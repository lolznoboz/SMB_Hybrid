// The game's draws through the RSX renderer of the PS3 rewrite.
//
// The game's graphics layer (all original 360 code) keeps a 1140-byte render
// state block. Each draw fills the pending block (*0x82761F40) and calls
// 82260468, which hands the block's differences to the 360's Direct3D and
// draws. We let that run (Direct3D's commands still go to the null GPU in
// gpu.cpp, so its bookkeeping stays right) and then draw the same thing
// with the RSX:
//
//   state +0     stream 0: engine vertex buffer (+12 stride, +24 D3D buffer,
//                whose fetch constant at +0x18 holds the data address)
//   state +76    sampler 0: engine texture (+20 -> {w, h, D3D texture})
//   state +148   primitive count; +152 nonzero when there is something to
//                draw; +156 primitive type (0 list, 1 fan, 2 strip, ...)
//   vertex shader c0..c3   world-view-projection, one row per output
//   vertex shader c28..c29 texture coordinate transform (when the shader
//                has one: the game sets it right before such draws)
//   pixel shader c0, c2 colour transform: the sprite shader is
//                tex * c0 + c2 (_fragMulAddChannel1), which is exactly the
//                renderer's mul/add. Not every write goes through D3D's
//                SetPixelShaderConstantF, so they're read from Direct3D's
//                own constant shadow in the device (VS at +0x780, PS at
//                +0x1780, 16 bytes a register).
//
// Vertices are float x, y, u, v (stride 16) for everything the menus draw.
//
// Textures: the game's texture creation (82261348) is replaced for images
// loaded from a file or from memory (PNGs): the PNG goes straight to an RSX
// texture, and the game gets a placeholder Direct3D texture with no memory
// behind it. That keeps every texture out of guest memory (they were 5.4 MB
// each, and the menus alone ran the arena out). Textures the game creates
// empty (render targets) still go through the original.
//
// USRDIR/nogfx turns all this off.
#include "rt.h"
#include "threads.h"
#include "smb/Platform.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <math.h>
#include <map>
#include <vector>
#include <malloc.h>
#ifdef __ALTIVEC__
#include <altivec.h>
#undef vector
#undef pixel
#undef bool
#endif
#ifdef __PPU__
#include <sys/thread.h>
#include <sys/systime.h>
#include <sys/file.h>
#endif

#ifndef HYBRID_TITLE_ID
#define HYBRID_TITLE_ID "SMBH00001"
#endif

namespace smb {
IRenderer* hybridRenderer();
bool hybridRendererInit();
void hybridPump();
bool hybridQuitRequested();
void hybridShutdown();
u32* hybridLoadPixels(const u8* png, size_t size, const char* cachePath, u32* w, u32* h, u32* pitch, bool* fromCache);
TextureHandle hybridCreateTextureArgb(const u32* argb, u32 w, u32 h, u32 pitch);
}

using namespace rt;

extern "C" PPC_FUNC(__imp__sub_82260468);   // engine: apply state + draw
extern "C" PPC_FUNC(__imp__sub_82261348);   // engine: create texture
extern "C" PPC_FUNC(__imp__sub_8227A030);   // D3D: set vertex shader constants
extern "C" PPC_FUNC(__imp__sub_8227A138);   // D3D: set pixel shader constants
extern "C" PPC_FUNC(__imp__sub_8225FD48);   // engine: apply the pending state to D3D
extern "C" PPC_FUNC(__imp__sub_82287148);   // D3D: DrawVertices
extern "C" PPC_FUNC(__imp__sub_82287600);   // D3D: DrawIndexedVertices
PPC_FUNC(sub_8225FD48);
extern "C" PPC_FUNC(__imp__sub_82264DF0);   // shader key builder: reset
extern "C" PPC_FUNC(__imp__sub_82265328);   // shader key builder: add a fragment
extern "C" PPC_FUNC(__imp__sub_82265EA8);   // shader key builder: find / make the shader
PPC_FUNC(sub_82264DF0);
PPC_FUNC(sub_82265328);
PPC_FUNC(sub_82265EA8);
PPC_FUNC(sub_821E1D50);   // 4x4 multiply (native.cpp)
extern "C" PPC_FUNC(__imp__sub_820E3220);
PPC_FUNC(sub_820E3220);
extern "C" PPC_FUNC(__imp__sub_820E5FC0);
PPC_FUNC(sub_820E5FC0);
extern "C" PPC_FUNC(__imp__sub_820F5F00);
PPC_FUNC(sub_820F5F00);
extern "C" PPC_FUNC(__imp__sub_820D7910);
PPC_FUNC(sub_820D7910);
extern "C" PPC_FUNC(__imp__sub_820D18A0);
PPC_FUNC(sub_820D18A0);
extern "C" PPC_FUNC(__imp__sub_820F7680);
PPC_FUNC(sub_820F7680);
extern "C" PPC_FUNC(__imp__sub_820DF590);
PPC_FUNC(sub_820DF590);
extern "C" PPC_FUNC(__imp__sub_82107710);
PPC_FUNC(sub_82107710);
extern "C" PPC_FUNC(__imp__sub_820D8A80);
PPC_FUNC(sub_820D8A80);
extern "C" PPC_FUNC(__imp__sub_820F1710);
PPC_FUNC(sub_820F1710);
extern "C" PPC_FUNC(__imp__sub_820EC680);
PPC_FUNC(sub_820EC680);
extern "C" PPC_FUNC(__imp__sub_820EE8E0);
PPC_FUNC(sub_820EE8E0);
extern "C" PPC_FUNC(__imp__sub_820DFA90);
PPC_FUNC(sub_820DFA90);
extern "C" PPC_FUNC(__imp__sub_821045A0);
PPC_FUNC(sub_821045A0);
extern "C" PPC_FUNC(__imp__sub_820FE380);
PPC_FUNC(sub_820FE380);
extern "C" PPC_FUNC(__imp__sub_820F9060);
PPC_FUNC(sub_820F9060);
extern "C" PPC_FUNC(__imp__sub_8211BA30);
PPC_FUNC(sub_8211BA30);
PPC_FUNC(sub_82287148);
PPC_FUNC(sub_82287600);
PPC_FUNC(sub_8211D460);                     // engine: matrix = identity
PPC_FUNC(sub_82260468);
PPC_FUNC(sub_82261348);
PPC_FUNC(sub_8227A030);
PPC_FUNC(sub_8227A138);
PPC_FUNC(sub_821E3410);                     // game: operator new

