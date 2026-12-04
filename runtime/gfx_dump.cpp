// Draw dump (USRDIR/dump_draws): for one frame after 20 s, writes everything
// the game's own draw call sees to USRDIR/hybrid_draws.txt, so the D3D
// replacement can be written against real data.
//
// The game's graphics layer keeps a 1140-byte render state block. The
// pending one is at *0x82761F40, the one last sent to D3D at *0x82761F3C.
// 82260468 is its "draw": it applies the pending state (8225FD48: textures,
// sampler and render states, shaders, constants, vertex/index buffers),
// then calls D3D's DrawVertices / DrawIndexedVertices. We wrap it, and a
// few of the D3D calls inside, and log what they get.
#include "rt.h"
#include "threads.h"
#include <stdio.h>
#include <string.h>
#include <stdarg.h>

#ifndef HYBRID_TITLE_ID
#define HYBRID_TITLE_ID "SMBH00001"
#endif

using namespace rt;

extern "C" PPC_FUNC(__imp__sub_8220ADC8);   // engine: set vertex shader
extern "C" PPC_FUNC(__imp__sub_8220ADD8);   // engine: set pixel shader
extern "C" PPC_FUNC(__imp__sub_8220B220);   // engine: flush batch (calls the draw)
PPC_FUNC(sub_8220ADC8);
PPC_FUNC(sub_8220ADD8);
PPC_FUNC(sub_8220B220);

namespace {

volatile bool s_armed = false;
volatile uint32_t s_thread = 0;   // dumping on this thread while nonzero
FILE* s_out = 0;
volatile bool s_active = false;   // a dump is being written (s_out stays a valid FILE once opened)
uint32_t s_draw = 0;

inline bool dumping() { return s_active; }   // every thread draws into the dump (loading screens draw from worker threads)

inline uint32_t gpuToGuest(uint32_t p) { return (p & 0x1FFFFFFFu) | 0x80000000u; }

void words(const char* tag, uint32_t a, uint32_t n)
{
    if (!a || !validGuest(a, n * 4)) { fprintf(s_out, "%s %08X: (not readable)\n", tag, a); return; }
    fprintf(s_out, "%s %08X:", tag, a);
    for (uint32_t i = 0; i < n; i++)
        fprintf(s_out, "%s%08X", (i % 8) ? " " : (i ? "\n    " : " "), rd32(a + i * 4));
    fprintf(s_out, "\n");
}

// an engine object at slot `off` of the state, plus the D3D object it holds
void object(const char* name, uint32_t s, uint32_t off, uint32_t d3dOff)
{
    const uint32_t o = rd32(s + off);
    if (!o) return;
    char tag[64];
    snprintf(tag, sizeof(tag), "  %s(+%u) obj", name, off);
    words(tag, o, 16);
    if (!validGuest(o + d3dOff, 4)) return;
    const uint32_t d = rd32(o + d3dOff);
    snprintf(tag, sizeof(tag), "  %s d3d(+%u)", name, d3dOff);
    words(tag, d, 16);
    // D3D resources carry their GPU fetch constant after the 0x18-byte
    // resource header: dump what the first address in it points at
    if (validGuest(d + 0x18, 8))
    {
        const uint32_t p = rd32(d + 0x18) & ~3u, p2 = rd32(d + 0x1C) & ~0xFFFu;
        snprintf(tag, sizeof(tag), "  %s data(+18)", name);
        if (p) words(tag, gpuToGuest(p), 32);
        snprintf(tag, sizeof(tag), "  %s data(+1C)", name);
        if (p2) words(tag, gpuToGuest(p2), 8);
    }
}

void dumpState()
{
    const uint32_t s = rd32(0x82761F40), cur = rd32(0x82761F3C);
    fprintf(s_out, "== draw %u: pending state %08X (current %08X), lr %08X\n", s_draw, s, cur, 0u);
    if (!validGuest(s, 1140)) return;
    words("  state", s, 1140 / 4);
    for (uint32_t i = 0; i < 16; i++)
    {
        char n[32];
        snprintf(n, sizeof(n), "tex%u", i);
        object(n, s, i * 4, 24);
        snprintf(n, sizeof(n), "samp%u", i);
        object(n, s, 76 + i * 4, 20);
    }
    object("ib", s, 64, 8);
    object("s68", s, 68, 8);
    object("vb", s, 72, 8);
    object("decl", s, 140, 8);
}

} // namespace

