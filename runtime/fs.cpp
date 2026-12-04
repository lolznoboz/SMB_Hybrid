// File system imports. The 360 game opens paths like "game:\Levels\1-1.smbl"
// or "\Device\Cdrom0\gamedata.dat"; those map onto the PS3's USRDIR, where
// the 360 game's files go (gamedata.dat, locdb.txt, ...). The 360 is
// case-insensitive and the PS3 isn't, so names are matched ignoring case.
//
// Handles are guest objects (type byte 0x20), mapped to host FILE*s here.
// Every open is logged, which shows what the game loads and in what order.
#include "rt.h"
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <map>
#include <string>
#include <vector>
#ifdef __PPU__
#include <sys/file.h>
#else
#include <dirent.h>
#include <sys/stat.h>
#endif

using namespace rt;

#ifndef HYBRID_TITLE_ID
#define HYBRID_TITLE_ID "SMBH00001"
#endif

namespace {

#ifdef __PPU__
const char* kRoot = "/dev_hdd0/game/" HYBRID_TITLE_ID "/USRDIR/";
#else
const char* kRoot = "./";
#endif

const uint32_t STATUS_SUCCESS = 0;
const uint32_t STATUS_END_OF_FILE = 0xC0000011;
const uint32_t STATUS_OBJECT_NAME_NOT_FOUND = 0xC0000034;
const uint32_t STATUS_INVALID_HANDLE = 0xC0000008;
const uint32_t STATUS_INVALID_PARAMETER = 0xC000000D;

struct OpenFile
{
    FILE* f = 0;
    std::string path;
    bool directory = false;
    uint64_t position = 0;
    uint64_t size = 0;
};

std::map<uint32_t, OpenFile> s_files;
volatile uint32_t s_lock = 0;   // guards s_files

struct Lock
{
    Lock() { while (!__sync_bool_compare_and_swap(&s_lock, 0u, 1u)) {} }
    ~Lock() { __sync_synchronize(); s_lock = 0; }
};

// "game:\a\b.txt", "d:\a", "\Device\Cdrom0\a", "\Device\Harddisk0\Partition1\a"
// -> "a/b.txt" relative to the root
std::string guestPathToRelative(std::string p)
{
    for (char& c : p) if (c == '\\') c = '/';
    static const char* prefixes[] = { "/Device/Cdrom0/", "/Device/Harddisk0/Partition1/", "/Device/Harddisk0/" };
    for (const char* pre : prefixes)
        if (strncasecmp(p.c_str(), pre, strlen(pre)) == 0) return p.substr(strlen(pre));
    // the save device: "save:\x" (the game prefixes it with "game:\") is USRDIR/save/x
    for (size_t i = 0; i + 5 <= p.size(); i++)
        if (strncasecmp(p.c_str() + i, "save:", 5) == 0)
        {
            std::string rest = p.substr(i + 5);
            while (!rest.empty() && rest[0] == '/') rest.erase(0, 1);
            return "save/" + rest;
        }
    const size_t colon = p.find(':');
    if (colon != std::string::npos)
    {
        p = p.substr(colon + 1);
    }
    while (!p.empty() && p[0] == '/') p.erase(0, 1);
    return p;
}

// file system helpers: the PS3's own calls (newlib's stat/opendir aren't
// wired up in PSL1GHT), POSIX elsewhere
bool statPath(const std::string& path, bool* isDir, uint64_t* size)
{
#ifdef __PPU__
    // sysFsStat isn't in this PSL1GHT's libraries: a directory is something
    // sysFsOpendir accepts, a file something fopen opens
    s32 fd;
    if (sysFsOpendir(path.c_str(), &fd) == 0)
    {
        sysFsClosedir(fd);
        if (isDir) *isDir = true;
        if (size) *size = 0;
        return true;
    }
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) return false;
    if (size) { fseek(f, 0, SEEK_END); *size = (uint64_t)ftell(f); }
    fclose(f);
    if (isDir) *isDir = false;
#else
    struct stat st;
    if (stat(path.c_str(), &st) != 0) return false;
    if (isDir) *isDir = S_ISDIR(st.st_mode);
    if (size) *size = (uint64_t)st.st_size;
#endif
    return true;
}