namespace {

smb::IRenderer* s_r = 0;
volatile bool s_shutDown = false;
bool s_shadowing = false;
bool s_lights = false;      // draw the level lights (USRDIR/lights): see drawState   // between a light's stencil reset and its light draw   // the RSX is stopped (quitting): draw nothing more
volatile int s_lock = 0;
struct Lock
{
    Lock() { while (__sync_lock_test_and_set(&s_lock, 1)) yieldThread(); }
    ~Lock() { __sync_lock_release(&s_lock); }
};

// Texture loading (decode or cache read) is slow and runs outside Lock, so
// drawing and presenting carry on meanwhile; this lock lets only one thread
// load at a time (each holds up to 16 MB of pixels in main memory).
volatile int s_loadLock = 0;
struct LoadLock
{
    LoadLock() { while (__sync_lock_test_and_set(&s_loadLock, 1)) usleepThread(); }
    ~LoadLock() { __sync_lock_release(&s_loadLock); }
    static void usleepThread()
    {
#ifdef __PPU__
        usleep(1000);
#else
        yieldThread();
#endif
    }
};
uint32_t s_cacheHits = 0, s_cacheMisses = 0;

bool s_frameOpen = false;
float s_vs[256][4], s_ps[256][4];
bool s_texGenSet = false;          // c28..c29 written since the last draw
std::map<uint32_t, smb::TextureHandle> s_textures;   // placeholder D3D texture -> RSX texture
uint32_t s_draws = 0, s_skipped = 0, s_frames = 0, s_texCount = 0, s_triangles = 0;
// frame timing, logged every 300 frames (microseconds)
uint64_t s_tFrameStart = 0, s_tCount = 0, s_tFrames = 0, s_tEnd = 0, s_tDraw = 0, s_tWorst = 0, s_tRsx = 0;
PPCContext* s_drawCtx = 0;   // the drawing thread's context, for the profiler's labels
inline uint64_t nowUs()
{
#ifdef __PPU__
    return sysGetSystemTime();
#else
    return 0;
#endif
}

inline uint32_t gpuToGuest(uint32_t p) { return (p & 0x1FFFFFFFu) | 0x80000000u; }
// a float straight from guest memory (both big-endian): a float load, not an
// integer load moved across through the stack (a load-hit-store stall on the
// PPU each time)
inline float rdf(uint32_t a) { return *hostPtr<const float>(a); }
// timebase ticks (79.8 MHz on the PS3), for the per-part draw timing
inline uint64_t ticks()
{
#ifdef __PPU__
    uint64_t t; __asm__ volatile("mftb %0" : "=r"(t)); return t;
#else
    return 0;
#endif
}
const double kTicksPerMs = 79800.0;
uint64_t s_tkXform = 0, s_tkTris = 0, s_inVerts = 0, s_tkD3d = 0, s_tkApply = 0, s_tkD3dDraw = 0;
// what the state apply (8225FD48) spends its time in, by callee (inclusive)
struct ApplyPart { const char* name; uint64_t tk; uint32_t calls; };
// The per-callee timing costs two timebase reads per call (~20,000 calls a
// frame on the Forest boss), so it is off unless USRDIR/applyparts exists.
bool s_timeParts = false;
ApplyPart s_parts[] = {
    { "820E3220 shader key: add fragment", 0, 0 },
    { "820E5FC0 shader key: reset", 0, 0 },
    { "820F5F00 get vertex shader", 0, 0 },
    { "820D7910 get pixel shader", 0, 0 },
    { "820D18A0 use vertex shader", 0, 0 },
    { "820F7680 use pixel shader", 0, 0 },
    { "820DF590 set texture", 0, 0 },
    { "82107710 set vertex stream", 0, 0 },
    { "820D8A80 set vertex declaration", 0, 0 },
    { "820F1710 D3D set pixel shader", 0, 0 },
    { "820EC680 D3D set vertex shader", 0, 0 },
    { "820EE8E0 set index buffer", 0, 0 },
    { "820DFA90 set shader constants", 0, 0 },
    { "821045A0 matrix product", 0, 0 },
    { "820FE380 matrix to constants", 0, 0 },
    { "820F9060 set VS constants c0-c3", 0, 0 },
    { "8211BA30 copy state block", 0, 0 }
};
// the native state apply's own steps (always timed: 8 timebase reads a call)
ApplyPart s_napply[] = {
    { "keys", 0, 0 }, { "get VS", 0, 0 }, { "use VS", 0, 0 }, { "get PS", 0, 0 },
    { "use PS", 0, 0 }, { "PS constants", 0, 0 }, { "world matrix", 0, 0 }, { "copy", 0, 0 }
};
bool s_memoOn = true;               // USRDIR/noshadermemo (see ShaderMemo)
uint32_t s_memoHits = 0, s_memoMisses = 0, s_memoChecks = 0;
bool s_noD3dDraw = true;    // skip the 360 D3D draw calls (we draw from the state block); USRDIR/d3ddraw keeps them   // since the last timing line

void shadowConstants(float (*regs)[4], PPCContext& ctx, bool vertex)
{
    const uint32_t first = ctx.r4.u32, data = ctx.r5.u32, count = ctx.r6.u32;
    if (first >= 256 || count > 256 - first || !validGuest(data, count * 16)) return;
    for (uint32_t i = 0; i < count; i++)
        for (int k = 0; k < 4; k++) regs[first + i][k] = rdf(data + i * 16 + k * 4);
    if (vertex && first <= 29 && first + count > 28) s_texGenSet = true;
}


// Does a pixel shader (a D3D pixel shader object, type 7) sample a texture?
// The game draws untextured shapes (shadows, fills, saw arms) without
// clearing sampler 0, so the last texture (often the font) is still bound;
// drawing those with it put the whole font atlas across the levels. The
// answer comes from the shader's Xenos microcode (at +0x18): walk the
// control-flow program's exec clauses and look for a texture fetch.
// 1 = samples, 0 = doesn't, -1 = couldn't tell. Cached per shader object.
std::map<uint32_t, int> s_psTex;

int psSamplesTexture(uint32_t ps)
{
    if (!ps || !validGuest(ps, 0x20)) return -1;
    std::map<uint32_t, int>::iterator it = s_psTex.find(ps);
    if (it != s_psTex.end()) return it->second;
    int result = -1;
    const uint32_t code = gpuToGuest(rd32(ps + 0x18));
    if (validGuest(code, 3 * 4 * 64))
    {
        result = 0;
        bool end = false;
        for (uint32_t pair = 0; pair < 32 && !end; pair++)
        {
            const uint32_t w0 = rd32(code + pair * 12), w1 = rd32(code + pair * 12 + 4), w2 = rd32(code + pair * 12 + 8);
            const uint64_t cf[2] = { w0 | ((uint64_t)(w1 & 0xFFFF) << 32), (w1 >> 16) | ((uint64_t)w2 << 16) };
            for (int k = 0; k < 2 && !end; k++)
            {
                const uint32_t op = (uint32_t)(cf[k] >> 44) & 0xF;
                const bool exec = op == 1 || op == 2 || op == 3 || op == 4 || op == 5 || op == 6 || op == 13 || op == 14;
                if (exec)
                {
                    const uint32_t addr = (uint32_t)cf[k] & 0xFFF, count = (uint32_t)(cf[k] >> 12) & 7;
                    const uint32_t seq = (uint32_t)(cf[k] >> 16) & 0xFFF;
                    for (uint32_t i = 0; i < count; i++)
                        if ((seq >> (i * 2)) & 1)   // a fetch instruction
                        {
                            const uint32_t at = code + (addr + i) * 12;
                            if (validGuest(at, 4) && (rd32(at) & 0x1F) == 1) result = 1;   // tfetch
                        }
                }
                if (op == 2 || op == 4 || op == 6 || op == 14) end = true;
            }
        }
        if (!end) result = -1;
    }
    s_psTex[ps] = result;
    static uint32_t logged = 0;
    if (logged++ < 40) log("gfx: pixel shader %08X %s", ps, result == 1 ? "samples a texture" : result == 0 ? "is untextured" : "couldn't be read");
    return result;
}
smb::TextureHandle s_white = 0;   // 1x1 white, for untextured shaders

// ---- what a pixel shader computes, as out = T * mul + add ------------------
// The game's pixel shaders are tiny (1-4 ALU instructions built from the
// fragments in resources/Shaders/psshaders.frags: tex * c0 + c2, plain tex,
// a constant, lerp toward a fog colour...). Every one seen so far is affine
// in T (the texture sample, or interpolator 0 for untextured shaders), which
// is exactly what the PS3 renderer can draw (texel * mul + add per channel).
// So run the Xenos microcode symbolically: each register component is
// k * T[ch] + a (ch -1 = a constant), with the constants read from the
// device's shadow at draw time. Anything that isn't affine (T * T, other
// opcodes, relative addressing) fails and the draw falls back to tex * c0 + c2.
struct Term { float k, a; int ch; };   // k * T[ch] + a; ch < 0: just a

struct ShaderProgram
{
    bool ok;
    std::vector<uint32_t> ops;   // per instruction: fetch flag, then its 3 dwords
};
std::map<uint32_t, ShaderProgram> s_programs;

const ShaderProgram& shaderProgram(uint32_t ps)
{
    std::map<uint32_t, ShaderProgram>::iterator it = s_programs.find(ps);
    if (it != s_programs.end()) return it->second;
    ShaderProgram& p = s_programs[ps];
    p.ok = false;
    if (!ps || !validGuest(ps, 0x20)) return p;
    const uint32_t code = gpuToGuest(rd32(ps + 0x18));
    if (!validGuest(code, 3 * 4 * 64)) return p;
    bool end = false;
    for (uint32_t pair = 0; pair < 32 && !end; pair++)
    {
        const uint32_t w0 = rd32(code + pair * 12), w1 = rd32(code + pair * 12 + 4), w2 = rd32(code + pair * 12 + 8);
        const uint64_t cf[2] = { w0 | ((uint64_t)(w1 & 0xFFFF) << 32), (w1 >> 16) | ((uint64_t)w2 << 16) };
        for (int k = 0; k < 2 && !end; k++)
        {
            const uint32_t op = (uint32_t)(cf[k] >> 44) & 0xF;
            if (op == 0 || op == 12) continue;               // nop, alloc
            if (op != 1 && op != 2) return p;                // only plain execs
            const uint32_t addr = (uint32_t)cf[k] & 0xFFF, count = (uint32_t)(cf[k] >> 12) & 7;
            const uint32_t seq = (uint32_t)(cf[k] >> 16) & 0xFFF;
            for (uint32_t i = 0; i < count; i++)
            {
                const uint32_t at = code + (addr + i) * 12;
                if (!validGuest(at, 12)) return p;
                p.ops.push_back((seq >> (i * 2)) & 1);
                p.ops.push_back(rd32(at)); p.ops.push_back(rd32(at + 4)); p.ops.push_back(rd32(at + 8));
            }
            if (op == 2) end = true;
        }
    }
    p.ok = end && !p.ops.empty();
    return p;
}

inline bool termAdd(const Term& x, const Term& y, Term& r)
{
    if (x.ch >= 0 && y.ch >= 0 && x.ch != y.ch) return false;
    r.ch = x.ch >= 0 ? x.ch : y.ch;
    r.k = (x.ch >= 0 ? x.k : 0) + (y.ch >= 0 ? y.k : 0);
    r.a = x.a + y.a;
    return true;
}
inline bool termMul(const Term& x, const Term& y, Term& r)
{
    if (x.ch >= 0 && y.ch >= 0) return false;   // T * T: not affine
    const Term& c = x.ch < 0 ? x : y;           // the constant one
    const Term& v = x.ch < 0 ? y : x;
    r.ch = v.ch; r.k = v.ch >= 0 ? v.k * c.a : 0; r.a = v.a * c.a;
    return true;
}
inline bool termSame(const Term& x, const Term& y) { return x.ch == y.ch && x.k == y.k && x.a == y.a; }

// Evaluates the program with the constants at device+0x1780. textured: T is
// the texture sample (else interpolator 0). Returns false if it can't.
bool evalShader(const ShaderProgram& p, uint32_t dev, float mul[4], float add[4])
{
    if (!p.ok) return false;
    Term r[64][4], out[4];
    bool written[4] = { false, false, false, false };
    for (int i = 0; i < 64; i++) for (int c = 0; c < 4; c++) { r[i][c].k = 0; r[i][c].a = 0; r[i][c].ch = -1; }
    for (int c = 0; c < 4; c++) { r[0][c].k = 1; r[0][c].a = 0; r[0][c].ch = c; }   // interpolator 0
    for (size_t n = 0; n + 3 < p.ops.size(); n += 4)
    {
        const uint32_t d0 = p.ops[n + 1], d1 = p.ops[n + 2], d2 = p.ops[n + 3];
        if (p.ops[n])
        {
            if ((d0 & 0x1F) != 1) return false;          // only texture fetches
            if ((d1 & 0xFFF) != 0x688) return false;     // destination swizzle xyzw
            const uint32_t dst = (d0 >> 12) & 0x3F;
            for (int c = 0; c < 4; c++) { r[dst][c].k = 1; r[dst][c].a = 0; r[dst][c].ch = c; }
            continue;
        }
        const uint32_t vdst = d0 & 0x3F, sdst = (d0 >> 8) & 0x3F;
        const bool exportData = (d0 >> 15) & 1;
        const uint32_t vmask = (d0 >> 16) & 0xF, smask = (d0 >> 20) & 0xF, sop = d0 >> 26;
        if ((d0 >> 6) & 1 || (d0 >> 14) & 1) return false;           // relative destinations
        if ((d1 >> 28) & 1) return false;                            // predicated
        const uint32_t vop = (d2 >> 24) & 0x1F;
        Term src[3][4];
        for (int si = 0; si < 3; si++)   // src1, src2, src3
        {
            const uint32_t reg = (d2 >> (16 - si * 8)) & 0xFF;
            const bool temp = (d2 >> (31 - si)) & 1;
            const uint32_t swz = (d1 >> (16 - si * 8)) & 0xFF;
            const bool neg = (d1 >> (26 - si)) & 1;
            for (int c = 0; c < 4; c++)
            {
                const int comp = ((swz >> (c * 2)) + c) & 3;
                Term t;
                if (temp)
                {
                    if (reg & 0x80) return false;                    // abs
                    t = r[reg & 0x3F][comp];
                }
                else
                {
                    if (!dev || reg >= 256) return false;
                    t.ch = -1; t.k = 0; t.a = rdf(dev + 0x1780 + reg * 16 + comp * 4);
                    if (t.a != t.a) t.a = 0;
                }
                if (neg) { t.k = -t.k; t.a = -t.a; }
                src[si][c] = t;
            }
        }
        Term vres[4], sres;
        if (vmask)
            for (int c = 0; c < 4; c++)
            {
                const Term &a = src[0][c], &b = src[1][c], &cc = src[2][c];
                Term m;
                switch (vop)
                {
                case 0: if (!termAdd(a, b, vres[c])) return false; break;                    // ADD
                case 1: if (!termMul(a, b, vres[c])) return false; break;                    // MUL
                case 2: case 3:                                                              // MAX / MIN
                    if (termSame(a, b)) vres[c] = a;
                    else if (a.ch < 0 && b.ch < 0) { vres[c] = a; vres[c].a = vop == 2 ? (a.a > b.a ? a.a : b.a) : (a.a < b.a ? a.a : b.a); }
                    else return false;
                    break;
                case 11: if (!termMul(a, b, m) || !termAdd(m, cc, vres[c])) return false; break;   // MULADD
                default: return false;
                }
            }
        if (smask)
        {
            // scalar ops take their operands from src3's first two swizzled components
            const Term &a = src[2][0], &b = src[2][1];
            switch (sop)
            {
            case 0: if (!termAdd(a, b, sres)) return false; break;   // ADDs
            case 2: if (!termMul(a, b, sres)) return false; break;   // MULs
            case 5: case 6:                                          // MAXs / MINs
                if (termSame(a, b)) sres = a;
                else if (a.ch < 0 && b.ch < 0) { sres = a; sres.a = sop == 5 ? (a.a > b.a ? a.a : b.a) : (a.a < b.a ? a.a : b.a); }
                else return false;
                break;
            default: return false;
            }
        }
        for (int c = 0; c < 4; c++)
        {
            if ((vmask >> c) & 1)
            {
                if (exportData) { if (vdst == 0) { out[c] = vres[c]; written[c] = true; } }
                else r[vdst][c] = vres[c];
            }
            if ((smask >> c) & 1)
            {
                if (exportData) { if (sdst == 0) { out[c] = sres; written[c] = true; } }
                else r[sdst][c] = sres;
            }
        }
    }
    for (int c = 0; c < 4; c++)
    {
        if (!written[c]) return false;
        if (out[c].ch >= 0 && out[c].ch != c) return false;   // a channel from another (e.g. alpha into red)
        mul[c] = out[c].ch >= 0 ? out[c].k : 0.0f;
        add[c] = out[c].a;
    }
    return true;
}


struct Vert { float x, y, u, v; };

// one of the game's vertices -> screen pixels and texture coordinates
bool transform(uint32_t a, bool texGen, smb::QuadVertex& out, bool hasUv = true)
{
    const float x = rdf(a), y = rdf(a + 4), u = hasUv ? rdf(a + 8) : 0.5f, v = hasUv ? rdf(a + 12) : 0.5f;
    const float* m0 = s_vs[0]; const float* m1 = s_vs[1]; const float* m3 = s_vs[3];
    const float cx = m0[0] * x + m0[1] * y + m0[3];
    const float cy = m1[0] * x + m1[1] * y + m1[3];
    float cw = m3[0] * x + m3[1] * y + m3[3];
    if (cw == 0.0f) cw = 1.0f;
    static const float W = (float)s_r->width(), H = (float)s_r->height();   // fixed once the renderer is up
    const float iw = 1.0f / cw;
    out.x = (cx * iw * 0.5f + 0.5f) * W;
    out.y = (0.5f - cy * iw * 0.5f) * H;
    if (texGen)
    {
        const float* t0 = s_vs[28]; const float* t1 = s_vs[29];
        out.u = t0[0] * u + t0[1] * v + t0[2];
        out.v = t1[0] * u + t1[1] * v + t1[2];
    }
    else { out.u = u; out.v = v; }
    if (!hasUv) { out.u = 0.5f; out.v = 0.5f; }
    return out.x == out.x && out.y == out.y && out.u == out.u && out.v == out.v;   // no NaNs
}

// A quad whose texture repeats (sampler address mode wrap, uv past 0..1):
// the PS3 renderer's textures clamp, so split it into one quad per repeat,
// each with uv back in 0..1. Only for quads that are parallelograms with u
// and v each running along one edge (all the game's tiled layers are).
// c = corners TL, TR, BR, BL. Returns false if it can't (draw it as it is).
bool drawTiled(smb::TextureHandle tex, const smb::QuadVertex c[4], bool wrapU, bool wrapV,
               const float mul[4], const float add[4])
{
    float umin = c[0].u, umax = c[0].u, vmin = c[0].v, vmax = c[0].v;
    for (int k = 1; k < 4; k++)
    {
        if (c[k].u < umin) umin = c[k].u; if (c[k].u > umax) umax = c[k].u;
        if (c[k].v < vmin) vmin = c[k].v; if (c[k].v > vmax) vmax = c[k].v;
    }
    const bool tileU = wrapU && (umin < -0.01f || umax > 1.01f);
    const bool tileV = wrapV && (vmin < -0.01f || vmax > 1.01f);
    if (!tileU && !tileV) return false;
    // uv(s, t) = uv0 + s * A + t * B (s along TL->TR, t along TL->BL)
    const float Au = c[1].u - c[0].u, Av = c[1].v - c[0].v, Bu = c[3].u - c[0].u, Bv = c[3].v - c[0].v;
    const float eps = 1e-6f;
    bool uAlongS;
    if (fabsf(Av) <= eps * (fabsf(Au) + 1) && fabsf(Bu) <= eps * (fabsf(Bv) + 1)) uAlongS = true;
    else if (fabsf(Au) <= eps * (fabsf(Av) + 1) && fabsf(Bv) <= eps * (fabsf(Bu) + 1)) uAlongS = false;
    else return false;
    const float du = uAlongS ? Au : Bu, dv = uAlongS ? Bv : Av;   // uv change across the quad
    if (fabsf(du) < eps || fabsf(dv) < eps) return false;
    const float u0 = c[0].u, v0 = c[0].v;
    const int ua = tileU ? (int)floorf(umin) : 0, ub = tileU ? (int)ceilf(umax) : 1;
    const int va = tileV ? (int)floorf(vmin) : 0, vb = tileV ? (int)ceilf(vmax) : 1;
    if ((ub - ua) * (vb - va) > 1024) return false;
    const float W = (float)s_r->width(), H = (float)s_r->height();
    for (int iu = ua; iu < ub; iu++)
        for (int iv = va; iv < vb; iv++)
        {
            // this repeat's uv rectangle, clipped to the quad's
            const float cu0 = tileU ? (float)iu : umin, cu1 = tileU ? (float)(iu + 1) : umax;
            const float cv0 = tileV ? (float)iv : vmin, cv1 = tileV ? (float)(iv + 1) : vmax;
            float pu0 = (cu0 - u0) / du, pu1 = (cu1 - u0) / du;   // parameter along u's edge
            float pv0 = (cv0 - v0) / dv, pv1 = (cv1 - v0) / dv;
            if (pu0 > pu1) { float x = pu0; pu0 = pu1; pu1 = x; }
            if (pv0 > pv1) { float x = pv0; pv0 = pv1; pv1 = x; }
            if (pu0 < 0) pu0 = 0; if (pu1 > 1) pu1 = 1; if (pv0 < 0) pv0 = 0; if (pv1 > 1) pv1 = 1;
            if (pu0 >= pu1 || pv0 >= pv1) continue;
            const float sp[4] = { pu0, pu1, pu1, pu0 }, tp[4] = { pv0, pv0, pv1, pv1 };
            smb::QuadVertex q[4];
            float xmin = 1e30f, xmax = -1e30f, ymin = 1e30f, ymax = -1e30f;
            for (int k = 0; k < 4; k++)
            {
                const float ss = uAlongS ? sp[k] : tp[k], tt = uAlongS ? tp[k] : sp[k];
                q[k].x = c[0].x + ss * (c[1].x - c[0].x) + tt * (c[3].x - c[0].x);
                q[k].y = c[0].y + ss * (c[1].y - c[0].y) + tt * (c[3].y - c[0].y);
                q[k].u = c[0].u + ss * Au + tt * Bu - (tileU ? (float)iu : 0.0f);
                q[k].v = c[0].v + ss * Av + tt * Bv - (tileV ? (float)iv : 0.0f);
                if (q[k].x < xmin) xmin = q[k].x; if (q[k].x > xmax) xmax = q[k].x;
                if (q[k].y < ymin) ymin = q[k].y; if (q[k].y > ymax) ymax = q[k].y;
            }
            if (xmax < 0 || ymax < 0 || xmin > W || ymin > H) continue;   // off screen
            s_r->drawQuad(tex, q, mul, add);
        }
    return true;
}

// Game vertices (x, y[, u, v] floats, big-endian like the host) -> screen
// pixels and texture coordinates, with a flag byte each: 1 no NaNs, 2 in
// front of the camera, 4/8/16/32 left of/right of/above/below the screen.
// The matrix rows are copies (not pointers into s_vs), so the compiler keeps
// them in registers instead of reloading them after every store.
struct XformParams { float m0[4], m1[4], m3[4], t0[4], t1[4]; float W, H; bool texGen, hasUv; };
void xformScalar(const uint8_t* src, uint32_t stride, uint32_t n, const XformParams& p,
                 smb::QuadVertex* out, uint32_t* flags)
{
    const float a0 = p.m0[0], a1 = p.m0[1], a3 = p.m0[3];
    const float b0 = p.m1[0], b1 = p.m1[1], b3 = p.m1[3];
    const float w0 = p.m3[0], w1 = p.m3[1], w3 = p.m3[3];
    const float u0 = p.t0[0], u1 = p.t0[1], u2 = p.t0[2];
    const float v0 = p.t1[0], v1 = p.t1[1], v2 = p.t1[2];
    const float W = p.W, H = p.H, hw = 0.5f * p.W, hh = 0.5f * p.H;
    const bool texGen = p.texGen, hasUv = p.hasUv;
    for (uint32_t i = 0; i < n; i++)
    {
        const uint8_t* v = src + i * stride;
        __builtin_prefetch(v + 512);   // dcbt a few cache lines ahead
        const float* f4 = reinterpret_cast<const float*>(v);
        const float x = f4[0], y = f4[1];
        const float cx = a0 * x + a1 * y + a3;
        const float cy = b0 * x + b1 * y + b3;
        float cw = w0 * x + w1 * y + w3;
        uint32_t f = cw > 0.0f ? 2 : 0;
        if (cw == 0.0f) cw = 1.0f;
        const float iw = 1.0f / cw;
        const float sx = hw + cx * iw * hw;
        const float sy = hh - cy * iw * hh;
        float su = 0.5f, sv = 0.5f;
        if (hasUv)
        {
            const float tu = f4[2], tv = f4[3];
            if (texGen) { su = u0 * tu + u1 * tv + u2; sv = v0 * tu + v1 * tv + v2; }
            else { su = tu; sv = tv; }
        }
        smb::QuadVertex& o = out[i];
        o.x = sx; o.y = sy; o.u = su; o.v = sv;
        if (sx == sx && sy == sy && su == su && sv == sv) f |= 1;   // no NaNs
        f |= (sx < 0 ? 4 : 0) | (sx > W ? 8 : 0) | (sy < 0 ? 16 : 0) | (sy > H ? 32 : 0);
        flags[i] = f;
    }
}

#ifdef __ALTIVEC__
// The same with VMX, 4 vertices at a time (8 per loop, two independent
// groups so the in-order PPU has work to fill its 10-cycle float latency).
// Only x, y, u, v vertices (stride 16); `out` and `flags` 16-byte aligned.
typedef __vector float vf;
typedef __vector unsigned int vu;
inline vf vsplat(float f) { float t[4] __attribute__((aligned(16))) = { f, f, f, f }; return vec_ld(0, t); }
inline vu vsplatu(uint32_t v) { uint32_t t[4] __attribute__((aligned(16))) = { v, v, v, v }; return vec_ld(0, t); }
inline vf vload(const float* p)   // unaligned
{
    const __vector unsigned char perm = vec_lvsl(0, p);
    return vec_perm(vec_ld(0, p), vec_ld(15, p), perm);
}
inline void transpose(vf& a, vf& b, vf& c, vf& d)
{
    const vf t0 = vec_mergeh(a, c), t1 = vec_mergeh(b, d), t2 = vec_mergel(a, c), t3 = vec_mergel(b, d);
    a = vec_mergeh(t0, t1); b = vec_mergel(t0, t1); c = vec_mergeh(t2, t3); d = vec_mergel(t2, t3);
}
struct VxConst
{
    vf a0, a1, a3, b0, b1, b3, w0, w1, w3, u0, u1, u2, v0, v1, v2, hw, hh, W, H, zero, one;
    vu f1, f2, f4, f8, f16, f32;
    bool texGen;
};
inline void xform4(const float* s, const VxConst& k, smb::QuadVertex* out, uint32_t* flags, uint32_t stride4)
{
    vf X = vload(s), Y = vload(s + stride4), U = vload(s + 2 * stride4), V = vload(s + 3 * stride4);
    transpose(X, Y, U, V);   // rows were vertices; now X = x0..x3 etc.
    const vf cx = vec_madd(k.a0, X, vec_madd(k.a1, Y, k.a3));
    const vf cy = vec_madd(k.b0, X, vec_madd(k.b1, Y, k.b3));
    vf cw = vec_madd(k.w0, X, vec_madd(k.w1, Y, k.w3));
    const vu front = vec_and((vu)vec_cmpgt(cw, k.zero), k.f2);
    cw = vec_sel(cw, k.one, (vu)vec_cmpeq(cw, k.zero));
    vf r = vec_re(cw);
    r = vec_madd(r, vec_nmsub(cw, r, k.one), r);   // one Newton step: r += r * (1 - cw * r)
    const vf sx = vec_madd(vec_madd(cx, r, k.zero), k.hw, k.hw);
    const vf sy = vec_nmsub(vec_madd(cy, r, k.zero), k.hh, k.hh);
    vf su = U, sv = V;
    if (k.texGen)
    {
        su = vec_madd(k.u0, U, vec_madd(k.u1, V, k.u2));
        sv = vec_madd(k.v0, U, vec_madd(k.v1, V, k.v2));
    }
    const vu ok = vec_and(vec_and((vu)vec_cmpeq(sx, sx), (vu)vec_cmpeq(sy, sy)), vec_and((vu)vec_cmpeq(su, su), (vu)vec_cmpeq(sv, sv)));
    vu f = vec_or(front, vec_and(ok, k.f1));
    f = vec_or(f, vec_and((vu)vec_cmpgt(k.zero, sx), k.f4));
    f = vec_or(f, vec_and((vu)vec_cmpgt(sx, k.W), k.f8));
    f = vec_or(f, vec_and((vu)vec_cmpgt(k.zero, sy), k.f16));
    f = vec_or(f, vec_and((vu)vec_cmpgt(sy, k.H), k.f32));
    vf o0 = sx, o1 = sy, o2 = su, o3 = sv;
    transpose(o0, o1, o2, o3);   // back to one vertex per vector
    vec_st(o0, 0, (float*)out); vec_st(o1, 16, (float*)out); vec_st(o2, 32, (float*)out); vec_st(o3, 48, (float*)out);
    vec_st(f, 0, flags);
}
void xformVector(const uint8_t* src, uint32_t n, const XformParams& p, smb::QuadVertex* out, uint32_t* flags)
{
    VxConst k;
    k.a0 = vsplat(p.m0[0]); k.a1 = vsplat(p.m0[1]); k.a3 = vsplat(p.m0[3]);
    k.b0 = vsplat(p.m1[0]); k.b1 = vsplat(p.m1[1]); k.b3 = vsplat(p.m1[3]);
    k.w0 = vsplat(p.m3[0]); k.w1 = vsplat(p.m3[1]); k.w3 = vsplat(p.m3[3]);
    k.u0 = vsplat(p.t0[0]); k.u1 = vsplat(p.t0[1]); k.u2 = vsplat(p.t0[2]);
    k.v0 = vsplat(p.t1[0]); k.v1 = vsplat(p.t1[1]); k.v2 = vsplat(p.t1[2]);
    k.hw = vsplat(0.5f * p.W); k.hh = vsplat(0.5f * p.H); k.W = vsplat(p.W); k.H = vsplat(p.H);
    k.zero = vsplat(0.0f); k.one = vsplat(1.0f);
    k.f1 = vsplatu(1); k.f2 = vsplatu(2); k.f4 = vsplatu(4); k.f8 = vsplatu(8); k.f16 = vsplatu(16); k.f32 = vsplatu(32);
    k.texGen = p.texGen;
    const float* s = reinterpret_cast<const float*>(src);
    uint32_t i = 0;
    for (; i + 8 <= n; i += 8)
    {
        __builtin_prefetch(s + 4 * i + 128);
        __builtin_prefetch(s + 4 * i + 160);
        xform4(s + 4 * i, k, out + i, flags + i, 4);
        xform4(s + 4 * i + 16, k, out + i + 4, flags + i + 4, 4);
    }
    for (; i + 4 <= n; i += 4) xform4(s + 4 * i, k, out + i, flags + i, 4);
    if (i < n) xformScalar(src + i * 16, 16, n - i, p, out + i, flags + i);
}
#endif

void xformVerts(const uint8_t* src, uint32_t stride, uint32_t n, const XformParams& p,
                smb::QuadVertex* out, uint32_t* flags)
{
#ifdef __ALTIVEC__
    if (stride == 16 && p.hasUv && !(reinterpret_cast<uintptr_t>(out) & 15) && !(reinterpret_cast<uintptr_t>(flags) & 15))
    {
        xformVector(src, n, p, out, flags);
        return;
    }
#endif
    xformScalar(src, stride, n, p, out, flags);
}

// How fast xformVerts is on vertices already in the cache (host memory),
// to compare with the in-game time per vertex (logged with the frame times).
void benchmarkXform()
{
    const uint32_t n = 32768;
    std::vector<float> src(n * 4);
    for (uint32_t i = 0; i < n * 4; i++) src[i] = (float)((i * 37) % 1000);
    smb::QuadVertex* out = (smb::QuadVertex*)memalign(16, n * sizeof(smb::QuadVertex));
    smb::QuadVertex* out2 = (smb::QuadVertex*)memalign(16, n * sizeof(smb::QuadVertex));
    uint32_t* fl = (uint32_t*)memalign(16, n * 4);
    uint32_t* fl2 = (uint32_t*)memalign(16, n * 4);
    XformParams p;
    const float m0[4] = { 0.001f, 0, 0, -0.5f }, m1[4] = { 0, 0.001f, 0, -0.5f }, m3[4] = { 0, 0, 0, 1 };
    const float t0[4] = { 1, 0, 0, 0 }, t1[4] = { 0, 1, 0, 0 };
    memcpy(p.m0, m0, 16); memcpy(p.m1, m1, 16); memcpy(p.m3, m3, 16); memcpy(p.t0, t0, 16); memcpy(p.t1, t1, 16);
    p.W = 1280; p.H = 720; p.texGen = true; p.hasUv = true;
    const uint8_t* in = reinterpret_cast<const uint8_t*>(&src[0]) + 4;   // misaligned on purpose, like game data can be
    uint64_t best = ~0ull, bestS = ~0ull;
    for (int r = 0; r < 3; r++)
    {
        uint64_t t = ticks();
        xformScalar(in, 16, n - 1, p, out2, fl2);
        uint64_t d = ticks() - t;
        if (d < bestS) bestS = d;
        t = ticks();
        xformVerts(in, 16, n - 1, p, out, fl);
        d = ticks() - t;
        if (d < best) best = d;
    }
    float maxd = 0; uint32_t flagDiff = 0;
    for (uint32_t i = 0; i < n - 1; i++)
    {
        const float d[4] = { out[i].x - out2[i].x, out[i].y - out2[i].y, out[i].u - out2[i].u, out[i].v - out2[i].v };
        for (int c = 0; c < 4; c++) if (fabsf(d[c]) > maxd) maxd = fabsf(d[c]);
        if (fl[i] != fl2[i]) ++flagDiff;
    }
#ifdef __ALTIVEC__
    const char* kind = "VMX";
#else
    const char* kind = "scalar (no VMX in this build)";
#endif
    log("gfx: vertex transform benchmark (%u vertices in the cache): %s %.2f ms (%.0f ns each), scalar %.2f ms (%.0f ns each); largest difference %g px, %u flags differ",
        n - 1, kind, best / kTicksPerMs, best / kTicksPerMs * 1e6 / n, bestS / kTicksPerMs, bestS / kTicksPerMs * 1e6 / n, maxd, flagDiff);
    free(out); free(out2); free(fl); free(fl2);
}


// ---- shader lookup cache ---------------------------------------------------
// Every draw, the state apply (8225FD48) rebuilds the vertex and pixel shader
// keys from fragments (reset 82264DF0, ~7 x add 82265328 each) and looks the
// shader up (82265EA8: a linear search of the builder's cache by key hash,
// compiling on a miss): ~4 ms a frame in heavy levels, almost always giving
// the shader of a key seen before. Here reset and add are only recorded; at
// the lookup, a key (the fragments' addresses and contents) seen before
// returns the shader it gave then. A new key replays the recorded calls on
// the real builder and keeps the result. Every 64th hit is replayed too and
// compared: a mismatch turns the cache off (logged). USRDIR/noshadercache
// turns it off.
struct ShaderRec
{
    bool open = false;
    std::vector<uint32_t> frags, key;
    std::map<std::vector<uint32_t>, uint32_t> cache;
};
std::map<uint32_t, ShaderRec> s_shaderRecs;
int s_shaderCache = -1;
uint32_t s_scHits = 0, s_scMisses = 0, s_scChecks = 0;

bool shaderCacheOn()
{
    if (s_shaderCache < 0)
    {
#ifdef __PPU__
        FILE* f = fopen("/dev_hdd0/game/" HYBRID_TITLE_ID "/USRDIR/noshadercache", "rb");
#else
        FILE* f = 0;
#endif
        if (f) fclose(f);
        s_shaderCache = f ? 0 : 1;
        log("gfx: shader lookup cache %s", s_shaderCache ? "on" : "off (USRDIR/noshadercache)");
    }
    return s_shaderCache == 1;
}

// runs a recorded key on the real builder; returns the lookup's result
uint32_t replayShaderKey(PPCContext& ctx, uint8_t* base, uint32_t builder, const std::vector<uint32_t>& frags)
{
    ctx.r3.u64 = builder;
    __imp__sub_82264DF0(ctx, base);
    for (size_t i = 0; i < frags.size(); i++)
    {
        ctx.r3.u64 = builder;
        ctx.r4.u64 = frags[i];
        __imp__sub_82265328(ctx, base);
    }
    ctx.r3.u64 = builder;
    __imp__sub_82265EA8(ctx, base);
    return ctx.r3.u32;
}

// reset + adds on the real builder (no lookup)
void replayShaderKeyAdds(PPCContext& ctx, uint8_t* base, uint32_t builder, const std::vector<uint32_t>& frags)
{
    ctx.r3.u64 = builder;
    __imp__sub_82264DF0(ctx, base);
    for (size_t i = 0; i < frags.size(); i++)
    {
        ctx.r3.u64 = builder;
        ctx.r4.u64 = frags[i];
        __imp__sub_82265328(ctx, base);
    }
}

// an operation the cache doesn't follow: bring the real builder up to date
void flushShaderRec(PPCContext& ctx, uint8_t* base, uint32_t builder, ShaderRec& r)
{
    if (!r.open) return;
    r.open = false;
    const uint64_t r3 = ctx.r3.u64, r4 = ctx.r4.u64;
    ctx.r3.u64 = builder;
    __imp__sub_82264DF0(ctx, base);
    for (size_t i = 0; i < r.frags.size(); i++)
    {
        ctx.r3.u64 = builder;
        ctx.r4.u64 = r.frags[i];
        __imp__sub_82265328(ctx, base);
    }
    ctx.r3.u64 = r3; ctx.r4.u64 = r4;
}

void drawState()
{
    if (s_shutDown) return;
    const uint32_t s = rd32(0x82761F40);
    const bool texGen = s_texGenSet;
    s_texGenSet = false;
    if (!validGuest(s, 1140) || !rd32(s + 152)) return;
    const uint32_t prim = rd32(s + 156), n = rd32(s + 148);
    const uint32_t vb = rd32(s + 0);
    if (!vb || !validGuest(vb, 32)) { ++s_skipped; return; }
    const uint32_t stride = rd16(vb + 12), d3dvb = rd32(vb + 24);
    if ((stride != 16 && stride != 12) || !validGuest(d3dvb, 0x20)) { ++s_skipped; return; }
    const uint32_t data = gpuToGuest(rd32(d3dvb + 0x18) & ~3u);

    smb::TextureHandle tex = 0;
    const uint32_t t = rd32(s + 76);
    if (t && validGuest(t + 20, 4))
    {
        const uint32_t inner = rd32(t + 20);
        if (inner && validGuest(inner, 12))
        {
            std::map<uint32_t, smb::TextureHandle>::iterator it = s_textures.find(rd32(inner + 8));
            if (it != s_textures.end()) tex = it->second;
        }
    }
    // untextured pixel shader: draw with plain white so the colour is the constant
    const uint32_t psObj = rd32(s + 72);
    const uint32_t psD3d = psObj && validGuest(psObj + 8, 4) ? rd32(psObj + 8) : 0;
    const bool untextured = psSamplesTexture(psD3d) == 0;
    if (untextured) tex = s_white;
    if (!tex) { ++s_skipped; return; }
    // 12-byte vertices: x, y and a colour (ARGB), drawn by an untextured
    // vertex-colour shader (the level's glows); anything else we don't know
    const bool colours = stride == 12;
    if (colours && !untextured) { ++s_skipped; return; }

    // vertex count and triangles as the game's tables give them
    uint32_t verts;
    switch (prim)
    {
    case 0: verts = n * 3; break;      // triangle list
    case 1: case 2: verts = n + 2; break;   // fan, strip
    default: ++s_skipped; return;
    }
    if (!verts || verts > 40000 || !validGuest(data, verts * stride)) { ++s_skipped; return; }

    if (!s_frameOpen)
    {
        // waits for the RSX to finish the last frame first
        if (s_drawCtx) s_drawCtx->lastFn = "[rt] gfx: waiting for the RSX";
        s_r->beginFrame(0, 0, 0);
        s_tRsx += uint64_t(s_r->frameWaitSeconds() * 1000000.0);
        if (s_drawCtx) s_drawCtx->lastFn = "[rt] gfx draw";
        s_frameOpen = true;
    }
    const bool dump = frameDumpActive();

    // colour transform from the pixel shader constants (see the top)
    float mul[4] = { 1, 1, 1, 1 }, add[4] = { 0, 0, 0, 0 };
    const uint32_t dev = validGuest(0x82761F44, 4) && validGuest(rd32(0x82761F44), 4) ? rd32(rd32(0x82761F44)) : 0;
    const bool evaluated = dev && validGuest(dev + 0x1780, 256 * 16) && evalShader(shaderProgram(psD3d), dev, mul, add);
    if (!evaluated) for (int k = 0; k < 4; k++) { mul[k] = 1; add[k] = 0; }
    if (!evaluated && dev && validGuest(dev + 0x1780, 64))
    {
        float c0[4], c2[4];
        for (int k = 0; k < 4; k++) { c0[k] = rdf(dev + 0x1780 + k * 4); c2[k] = rdf(dev + 0x1780 + 32 + k * 4); }
        const bool set = c0[0] || c0[1] || c0[2] || c0[3] || c2[0] || c2[1] || c2[2] || c2[3];
        if (set)
            for (int k = 0; k < 4; k++)
            {
                mul[k] = c0[k] == c0[k] ? c0[k] : 1.0f;
                // an untextured shader's colour is its constant (c0); c2 can
                // still hold the last textured draw's add
                add[k] = untextured ? 0.0f : c2[k] == c2[k] ? c2[k] : 0.0f;
            }
    }
    // Render states (+180 source blend, +184 destination blend, +192 alpha
    // blending on, +208 colour write mask; -1 = unset; blend factors in the
    // engine's numbering: 0 zero, 1 one, 4 source alpha, 5 inverse).
    // Level lights are drawn the way the PS3 rewrite draws them: a full-screen
    // quad with colour writes off resets the stencil, shadow triangles (colour
    // writes off) mark it, and the light (vertex-colour fan, ONE/ONE) adds
    // its colour where the stencil isn't marked.
    const uint32_t colourWrite = rd32(s + 208), srcBlend = rd32(s + 180), dstBlend = rd32(s + 184);
    const bool blendOn = rd32(s + 192) == 1;
    const bool additive = blendOn && srcBlend == 1 && dstBlend == 1;
    const bool opaque = !blendOn || (srcBlend == 1 && dstBlend == 0);
    // The lights come before the level's opaque background, which covers
    // them (the 360 must draw them somewhere we don't see yet, then add them
    // later), and their ~20,000 shadow triangles a frame cost ~40 ms. Off
    // unless USRDIR/lights exists.
    if (!s_lights && (colourWrite == 0 || (additive && colours)))
    {
        if (dump) frameDumpPrintf("  >> light pass: skipped (no USRDIR/lights)\n");
        return;
    }
    if (colourWrite == 0)
    {
        if (verts == 4 && (prim == 1 || prim == 2))
        {
            s_r->lightDrawEnd();
            s_r->beginLight();
            s_shadowing = true;
        }
        else if (s_shadowing)
        {
            smb::QuadVertex q[4];
            for (uint32_t i = 0; i + 2 < verts; i += (prim == 0 ? 3 : 1))
            {
                uint32_t a = i, b = i + 1, c = i + 2;
                if (prim == 1) { a = 0; b = i + 1; c = i + 2; }
                if (!transform(data + a * stride, false, q[0], false) || !transform(data + b * stride, false, q[1], false) ||
                    !transform(data + c * stride, false, q[2], false))
                    continue;
                q[3] = q[2];
                s_r->drawShadow(q);
            }
        }
        if (dump) frameDumpPrintf("  >> %s\n", verts == 4 ? "light: stencil reset" : s_shadowing ? "light: shadow triangles" : "colour writes off: nothing drawn");
        ++s_draws;
        return;
    }
    const bool light = s_shadowing && additive && colours;
    if (light) s_r->lightDrawBegin();
    else
    {
        if (s_shadowing) { s_r->lightDrawEnd(); s_shadowing = false; }
        s_r->setAdditive(additive);
    }
    if (opaque) { mul[3] = 0.0f; add[3] = 1.0f; }   // blending off / ONE, ZERO: write it as it is

    // sampler 0 address modes (+212 U, +216 V; 0 = wrap, 2 = clamp)
    const bool wrapU = rd32(s + 212) == 0, wrapV = rd32(s + 216) == 0;
    if (!colours && verts == 4 && (prim == 1 || prim == 2) && (wrapU || wrapV))
    {
        smb::QuadVertex c[4];
        static const int stripOrder[4] = { 0, 1, 3, 2 }, fanOrder[4] = { 0, 1, 2, 3 };
        const int* order = prim == 2 ? stripOrder : fanOrder;
        bool ok = true;
        for (int k = 0; k < 4 && ok; k++) ok = transform(data + order[k] * 16, texGen, c[k]);
        if (ok && drawTiled(tex, c, wrapU, wrapV, mul, add))
        {
            if (dump) frameDumpPrintf("  >> drawn tiled (wrap %d %d): tex %u, uv %.2f,%.2f / %.2f,%.2f / %.2f,%.2f / %.2f,%.2f\n",
                wrapU, wrapV, tex, c[0].u, c[0].v, c[1].u, c[1].v, c[2].u, c[2].v, c[3].u, c[3].v);
            ++s_draws;
            return;
        }
    }
    // Every vertex is transformed once, then the triangles go to the
    // renderer as one triangle batch; triangles wholly off one side of the
    // screen (all corners in front of the camera) are dropped.
    if (s_drawCtx) s_drawCtx->lastFn = "[rt] gfx: triangles";
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f, u0 = 1e9f, v0 = 1e9f, u1 = -1e9f, v1 = -1e9f;
    struct C4 { float c[4]; };
    static std::vector<smb::QuadVertex> s_tri;
    static smb::QuadVertex* s_xv = 0;   // 16-byte aligned (the vector transform stores whole vertices)
    static uint32_t* s_flag = 0;
    static uint32_t s_xvCap = 0;
    static std::vector<C4> s_vc, s_tvc;
    if (s_xvCap < verts)
    {
        free(s_xv); free(s_flag);
        s_xvCap = (verts + 1023) & ~1023u;
        s_xv = (smb::QuadVertex*)memalign(16, s_xvCap * sizeof(smb::QuadVertex));
        s_flag = (uint32_t*)memalign(16, s_xvCap * sizeof(uint32_t));
    }
    if (s_vc.size() < verts) s_vc.resize(verts);
    static float s_byte[256];   // n / 255 (an int -> float conversion would go through memory)
    if (s_byte[255] == 0.0f) for (int k = 0; k < 256; k++) s_byte[k] = k / 255.0f;
    const uint64_t tk0 = ticks();
    s_inVerts += verts;
    {
        XformParams xp;
        for (int k = 0; k < 4; k++) { xp.m0[k] = s_vs[0][k]; xp.m1[k] = s_vs[1][k]; xp.m3[k] = s_vs[3][k]; xp.t0[k] = s_vs[28][k]; xp.t1[k] = s_vs[29][k]; }
        xp.W = (float)s_r->width(); xp.H = (float)s_r->height();
        xp.texGen = texGen; xp.hasUv = !colours;
        xformVerts(host(data), stride, verts, xp, s_xv, s_flag);
        if (colours)
            for (uint32_t i = 0; i < verts; i++)
            {
                // the vertex colour (ARGB) as it is: the shader is a single ALU
                // instruction, so most likely a plain copy of it; T is the
                // vertex colour here: out = T * mul + add
                const uint32_t argb = rd32(data + i * stride + 8);
                C4& c = s_vc[i];
                c.c[0] = s_byte[(argb >> 16) & 0xFF] * mul[0];
                c.c[1] = s_byte[(argb >> 8) & 0xFF] * mul[1];
                c.c[2] = s_byte[argb & 0xFF] * mul[2];
                c.c[3] = s_byte[argb >> 24] * mul[3];
            }
    }
    const uint64_t tk1 = ticks();
    s_tkXform += tk1 - tk0;
    const uint32_t triMax = prim == 0 ? verts / 3 : verts - 2;
    if (s_tri.size() < triMax * 3) { s_tri.resize(triMax * 3); s_tvc.resize(triMax * 3); }
    uint32_t tris = 0;
    for (uint32_t i = 0; i + 2 < verts; i += (prim == 0 ? 3 : 1))
    {
        uint32_t a = i, b = i + 1, c = i + 2;
        if (prim == 1) { a = 0; b = i + 1; c = i + 2; }
        else if (prim == 2 && (i & 1)) { b = i + 2; c = i + 1; }   // keep the winding (not that it matters)
        const uint32_t fa = s_flag[a], fb = s_flag[b], fc = s_flag[c];
        if (!(fa & fb & fc & 1)) continue;
        if ((fa & fb & fc & 2) && (fa & fb & fc & 0x3C)) continue;   // off screen
        smb::QuadVertex* t = &s_tri[tris * 3];
        t[0] = s_xv[a]; t[1] = s_xv[b]; t[2] = s_xv[c];
        if (colours) { C4* tc = &s_tvc[tris * 3]; tc[0] = s_vc[a]; tc[1] = s_vc[b]; tc[2] = s_vc[c]; }
        ++tris;
        if (dump)
            for (int k = 0; k < 3; k++)
            {
                if (t[k].x < x0) x0 = t[k].x; if (t[k].x > x1) x1 = t[k].x;
                if (t[k].y < y0) y0 = t[k].y; if (t[k].y > y1) y1 = t[k].y;
                if (t[k].u < u0) u0 = t[k].u; if (t[k].u > u1) u1 = t[k].u;
                if (t[k].v < v0) v0 = t[k].v; if (t[k].v > v1) v1 = t[k].v;
            }
    }
    if (tris)
        s_r->drawTriangles(tex, &s_tri[0], tris, mul, add,
                           colours ? reinterpret_cast<const float (*)[4]>(&s_tvc[0]) : 0);
    s_triangles += tris;
    s_tkTris += ticks() - tk1;
    if (s_drawCtx) s_drawCtx->lastFn = "[rt] gfx draw";
    if (light) { s_r->lightDrawEnd(); s_shadowing = false; }
    if (dump)
    {
        if (light) frameDumpPrintf("  >> light (additive, outside the shadows)\n");
        frameDumpPrintf("  >> pixel shader %08X: %s, %s\n", psD3d, untextured ? "untextured" : "textured",
            evaluated ? "colour worked out from its microcode" : "microcode not understood: tex * c0 + c2 assumed");
        static std::map<uint32_t, bool> s_codeShown;   // each shader's microcode once (for working out what it computes)
        if (psD3d && !s_codeShown[psD3d] && validGuest(psD3d, 0x30))
        {
            s_codeShown[psD3d] = true;
            const uint32_t code = gpuToGuest(rd32(psD3d + 0x18));
            frameDumpPrintf("  >> pixel shader %08X object:", psD3d);
            for (int k = 0; k < 16; k++) frameDumpPrintf(" %08X", rd32(psD3d + k * 4));
            frameDumpPrintf("\n  >> microcode %08X:", code);
            if (validGuest(code, 96 * 4))
                for (int k = 0; k < 96; k++) frameDumpPrintf("%s%08X", (k % 12) ? " " : "\n     ", rd32(code + k * 4));
            frameDumpPrintf("\n");
        }
        frameDumpPrintf("  >> drawn: tex %u, screen %.0f,%.0f..%.0f,%.0f uv %.3f,%.3f..%.3f,%.3f texgen %d\n",
            tex, x0, y0, x1, y1, u0, v0, u1, v1, texGen ? 1 : 0);
        frameDumpPrintf("     colour: mul %g %g %g %g add %g %g %g %g (device %08X)\n",
            mul[0], mul[1], mul[2], mul[3], add[0], add[1], add[2], add[3], dev);
        if (dev && validGuest(dev + 0x1780, 128))
            for (int r = 0; r < 8; r++)
                frameDumpPrintf("     device ps c%d = %g %g %g %g\n", r, rdf(dev + 0x1780 + r * 16), rdf(dev + 0x1784 + r * 16),
                    rdf(dev + 0x1788 + r * 16), rdf(dev + 0x178C + r * 16));
        for (int r = 4; r < 64; r++)
            if (s_vs[r][0] || s_vs[r][1] || s_vs[r][2] || s_vs[r][3])
                frameDumpPrintf("     vs c%d = %g %g %g %g\n", r, s_vs[r][0], s_vs[r][1], s_vs[r][2], s_vs[r][3]);
    }
    ++s_draws;
}

// Decoded textures are cached in USRDIR/texcache, named after a 64-bit
// FNV-1a hash of the PNG's bytes (so a changed PNG gets a new entry).
// USRDIR/notexcache turns the cache off; deleting the folder clears it.
std::string textureCachePath(const uint8_t* png, size_t size)
{
#ifdef __PPU__
    static int s_enabled = -1;
    static const char* kDir = "/dev_hdd0/game/" HYBRID_TITLE_ID "/USRDIR/texcache";
    if (s_enabled < 0)
    {
        // Off unless USRDIR/usetexcache exists: on a real PS3, reading the
        // decoded pixels back from the hard disk was no faster than decoding.
        FILE* on = fopen("/dev_hdd0/game/" HYBRID_TITLE_ID "/USRDIR/usetexcache", "rb");
        if (on) fclose(on);
        s_enabled = on ? 1 : 0;
        if (s_enabled) sysFsMkdir(kDir, 0755);
        log("gfx: texture cache %s", s_enabled ? "on (USRDIR/usetexcache)" : "off");
    }
    if (!s_enabled) return std::string();
    uint64_t hash = 1469598103934665603ull;
    for (size_t i = 0; i < size; i++) { hash ^= png[i]; hash *= 1099511628211ull; }
    char name[160];
    snprintf(name, sizeof(name), "%s/%016llx_%u.tex", kDir, (unsigned long long)hash, (unsigned)size);
    return name;
#else
    (void)png; (void)size;
    return std::string();
#endif
}

bool pngSize(const uint8_t* p, size_t n, uint32_t& w, uint32_t& h)
{
    static const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
    if (n < 24 || memcmp(p, sig, 8) != 0 || memcmp(p + 12, "IHDR", 4) != 0) return false;
    w = (p[16] << 24) | (p[17] << 16) | (p[18] << 8) | p[19];
    h = (p[20] << 24) | (p[21] << 16) | (p[22] << 8) | p[23];
    return w && h && w <= 4096 && h <= 4096;
}

// A Direct3D texture header with no memory behind it, for the game to hold
// on to. The reference count is high so Direct3D never frees it.
uint32_t placeholderTexture(uint32_t w, uint32_t h)
{
    const uint32_t d = heapAlloc(0x40, 16);
    if (!d) return 0;
    wr32(d + 0x00, 0x00000003);          // Common: texture
    wr32(d + 0x04, 0x10000000);          // reference count
    wr32(d + 0x14, 0xFFFF0000);          // BaseFlush
    wr32(d + 0x18, 0xFFFF0000);          // MipFlush
    wr32(d + 0x1C, 0x00000002);          // fetch constant: a texture, no base address
    wr32(d + 0x24, (w - 1) | ((h - 1) << 13));   // fetch constant: size (2D)
    return d;
}

} // namespace

