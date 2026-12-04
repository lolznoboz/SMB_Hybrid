// Big-endian VMX / VMX128 helpers for the PS3 build.
//
// With patches/xenonrecomp-smb-3.patch and `big_endian_host = true` in
// smb.toml, XenonRecomp emits every vector instruction as one call to a
// vbe_* function below instead of its x86 (SSE, byte-reversed) code.
//
// Layout: a PPCVRegister holds the 16 bytes exactly as the guest has them
// in memory, so on the big-endian PPU element i of every width (u8[i],
// u16[i], u32[i], f32[i]) is the guest's element i. No reversal anywhere.
//
// These are plain C++ for now (correct first). The PPU's own VMX unit is
// the same design as the Xenon's, so the hot ones (madd, mul, add, perm,
// splat, dot products) are worth moving to AltiVec intrinsics later; that
// also gets the Xenon's exact estimate results for vrefp / vrsqrtefp and its
// denormal flushing, which the scalar versions don't reproduce.
//
// Every helper copies its inputs before writing the destination, so the
// destination may be any of the sources.

#ifndef PPC_VECTOR_BE_H_INCLUDED
#define PPC_VECTOR_BE_H_INCLUDED

#include <cmath>
#include <cstdint>
#include <cstring>

typedef PPCVRegister VR;