bool exists(const std::string& path, bool* isDir = 0) { return statPath(path, isDir, 0); }

// finds `part` in directory `dir` ignoring case; returns the real name or ""
std::string findInDir(const std::string& dir, const std::string& part)
{
    std::string found;
#ifdef __PPU__
    s32 fd;
    if (sysFsOpendir(dir.c_str(), &fd) != 0) return found;
    sysFSDirent e;
    u64 read = 0;
    while (sysFsReaddir(fd, &e, &read) == 0 && read != 0)
        if (strcasecmp(e.d_name, part.c_str()) == 0) { found = e.d_name; break; }
    sysFsClosedir(fd);
#else
    if (DIR* d = opendir(dir.c_str()))
    {
        while (dirent* e = readdir(d))
            if (strcasecmp(e->d_name, part.c_str()) == 0) { found = e->d_name; break; }
        closedir(d);
    }
#endif
    return found;
}

// resolve each path component case-insensitively; returns "" when missing
std::string resolveHostPath(const std::string& rel)
{
    std::string cur = kRoot;
    size_t start = 0;
    while (start <= rel.size())
    {
        size_t end = rel.find('/', start);
        if (end == std::string::npos) end = rel.size();
        const std::string part = rel.substr(start, end - start);
        start = end + 1;
        if (part.empty() || part == ".") { if (end == rel.size()) break; continue; }
        std::string next = cur + part;
        if (!exists(next))
        {
            const std::string real = findInDir(cur, part);
            if (real.empty()) return "";
            next = cur + real;
        }
        cur = next;
        if (end < rel.size()) cur += "/";
        if (end == rel.size()) break;
    }
    return cur;
}

std::string guestString(uint32_t ansiString)
{
    if (!ansiString) return "";
    const uint16_t len = rd16(ansiString);
    const uint32_t buf = rd32(ansiString + 4);
    return std::string((const char*)host(buf), len);
}

// OBJECT_ATTRIBUTES: u32 root, u32 name (ANSI_STRING*), u32 attributes
std::string objectName(uint32_t attrs)
{
    return guestString(rd32(attrs + 4));
}

void setIoStatus(uint32_t iosb, uint32_t status, uint32_t info)
{
    if (!iosb) return;
    wr32(iosb, status);
    wr32(iosb + 4, info);
}

void wr64(uint32_t a, uint64_t v) { wr32(a, (uint32_t)(v >> 32)); wr32(a + 4, (uint32_t)v); }

// FILE_NETWORK_OPEN_INFORMATION (0x38): 4 times, allocation size, end of
// file, attributes
void writeNetworkOpenInfo(uint32_t p, uint64_t size, bool dir)
{
    memset(host(p), 0, 0x38);
    const uint64_t t = 0x01D6F0000000000ull;   // some time in 2021
    wr64(p + 0x00, t); wr64(p + 0x08, t); wr64(p + 0x10, t); wr64(p + 0x18, t);
    wr64(p + 0x20, (size + 0xFFF) & ~0xFFFull);
    wr64(p + 0x28, size);
    wr32(p + 0x30, dir ? 0x10 : 0x80);   // FILE_ATTRIBUTE_DIRECTORY / NORMAL
}

// USRDIR/save, made when the game first writes there
void ensureSaveDir()
{
    const std::string d = std::string(kRoot) + "save";
    if (exists(d)) return;
#ifdef __PPU__
    sysFsMkdir(d.c_str(), 0755);
#else
    mkdir(d.c_str(), 0755);
#endif
    log("save device: made %s", d.c_str());
}