void rt::gfxInit()
{
#ifdef __PPU__
    if (FILE* f = fopen("/dev_hdd0/game/" HYBRID_TITLE_ID "/USRDIR/nogfx", "rb"))
    {
        fclose(f);
        log("gfx: off (nogfx)");
        return;
    }
    if (!smb::hybridRendererInit()) { log("gfx: the RSX renderer didn't start; drawing nothing"); return; }
    s_r = smb::hybridRenderer();
    if (FILE* f = fopen("/dev_hdd0/game/" HYBRID_TITLE_ID "/USRDIR/lights", "rb"))
    {
        fclose(f);
        s_lights = true;
        log("gfx: level lights on (USRDIR/lights)");
    }
    if (FILE* f = fopen("/dev_hdd0/game/" HYBRID_TITLE_ID "/USRDIR/applyparts", "rb"))
    {
        fclose(f);
        s_timeParts = true;
        log("gfx: timing the state apply's callees (USRDIR/applyparts)");
    }
    if (FILE* f = fopen("/dev_hdd0/game/" HYBRID_TITLE_ID "/USRDIR/d3ddraw", "rb"))
    {
        fclose(f);
        s_noD3dDraw = false;
        log("gfx: the 360 D3D draw calls are kept (USRDIR/d3ddraw)");
    }
    {
        static const uint8_t white[4] = { 255, 255, 255, 255 };
        s_white = s_r->createTextureRgba(white, 1, 1);
    }
    log("gfx: RSX renderer up, %ux%u (its own log is smb_log.txt)", s_r->width(), s_r->height());
    benchmarkXform();
#endif
}