bool s_dumpEnabled = false;        // dump_draws is present
volatile bool s_requested = false; // R3 pressed: dump the next frame
uint32_t s_dumpCount = 0;

void rt::frameDumpArm() { s_armed = true; s_dumpEnabled = true; }
void rt::frameDumpRequest() { if (s_dumpEnabled && !s_active) s_requested = true; }

// from VdSwap: start after 20 s (or when R3 is pressed), stop at the
// presenting thread's next swap. The first dump goes to hybrid_draws.txt,
// later ones to hybrid_draws2.txt, hybrid_draws3.txt...
void rt::frameDumpSwap()
{
    if (!s_active)
    {
        if (s_armed ? g_vblankCount < 1200 : !s_requested) return;
        char name[32];
        if (s_dumpCount == 0) snprintf(name, sizeof(name), "hybrid_draws.txt");
        else snprintf(name, sizeof(name), "hybrid_draws%u.txt", s_dumpCount + 1);
        s_armed = s_requested = false;
        s_draw = 0;
        s_thread = currentThreadId();
        FILE* f = fopen((std::string("/dev_hdd0/game/" HYBRID_TITLE_ID "/USRDIR/") + name).c_str(), "w");
        if (!f) { s_thread = 0; return; }
        s_out = f;   // an earlier dump's FILE is left open: another thread may still be writing to it
        s_active = true;
        ++s_dumpCount;
        log("draw dump: one frame (presenting thread %u) into %s", s_thread, name);
        return;
    }
    // the next swap from any thread ends it (the presenting thread can exit mid-dump)
    fprintf(s_out, "== swap (thread %u), %u draws\n", currentThreadId(), s_draw);
    s_active = false;
    fflush(s_out);
    log("draw dump: done, %u draws (press R3 for another)", s_draw);
}

PPC_FUNC(sub_8220B220)
{
    if (dumping()) fprintf(s_out, "-- flush batch (8220B220) r3 %08X r4 %08X lr %08X\n", ctx.r3.u32, ctx.r4.u32, uint32_t(ctx.lr));
    __imp__sub_8220B220(ctx, base);
}

bool rt::frameDumpActive() { return dumping(); }

void rt::frameDumpPrintf(const char* fmt, ...)
{
    if (!dumping()) return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(s_out, fmt, ap);
    va_end(ap);
}

// from gfx.cpp's draw hook, before the game's own draw runs
void rt::frameDumpDraw()
{
    if (dumping())
    {
        dumpState();
        ++s_draw;
    }
}

static void constants(const char* what, PPCContext& ctx)
{
    // (device, first register, data, count of float4s, ...)
    const uint32_t first = ctx.r4.u32, data = ctx.r5.u32, count = ctx.r6.u32;
    fprintf(s_out, "  %s c%u x%u lr %08X r7 %08X\n", what, first, count, uint32_t(ctx.lr), ctx.r7.u32);
    if (count && count <= 64 && validGuest(data, count * 16))
        for (uint32_t i = 0; i < count; i++)
        {
            float f[4];
            for (int k = 0; k < 4; k++) { uint32_t u = rd32(data + i * 16 + k * 4); memcpy(&f[k], &u, 4); }
            fprintf(s_out, "    c%u = %g %g %g %g\n", first + i, f[0], f[1], f[2], f[3]);
        }
}

// from gfx.cpp's shader-constant hooks
void rt::frameDumpConstants(bool pixel, PPCContext& ctx)
{
    if (dumping()) constants(pixel ? "ps const (8227A138)" : "vs const (8227A030)", ctx);
}

static void shader(const char* what, PPCContext& ctx)
{
    fprintf(s_out, "  %s r3 %08X r4 %08X lr %08X\n", what, ctx.r3.u32, ctx.r4.u32, uint32_t(ctx.lr));
    words("    shader obj", ctx.r4.u32, 16);
}

PPC_FUNC(sub_8220ADC8)
{
    if (dumping()) shader("set vertex shader (8220ADC8)", ctx);
    __imp__sub_8220ADC8(ctx, base);
}

PPC_FUNC(sub_8220ADD8)
{
    if (dumping()) shader("set pixel shader (8220ADD8)", ctx);
    __imp__sub_8220ADD8(ctx, base);
}