static inline uint8_t* vbe_ptr(uint8_t* base, uint32_t ea) { return base + ea; }
static inline float vbe_f(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static inline uint32_t vbe_u(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }

// ---- loads / stores ------------------------------------------------------

// lvx, lvewx, lvehx: the aligned quadword (lvewx/lvehx only promise the
// addressed element, which this puts in its place).
static inline void vbe_lvx(VR& d, uint8_t* base, uint32_t ea)
{ memcpy(d.u8, vbe_ptr(base, ea & ~0xFu), 16); }

static inline void vbe_stvx(const VR& s, uint8_t* base, uint32_t ea)
{ memcpy(vbe_ptr(base, ea & ~0xFu), s.u8, 16); }

// lvlx: bytes from ea to the end of its quadword, left-justified, zero fill.
static inline void vbe_lvlx(VR& d, uint8_t* base, uint32_t ea)
{
    const uint32_t sh = ea & 0xF;
    VR t; memset(t.u8, 0, 16);
    memcpy(t.u8, vbe_ptr(base, ea), 16 - sh);
    d = t;
}

// lvrx: bytes from the start of ea's quadword up to ea, right-justified.
static inline void vbe_lvrx(VR& d, uint8_t* base, uint32_t ea)
{
    const uint32_t sh = ea & 0xF;
    VR t; memset(t.u8, 0, 16);
    if (sh) memcpy(t.u8 + 16 - sh, vbe_ptr(base, ea & ~0xFu), sh);
    d = t;
}

static inline void vbe_stvlx(const VR& s, uint8_t* base, uint32_t ea)
{ memcpy(vbe_ptr(base, ea), s.u8, 16 - (ea & 0xF)); }

static inline void vbe_stvrx(const VR& s, uint8_t* base, uint32_t ea)
{
    const uint32_t sh = ea & 0xF;
    if (sh) memcpy(vbe_ptr(base, ea & ~0xFu), s.u8 + 16 - sh, sh);
}

static inline void vbe_stvewx(const VR& s, uint8_t* base, uint32_t ea)
{ *(uint32_t*)vbe_ptr(base, ea & ~3u) = s.u32[(ea & 0xF) >> 2]; }

static inline void vbe_stvehx(const VR& s, uint8_t* base, uint32_t ea)
{ *(uint16_t*)vbe_ptr(base, ea & ~1u) = s.u16[(ea & 0xF) >> 1]; }

static inline void vbe_lvsl(VR& d, uint32_t ea)
{ for (int i = 0; i < 16; i++) d.u8[i] = uint8_t((ea & 0xF) + i); }

static inline void vbe_lvsr(VR& d, uint32_t ea)
{ for (int i = 0; i < 16; i++) d.u8[i] = uint8_t(16 - (ea & 0xF) + i); }

// ---- logic ---------------------------------------------------------------

static inline void vbe_and(VR& d, const VR& a, const VR& b)  { VR t; for (int i = 0; i < 4; i++) t.u32[i] = a.u32[i] & b.u32[i]; d = t; }
static inline void vbe_andc(VR& d, const VR& a, const VR& b) { VR t; for (int i = 0; i < 4; i++) t.u32[i] = a.u32[i] & ~b.u32[i]; d = t; }
static inline void vbe_or(VR& d, const VR& a, const VR& b)   { VR t; for (int i = 0; i < 4; i++) t.u32[i] = a.u32[i] | b.u32[i]; d = t; }
static inline void vbe_xor(VR& d, const VR& a, const VR& b)  { VR t; for (int i = 0; i < 4; i++) t.u32[i] = a.u32[i] ^ b.u32[i]; d = t; }
// vsel: bits of b where the mask is set, of a where it isn't
static inline void vbe_sel(VR& d, const VR& a, const VR& b, const VR& m)
{ VR t; for (int i = 0; i < 4; i++) t.u32[i] = (a.u32[i] & ~m.u32[i]) | (b.u32[i] & m.u32[i]); d = t; }

// ---- integer -------------------------------------------------------------

static inline void vbe_adduwm(VR& d, const VR& a, const VR& b) { VR t; for (int i = 0; i < 4; i++) t.u32[i] = a.u32[i] + b.u32[i]; d = t; }
static inline void vbe_slw(VR& d, const VR& a, const VR& b) { VR t; for (int i = 0; i < 4; i++) t.u32[i] = a.u32[i] << (b.u32[i] & 31); d = t; }
static inline void vbe_srw(VR& d, const VR& a, const VR& b) { VR t; for (int i = 0; i < 4; i++) t.u32[i] = a.u32[i] >> (b.u32[i] & 31); d = t; }
static inline void vbe_slb(VR& d, const VR& a, const VR& b) { VR t; for (int i = 0; i < 16; i++) t.u8[i] = uint8_t(a.u8[i] << (b.u8[i] & 7)); d = t; }

static inline void vbe_spltisw(VR& d, int32_t v) { for (int i = 0; i < 4; i++) d.s32[i] = v; }
static inline void vbe_spltisb(VR& d, int32_t v) { for (int i = 0; i < 16; i++) d.s8[i] = int8_t(v); }
static inline void vbe_spltw(VR& d, const VR& b, int e) { uint32_t x = b.u32[e & 3]; for (int i = 0; i < 4; i++) d.u32[i] = x; }
static inline void vbe_splth(VR& d, const VR& b, int e) { uint16_t x = b.u16[e & 7]; for (int i = 0; i < 8; i++) d.u16[i] = x; }
static inline void vbe_spltb(VR& d, const VR& b, int e) { uint8_t x = b.u8[e & 15]; for (int i = 0; i < 16; i++) d.u8[i] = x; }

static inline void vbe_mrghw(VR& d, const VR& a, const VR& b)
{ VR t; t.u32[0] = a.u32[0]; t.u32[1] = b.u32[0]; t.u32[2] = a.u32[1]; t.u32[3] = b.u32[1]; d = t; }
static inline void vbe_mrglw(VR& d, const VR& a, const VR& b)
{ VR t; t.u32[0] = a.u32[2]; t.u32[1] = b.u32[2]; t.u32[2] = a.u32[3]; t.u32[3] = b.u32[3]; d = t; }

// vperm: each byte of c picks one of the 32 bytes of a:b
static inline void vbe_perm(VR& d, const VR& a, const VR& b, const VR& c)
{
    VR t;
    for (int i = 0; i < 16; i++)
    {
        const int k = c.u8[i] & 31;
        t.u8[i] = k < 16 ? a.u8[k] : b.u8[k - 16];
    }
    d = t;
}

// vsldoi: bytes sh..sh+15 of a:b
static inline void vbe_sldoi(VR& d, const VR& a, const VR& b, int sh)
{
    VR t;
    for (int i = 0; i < 16; i++)
    {
        const int k = i + sh;
        t.u8[i] = k < 16 ? a.u8[k] : b.u8[k - 16];
    }
    d = t;
}

// vpermwi128: word i comes from b's word (imm >> (6 - 2i)) & 3
static inline void vbe_permwi(VR& d, const VR& b, int imm)
{ VR t; for (int i = 0; i < 4; i++) t.u32[i] = b.u32[(imm >> (6 - 2 * i)) & 3]; d = t; }

// vrlimi128: rotate b left by `rot` words, then write the words whose mask
// bit is set (bit 3 = word 0 ... bit 0 = word 3) into d
static inline void vbe_rlimi(VR& d, const VR& b, int mask, int rot)
{
    VR r;
    for (int i = 0; i < 4; i++) r.u32[i] = b.u32[(i + rot) & 3];
    for (int i = 0; i < 4; i++) if (mask & (8 >> i)) d.u32[i] = r.u32[i];
}

static inline int16_t vbe_sat16(int32_t x) { return int16_t(x > 32767 ? 32767 : x < -32768 ? -32768 : x); }
static inline void vbe_pkswss(VR& d, const VR& a, const VR& b)
{ VR t; for (int i = 0; i < 4; i++) { t.s16[i] = vbe_sat16(a.s32[i]); t.s16[4 + i] = vbe_sat16(b.s32[i]); } d = t; }

// unpack high (first) / low (second) half, sign-extending
static inline void vbe_upkhsb(VR& d, const VR& b) { VR t; for (int i = 0; i < 8; i++) t.s16[i] = b.s8[i]; d = t; }
static inline void vbe_upklsb(VR& d, const VR& b) { VR t; for (int i = 0; i < 8; i++) t.s16[i] = b.s8[8 + i]; d = t; }
static inline void vbe_upkhsh(VR& d, const VR& b) { VR t; for (int i = 0; i < 4; i++) t.s32[i] = b.s16[i]; d = t; }
static inline void vbe_upklsh(VR& d, const VR& b) { VR t; for (int i = 0; i < 4; i++) t.s32[i] = b.s16[4 + i]; d = t; }

// ---- float ---------------------------------------------------------------
// Multiply-adds are fused (one rounding), as on the hardware.

static inline void vbe_addfp(VR& d, const VR& a, const VR& b) { VR t; for (int i = 0; i < 4; i++) t.f32[i] = a.f32[i] + b.f32[i]; d = t; }
static inline void vbe_subfp(VR& d, const VR& a, const VR& b) { VR t; for (int i = 0; i < 4; i++) t.f32[i] = a.f32[i] - b.f32[i]; d = t; }
static inline void vbe_mulfp(VR& d, const VR& a, const VR& b) { VR t; for (int i = 0; i < 4; i++) t.f32[i] = a.f32[i] * b.f32[i]; d = t; }
// d = a * c + b
static inline void vbe_maddfp(VR& d, const VR& a, const VR& c, const VR& b)
{ VR t; for (int i = 0; i < 4; i++) t.f32[i] = fmaf(a.f32[i], c.f32[i], b.f32[i]); d = t; }
// d = -(a * c - b)
static inline void vbe_nmsubfp(VR& d, const VR& a, const VR& c, const VR& b)
{ VR t; for (int i = 0; i < 4; i++) t.f32[i] = -fmaf(a.f32[i], c.f32[i], -b.f32[i]); d = t; }

static inline void vbe_maxfp(VR& d, const VR& a, const VR& b) { VR t; for (int i = 0; i < 4; i++) t.f32[i] = a.f32[i] > b.f32[i] ? a.f32[i] : b.f32[i]; d = t; }
static inline void vbe_minfp(VR& d, const VR& a, const VR& b) { VR t; for (int i = 0; i < 4; i++) t.f32[i] = a.f32[i] < b.f32[i] ? a.f32[i] : b.f32[i]; d = t; }

static inline void vbe_refp(VR& d, const VR& b) { VR t; for (int i = 0; i < 4; i++) t.f32[i] = 1.0f / b.f32[i]; d = t; }
static inline void vbe_rsqrtefp(VR& d, const VR& b) { VR t; for (int i = 0; i < 4; i++) t.f32[i] = 1.0f / sqrtf(b.f32[i]); d = t; }
static inline void vbe_exptefp(VR& d, const VR& b) { VR t; for (int i = 0; i < 4; i++) t.f32[i] = exp2f(b.f32[i]); d = t; }
static inline void vbe_logefp(VR& d, const VR& b) { VR t; for (int i = 0; i < 4; i++) t.f32[i] = log2f(b.f32[i]); d = t; }
static inline void vbe_rfin(VR& d, const VR& b) { VR t; for (int i = 0; i < 4; i++) t.f32[i] = rintf(b.f32[i]); d = t; }
static inline void vbe_rfiz(VR& d, const VR& b) { VR t; for (int i = 0; i < 4; i++) t.f32[i] = truncf(b.f32[i]); d = t; }
static inline void vbe_rfim(VR& d, const VR& b) { VR t; for (int i = 0; i < 4; i++) t.f32[i] = floorf(b.f32[i]); d = t; }

// dot products, result in every word
static inline void vbe_msum4fp(VR& d, const VR& a, const VR& b)
{ float s = a.f32[0] * b.f32[0] + a.f32[1] * b.f32[1] + a.f32[2] * b.f32[2] + a.f32[3] * b.f32[3]; for (int i = 0; i < 4; i++) d.f32[i] = s; }
static inline void vbe_msum3fp(VR& d, const VR& a, const VR& b)
{ float s = a.f32[0] * b.f32[0] + a.f32[1] * b.f32[1] + a.f32[2] * b.f32[2]; for (int i = 0; i < 4; i++) d.f32[i] = s; }

// int <-> float, scaled by 2^-uimm / 2^uimm
static inline void vbe_csxwfp(VR& d, const VR& b, int sh) { VR t; for (int i = 0; i < 4; i++) t.f32[i] = ldexpf(float(b.s32[i]), -sh); d = t; }
static inline void vbe_cuxwfp(VR& d, const VR& b, int sh) { VR t; for (int i = 0; i < 4; i++) t.f32[i] = ldexpf(float(b.u32[i]), -sh); d = t; }
static inline void vbe_cfpsxws(VR& d, const VR& b, int sh)
{
    VR t;
    for (int i = 0; i < 4; i++)
    {
        const double x = ldexp(double(b.f32[i]), sh);
        t.s32[i] = x != x ? 0 : x >= 2147483647.0 ? 2147483647 : x <= -2147483648.0 ? int32_t(-2147483647 - 1) : int32_t(x);
    }
    d = t;
}
static inline void vbe_cfpuxws(VR& d, const VR& b, int sh)
{
    VR t;
    for (int i = 0; i < 4; i++)
    {
        const double x = ldexp(double(b.f32[i]), sh);
        t.u32[i] = !(x > 0.0) ? 0u : x >= 4294967295.0 ? 0xFFFFFFFFu : uint32_t(x);
    }
    d = t;
}

// ---- compares ------------------------------------------------------------
// The record forms (vcmp*.) set CR6: lt = every lane true, eq = no lane true.

static inline void vbe_cr6(PPCCRRegister& cr, const VR& d)
{
    const bool all = (d.u32[0] & d.u32[1] & d.u32[2] & d.u32[3]) == 0xFFFFFFFFu;
    const bool none = (d.u32[0] | d.u32[1] | d.u32[2] | d.u32[3]) == 0;
    cr.lt = all; cr.gt = 0; cr.eq = none; cr.so = 0;
}

static inline void vbe_cmpeqfp(VR& d, const VR& a, const VR& b) { VR t; for (int i = 0; i < 4; i++) t.u32[i] = a.f32[i] == b.f32[i] ? ~0u : 0u; d = t; }
static inline void vbe_cmpgtfp(VR& d, const VR& a, const VR& b) { VR t; for (int i = 0; i < 4; i++) t.u32[i] = a.f32[i] > b.f32[i] ? ~0u : 0u; d = t; }
static inline void vbe_cmpgefp(VR& d, const VR& a, const VR& b) { VR t; for (int i = 0; i < 4; i++) t.u32[i] = a.f32[i] >= b.f32[i] ? ~0u : 0u; d = t; }
static inline void vbe_cmpequw(VR& d, const VR& a, const VR& b) { VR t; for (int i = 0; i < 4; i++) t.u32[i] = a.u32[i] == b.u32[i] ? ~0u : 0u; d = t; }

// vcmpbfp: bit 31 = not a <= b, bit 30 = not a >= -b (both set for NaN).
// Its record form sets CR6.eq when every lane is within bounds.
static inline void vbe_cmpbfp(VR& d, const VR& a, const VR& b)
{
    VR t;
    for (int i = 0; i < 4; i++)
        t.u32[i] = (!(a.f32[i] <= b.f32[i]) ? 0x80000000u : 0u) | (!(a.f32[i] >= -b.f32[i]) ? 0x40000000u : 0u);
    d = t;
}
static inline void vbe_cr6_bounds(PPCCRRegister& cr, const VR& d)
{
    cr.lt = 0; cr.gt = 0; cr.so = 0;
    cr.eq = (d.u32[0] | d.u32[1] | d.u32[2] | d.u32[3]) == 0;
}

// ---- Direct3D pack / unpack (VMX128) --------------------------------------

// vupkd3d128. type 0: D3DCOLOR in word 3 (bytes A R G B) -> four floats
// 1.0 + c/2^23 in x y z w = R G B A. type 1: two shorts in the low word ->
// (3.0 + s/2^22-ish bit trick) x, y; z = 0, w = 1.
static inline bool vbe_upkd3d(VR& d, const VR& b, int type)
{
    VR t;
    switch (type)
    {
    case 0:
        t.u32[0] = 0x3F800000u | b.u8[13];
        t.u32[1] = 0x3F800000u | b.u8[14];
        t.u32[2] = 0x3F800000u | b.u8[15];
        t.u32[3] = 0x3F800000u | b.u8[12];
        break;
    case 1:
        t.u32[0] = uint32_t(int32_t(0x40400000) + b.s16[6]);
        t.u32[1] = uint32_t(int32_t(0x40400000) + b.s16[7]);
        t.f32[2] = 0.0f;
        t.f32[3] = 1.0f;
        break;
    default:
        return false;
    }
    d = t;
    return true;
}

// float -> half the way the Xenon's vpkd3d128 does it (clamps to 0x7FFF
// instead of producing infinities, flushes small values towards zero)
static inline uint16_t vbe_half(uint32_t f)
{
    const uint32_t mag = f & 0x7FFFFFFFu;
    const float fm = vbe_f(mag);
    const uint32_t exp = (fm != fm || fm > 65504.0f) ? 0xFFu : ((f & 0x7F800000u) >> 23);
    const uint16_t man = exp != 0xFF ? uint16_t((f & 0x7FE000u) >> 13) : 0;
    uint16_t h;
    if (exp == 0xFF) h = 0x7FFF;
    else if (exp > 0x70) h = uint16_t(((exp - 0x70) << 10) + man);
    else h = (0x71 - exp > 31) ? 0 : uint16_t((0x400u + man) >> (0x71 - exp));
    return uint16_t(h | ((f & 0x80000000u) >> 16));
}

// vpkd3d128. type 0 (D3DCOLOR, pack 1): clamp each float to [3, 3+255/2^22],
// take its low byte, and write the packed ARGB word into word 3 - pos.
// type 5 (float16_4, pack 2): four halves into halfwords 4 - 2*pos .. 7 - 2*pos.
static inline bool vbe_pkd3d(VR& d, const VR& b, int type, int pack, int pos)
{
    if (type == 0 && pack == 1)
    {
        uint32_t c[4];
        for (int i = 0; i < 4; i++)
        {
            const float hi = vbe_f(0x404000FFu);
            const float x = b.f32[i] < 3.0f ? 3.0f : (b.f32[i] > hi ? hi : b.f32[i]);
            c[i] = vbe_u(x) & 0xFF;
        }
        d.u32[(3 - pos) & 3] = (c[3] << 24) | (c[0] << 16) | (c[1] << 8) | c[2];
        return true;
    }
    if (type == 5 && pack == 2 && pos <= 2)
    {
        VR s = b;
        for (int e = 0; e < 4; e++) d.u16[4 + e - 2 * pos] = vbe_half(s.u32[e]);
        return true;
    }
    return false;
}

#endif