bool rt::gfxPaces() { return s_r != 0; }

// Quitting from the PS button menu: the system sends an exit request and
// expects the game to end within a few seconds; ignoring it made the PS3
// restart. Called every 100 ms from the main thread's watch loop (the game
// may not be presenting frames, e.g. while loading).
void rt::gfxCheckQuit()
{
#ifdef __PPU__
    if (!s_r) return;
    bool quit;
    {
        Lock l;
        smb::hybridPump();
        quit = smb::hybridQuitRequested();
        if (quit)
        {
            // still holding the lock: no thread can be mid-draw
            log("quit requested from the system menu: stopping the RSX and exiting");
            smb::hybridShutdown();
            s_shutDown = true;
        }
    }
    if (quit) exitNow(0);
#endif
}

void rt::gfxSwap()
{
    if (!s_r) return;
    Lock l;
    if (s_shutDown) return;
    const uint64_t t0 = nowUs();
    s_shadowing = false;
    if (s_frameOpen)
    {
        s_r->endFrame();
        s_frameOpen = false;
    }
    const uint64_t t1 = nowUs();
    s_tEnd += t1 - t0;
    if (s_tFrameStart)
    {
        const uint64_t frame = t1 - s_tFrameStart;
        s_tFrames += frame;
        ++s_tCount;
        if (frame > s_tWorst) s_tWorst = frame;
    }
    s_tFrameStart = t1;
    if (s_tCount >= 300)
    {
        log("gfx: last %u frames: %.1f ms a frame (%.1f fps), worst %.1f ms; per frame %.1f ms in endFrame (flip wait), %.1f ms drawing (%.1f of it waiting for the RSX, %.1f transforming %u vertices, %.1f building and writing triangles); %.1f ms in the game's D3D draw calls (%.1f applying state, %.1f in DrawVertices%s)",
            (unsigned)s_tCount, s_tFrames / 1000.0 / s_tCount, 1000000.0 * s_tCount / s_tFrames, s_tWorst / 1000.0,
            s_tEnd / 1000.0 / s_tCount, s_tDraw / 1000.0 / s_tCount, s_tRsx / 1000.0 / s_tCount,
            s_tkXform / kTicksPerMs / s_tCount, (unsigned)(s_inVerts / s_tCount), s_tkTris / kTicksPerMs / s_tCount, s_tkD3d / kTicksPerMs / s_tCount,
            s_tkApply / kTicksPerMs / s_tCount, s_tkD3dDraw / kTicksPerMs / s_tCount, s_noD3dDraw ? ", skipped" : "");
        {
            char line[1024]; int n = 0;
            for (size_t k = 0; k < sizeof(s_parts) / sizeof(s_parts[0]) && n < (int)sizeof(line) - 80; k++)
                if (s_parts[k].calls)
                    n += snprintf(line + n, sizeof(line) - n, "%s%s %.2f ms/%u", n ? ", " : "", s_parts[k].name,
                                  s_parts[k].tk / kTicksPerMs / s_tCount, (unsigned)(s_parts[k].calls / s_tCount));
            if (n) log("gfx: state apply parts, per frame (ms/calls): %s", line);
            n = 0;
            for (size_t k = 0; k < sizeof(s_napply) / sizeof(s_napply[0]); k++)
                if (s_napply[k].calls)
                    n += snprintf(line + n, sizeof(line) - n, "%s%s %.2f ms/%u", n ? ", " : "", s_napply[k].name,
                                  s_napply[k].tk / kTicksPerMs / s_tCount, (unsigned)(s_napply[k].calls / s_tCount));
            if (n) log("gfx: native state apply, per frame (ms/calls): %s; shader memo %u hits, %u misses, %u checked%s", line,
                       s_memoHits, s_memoMisses, s_memoChecks, s_memoOn ? "" : " (off)");
            s_memoHits = s_memoMisses = s_memoChecks = 0;
            if (s_scHits + s_scMisses)
                log("gfx: shader lookup cache: %u hits, %u misses (new keys) in the last %u frames, %u hits checked against the builder",
                    s_scHits, s_scMisses, (unsigned)s_tCount, s_scChecks);
            s_scHits = s_scMisses = s_scChecks = 0;
            for (size_t k = 0; k < sizeof(s_parts) / sizeof(s_parts[0]); k++) s_parts[k].tk = s_parts[k].calls = 0;
            for (size_t k = 0; k < sizeof(s_napply) / sizeof(s_napply[0]); k++) s_napply[k].tk = s_napply[k].calls = 0;
        }
        s_tCount = s_tFrames = s_tEnd = s_tDraw = s_tWorst = s_tRsx = 0;
        s_tkXform = s_tkTris = s_inVerts = s_tkD3d = s_tkApply = s_tkD3dDraw = 0;
    }
#ifdef __PPU__
    smb::hybridPump();
#endif
    if (++s_frames == 60 || (s_frames % 1800) == 0)
        log("gfx: frame %u: %u draws, %u skipped, %u textures, %u triangles drawn (after dropping off-screen ones)",
            s_frames, s_draws, s_skipped, s_texCount, s_triangles);
    s_draws = s_skipped = s_triangles = 0;
}