uint32_t openCommon(PPCContext& ctx, uint32_t pHandle, uint32_t attrs, uint32_t iosb, uint32_t disposition, const char* who)
{
    const std::string name = objectName(attrs);
    const std::string rel = guestPathToRelative(name);
    std::string hostPath = resolveHostPath(rel);
    const bool create = disposition == 0 || disposition == 2 || disposition == 3 || disposition == 4 || disposition == 5;

    OpenFile of;
    if (hostPath.empty())
    {
        if (!create)
        {
            log("%s \"%s\": not found", who, name.c_str());
            setIoStatus(iosb, STATUS_OBJECT_NAME_NOT_FOUND, 0);
            return STATUS_OBJECT_NAME_NOT_FOUND;
        }
        hostPath = std::string(kRoot) + rel;
        if (rel.compare(0, 5, "save/") == 0) ensureSaveDir();
    }
    bool isDir = false;
    const bool there = exists(hostPath, &isDir);
    of.path = hostPath;
    if (there && isDir)
    {
        of.directory = true;
    }
    else
    {
        const char* mode = "rb";
        if (disposition == 2 || disposition == 4 || disposition == 5 || disposition == 0) mode = "w+b";
        else if (disposition == 3) mode = there ? "r+b" : "w+b";
        of.f = fopen(hostPath.c_str(), mode);
        if (!of.f && strcmp(mode, "rb") != 0 && there) of.f = fopen(hostPath.c_str(), "rb");
        if (!of.f)
        {
            log("%s \"%s\" -> %s: can't open (%s)", who, name.c_str(), hostPath.c_str(), mode);
            setIoStatus(iosb, STATUS_OBJECT_NAME_NOT_FOUND, 0);
            return STATUS_OBJECT_NAME_NOT_FOUND;
        }
        fseek(of.f, 0, SEEK_END);
        of.size = (uint64_t)ftell(of.f);
        fseek(of.f, 0, SEEK_SET);
    }

    const uint32_t h = systemAlloc(16, 16);
    *host(h) = 0x20;
    {
        Lock l;
        s_files[h] = of;
    }
    wr32(pHandle, h);
    log("%s \"%s\" -> %s (%s, %llu bytes) = handle %08X", who, name.c_str(), hostPath.c_str(),
        of.directory ? "directory" : "file", (unsigned long long)of.size, h);
    // from the font on (the first resource the game loads after its
    // shaders), log every runtime call and game function (see
    // rt::g_traceAll), when USRDIR has a file called trace_on
    static bool s_traceChecked = false;
    if (!s_traceChecked && name.find("EFIGS") != std::string::npos)
    {
        s_traceChecked = true;
        FILE* t = fopen((std::string(kRoot) + "trace_on").c_str(), "rb");
        if (t) fclose(t);
        if (t)
        {
        g_traceAll = true;
        rt_traceFunctions = 1;
        log("tracing every runtime call and every game function entry from here on");
        }
    }
    setIoStatus(iosb, STATUS_SUCCESS, there ? 1 /* FILE_OPENED */ : 2 /* FILE_CREATED */);
    (void)ctx;
    return STATUS_SUCCESS;
}

OpenFile* find(uint32_t h)
{
    Lock l;
    std::map<uint32_t, OpenFile>::iterator i = s_files.find(h);
    return i == s_files.end() ? 0 : &i->second;
}

} // namespace

bool rt::closeFileHandle(uint32_t h)
{
    Lock l;
    std::map<uint32_t, OpenFile>::iterator i = s_files.find(h);
    if (i == s_files.end()) return false;
    if (i->second.f) fclose(i->second.f);
    s_files.erase(i);
    return true;
}

// NTSTATUS NtCreateFile(HANDLE*, access, OBJECT_ATTRIBUTES*, IO_STATUS_BLOCK*,
//                       LARGE_INTEGER* allocationSize, attributes, share, disposition)
GUEST_IMPORT(NtCreateFile)
{
    ctx.r3.u64 = openCommon(ctx, ctx.r3.u32, ctx.r5.u32, ctx.r6.u32, ctx.r10.u32, "NtCreateFile");
}

