// Video / graphics-interrupt imports (the parts of Vd* the 360's own
// Direct3D needs to get through device creation).
#include "rt.h"
#include "threads.h"
#include <string.h>

using namespace rt;

static void wrf(uint32_t a, float f) { uint32_t u; memcpy(&u, &f, 4); wr32(a, u); }

// X_VIDEO_MODE (0x30 bytes): width, height, interlaced, widescreen, hi-def,
// refresh rate (float), standard (1 = NTSC), then two fields Xenia fills
// with 0x4A and 0x01, then reserved. Report 1280x720 progressive 60 Hz.
static void fillVideoMode(uint32_t p)
{
    memset(host(p), 0, 0x30);
    wr32(p + 0x00, 1280);
    wr32(p + 0x04, 720);
    wr32(p + 0x08, 0);
    wr32(p + 0x0C, 1);
    wr32(p + 0x10, 1);
    wrf(p + 0x14, 60.0f);
    wr32(p + 0x18, 1);
    wr32(p + 0x1C, 0x4A);
    wr32(p + 0x20, 0x01);
}

GUEST_IMPORT(VdQueryVideoMode) { fillVideoMode(ctx.r3.u32); }
GUEST_IMPORT(XGetVideoMode) { fillVideoMode(ctx.r3.u32); }

// void VdSetGraphicsInterruptCallback(routine, context)
GUEST_IMPORT(VdSetGraphicsInterruptCallback) { setGraphicsInterrupt(ctx.r3.u32, ctx.r4.u32); }

// KDPC: +0xC routine, +0x10 context, +0x14 arg1, +0x18 arg2
GUEST_IMPORT(KeInitializeDpc)
{
    const uint32_t dpc = ctx.r3.u32;
    memset(host(dpc), 0, 0x1C);
    wr16(dpc, 0x13);           // DpcObject
    wr32(dpc + 0x0C, ctx.r4.u32);
    wr32(dpc + 0x10, ctx.r5.u32);
}

// BOOLEAN KeInsertQueueDpc(dpc, arg1, arg2): run it right away on this
// thread, routine(dpc, context, arg1, arg2)
GUEST_IMPORT(KeInsertQueueDpc)
{
    const uint32_t dpc = ctx.r3.u32;
    const uint32_t routine = rd32(dpc + 0x0C);
    wr32(dpc + 0x14, ctx.r4.u32);
    wr32(dpc + 0x18, ctx.r5.u32);
    PPCFunc* fn = routine ? PPC_LOOKUP_FUNC(g_base, routine) : 0;
    if (fn)
    {
        PPCContext saved = ctx;
        ctx.r3.u64 = dpc;
        ctx.r4.u64 = rd32(dpc + 0x10);
        ctx.r5.u64 = rd32(dpc + 0x14);
        ctx.r6.u64 = rd32(dpc + 0x18);
        fn(ctx, base);
        ctx = saved;
    }
    ctx.r3.u64 = 1;
}