PPC_FUNC(sub_8227A030)
{
    frameDumpConstants(false, ctx);
    shadowConstants(s_vs, ctx, true);
    __imp__sub_8227A030(ctx, base);
}

PPC_FUNC(sub_8227A138)
{
    frameDumpConstants(true, ctx);
    shadowConstants(s_ps, ctx, false);
    __imp__sub_8227A138(ctx, base);
}

// Timed, to see what the 360 D3D side costs. The
// draw calls (command packets for a GPU nobody reads) are skipped by default
// (USRDIR/d3ddraw keeps them: tested the same on 1-4, ~2-3 ms a frame saved); the state
// is still applied, as that sets the shader constants we shadow.
PPC_FUNC(sub_82264DF0)
{
    if (!shaderCacheOn()) { __imp__sub_82264DF0(ctx, base); return; }
    ShaderRec& r = s_shaderRecs[ctx.r3.u32];
    r.open = true;
    r.frags.clear();
    r.key.clear();
}

PPC_FUNC(sub_82265328)
{
    if (!shaderCacheOn()) { __imp__sub_82265328(ctx, base); return; }
    const uint32_t builder = ctx.r3.u32, frag = ctx.r4.u32;
    ShaderRec& r = s_shaderRecs[builder];
    uint32_t count = validGuest(frag, 8) ? rd32(frag + 4) : ~0u;
    if (!r.open || count > 64 || !validGuest(frag, 8 + count * 4))
    {
        flushShaderRec(ctx, base, builder, r);
        __imp__sub_82265328(ctx, base);
        return;
    }
    r.frags.push_back(frag);
    r.key.push_back(frag);
    r.key.push_back(rd32(frag));
    r.key.push_back(count);
    for (uint32_t i = 0; i < count; i++) r.key.push_back(rd32(frag + 8 + i * 4));
}