// NTSTATUS NtOpenFile(HANDLE*, access, OBJECT_ATTRIBUTES*, IO_STATUS_BLOCK*, share, options)
GUEST_IMPORT(NtOpenFile)
{
    ctx.r3.u64 = openCommon(ctx, ctx.r3.u32, ctx.r5.u32, ctx.r6.u32, 1 /* FILE_OPEN */, "NtOpenFile");
}

// NTSTATUS NtReadFile(HANDLE, event, apc, apcContext, IO_STATUS_BLOCK*, buffer, length, LARGE_INTEGER* offset)
GUEST_IMPORT(NtReadFile)
{
    OpenFile* of = find(ctx.r3.u32);
    const uint32_t iosb = ctx.r7.u32, buf = ctx.r8.u32, len = ctx.r9.u32, pOffset = ctx.r10.u32;
    if (!of || !of->f) { setIoStatus(iosb, STATUS_INVALID_HANDLE, 0); ctx.r3.u64 = STATUS_INVALID_HANDLE; return; }
    CHECK_GUEST("NtReadFile", "buffer", buf, len);
    uint64_t offset = of->position;
    if (pOffset)
    {
        const uint64_t o = ((uint64_t)rd32(pOffset) << 32) | rd32(pOffset + 4);
        if (o != 0xFFFFFFFFFFFFFFFEull) offset = o;    // -2 = current position
    }
    fseek(of->f, (long)offset, SEEK_SET);
    const size_t n = fread(host(buf), 1, len, of->f);
    of->position = offset + n;
    if (ctx.r4.u32) wr32(ctx.r4.u32 + 4, 1);           // signal the event, if any
    const uint32_t status = (n == 0 && len != 0) ? STATUS_END_OF_FILE : STATUS_SUCCESS;
    setIoStatus(iosb, status, (uint32_t)n);
    ctx.r3.u64 = status;
}

// NTSTATUS NtWriteFile(HANDLE, event, apc, apcContext, IO_STATUS_BLOCK*, buffer, length, LARGE_INTEGER* offset)
GUEST_IMPORT(NtWriteFile)
{
    OpenFile* of = find(ctx.r3.u32);
    const uint32_t iosb = ctx.r7.u32, buf = ctx.r8.u32, len = ctx.r9.u32, pOffset = ctx.r10.u32;
    if (!of || !of->f) { setIoStatus(iosb, STATUS_INVALID_HANDLE, 0); ctx.r3.u64 = STATUS_INVALID_HANDLE; return; }
    CHECK_GUEST("NtWriteFile", "buffer", buf, len);
    uint64_t offset = of->position;
    if (pOffset)
    {
        const uint64_t o = ((uint64_t)rd32(pOffset) << 32) | rd32(pOffset + 4);
        if (o != 0xFFFFFFFFFFFFFFFEull) offset = o;
    }
    fseek(of->f, (long)offset, SEEK_SET);
    const size_t n = fwrite(host(buf), 1, len, of->f);
    of->position = offset + n;
    if (of->position > of->size) of->size = of->position;
    if (ctx.r4.u32) wr32(ctx.r4.u32 + 4, 1);
    setIoStatus(iosb, STATUS_SUCCESS, (uint32_t)n);
    ctx.r3.u64 = STATUS_SUCCESS;
}

