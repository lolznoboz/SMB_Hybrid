// Replacements for a few of the game's own functions. The recompiled code
// defines every sub_X as a weak alias of __imp__sub_X, so a strong sub_X
// here takes its place for every direct call (and the call table still
// points at the original for indirect ones).
//
// gamedata.dat: the game opens it with its "read the whole file into
// memory" flag (0x40) and serves every file inside it out of that 97 MB
// buffer. That fits in the 360's 512 MB but not next to the game's 90 MB
// pool in ours. So the open drops the flag, which leaves the archive as an
// ordinary file stream (the archive reads its directory through it), and
// the one function that copies a file's bytes out of the buffer reads them
// from disk instead.
#include "rt.h"
#include <stdio.h>
#include <string.h>
#include <ctype.h>
#ifdef __PPU__
#include <sys/thread.h>
#endif

#ifndef HYBRID_TITLE_ID
#define HYBRID_TITLE_ID "SMBH00001"
#endif

using namespace rt;

extern "C" PPC_FUNC(__imp__sub_82106DE0);
extern "C" PPC_FUNC(__imp__sub_820EFDF0);
extern "C" PPC_FUNC(__imp__sub_820E1E00);
PPC_FUNC(sub_820E1E00);
PPC_FUNC(sub_820EFDF0);
PPC_FUNC(sub_82106DE0);
PPC_FUNC(sub_821EF8A0);

namespace {

#ifdef __PPU__
const char* kDatPath = "/dev_hdd0/game/" HYBRID_TITLE_ID "/USRDIR/gamedata.dat";
#else
const char* kDatPath = "./gamedata.dat";
#endif

FILE* s_dat = 0;
// The game reads archive files from more than one thread (the main thread
// and its background loader), and a shared FILE's seek + read isn't atomic:
// without this, one thread's seek lands between the other's seek and read
// and it gets bytes from the wrong file.
volatile int s_datLock = 0;
struct DatLock
{
    DatLock() { while (__sync_lock_test_and_set(&s_datLock, 1)) { yieldNow(); } }
    ~DatLock() { __sync_lock_release(&s_datLock); }
    static void yieldNow()
    {
#ifdef __PPU__
        sysThreadYield();
#endif
    }
};
uint64_t s_datReads = 0, s_datBytes = 0;

bool endsWithNoCase(const char* s, const char* tail)
{
    const size_t n = strlen(s), m = strlen(tail);
    if (n < m) return false;
    for (size_t i = 0; i < m; i++)
        if (tolower((unsigned char)s[n - m + i]) != tolower((unsigned char)tail[i])) return false;
    return true;
}

} // namespace

// File object constructor (thunk to 821E4D78): r3 = object, r4 = open
// description { name, mode, flags, buffer, size, convertPath, ... }.
PPC_FUNC(sub_82106DE0)
{
    const uint32_t desc = ctx.r4.u32;
    if (validGuest(desc, 12))
    {
        const uint32_t name = rd32(desc), flags = rd32(desc + 8);
        if ((flags & 0x40) && validGuest(name, 1))
        {
            char buf[260];
            size_t i = 0;
            for (; i < sizeof(buf) - 1 && validGuest(name + i, 1) && rd8(name + i); i++) buf[i] = (char)rd8(name + i);
            buf[i] = 0;
            if (endsWithNoCase(buf, "gamedata.dat"))
            {
                wr32(desc + 8, flags & ~0x40u);
                log("gamedata.dat: opened as a stream, files inside are read from disk on demand");
            }
        }
    }
    __imp__sub_82106DE0(ctx, base);
}

// Archive read: copies n bytes at absolute offset `off` of the archive's
// in-memory file to dest (r3 archive, r4 dest, r5 offset, r6 n); the
// original is "memcpy(dest, archive->file->buffer + off, n)".
PPC_FUNC(sub_821EF8A0)
{
    const uint32_t dest = ctx.r4.u32, off = ctx.r5.u32, n = ctx.r6.u32;
    if (g_traceAll)
        log("archive read: %u bytes at %08X -> %08X (lr %08X)", n, off, dest, uint32_t(ctx.lr));
    if (n && !validGuest(dest, n))
        badPointer("archive read", "destination", dest, ctx);
    size_t got = 0;
    {
        DatLock lock;
        if (!s_dat)
        {
            s_dat = fopen(kDatPath, "rb");
            if (!s_dat) fatal("can't open %s", kDatPath);
        }
        if (n && fseek(s_dat, (long)off, SEEK_SET) == 0)
            got = fread(host(dest), 1, n, s_dat);
        ++s_datReads;
        s_datBytes += n;
    }
    if (got != n)
    {
        log("gamedata.dat: read of %u bytes at %08X got %u", n, off, (unsigned)got);
        if (got < n) memset(host(dest + got), 0, n - got);
    }
    ctx.r3.u64 = dest;   // memcpy returns dest
}

// The game's main heap: HeapCreate(0, 90 MB, 0) (thunk 820EFDF0, from
// sub_821E0530 / sub_821E0590). 90 MB is the initial commit of a growable
// heap (maximum 0), a budget the 360's 512 MB affords; we don't have it
// spare, so start it at 24 MB and let it grow in segments like any
// growable heap when the game really needs more.
PPC_FUNC(sub_820EFDF0)
{
    const uint32_t kGameHeapInitial = 0x5A00000, kOurInitial = 24u << 20;
    if (ctx.r4.u32 == kGameHeapInitial && ctx.r5.u32 == 0)
    {
        log("HeapCreate: main heap %u MB -> %u MB initial (growable)", ctx.r4.u32 >> 20, kOurInitial >> 20);
        ctx.r4.u64 = kOurInitial;
    }
    __imp__sub_820EFDF0(ctx, base);
}

// Direct3D's "the GPU looks hung" handler (called from its wait loop,
// sub_8226CF80, after 5 s without progress). It resets the GPU and replays
// the ring, so worth knowing about when it happens.
PPC_FUNC(sub_820E1E00)
{
    log("Direct3D: GPU hang check fired (device %08X)", ctx.r3.u32);
    backtrace(ctx);
    __imp__sub_820E1E00(ctx, base);
    log("Direct3D: GPU hang check returned %08X", ctx.r3.u32);
}