PPC_FUNC(sub_82265EA8)
{
    if (!shaderCacheOn()) { __imp__sub_82265EA8(ctx, base); return; }
    const uint32_t builder = ctx.r3.u32;
    ShaderRec& r = s_shaderRecs[builder];
    if (!r.open) { __imp__sub_82265EA8(ctx, base); return; }
    r.open = false;
    std::map<std::vector<uint32_t>, uint32_t>::iterator it = r.cache.find(r.key);
    if (it != r.cache.end())
    {
        ++s_scHits;
        if ((s_scHits & 63) == 0)
        {
            ++s_scChecks;
            const uint32_t real = replayShaderKey(ctx, base, builder, r.frags);
            if (real != it->second)
            {
                log("gfx: shader lookup cache gave %08X, the builder %08X (builder %08X, %u fragments): cache off",
                    it->second, real, builder, (unsigned)r.frags.size());
                s_shaderCache = 0;
                ctx.r3.u64 = real;
                return;
            }
        }
        ctx.r3.u64 = it->second;
        return;
    }
    ++s_scMisses;
    const uint32_t result = replayShaderKey(ctx, base, builder, r.frags);
    if (result) r.cache[r.key] = result;
    ctx.r3.u64 = result;
}

// Timing of the state apply's callees (see s_parts)
PPC_FUNC(sub_820E3220) { if (!s_timeParts) { __imp__sub_820E3220(ctx, base); return; } const uint64_t t = ticks(); __imp__sub_820E3220(ctx, base); s_parts[0].tk += ticks() - t; ++s_parts[0].calls; }
PPC_FUNC(sub_820E5FC0) { if (!s_timeParts) { __imp__sub_820E5FC0(ctx, base); return; } const uint64_t t = ticks(); __imp__sub_820E5FC0(ctx, base); s_parts[1].tk += ticks() - t; ++s_parts[1].calls; }
PPC_FUNC(sub_820F5F00) { if (!s_timeParts) { __imp__sub_820F5F00(ctx, base); return; } const uint64_t t = ticks(); __imp__sub_820F5F00(ctx, base); s_parts[2].tk += ticks() - t; ++s_parts[2].calls; }
PPC_FUNC(sub_820D7910) { if (!s_timeParts) { __imp__sub_820D7910(ctx, base); return; } const uint64_t t = ticks(); __imp__sub_820D7910(ctx, base); s_parts[3].tk += ticks() - t; ++s_parts[3].calls; }
PPC_FUNC(sub_820D18A0) { if (!s_timeParts) { __imp__sub_820D18A0(ctx, base); return; } const uint64_t t = ticks(); __imp__sub_820D18A0(ctx, base); s_parts[4].tk += ticks() - t; ++s_parts[4].calls; }
PPC_FUNC(sub_820F7680) { if (!s_timeParts) { __imp__sub_820F7680(ctx, base); return; } const uint64_t t = ticks(); __imp__sub_820F7680(ctx, base); s_parts[5].tk += ticks() - t; ++s_parts[5].calls; }
PPC_FUNC(sub_820DF590) { if (!s_timeParts) { __imp__sub_820DF590(ctx, base); return; } const uint64_t t = ticks(); __imp__sub_820DF590(ctx, base); s_parts[6].tk += ticks() - t; ++s_parts[6].calls; }
PPC_FUNC(sub_82107710) { if (!s_timeParts) { __imp__sub_82107710(ctx, base); return; } const uint64_t t = ticks(); __imp__sub_82107710(ctx, base); s_parts[7].tk += ticks() - t; ++s_parts[7].calls; }
PPC_FUNC(sub_820D8A80) { if (!s_timeParts) { __imp__sub_820D8A80(ctx, base); return; } const uint64_t t = ticks(); __imp__sub_820D8A80(ctx, base); s_parts[8].tk += ticks() - t; ++s_parts[8].calls; }
PPC_FUNC(sub_820F1710) { if (!s_timeParts) { __imp__sub_820F1710(ctx, base); return; } const uint64_t t = ticks(); __imp__sub_820F1710(ctx, base); s_parts[9].tk += ticks() - t; ++s_parts[9].calls; }
PPC_FUNC(sub_820EC680) { if (!s_timeParts) { __imp__sub_820EC680(ctx, base); return; } const uint64_t t = ticks(); __imp__sub_820EC680(ctx, base); s_parts[10].tk += ticks() - t; ++s_parts[10].calls; }
PPC_FUNC(sub_820EE8E0) { if (!s_timeParts) { __imp__sub_820EE8E0(ctx, base); return; } const uint64_t t = ticks(); __imp__sub_820EE8E0(ctx, base); s_parts[11].tk += ticks() - t; ++s_parts[11].calls; }
PPC_FUNC(sub_820DFA90) { if (!s_timeParts) { __imp__sub_820DFA90(ctx, base); return; } const uint64_t t = ticks(); __imp__sub_820DFA90(ctx, base); s_parts[12].tk += ticks() - t; ++s_parts[12].calls; }
PPC_FUNC(sub_821045A0) { if (!s_timeParts) { __imp__sub_821045A0(ctx, base); return; } const uint64_t t = ticks(); __imp__sub_821045A0(ctx, base); s_parts[13].tk += ticks() - t; ++s_parts[13].calls; }
PPC_FUNC(sub_820FE380) { if (!s_timeParts) { __imp__sub_820FE380(ctx, base); return; } const uint64_t t = ticks(); __imp__sub_820FE380(ctx, base); s_parts[14].tk += ticks() - t; ++s_parts[14].calls; }
PPC_FUNC(sub_820F9060) { if (!s_timeParts) { __imp__sub_820F9060(ctx, base); return; } const uint64_t t = ticks(); __imp__sub_820F9060(ctx, base); s_parts[15].tk += ticks() - t; ++s_parts[15].calls; }
PPC_FUNC(sub_8211BA30) { if (!s_timeParts) { __imp__sub_8211BA30(ctx, base); return; } const uint64_t t = ticks(); __imp__sub_8211BA30(ctx, base); s_parts[16].tk += ticks() - t; ++s_parts[16].calls; }