// NTSTATUS NtQueryInformationFile(HANDLE, IO_STATUS_BLOCK*, info, length, class)
GUEST_IMPORT(NtQueryInformationFile)
{
    OpenFile* of = find(ctx.r3.u32);
    const uint32_t iosb = ctx.r4.u32, info = ctx.r5.u32, len = ctx.r6.u32, cls = ctx.r7.u32;
    if (!of) { setIoStatus(iosb, STATUS_INVALID_HANDLE, 0); ctx.r3.u64 = STATUS_INVALID_HANDLE; return; }
    switch (cls)
    {
    case 5:     // FileStandardInformation: allocation, end of file, links, delete pending, directory
        memset(host(info), 0, 24);
        wr64(info, (of->size + 0xFFF) & ~0xFFFull);
        wr64(info + 8, of->size);
        wr32(info + 16, 1);
        *host(info + 21) = of->directory ? 1 : 0;
        setIoStatus(iosb, STATUS_SUCCESS, 24);
        break;
    case 14:    // FilePositionInformation
        wr64(info, of->position);
        setIoStatus(iosb, STATUS_SUCCESS, 8);
        break;
    case 34:    // FileNetworkOpenInformation
        writeNetworkOpenInfo(info, of->size, of->directory);
        setIoStatus(iosb, STATUS_SUCCESS, 0x38);
        break;
    default:
        log("NtQueryInformationFile: class %u (length %u) not handled", cls, len);
        setIoStatus(iosb, STATUS_INVALID_PARAMETER, 0);
        ctx.r3.u64 = STATUS_INVALID_PARAMETER;
        return;
    }
    ctx.r3.u64 = STATUS_SUCCESS;
}

// NTSTATUS NtSetInformationFile(HANDLE, IO_STATUS_BLOCK*, info, length, class)
GUEST_IMPORT(NtSetInformationFile)
{
    OpenFile* of = find(ctx.r3.u32);
    const uint32_t iosb = ctx.r4.u32, info = ctx.r5.u32, cls = ctx.r7.u32;
    if (!of) { setIoStatus(iosb, STATUS_INVALID_HANDLE, 0); ctx.r3.u64 = STATUS_INVALID_HANDLE; return; }
    switch (cls)
    {
    case 14:    // FilePositionInformation
        of->position = ((uint64_t)rd32(info) << 32) | rd32(info + 4);
        break;
    case 13:    // FileDispositionInformation (delete on close): ignored
    case 19:    // FileAllocationInformation
        break;
    case 20:    // FileEndOfFileInformation: only extending/truncating our idea of it
        of->size = ((uint64_t)rd32(info) << 32) | rd32(info + 4);
        break;
    default:
        log("NtSetInformationFile: class %u not handled", cls);
        break;
    }
    setIoStatus(iosb, STATUS_SUCCESS, 0);
    ctx.r3.u64 = STATUS_SUCCESS;
}

// NTSTATUS NtQueryFullAttributesFile(OBJECT_ATTRIBUTES*, FILE_NETWORK_OPEN_INFORMATION*)
GUEST_IMPORT(NtQueryFullAttributesFile)
{
    const std::string name = objectName(ctx.r3.u32);
    const std::string hostPath = resolveHostPath(guestPathToRelative(name));
    bool isDir = false;
    if (hostPath.empty() || !exists(hostPath, &isDir))
    {
        ctx.r3.u64 = STATUS_OBJECT_NAME_NOT_FOUND;
        return;
    }
    uint64_t size = 0;
    statPath(hostPath, 0, &size);
    writeNetworkOpenInfo(ctx.r4.u32, isDir ? 0 : size, isDir);
    ctx.r3.u64 = STATUS_SUCCESS;
}

GUEST_IMPORT(NtFlushBuffersFile)
{
    OpenFile* of = find(ctx.r3.u32);
    if (of && of->f) fflush(of->f);
    setIoStatus(ctx.r4.u32, STATUS_SUCCESS, 0);
    ctx.r3.u64 = STATUS_SUCCESS;
}

std::string rt::hostPathFor(const std::string& guestPath)
{
    return resolveHostPath(guestPathToRelative(guestPath));
}

// debugging switches, checked once at startup: empty files in USRDIR
void rt::checkDebugSwitches()
{
    if (FILE* f = fopen((std::string(kRoot) + "trace_frame").c_str(), "rb"))
    {
        fclose(f);
        g_frameTraceArmed = true;
        log("frame trace armed: two frames of the presenting thread after 20 s");
    }
    if (FILE* f = fopen((std::string(kRoot) + "dump_draws").c_str(), "rb"))
    {
        fclose(f);
        frameDumpArm();
        log("draw dump armed: one frame of draw calls after 20 s");
    }
}
