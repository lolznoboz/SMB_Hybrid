// Loads the decrypted, uncompressed default.xex (tools/xex_uncompress.py
// makes it) into guest memory, fills the indirect-call table and resolves
// the imports.
#include "rt.h"
#include "loader.h"
#include "threads.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <map>

namespace rt {

XexInfo g_xex;

static uint32_t be32(const uint8_t* p) { return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3]; }
static uint16_t be16(const uint8_t* p) { return uint16_t((p[0] << 8) | p[1]); }

static uint8_t* readFile(const char* path, uint32_t& size)
{
    FILE* f = fopen(path, "rb");
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    size = (uint32_t)ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t* d = (uint8_t*)malloc(size);
    if (d && fread(d, 1, size, f) != size) { free(d); d = 0; }
    fclose(f);
    return d;
}

// Every slot without a recompiled function points here, so a call into
// code the recompiler didn't treat as a function start stops with its
// address in the log instead of jumping to 0. For thunks (mtctr/bctr) the
// target is in ctr; for direct branches lr points just past the caller.
static void missingFunction(PPCContext& ctx, uint8_t* base)
{
    (void)base;
    log("call into code with no recompiled function: ctr %08X, lr %08X, last game function %s",
        ctx.ctr.u32, uint32_t(ctx.lr), ctx.lastFn ? ctx.lastFn : "?");
    log("  (add the target to the functions list in recomp/smb.toml)");
    backtrace(ctx);
    fatal("call into code with no recompiled function");
}

extern "C" void rt_badIndirectCall(PPCContext& ctx, uint32_t target)
{
    log("indirect call to %08X, which isn't game code (ctr %08X, lr %08X, last game function %s)",
        target, ctx.ctr.u32, uint32_t(ctx.lr), ctx.lastFn ? ctx.lastFn : "?");
    backtrace(ctx);
    gpuDumpRecent();
    fatal("indirect call outside the game's code");
}

static void fillCallTable()
{
    uint32_t n = 0;
    for (uint32_t a = PPC_CODE_BASE; a < PPC_CODE_BASE + PPC_CODE_SIZE; a += 4)
        *hostPtr<PPCFunc*>(uint32_t(PPC_IMAGE_BASE + PPC_IMAGE_SIZE + (a - PPC_CODE_BASE) * 2)) = missingFunction;
    for (PPCFuncMapping* m = PPCFuncMappings; m->host; ++m, ++n)
    {
        const uint32_t slot = uint32_t(PPC_IMAGE_BASE + PPC_IMAGE_SIZE + (uint32_t(m->guest) - PPC_CODE_BASE) * 2);
        *hostPtr<PPCFunc*>(slot) = m->host;
    }
    log("call table: %u functions", n);
}

static void resolveImports(const uint8_t* d, uint32_t headerOffset)
{
    const uint8_t* p = d + headerOffset;
    const uint32_t stringSize = be32(p + 4);
    const uint32_t libCount = be32(p + 8);
    std::vector<const char*> names;
    for (const char* s = (const char*)p + 12; s < (const char*)p + 12 + stringSize && *s; s += strlen(s) + 1)
        names.push_back(s);
    p += 12 + stringSize;

    for (uint32_t lib = 0; lib < libCount; lib++)
    {
        const uint32_t length = be32(p);
        const uint16_t nameIndex = be16(p + 0x24);
        const uint16_t count = be16(p + 0x26);
        const char* libName = nameIndex < names.size() ? names[nameIndex] : "?";
        const uint8_t* records = p + 0x28;

        // a function import has two records: its IAT slot (type 0) and its
        // thunk (type 1); a variable import only the slot
        std::map<uint32_t, uint32_t> thunks;     // ordinal -> thunk address
        for (uint32_t i = 0; i < count; i++)
        {
            const uint32_t addr = be32(records + i * 4);
            const uint32_t value = rd32(addr);
            if ((value >> 24) == 1)
                thunks[value & 0xFFFF] = addr;
        }
        uint32_t vars = 0;
        for (uint32_t i = 0; i < count; i++)
        {
            const uint32_t addr = be32(records + i * 4);
            const uint32_t value = rd32(addr);
            if ((value >> 24) != 0)
                continue;
            const uint32_t ordinal = value & 0xFFFF;
            std::map<uint32_t, uint32_t>::iterator t = thunks.find(ordinal);
            if (t != thunks.end())
            {
                wr32(addr, t->second);
            }
            else
            {
                // a kernel variable (KeDebugMonitorData, XboxHardwareInfo, ...):
                // point it at a zeroed block for now; real values per ordinal
                // go in kernel_data.cpp as they turn out to matter
                const uint32_t block = kernelVariable(libName, ordinal);
                wr32(addr, block);
                ++vars;
            }
        }
        log("imports from %s: %u functions, %u variables", libName, (uint32_t)thunks.size(), vars);
        p += length;
    }
}

bool loadImage(const char* path, uint32_t& entry)
{
    uint32_t size = 0;
    uint8_t* d = readFile(path, size);
    if (!d)
    {
        log("can't read %s", path);
        return false;
    }
    if (size < 24 || memcmp(d, "XEX2", 4) != 0)
    {
        log("%s isn't an XEX2 file", path);
        return false;
    }

    const uint32_t peOffset = be32(d + 8);
    const uint32_t securityOffset = be32(d + 16);
    const uint32_t headerCount = be32(d + 20);
    std::map<uint32_t, uint32_t> hdr;
    for (uint32_t i = 0; i < headerCount; i++)
        hdr[be32(d + 24 + i * 8)] = be32(d + 28 + i * 8);

    const uint32_t imageSize = be32(d + securityOffset + 4);
    const uint32_t imageBase = hdr.count(0x10201) ? hdr[0x10201] : 0;
    entry = hdr.count(0x10100) ? hdr[0x10100] : 0;

    if (hdr.count(0x3FF))
    {
        const uint8_t* ff = d + hdr[0x3FF];
        if (be16(ff + 4) != 0 || be16(ff + 6) != 0)
        {
            log("%s is still encrypted or compressed: make it with tools/xex_uncompress.py", path);
            return false;
        }
    }
    if (imageBase != PPC_IMAGE_BASE || imageSize != PPC_IMAGE_SIZE)
    {
        log("image %08X+%X doesn't match the recompiled code (%08X+%X): wrong default.xex?",
            imageBase, imageSize, (uint32_t)PPC_IMAGE_BASE, (uint32_t)PPC_IMAGE_SIZE);
        return false;
    }
    if (peOffset + imageSize > size)
    {
        log("%s is truncated", path);
        return false;
    }

    memcpy(host(imageBase), d + peOffset, imageSize);
    log("image: %08X..%08X, entry %08X", imageBase, imageBase + imageSize, entry);

    g_xex.stackSize = hdr.count(0x20200) ? hdr[0x20200] : 0x40000;
    if (hdr.count(0x20104))
    {
        const uint8_t* t = d + hdr[0x20104];
        g_xex.tlsSlots = be32(t);
        g_xex.tlsRawData = be32(t + 4);
        g_xex.tlsDataSize = be32(t + 8);
        g_xex.tlsRawSize = be32(t + 12);
        log("TLS: %u slots, %u bytes of data (%u initialised from %08X)", g_xex.tlsSlots,
            g_xex.tlsDataSize, g_xex.tlsRawSize, g_xex.tlsRawData);
    }

    fillCallTable();
    if (hdr.count(0x103FF))
        resolveImports(d, hdr[0x103FF]);

    free(d);
    return true;
}

} // namespace rt