// The state apply, natively (USRDIR/origapply runs the recompiled one).
// The original (8225FD48) compares the pending block with the last applied
// one and sends what changed to D3D: textures and sampler states, vertex
// streams, the vertex declaration, the index buffer, the D3D shaders and 13
// render states. None of that reaches the screen any more (we draw from the
// pending block, and the D3D draw calls are skipped), so it is left out. What
// is kept, in the original's order: the shader keys (the same fragments, from
// the same loops, filled straight into the lookup cache's records instead of
// ~14 calls through thunks), the shader lookups and the renderer's "use
// shader" calls, the PS constant block, the world matrix product into VS
// c0-c3 when the block says so, and the copy to the last applied block.
int s_nativeApply = -1;

// Shader memo: the fragment pointers of one apply (they point into fixed
// tables in the image) -> the shader the lookup gave for them. A hit skips
// building the key and searching the lookup cache. Every 64th hit goes the
// full way and is compared; a difference turns the memo off.
struct ShaderMemo { uint32_t builder, n, result; uint32_t frag[32]; };
ShaderMemo s_memo[128];
bool s_nativeWorld = true;          // USRDIR/noworldnative: world matrix through the game's calls

inline uint32_t memoHash(uint32_t builder, const std::vector<uint32_t>& f)
{
    uint32_t h = builder * 2654435761u;
    for (size_t i = 0; i < f.size(); i++) h = (h ^ f[i]) * 16777619u;
    return (h ^ (h >> 15)) & 127;
}

inline ShaderMemo* memoFind(uint32_t builder, const std::vector<uint32_t>& f)
{
    if (!s_memoOn || f.size() > 32) return 0;
    ShaderMemo& m = s_memo[memoHash(builder, f)];
    if (m.builder != builder || m.n != f.size() || !m.result) return 0;
    for (size_t i = 0; i < f.size(); i++) if (m.frag[i] != f[i]) return 0;
    return &m;
}

inline void memoStore(uint32_t builder, const std::vector<uint32_t>& f, uint32_t result)
{
    if (!s_memoOn || f.size() > 32 || !result) return;
    ShaderMemo& m = s_memo[memoHash(builder, f)];
    m.builder = builder; m.n = uint32_t(f.size()); m.result = result;
    for (size_t i = 0; i < f.size(); i++) m.frag[i] = f[i];
}

inline void recReset(uint32_t builder, ShaderRec*& r)
{
    r = &s_shaderRecs[builder];
    r->open = true;
    r->frags.clear();
    r->key.clear();
}

// false: a fragment the cache can't key (the caller replays on the real builder)
inline bool recAdd(ShaderRec& r, uint32_t frag)
{
    const uint32_t count = validGuest(frag, 8) ? rd32(frag + 4) : ~0u;
    if (count > 64 || !validGuest(frag, 8 + count * 4)) return false;
    r.frags.push_back(frag);
    r.key.push_back(frag);
    r.key.push_back(rd32(frag));
    r.key.push_back(count);
    for (uint32_t i = 0; i < count; i++) r.key.push_back(rd32(frag + 8 + i * 4));
    return true;
}

void nativeApply(PPCContext& ctx, uint8_t* base)
{
    const uint32_t pend = rd32(0x82761F40), vsB = rd32(0x82761F48), psB = rd32(0x82761F4C);
    const uint32_t renderer = rd32(0x8276159C);
    const uint32_t decl = rd32(pend + 140);
    // the original's 320-byte frame (callees may write into their caller's)
    const uint32_t sp0 = ctx.r1.u32, sp = sp0 - 320;
    wr32(sp, sp0);
    ctx.r1.u64 = sp;
    uint64_t tk0 = ticks(), tk1;
#define NAPPLY(i) do { tk1 = ticks(); s_napply[i].tk += tk1 - tk0; s_napply[i].calls++; tk0 = tk1; } while (0)

    // shader keys (8225FF24..82260170)
    static std::vector<uint32_t> vsF, psF;
    vsF.clear(); psF.clear();
    if (validGuest(decl, 20))
    {
        uint32_t el = rd32(decl + 12);
        const int n = rd16(decl + 16);
        uint32_t texArg = 0x8273FEF0, extra = pend + 1040;
        int nTex = 0;
        for (int i = 0; i < n && validGuest(el, 16); i++, el += 16)
        {
            if (rd8(el) == 255) break;
            const uint32_t t = rd32(el + 4);
            if (t == 0) { psF.push_back(0x8273FB90); vsF.push_back(0x8273FB30); }
            else if (t == 1)
            {
                psF.push_back(texArg);
                if (nTex < int32_t(rd32(pend + 1028)) && rd32(extra - 4) != 0)
                    psF.push_back(rd32(extra) * 48 + 0x8273FBF0);
                nTex++; texArg += 48; extra += 12;
            }
            else if (t == 3) { psF.push_back(0x8273FBC0); vsF.push_back(0x8273FB60); }
        }
    }
    {
        uint32_t e = pend + 820;
        for (int i = 0; i < int32_t(rd32(pend + 804)); i++, e += 24)
        {
            if (const uint32_t a = rd32(e - 12))
            {
                if (const uint32_t b = rd32(e - 8)) vsF.push_back(b * 48 + 0x8273F980);
                vsF.push_back(a * 48 + 0x8273F140);
            }
            if (const uint32_t c = rd32(e - 4))
            {
                if (const uint32_t d = rd32(e)) vsF.push_back(d * 48 + 0x8273F980);
                vsF.push_back(c * 48 + 0x8273F560);
            }
            if (const uint32_t f = rd32(e + 4)) vsF.push_back(f * 48 + 0x8273EE40);
            if (const uint32_t g = rd32(e + 8)) vsF.push_back(g * 48 + 0x8273F020);
        }
    }
    // memo hits skip the key and the lookup (see ShaderMemo)
    ShaderMemo* mv = memoFind(vsB, vsF);
    ShaderMemo* mp = memoFind(psB, psF);
    bool checkV = false, checkP = false;
    if (mv) { if ((++s_memoHits & 63) == 0) { checkV = true; ++s_memoChecks; mv = 0; } }
    else ++s_memoMisses;
    if (mp) { if ((++s_memoHits & 63) == 0) { checkP = true; ++s_memoChecks; mp = 0; } }
    else ++s_memoMisses;

    // fill the records the lookup hook (82265EA8) reads; a fragment it can't
    // key: build that key on the real builder instead (record closed)
    ShaderRec *rv, *rp;
    if (!mv)
    {
        recReset(vsB, rv);
        for (size_t i = 0; i < vsF.size() && rv->open; i++) if (!recAdd(*rv, vsF[i])) rv->open = false;
        if (!rv->open) replayShaderKeyAdds(ctx, base, vsB, vsF);
    }
    if (!mp)
    {
        recReset(psB, rp);
        for (size_t i = 0; i < psF.size() && rp->open; i++) if (!recAdd(*rp, psF[i])) rp->open = false;
        if (!rp->open) replayShaderKeyAdds(ctx, base, psB, psF);
    }
    NAPPLY(0);

    uint32_t vsShader;
    if (mv) vsShader = mv->result;
    else
    {
        ctx.r3.u64 = vsB; sub_820F5F00(ctx, base);
        vsShader = ctx.r3.u32;
        if (checkV)
        {
            ShaderMemo* m = memoFind(vsB, vsF);
            if (m && m->result != vsShader)
            {
                log("gfx: shader memo gave VS %08X, the lookup %08X: memo off", m->result, vsShader);
                s_memoOn = false;
            }
        }
        memoStore(vsB, vsF, vsShader);
    }
    NAPPLY(1);
    ctx.r4.u64 = vsShader; ctx.r3.u64 = renderer; sub_820D18A0(ctx, base);
    NAPPLY(2);
    uint32_t psShader;
    if (mp) psShader = mp->result;
    else
    {
        ctx.r3.u64 = psB; sub_820D7910(ctx, base);
        psShader = ctx.r3.u32;
        if (checkP)
        {
            ShaderMemo* m = memoFind(psB, psF);
            if (m && m->result != psShader)
            {
                log("gfx: shader memo gave PS %08X, the lookup %08X: memo off", m->result, psShader);
                s_memoOn = false;
            }
        }
        memoStore(psB, psF, psShader);
    }
    NAPPLY(3);
    ctx.r4.u64 = psShader; ctx.r3.u64 = rd32(0x8276159C); sub_820F7680(ctx, base);
    NAPPLY(4);
    ctx.r3.u64 = rd32(0x8276159C); ctx.r4.u64 = 3; ctx.r5.u64 = pend + 788; ctx.r6.u64 = 1; ctx.r7.u64 = 0;
    sub_820DFA90(ctx, base);
    NAPPLY(5);

    // world matrix (82260274..82260314), in the original's 320-byte frame
    if (int32_t(rd32(pend + 1128)) == 1 && s_nativeWorld)
    {
        // the same steps without the thunks: identity (821E14C0: 0.0f from
        // 0x82001A40, 1.0f from 0x82001994), the products (821E1D50 hook),
        // 821E0F00 (just blr), and D3D's set VS constants 8227A030(dev, 0,
        // m, 4, 1<<63): copy to dev+0x780, OR the dirty bit into dev+0
        const uint32_t m = sp + 96;
        const uint32_t z = rd32(0x82001A40), o = rd32(0x82001994);
        for (int i = 0; i < 16; i++) wr32(m + i * 4, (i % 5) == 0 ? o : z);
        const uint32_t r30 = rd32(0x8276159C);
        bool any = false;
        for (uint32_t k = 0; k < 4; k++)
        {
            const int32_t mode = int32_t(rd32(pend + 1132));
            if ((mode == 0 && k != 2) || mode == 1)
            {
                ctx.r3.u64 = m; ctx.r4.u64 = m; ctx.r5.u64 = r30 + k * 64;
                sub_821E1D50(ctx, base);
                any = true;
            }
        }
        if (any)
        {
            const uint32_t dev = rd32(rd32(0x82761F44));
            ctx.r3.u64 = dev; ctx.r4.u64 = 0; ctx.r5.u64 = m; ctx.r6.u64 = 4; ctx.r7.u64 = 0x8000000000000000ull;
            frameDumpConstants(false, ctx);
            shadowConstants(s_vs, ctx, true);
            memcpy(base + dev + 120 * 16, base + m, 64);
            wr32(dev, rd32(dev) | 0x80000000u);
        }
    }
    else if (int32_t(rd32(pend + 1128)) == 1)
    {
        const uint32_t m = sp + 96;
        ctx.r3.u64 = m; sub_8211D460(ctx, base);
        const uint32_t r30 = rd32(0x8276159C);
        bool any = false;
        for (uint32_t k = 0; k < 4; k++)
        {
            const int32_t mode = int32_t(rd32(pend + 1132));
            if ((mode == 0 && k != 2) || mode == 1)
            {
                ctx.r3.u64 = m; ctx.r4.u64 = m; ctx.r5.u64 = r30 + k * 64;
                sub_821045A0(ctx, base);
                any = true;
            }
        }
        if (any)
        {
            const uint32_t dev = rd32(rd32(0x82761F44));
            ctx.r3.u64 = m; sub_820FE380(ctx, base);
            ctx.r5.u64 = ctx.r3.u32; ctx.r7.u64 = 0x8000000000000000ull; ctx.r6.u64 = 4; ctx.r4.u64 = 0; ctx.r3.u64 = dev;
            sub_820F9060(ctx, base);
        }
    }
    NAPPLY(6);
    wr32(pend + 1128, 0);
    ctx.r3.u64 = rd32(0x8276159C) + 844; ctx.r4.u64 = pend; ctx.r5.u64 = 1140;
    sub_8211BA30(ctx, base);
    NAPPLY(7);
#undef NAPPLY
    ctx.r1.u64 = sp0;
}

PPC_FUNC(sub_8225FD48)
{
    const uint64_t t = ticks();
    if (s_nativeApply < 0)
    {
        FILE* f = fopen("/dev_hdd0/game/" HYBRID_TITLE_ID "/USRDIR/origapply", "rb");
        if (f) fclose(f);
        s_nativeApply = f ? 0 : 1;
        f = fopen("/dev_hdd0/game/" HYBRID_TITLE_ID "/USRDIR/noshadermemo", "rb");
        if (f) { fclose(f); s_memoOn = false; }
        f = fopen("/dev_hdd0/game/" HYBRID_TITLE_ID "/USRDIR/noworldnative", "rb");
        if (f) { fclose(f); s_nativeWorld = false; }
        log("gfx: state apply %s; shader memo %s, world matrix %s", s_nativeApply ? "native (only what reaches the screen)" : "recompiled (USRDIR/origapply)",
            s_memoOn ? "on" : "off", s_nativeWorld ? "native" : "through the game's calls");
    }
    if (s_nativeApply == 1 && shaderCacheOn() && validGuest(rd32(0x82761F40), 1140))
        nativeApply(ctx, base);
    else
        __imp__sub_8225FD48(ctx, base);
    s_tkApply += ticks() - t;
}

PPC_FUNC(sub_82287148)
{
    if (s_noD3dDraw) return;
    const uint64_t t = ticks();
    __imp__sub_82287148(ctx, base);
    s_tkD3dDraw += ticks() - t;
}

PPC_FUNC(sub_82287600)
{
    if (s_noD3dDraw) return;
    const uint64_t t = ticks();
    __imp__sub_82287600(ctx, base);
    s_tkD3dDraw += ticks() - t;
}

PPC_FUNC(sub_82260468)
{
    frameDumpDraw();
    const uint64_t tkd = ticks();
    __imp__sub_82260468(ctx, base);   // the 360 D3D side: state to GPU commands, the draw packet
    s_tkD3d += ticks() - tkd;
    if (s_r)
    {
        const char* const prevFn = ctx.lastFn;
        ctx.lastFn = "[rt] gfx draw";
        const uint64_t t0 = nowUs();
        {
            Lock l;
            s_drawCtx = &ctx;
            drawState();
            s_drawCtx = 0;
        }
        s_tDraw += nowUs() - t0;
        ctx.lastFn = prevFn;
    }
}

// texture descriptor: +0 file name (char*), +4 data, +8 size, +12 width,
// +16 height, +24 format, +28 flags (0x20: data in memory, 0x40: none);
// returns {width, height, D3D texture, surface} (16 bytes, the game's new)
PPC_FUNC(sub_82261348)
{
    const uint32_t desc = ctx.r3.u32;
    ctx.lastFn = "[rt] texture load";
    if (s_r && validGuest(desc, 32))
    {
        const uint32_t name = rd32(desc), flags = rd32(desc + 28);
        std::vector<uint8_t> file;
        const uint8_t* png = 0;
        size_t size = 0;
        if (name && validGuest(name, 1))
        {
            const std::string path = hostPathFor((const char*)host(name));
            if (FILE* f = path.empty() ? 0 : fopen(path.c_str(), "rb"))
            {
                fseek(f, 0, SEEK_END);
                const long n = ftell(f);
                fseek(f, 0, SEEK_SET);
                if (n > 0 && n < (32 << 20))
                {
                    file.resize(n);
                    if (fread(&file[0], 1, n, f) == (size_t)n) { png = &file[0]; size = n; }
                }
                fclose(f);
            }
        }
        else if (!name && !(flags & 0x40) && (flags & 0x20) && validGuest(rd32(desc + 4), rd32(desc + 8)))
        {
            png = host(rd32(desc + 4));
            size = rd32(desc + 8);
        }
        uint32_t w = 0, h = 0;
        if (png && pngSize(png, size, w, h))
        {
            smb::TextureHandle t;
            const uint64_t tQueued = nowUs();
            uint64_t t0 = tQueued;
            bool fromCache = false;
            {
                LoadLock ll;
                t0 = nowUs();   // the load itself, not the wait for other loads
                const std::string cache = textureCachePath(png, size);
                uint32_t pw = 0, ph = 0, pitch = 0;
                uint32_t* pixels = s_shutDown ? 0 : smb::hybridLoadPixels(png, size, cache.empty() ? 0 : cache.c_str(), &pw, &ph, &pitch, &fromCache);
                if (pixels)
                {
                    {
                        Lock l;   // only for the copy into RSX memory
                        t = s_shutDown ? 0 : smb::hybridCreateTextureArgb(pixels, pw, ph, pitch);
                    }
                    free(pixels);
                }
            }
            if (fromCache) ++s_cacheHits; else ++s_cacheMisses;
            const uint64_t took = nowUs() - t0;
            if (took > 30000)
                log("gfx: %ux%u PNG (%u KB) took %u ms to load (%s), after %u ms waiting for other loads", w, h, (unsigned)(size >> 10),
                    (unsigned)(took / 1000), fromCache ? "from the cache" : "decoded", (unsigned)((t0 - tQueued) / 1000));
            // If the PS3 can't decode it, still hand the game a texture (one
            // that draws nothing): the 360 path would decode it into guest
            // memory, which is where the game died last time.
            if (!t)
                log("gfx: couldn't decode %ux%u PNG (%s, %u bytes); it won't be drawn", w, h,
                    name ? (const char*)host(name) : "from memory", (unsigned)size);
            const uint32_t d = placeholderTexture(w, h);
            if (d)
            {
                const uint64_t lr = ctx.lr;
                ctx.r3.u64 = 16;
                sub_821E3410(ctx, base);
                ctx.lr = lr;
                const uint32_t obj = ctx.r3.u32;
                if (obj)
                {
                    wr32(obj + 0, w);
                    wr32(obj + 4, h);
                    wr32(obj + 8, d);
                    wr32(obj + 12, 0);
                    wr32(desc + 12, w);
                    wr32(desc + 16, h);
                    {
                        Lock l;
                        if (t) s_textures[d] = t;
                        ++s_texCount;
                    }
                    if (s_texCount <= 3 || (s_texCount % 50) == 0)
                        log("gfx: texture %u: %ux%u (%s) -> RSX", s_texCount, w, h,
                            name ? (const char*)host(name) : "from memory");
                    ctx.r3.u64 = obj;
                    return;
                }
            }
        }
    }
    __imp__sub_82261348(ctx, base);
}
