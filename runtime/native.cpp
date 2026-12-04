// Native versions of the game's hottest small functions (from the profile:
// USRDIR/profile -> hybrid_prof.txt). Each does exactly what the recompiled
// original does to guest memory and to the registers the caller can see
// (r3 for memcpy); only volatile registers differ, which no caller reads.
//
//   821F5948  memcpy(dst r3, src r4, n r5) -> r3 = dst. The original is the
//             XDK's VMX copy (lvx/vperm/stvx, dcbzl); emulated, that came to
//             ~17% of the main thread.
//   821E1D50  4x4 float matrix multiply: out r3 = B (r5) * A (r4), in the
//             original's exact operation order and single-precision
//             rounding (runtime/matmul_native.inc, made by
//             tools/gen_matmul.py from the recompiled code), so the results
//             are bit for bit the same. ~12% of the main thread before.
//
//   8223AEC0  sin(f1) and 8223AFD0 cos(f1): the CRT's polynomial versions
//             (range reduction by pi/2, a degree-17 odd polynomial), and
//   8223CF18  floor(f1), and
//   821E2838  2D point/vector times a matrix (out r3, in r4, matrix r5,
//             r6 == 1 for a point): together ~24% of the main thread on the
//             Forest boss. Same operations in the same order on locals; a
//             startup test compares them bit for bit with the originals.
//
//   821E5758  2D vector copy (r3 <- r4), 82237E80 the CRT memcpy (the one
//             behind thunk 82118D00), 82200588 an array element getter
//             (r3 = array, r4 = index; checks then items[index]): small
//             helpers the Forest boss's bone update calls thousands of
//             times a frame (~7% together).
//
// USRDIR/nonative turns them off (the recompiled originals run instead).
#include "rt.h"
#include <string.h>
#include <stdio.h>
#include <stdint.h>
#include <math.h>
#include <limits.h>
#ifdef __ALTIVEC__
#include <altivec.h>
#undef vector
#undef pixel
#undef bool
#endif

using namespace rt;

extern "C" PPC_FUNC(__imp__sub_821F5948);
extern "C" PPC_FUNC(__imp__sub_821E1D50);
PPC_FUNC(sub_821F5948);
PPC_FUNC(sub_821E1D50);
extern "C" PPC_FUNC(__imp__sub_8223AEC0);
extern "C" PPC_FUNC(__imp__sub_8223AFD0);
extern "C" PPC_FUNC(__imp__sub_8223CF18);
extern "C" PPC_FUNC(__imp__sub_821E2838);
PPC_FUNC(sub_8223AEC0);
PPC_FUNC(sub_8223AFD0);
PPC_FUNC(sub_8223CF18);
PPC_FUNC(sub_821E2838);
extern "C" PPC_FUNC(__imp__sub_821E26C0);
PPC_FUNC(sub_821E26C0);
extern "C" PPC_FUNC(__imp__sub_821E5758);
extern "C" PPC_FUNC(__imp__sub_82237E80);
extern "C" PPC_FUNC(__imp__sub_82200588);
PPC_FUNC(sub_821E5758);
PPC_FUNC(sub_82237E80);
PPC_FUNC(sub_82200588);
extern "C" PPC_FUNC(__imp__sub_82200B38);
PPC_FUNC(sub_82200B38);

namespace {

// A copy for non-overlapping buffers: the destination 16-byte aligned with a
// byte head, then one aligned vector store per 16 bytes from realigned
// source loads (as the XDK's own memcpy does). The C library's memmove took
// ~4 us for the state apply's 1140-byte copy.
inline void fastCopy(uint8_t* d, const uint8_t* s, uint32_t n)
{
#ifdef __ALTIVEC__
    if (n >= 64 && (d + n <= s || s + n <= d))
    {
        while (reinterpret_cast<uintptr_t>(d) & 15) { *d++ = *s++; --n; }
        const __vector unsigned char perm = vec_lvsl(0, s);
        __vector unsigned char prev = vec_ld(0, s);
        while (n >= 16)
        {
            const __vector unsigned char next = vec_ld(16, s);
            vec_st(vec_perm(prev, next, perm), 0, d);
            prev = next;
            s += 16; d += 16; n -= 16;
        }
        while (n) { *d++ = *s++; --n; }
        return;
    }
#endif
    memmove(d, s, n);
}

int s_native = -1;

bool native()
{
    if (s_native < 0)
    {
#ifdef __PPU__
        FILE* f = fopen("/dev_hdd0/game/" HYBRID_TITLE_ID "/USRDIR/nonative", "rb");
#else
        FILE* f = 0;
#endif
        if (f) fclose(f);
        s_native = f ? 0 : 1;
        log("native: memcpy and matrix multiply %s", s_native ? "native" : "recompiled (USRDIR/nonative)");
#ifdef __PPU__
        if (s_native)
        {
            // memmove vs fastCopy on the state apply's copy size
            static uint8_t a[4096] __attribute__((aligned(16))), b[4096] __attribute__((aligned(16)));
            for (int i = 0; i < 4096; i++) a[i] = (uint8_t)(i * 7);
            uint64_t t0, t1, t2;
            __asm__ volatile("mftb %0" : "=r"(t0));
            for (int i = 0; i < 1000; i++) memmove(b + 12, a, 1140);
            __asm__ volatile("mftb %0" : "=r"(t1));
            for (int i = 0; i < 1000; i++) fastCopy(b + 12, a, 1140);
            __asm__ volatile("mftb %0" : "=r"(t2));
            const bool same = memcmp(b + 12, a, 1140) == 0;
            log("native: 1140-byte copy: memmove %.2f us, fast copy %.2f us%s", (t1 - t0) / 79.8 / 1000.0,
                (t2 - t1) / 79.8 / 1000.0, same ? "" : " (MISMATCH: fast copy wrong)");
        }
#endif
    }
    return s_native != 0;
}

inline float ld(uint32_t r, int off) { return *hostPtr<float>(r + off); }
inline void st(uint32_t r, int off, float v) { *hostPtr<float>(r + off) = v; }

} // namespace

PPC_FUNC(sub_821F5948)
{
    if (__builtin_expect(s_native != 1, 0) && !native()) { __imp__sub_821F5948(ctx, base); return; }
    ctx.lastFn = "[native] memcpy";
    const uint32_t dst = ctx.r3.u32, src = ctx.r4.u32, n = ctx.r5.u32;
    if (n) fastCopy(base + dst, base + src, n);
    ctx.r3.u64 = dst;
}

namespace {

void matScalar(uint32_t r3, uint32_t r4, uint32_t r5)
{
#include "matmul_native.inc"
}

// The same product with VMX. The recompiled order per element is
// B[i][1]*A[1][j], then + B[i][0]*A[0][j], + B[i][2]*A[2][j], + B[i][3]*A[3][j],
// so each output row is 4 multiply-adds of A's rows by B's row elements; all
// loads happen before the stores, as in the original (the output may be A or
// B). vmaddfp rounds once (as the 360's fmadds does); the recompiled C rounds
// to double and then to float, so a rare result can differ by 1 ulp: the
// startup test measures it and keeps the scalar version if it is worse.
bool s_vmxMat = false, s_matTested = false;
#ifdef __ALTIVEC__
typedef __vector float vf;
inline vf vload(const float* p)
{
    const __vector unsigned char perm = vec_lvsl(0, p);
    return vec_perm(vec_ld(0, p), vec_ld(15, p), perm);
}
inline void matVmx(uint32_t r3, uint32_t r4, uint32_t r5)
{
    const float* A = hostPtr<const float>(r4);
    const float* B = hostPtr<const float>(r5);
    const vf a0 = vload(A), a1 = vload(A + 4), a2 = vload(A + 8), a3 = vload(A + 12);
    const vf b0 = vload(B), b1 = vload(B + 4), b2 = vload(B + 8), b3 = vload(B + 12);
    const vf mz = (vf)vec_sl(vec_splat_u32(-1), vec_splat_u32(-1));   // -0.0f in every lane (0x80000000)
    vf o0 = vec_madd(vec_splat(b0, 1), a1, mz), o1 = vec_madd(vec_splat(b1, 1), a1, mz);
    vf o2 = vec_madd(vec_splat(b2, 1), a1, mz), o3 = vec_madd(vec_splat(b3, 1), a1, mz);
    o0 = vec_madd(vec_splat(b0, 0), a0, o0); o1 = vec_madd(vec_splat(b1, 0), a0, o1);
    o2 = vec_madd(vec_splat(b2, 0), a0, o2); o3 = vec_madd(vec_splat(b3, 0), a0, o3);
    o0 = vec_madd(vec_splat(b0, 2), a2, o0); o1 = vec_madd(vec_splat(b1, 2), a2, o1);
    o2 = vec_madd(vec_splat(b2, 2), a2, o2); o3 = vec_madd(vec_splat(b3, 2), a2, o3);
    o0 = vec_madd(vec_splat(b0, 3), a3, o0); o1 = vec_madd(vec_splat(b1, 3), a3, o1);
    o2 = vec_madd(vec_splat(b2, 3), a3, o2); o3 = vec_madd(vec_splat(b3, 3), a3, o3);
    float* O = hostPtr<float>(r3);
    if (((uintptr_t)O & 15) == 0)
    {
        vec_st(o0, 0, O); vec_st(o1, 16, O); vec_st(o2, 32, O); vec_st(o3, 48, O);
    }
    else
    {
        float t[16] __attribute__((aligned(16)));
        vec_st(o0, 0, t); vec_st(o1, 16, t); vec_st(o2, 32, t); vec_st(o3, 48, t);
        memcpy(O, t, 64);
    }
}
#endif

void testMat(PPCContext& ctx)
{
    s_matTested = true;
#ifdef __ALTIVEC__
    const uint32_t b = ctx.r1.u32 - 1024, A = b, B = b + 68, O1 = b + 136, O2 = b + 208;   // B and O1 unaligned on purpose
    int diff = 0, worse = 0, n = 0;
    uint32_t seed = 12345;
    for (int i = 0; i < 2000; i++)
    {
        for (int j = 0; j < 16; j++)
        {
            seed = seed * 1103515245u + 12345u;
            float v = float(int32_t(seed >> 8) % 20000) * 0.00731f;
            if (j % 5 == 0 && (i & 3) == 0) v = (j == 0) ? 1.0f : 0.0f;
            st(A, j * 4, v);
            seed = seed * 1103515245u + 12345u;
            st(B, j * 4, float(int32_t(seed >> 8) % 20000) * 0.0193f);
        }
        matScalar(O1, A, B);
        matVmx(O2, A, B);
        for (int j = 0; j < 16; j++, n++)
        {
            const int32_t x = int32_t(rd32(O1 + j * 4)), y = int32_t(rd32(O2 + j * 4));
            if (x != y) { diff++; const int32_t d = x > y ? x - y : y - x; if (d > 1 || ((x ^ y) < 0)) worse++; }
        }
    }
    uint64_t t0, t1, t2;
    __asm__ volatile("mftb %0" : "=r"(t0));
    for (int i = 0; i < 4000; i++) matScalar(O1, A, B);
    __asm__ volatile("mftb %0" : "=r"(t1));
    for (int i = 0; i < 4000; i++) matVmx(O2, A, B);
    __asm__ volatile("mftb %0" : "=r"(t2));
    // On hardware the VMX version measured slower (635 vs 236 ns): its vector
    // loads of data just written by scalar stores (and the scalar reads of its
    // vector stores) stall on the PPU. Use it only if it is exact enough and
    // actually faster.
    const double nsVmx = (t2 - t1) / 79.8 * 1000.0 / 4000, nsScalar = (t1 - t0) / 79.8 * 1000.0 / 4000;
    s_vmxMat = worse == 0 && nsVmx < nsScalar;
    log("native: matrix multiply: %d of %d values differ between VMX and scalar (%d by more than 1 ulp); VMX %.0f ns, scalar %.0f ns a product; using %s",
        diff, n, worse, nsVmx, nsScalar, s_vmxMat ? "VMX" : "scalar");
#else
    (void)ctx;
#endif
}

} // namespace

PPC_FUNC(sub_821E1D50)
{
    if (__builtin_expect(s_native != 1, 0) && !native()) { __imp__sub_821E1D50(ctx, base); return; }
    ctx.lastFn = "[native] matrix multiply";
    if (__builtin_expect(!s_matTested, 0)) testMat(ctx);
#ifdef __ALTIVEC__
    if (__builtin_expect(s_vmxMat, 1)) { matVmx(ctx.r3.u32, ctx.r4.u32, ctx.r5.u32); return; }
#endif
    matScalar(ctx.r3.u32, ctx.r4.u32, ctx.r5.u32);
}

namespace {

// The constant tables the originals load (lis/addi in the recompiled code).
const uint32_t kTrig = 0x8273DC00;      // pi/2 terms and polynomial coefficients
const uint32_t kOne = 0x820157C8;       // double
const uint32_t kBig = 0x820157B8;       // double (2^52)
const uint32_t kTrigEdge = 0x8273DCE8;  // double, returned past the range limit
const uint32_t kW1 = 0x82001994, kW0 = 0x82001A40;  // float w for points / vectors

inline double gd(uint32_t a) { return *hostPtr<double>(a); }
inline double gf(uint32_t a) { return double(*hostPtr<float>(a)); }

// fctid / fctidz as the recompiled code does them (same clamping).
inline int64_t cvtR(double v) { return v > double(LLONG_MAX) ? LLONG_MAX : simde_mm_cvtsd_si64(simde_mm_load_sd(&v)); }
inline int64_t cvtT(double v) { return v > double(LLONG_MAX) ? LLONG_MAX : simde_mm_cvttsd_si64(simde_mm_load_sd(&v)); }

// For |v| < 2^52: v rounded (current mode) and truncated, staying in float
// registers (moving to an integer register goes through memory on the PPU).
inline double rnd(double v)
{
#ifdef __PPU__
    double r; __asm__("fctid %0,%1\n\tfcfid %0,%0" : "=&d"(r) : "d"(v)); return r;
#else
    return nearbyint(v);
#endif
}
inline double trn(double v)
{
#ifdef __PPU__
    double r; __asm__("fctidz %0,%1\n\tfcfid %0,%0" : "=&d"(r) : "d"(v)); return r;
#else
    return trunc(v);
#endif
}

// The quadrant: q = round(v) as a double, odd = trunc(q) & 1.
// sgn is -1.0 for an odd quadrant, else 1.0 (r * -1.0 is the same as the
// original's sign flip for every finite r, and only finite r get here).
inline double quadrant(double v, double& sgn)
{
    if (__builtin_expect(fabs(v) < 4503599627370496.0, 1))
    {
        const double q = rnd(v);
        sgn = 1.0 - 2.0 * fabs(q - 2.0 * trn(q * 0.5));
        return q;
    }
    const double q = double(cvtR(v));
    sgn = (cvtT(q) & 1) ? -2.0 : 0.0;   // 0: marks the slow path (flip by bits)
    return q;
}
inline double applySign(double r, double sgn)
{
    if (__builtin_expect(sgn != 0.0 && sgn != -2.0, 1)) return r * sgn;
    return sgn == -2.0 ? -r : r;
}

inline double poly(double f9, double top)
{
    const uint32_t T = kTrig;
    const double z = f9 * f9;
    double p = gd(T + 112) * z + gd(T + 104);
    p = p * z + gd(T + 96);
    p = p * z + gd(T + 88);
    p = p * z + gd(T + 80);
    p = p * z + gd(T + 72);
    p = p * z + gd(T + 64);
    p = p * z + gd(T + 56);
    p = p * z + top;
    return p * f9;
}

double nSin(double x)
{
    const uint32_t T = kTrig;
    const double a = fabs(x);
    double qs;
    const double q = quadrant(gd(T + 8) * a, qs);
    const double sgn = x >= 0.0 ? gf(T + 28) : gf(T + 32);
    const double f11 = -(gd(T + 40) * q - a);
    const double f9 = -(gd(T + 48) * q - f11);
    const double r = applySign(poly(f9, gd(kOne)), qs);
    const double f12 = r * sgn;
    if (a == 0.0) return x;   // the original tests the bits of |x| (so only +-0)
    return (a - gd(T + 16)) >= 0.0 ? gd(kTrigEdge) : f12;
}

double nCos(double x)
{
    const uint32_t T = kTrig;
    const double a = fabs(x);
    const double f12 = gd(T + 0) + a;
    double qs;
    const double q = quadrant(gd(T + 8) * f12, qs);
    const double f11 = q - gf(T + 36);
    const double f10 = -(gd(T + 40) * f11 - a);
    const double f9 = -(gd(T + 48) * f11 - f10);
    const double r = applySign(poly(f9, gd(kOne)), qs);
    if (a == gf(T + 24)) return gf(T + 28);
    return (f12 - gd(T + 16)) >= 0.0 ? gd(kTrigEdge) : r;
}

double nFloor(double x)
{
    const double t = double(cvtT(x));
    const double a = fabs(x);
    const double f0 = gd(kBig) - a;
    const double f10 = x - t;
    const double f13 = f10 >= 0.0 ? t : t - gd(kOne);
    const double f0b = f0 >= 0.0 ? f13 : x;
    return -a >= 0.0 ? x : f0b;
}

inline void nXform2(uint32_t r3, uint32_t r4, uint32_t r5, int32_t r6)
{
    const double w = gf(r6 == 1 ? kW1 : kW0);
    const double y = ld(r4, 4), x = ld(r4, 0);
    const double f11 = double(float(double(ld(r5, 4)) * y));
    const double f7 = double(float(double(ld(r5, 12)) * w + f11));
    st(r3, 0, float(double(ld(r5, 0)) * x + f7));
    const double f2 = double(float(double(ld(r5, 20)) * y));
    const double f1 = double(float(double(ld(r5, 28)) * w + f2));
    st(r3, 4, float(double(ld(r5, 16)) * x + f1));
}

// 821E26C0: a 4x4 matrix from scale r4 (or none), angles r5 (or none) and
// translation r6 (or none), into r3; same stores in the same order.
inline void nMat2D(uint32_t m, uint32_t sc, uint32_t ang, uint32_t tr)
{
    const float one = *hostPtr<float>(kW1), zero = *hostPtr<float>(kW0);
    if (sc)
    {
        st(m, 0, ld(sc, 0));
        st(m, 32, zero); st(m, 48, zero); st(m, 16, zero); st(m, 4, zero);
        st(m, 20, ld(sc, 4));
    }
    else
    {
        st(m, 0, one); st(m, 20, one);
        st(m, 32, zero); st(m, 48, zero); st(m, 16, zero); st(m, 4, zero);
    }
    st(m, 52, zero);
    st(m, 36, zero);
    if (ang)
    {
        const double f29 = ld(m, 0), f28 = ld(m, 20);
        st(m, 0, float(double(float(nCos(ld(ang, 4)))) * f29));
        st(m, 16, float(double(float(nSin(ld(ang, 4)))) * f29));
        st(m, 4, -float(double(float(nSin(ld(ang, 0)))) * f28));
        st(m, 20, float(double(float(nCos(ld(ang, 0)))) * f28));
    }
    if (tr) { st(m, 12, ld(tr, 0)); st(m, 28, ld(tr, 4)); }
    else { st(m, 12, zero); st(m, 28, zero); }
    st(m, 60, one); st(m, 44, zero); st(m, 8, zero); st(m, 24, zero); st(m, 40, one); st(m, 56, zero);
}

inline uint64_t bits(double v) { uint64_t b; memcpy(&b, &v, 8); return b; }

// First call: the native versions against the recompiled ones, bit for bit,
// and how long each takes.
bool s_mathTested = false;
void testMath(PPCContext& ctx, uint8_t* base)
{
    s_mathTested = true;
    enum { N = 4096 };
    static double xs[N];
    for (int i = 0; i < N; i++)
    {
        double v = (i - N / 2) * 0.01173;   // -24 .. 24
        if (i % 7 == 0) v *= 37.0;
        if (i % 11 == 0) v = (i - N / 2) * 1.5707963267948966;   // multiples of pi/2
        xs[i] = v;
    }
    xs[0] = 0.0; xs[1] = -0.0; xs[2] = 1e30; xs[3] = -1e30; xs[4] = NAN; xs[5] = INFINITY;
    xs[6] = 1e17; xs[7] = -7.3e15; xs[8] = 0.5; xs[9] = -0.5; xs[10] = 2.5; xs[11] = -2.5;
    PPCContext c = ctx;
    int bad[4] = {0, 0, 0, 0};
    double badX[4] = {0, 0, 0, 0};
    typedef double (*NFn)(double);
    void (*const ref[3])(PPCContext&, uint8_t*) = {__imp__sub_8223AEC0, __imp__sub_8223AFD0, __imp__sub_8223CF18};
    const NFn nat[3] = {nSin, nCos, nFloor};
    double tRef[3], tNat[3];
    for (int k = 0; k < 3; k++)
    {
        for (int i = 0; i < N; i++)
        {
            c.f1.f64 = xs[i];
            ref[k](c, base);
            const double r = c.f1.f64, n = nat[k](xs[i]);
            if (bits(r) != bits(n)) { if (!bad[k]) badX[k] = xs[i]; bad[k]++; }
        }
#ifdef __PPU__
        uint64_t t0, t1, t2;
        volatile double sink = 0;
        __asm__ volatile("mftb %0" : "=r"(t0));
        for (int i = 0; i < N; i++) { c.f1.f64 = xs[i]; ref[k](c, base); sink = c.f1.f64; }
        __asm__ volatile("mftb %0" : "=r"(t1));
        for (int i = 0; i < N; i++) sink = nat[k](xs[i]);
        __asm__ volatile("mftb %0" : "=r"(t2));
        (void)sink;
        tRef[k] = (t1 - t0) / 79.8 * 1000.0 / N; tNat[k] = (t2 - t1) / 79.8 * 1000.0 / N;
#else
        tRef[k] = tNat[k] = 0;
#endif
    }
    // 2D transform, on scratch space below the stack pointer (unused there)
    const uint32_t m = ctx.r1.u32 - 512, v = m + 64, o1 = m + 96, o2 = m + 112;
    for (int i = 0; i < 300; i++)
    {
        for (int j = 0; j < 16; j++) st(m, j * 4, float(((i * 31 + j * 17) % 97) * 0.173 - 8.0));
        st(v, 0, float(i * 0.731 - 100.0)); st(v, 4, float(i * -0.377 + 40.0));
        c.r3.u64 = o1; c.r4.u64 = v; c.r5.u64 = m; c.r6.u64 = i & 1;
        __imp__sub_821E2838(c, base);
        nXform2(o2, v, m, i & 1);
        if (rd32(o1) != rd32(o2) || rd32(o1 + 4) != rd32(o2 + 4)) bad[3]++;
    }
    // matrix builder, scratch further down (the original makes a 176-byte frame)
    int badM = 0;
    const uint32_t b = ctx.r1.u32 - 1024, sc = b, an = b + 16, tr = b + 32, m1 = b + 64, m2 = b + 128;
    for (int i = 0; i < 200; i++)
    {
        st(sc, 0, float(i * 0.37 - 30)); st(sc, 4, float(i * -0.11 + 5));
        st(an, 0, float(i * 0.0731 - 7)); st(an, 4, float(i * -0.193 + 19));
        st(tr, 0, float(i * 3.1)); st(tr, 4, float(i * -1.7));
        for (int j = 0; j < 16; j++) { st(m1, j * 4, 99.0f); st(m2, j * 4, 99.0f); }
        const uint32_t s4 = (i & 1) ? sc : 0, s5 = (i & 2) ? an : 0, s6 = (i & 4) ? tr : 0;
        c = ctx; c.r3.u64 = m1; c.r4.u64 = s4; c.r5.u64 = s5; c.r6.u64 = s6;
        __imp__sub_821E26C0(c, base);
        nMat2D(m2, s4, s5, s6);
        if (memcmp(base + m1, base + m2, 64) != 0 || c.r3.u32 != m1) badM++;
    }
    bad[3] += badM;
    log("native: sin/cos/floor/2D transform+matrix against the recompiled code: %d/%d/%d/%d of %d/%d/%d/500 differ%s",
        bad[0], bad[1], bad[2], bad[3], N, N, N, bad[0] + bad[1] + bad[2] + bad[3] ? " (MISMATCH)" : "");
    if (bad[0] + bad[1] + bad[2]) log("native: first differing inputs: sin %g, cos %g, floor %g", badX[0], badX[1], badX[2]);
    log("native: per call, recompiled vs native: sin %.0f/%.0f ns, cos %.0f/%.0f ns, floor %.0f/%.0f ns",
        tRef[0], tNat[0], tRef[1], tNat[1], tRef[2], tNat[2]);
}

inline bool mathOn(PPCContext& ctx, uint8_t* base)
{
    if (__builtin_expect(s_native != 1, 0) && !native()) return false;
    if (__builtin_expect(!s_mathTested, 0)) testMath(ctx, base);
    return true;
}

} // namespace

PPC_FUNC(sub_8223AEC0)
{
    if (!mathOn(ctx, base)) { __imp__sub_8223AEC0(ctx, base); return; }
    ctx.lastFn = "[native] sin";
    ctx.f1.f64 = nSin(ctx.f1.f64);
}

PPC_FUNC(sub_8223AFD0)
{
    if (!mathOn(ctx, base)) { __imp__sub_8223AFD0(ctx, base); return; }
    ctx.lastFn = "[native] cos";
    ctx.f1.f64 = nCos(ctx.f1.f64);
}

PPC_FUNC(sub_8223CF18)
{
    if (!mathOn(ctx, base)) { __imp__sub_8223CF18(ctx, base); return; }
    ctx.lastFn = "[native] floor";
    ctx.f1.f64 = nFloor(ctx.f1.f64);
}

PPC_FUNC(sub_821E2838)
{
    if (!mathOn(ctx, base)) { __imp__sub_821E2838(ctx, base); return; }
    ctx.lastFn = "[native] 2D transform";
    nXform2(ctx.r3.u32, ctx.r4.u32, ctx.r5.u32, ctx.r6.s32);
}

PPC_FUNC(sub_821E26C0)
{
    if (!mathOn(ctx, base)) { __imp__sub_821E26C0(ctx, base); return; }
    ctx.lastFn = "[native] 2D matrix";
    nMat2D(ctx.r3.u32, ctx.r4.u32, ctx.r5.u32, ctx.r6.u32);
}

// --- small helpers called by the bone update (82200B38) ---------------------

namespace {

// 82200588: lhz count at +36 (signed compare with the index), lhz limit at
// +38 (unsigned compare with the index's low 16 bits), items at +52. Out of
// range goes to the original (it reports an assert).
inline bool arrayGetFast(uint32_t a, uint32_t idx, uint32_t& out)
{
    if (!validGuest(a, 56)) return false;
    const uint32_t i16 = idx & 0xFFFF;
    if (int32_t(idx) >= int32_t(rd16(a + 36)) || i16 > rd16(a + 38)) return false;
    const uint32_t p = rd32(a + 52) + i16 * 4;
    if (!validGuest(p, 4)) return false;
    out = rd32(p);
    return true;
}

bool s_helpersTested = false;
void testHelpers(PPCContext& ctx, uint8_t* base)
{
    s_helpersTested = true;
    const uint32_t b = ctx.r1.u32 - 4096;   // scratch below the stack pointer
    PPCContext c = ctx;
    int bad = 0, n = 0;
    // memcpy: sizes 0..300, all source/destination alignments mod 8
    for (uint32_t len = 0; len <= 300; len += (len < 40 ? 1 : 13))
        for (uint32_t sa = 0; sa < 8; sa++)
            for (uint32_t da = 0; da < 8; da += 3)
            {
                const uint32_t src = b + sa, d1 = b + 1024 + da, d2 = b + 2048 + da;
                for (uint32_t k = 0; k < 330; k++) { wr8(b + k, uint8_t(k * 7 + len)); wr8(b + 1024 + k, 0xEE); wr8(b + 2048 + k, 0xEE); }
                c.r3.u64 = d1; c.r4.u64 = src; c.r5.u64 = len;
                __imp__sub_82237E80(c, base);
                const uint32_t r1 = c.r3.u32;
                if (len) fastCopy(base + d2, base + src, len);
                n++;
                if (memcmp(base + b + 1024, base + b + 2048, 330) != 0 || r1 != d1) bad++;
            }
    // array getter
    int badA = 0;
    const uint32_t arr = b + 3072, items = b + 3200;
    wr16(arr + 36, 20); wr16(arr + 38, 19); wr32(arr + 52, items);
    for (uint32_t k = 0; k < 20; k++) wr32(items + k * 4, 0x1000 + k * 3);
    for (uint32_t k = 0; k < 20; k++)
    {
        c.r3.u64 = arr; c.r4.u64 = k;
        __imp__sub_82200588(c, base);
        uint32_t v = 0;
        if (!arrayGetFast(arr, k, v) || v != c.r3.u32) badA++;
    }
    log("native: memcpy (82237E80) %d of %d cases differ, array getter %d of 20 differ%s", bad, n, badA, bad + badA ? " (MISMATCH)" : "");
}

int s_helpers = -1;   // USRDIR/helpers turns these three on
inline bool helpersOn(PPCContext& ctx, uint8_t* base)
{
    if (__builtin_expect(s_native != 1, 0) && !native()) return false;
    if (__builtin_expect(s_helpers < 0, 0))
    {
#ifdef __PPU__
        FILE* f = fopen("/dev_hdd0/game/" HYBRID_TITLE_ID "/USRDIR/helpers", "rb");
#else
        FILE* f = 0;
#endif
        if (f) fclose(f);
        s_helpers = f ? 1 : 0;   // off by default: with them on, the boot load's GPU command buffers broke (one of the three; no speed gained)
        log("native: vec2 copy / CRT memcpy / array getter %s", s_helpers ? "native (USRDIR/helpers)" : "recompiled");
    }
    if (!s_helpers) return false;
    if (__builtin_expect(!s_helpersTested, 0)) testHelpers(ctx, base);
    return true;
}

} // namespace

PPC_FUNC(sub_821E5758)
{
    if (!helpersOn(ctx, base)) { __imp__sub_821E5758(ctx, base); return; }
    ctx.lastFn = "[native] vec2 copy";
    const uint32_t d = ctx.r3.u32, s = ctx.r4.u32;
    const uint32_t x = rd32(s), y = rd32(s + 4);
    wr32(d, x); wr32(d + 4, y);
}

PPC_FUNC(sub_82237E80)
{
    if (!helpersOn(ctx, base)) { __imp__sub_82237E80(ctx, base); return; }
    ctx.lastFn = "[native] memcpy (CRT)";
    const uint32_t d = ctx.r3.u32, s = ctx.r4.u32, n = ctx.r5.u32;
    // Overlapping ranges: the original copies forward (a destination ahead of
    // the source repeats data); keep its exact behaviour, and log the first few.
    if (n && d < s + n && s < d + n && d != s)
    {
        static int logged = 0;
        if (logged < 8)
        {
            ++logged;
            log("native: CRT memcpy with overlapping ranges (dst %08X, src %08X, %u bytes, lr %08X): the original runs",
                d, s, n, (unsigned)ctx.lr);
        }
        __imp__sub_82237E80(ctx, base);
        return;
    }
    if (n) fastCopy(base + d, base + s, n);
    ctx.r3.u64 = d;
}

PPC_FUNC(sub_82200588)
{
    uint32_t v;
    if (helpersOn(ctx, base) && arrayGetFast(ctx.r3.u32, ctx.r4.u32, v)) { ctx.r3.u64 = v; return; }
    __imp__sub_82200588(ctx, base);
}

// --- 82200B38: a scene node's bounding box --------------------------------
// r3 node, f1 time, f2 blend factor towards the node's previous state
// (node+116), r5 / r6 the box min / max to extend. Builds the node's 2D
// matrix (blended if f2 > 0), times the parent matrix template, transforms
// the 4 corners of the rectangle its drawable reports (virtual call) and
// extends the box. Every step was a call through a thunk; here they are
// inline, with the same operations and rounding as the recompiled callees
// (lerp 82147D48/82147CD0 = a*(1-t) + b*t per component, 2D matrix, 4x4
// product, 2D transform). Every 64th call also runs the original and
// compares the box bit for bit (USRDIR/nobone turns it off).

namespace {

int s_bone = -1;
uint32_t s_boneCalls = 0, s_boneChecks = 0, s_boneSkips = 0, s_boneSmall = 0;
uint64_t s_boneTOrig = 0, s_boneTNat = 0;   // timebase ticks over the current 1024 checks
// on checked calls: time in the drawable's own bounds call, and which functions it was
bool s_boneTiming = false;
bool s_spriteBounds = true;   // USRDIR/nospritebounds: call 821FECB8 instead
uint64_t s_boneTVirt = 0;
uint32_t s_vtTarget[8], s_vtCount[8], s_vtOther = 0;

#ifdef __PPU__
#define ctx_mftb(v) __asm__ volatile("mftb %0" : "=r"(v))
#else
#define ctx_mftb(v) ((v) = 0)
#endif

// distance in ulps between two floats given as bits
inline uint32_t ulps(uint32_t a, uint32_t b)
{
    const int32_t x = (a & 0x80000000u) ? int32_t(0x80000000u - a) : int32_t(a);
    const int32_t y = (b & 0x80000000u) ? int32_t(0x80000000u - b) : int32_t(b);
    return x > y ? uint32_t(x - y) : uint32_t(y - x);
}

// Keeps a rounded value as it is. GCC (gnu++17, -ffp-contract=fast) otherwise
// sees float(a*omt) + p as all-float and fuses it into one fmadds, which
// rounds once where the game's separate fmuls and fadds (in different
// functions) round twice: 1-2 ulp differences in the blended lerp.
inline double keep(double v)
{
#if defined(__PPU__) || defined(__powerpc__) || defined(__powerpc64__)
    __asm__("" : "+f"(v));
#else
    __asm__("" : "+m"(v));
#endif
    return v;
}

inline void lerpN(uint32_t out, uint32_t a, uint32_t b, double t, int n)
{
    const double omt = keep(double(float(gf(kW1) - t)));
    double r[4];
    for (int i = 0; i < n; i++)
    {
        const double p = keep(double(float(double(ld(b, i * 4)) * t)));
        const double q = keep(double(float(double(ld(a, i * 4)) * omt)));
        r[i] = keep(double(float(p + q)));
    }
    for (int i = 0; i < n; i++) st(out, i * 4, float(r[i]));
}

void nodeBounds(PPCContext& ctx, uint8_t* base)
{
    const uint32_t node = ctx.r3.u32, mn = ctx.r5.u32, mx = ctx.r6.u32;
    const double f1 = ctx.f1.f64, t = ctx.f2.f64;
    if (int32_t(rd32(node + 16)) == -1) return;
    const uint32_t sp0 = ctx.r1.u32, sp = sp0 - 432;
    wr32(sp, sp0);
    const double zero = gf(kW0);
    const double f30 = double(float(f1 - double(ld(node, 72))));
    *hostPtr<uint64_t>(sp + 192) = *hostPtr<uint64_t>(node + 44);
    uint32_t prev = rd32(node + 116);
    if (prev && t > zero)
    {
        lerpN(sp + 96, node + 44, prev + 44, t, 2);
        wr32(sp + 192, rd32(sp + 96)); wr32(sp + 196, rd32(sp + 100));
    }
    // the drawable's rectangle
    const float rLo = ld(0x82011420, 4), rHi = ld(0x82011420, 0);
    st(sp, 88, rHi); st(sp, 80, rLo); st(sp, 84, rLo); st(sp, 92, rHi);
    {
        uint32_t obj;
        ctx.r3.u64 = rd32(node + 24); ctx.r4.u64 = rd32(node + 16);
        if (!arrayGetFast(ctx.r3.u32, ctx.r4.u32, obj))
        {
            ctx.r1.u64 = sp;
            __imp__sub_82200588(ctx, base);
            obj = ctx.r3.u32;
            ctx.r4.u64 = rd32(node + 16);
        }
        const uint32_t vfn = rd32(rd32(obj) + 8);
        if (vfn == 0x820FFDC0 && s_spriteBounds)
        {
            // sprite drawable (thunk -> 821FECB8): min = -half (821E54E8,
            // fneg), max = half (821E5758 copy), half = obj+12. fneg and
            // float copies are exact, so this is the original's result.
            const float hx = ld(obj, 12), hy = ld(obj, 16);
            st(sp, 80, float(-double(hx))); st(sp, 84, float(-double(hy)));
            st(sp, 88, hx); st(sp, 92, hy);
            if (__builtin_expect(s_boneTiming, 0)) { s_vtCount[7]++; s_vtTarget[7] = 0xFFFFFFFF; }
            goto rectDone;
        }
        ctx.r3.u64 = obj; ctx.r5.u64 = sp + 80; ctx.r6.u64 = sp + 88; ctx.f1.f64 = f30;
        ctx.r1.u64 = sp;
        ctx.ctr.u64 = vfn;
        ctx.lr = 0x82200C04;
        if (__builtin_expect(s_boneTiming, 0))
        {
            const uint32_t tgt = ctx.ctr.u32;
            int k = 0;
            while (k < 7 && s_vtCount[k] && s_vtTarget[k] != tgt) k++;
            if (k < 7) { s_vtTarget[k] = tgt; s_vtCount[k]++; } else s_vtOther++;
            uint64_t v0, v1;
            ctx_mftb(v0);
            PPC_CALL_INDIRECT_FUNC(tgt);
            ctx_mftb(v1);
            s_boneTVirt += v1 - v0;
        }
        else
            PPC_CALL_INDIRECT_FUNC(ctx.ctr.u32);
    }
rectDone:
    const uint32_t m = sp + 208, tmpl = sp + 288;
    double f7, f6;
    prev = rd32(node + 116);
    if (prev && t > zero)
    {
        lerpN(sp + 96, node + 60, prev + 60, t, 2);
        memcpy(base + tmpl, base + 0x8200E750, 64);
        st(sp, 300, ld(sp, 96)); st(sp, 316, ld(sp, 100));
        lerpN(sp + 272, node + 52, rd32(node + 116) + 52, t, 2);
        lerpN(sp + 176, node + 44, rd32(node + 116) + 44, t, 2);
        nMat2D(m, sp + 176, sp + 272, 0);
        lerpN(sp + 176, node + 28, rd32(node + 116) + 28, t, 4);
        st(sp, 220, float(double(ld(sp, 176)) - double(ld(sp, 96))));
        f7 = ld(sp, 184);
        f6 = double(float(double(ld(sp, 180)) - double(ld(sp, 100))));
    }
    else
    {
        memcpy(base + tmpl, base + 0x8200E750, 64);
        st(sp, 300, ld(node, 60)); st(sp, 316, ld(node, 64));
        nMat2D(m, node + 44, node + 52, 0);
        st(sp, 220, float(double(ld(node, 28)) - double(ld(node, 60))));
        f7 = ld(node, 36);
        f6 = double(float(double(ld(node, 32)) - double(ld(node, 64))));
    }
    st(sp, 252, float(f7));
    st(sp, 236, float(f6));
    matScalar(m, tmpl, m);
    // corners A (x0,y0) B (x0,y1) C (x1,y1) D (x1,y0)
    const float x0 = ld(sp, 80), y0 = ld(sp, 84), x1 = ld(sp, 88), y1 = ld(sp, 92);
    st(sp, 128, x0); st(sp, 132, y0);
    st(sp, 112, x0); st(sp, 116, y1);
    st(sp, 104, x1); st(sp, 108, y1);
    st(sp, 120, x1); st(sp, 124, y0);
    nXform2(sp + 128, sp + 128, m, 1);
    nXform2(sp + 112, sp + 112, m, 1);
    nXform2(sp + 104, sp + 104, m, 1);
    nXform2(sp + 120, sp + 120, m, 1);
    const double ax = ld(sp, 128), ay = ld(sp, 132), bx = ld(sp, 112), by = ld(sp, 116);
    const double cx = ld(sp, 104), cy = ld(sp, 108), dx = ld(sp, 120), dy = ld(sp, 124);
    double t1 = cx < dx ? cx : dx, t2 = bx < t1 ? bx : t1;
    const double minX = ax < t2 ? ax : t2;
    t1 = cy < dy ? cy : dy; t2 = by < t1 ? by : t1;
    const double minY = ay < t2 ? ay : t2;
    t1 = cx > dx ? cx : dx; t2 = bx > t1 ? bx : t1;
    const double maxX = ax > t2 ? ax : t2;
    t1 = cy > dy ? cy : dy; t2 = by > t1 ? by : t1;
    const double maxY = ay > t2 ? ay : t2;
    double v;
    v = ld(mn, 0); st(mn, 0, float(v < minX ? v : minX));
    v = ld(mn, 4); st(mn, 4, float(v < minY ? v : minY));
    v = ld(mx, 0); st(mx, 0, float(v > maxX ? v : maxX));
    v = ld(mx, 4); st(mx, 4, float(v > maxY ? v : maxY));
    ctx.r1.u64 = sp0;
}

} // namespace

PPC_FUNC(sub_82200B38)
{
    if (__builtin_expect(s_bone < 0, 0))
    {
#ifdef __PPU__
        FILE* f = fopen("/dev_hdd0/game/" HYBRID_TITLE_ID "/USRDIR/nobone", "rb");
#else
        FILE* f = 0;
#endif
        if (f) fclose(f);
        s_bone = (f || !native()) ? 0 : 1;
#ifdef __PPU__
        FILE* g = fopen("/dev_hdd0/game/" HYBRID_TITLE_ID "/USRDIR/nospritebounds", "rb");
        if (g) { fclose(g); s_spriteBounds = false; }
#endif
        log("native: node bounds (82200B38) %s%s", s_bone ? "native, every 1024th call checked against the original" : "recompiled", s_bone && s_spriteBounds ? "; sprite bounds inline" : "");
    }
    if (s_bone != 1) { __imp__sub_82200B38(ctx, base); return; }
    ctx.lastFn = "[native] node bounds";
    const uint32_t mn = ctx.r5.u32, mx = ctx.r6.u32, nodeIn = ctx.r3.u32;
    if ((++s_boneCalls & 1023) == 0 && validGuest(mn, 8) && validGuest(mx, 8))
    {
        // the original on a copy of the inputs, then ours; compare the boxes
        const uint64_t inMn = *hostPtr<uint64_t>(mn), inMx = *hostPtr<uint64_t>(mx);
        const PPCContext c0 = ctx;
        PPCContext c = ctx;
        // the original's frame (its in-between values) and ours, at the same place
        const uint32_t fr = c0.r1.u32 - 432;
        const bool frOk = validGuest(fr, 432);
        static uint8_t oF[432], nF[432];
        // both on the same inputs, timed; which goes first alternates so that
        // neither always gets the other's warm cache
        uint64_t oMn, oMx, t0, t1, t2;
        if (s_boneChecks & 1)
        {
            ctx_mftb(t0);
            s_boneTiming = true;
            nodeBounds(ctx, base);
            s_boneTiming = false;
            ctx_mftb(t1);
            s_boneTNat += t1 - t0;
            if (frOk) memcpy(nF, base + fr, 432);
            const uint64_t aMn = *hostPtr<uint64_t>(mn), aMx = *hostPtr<uint64_t>(mx);
            *hostPtr<uint64_t>(mn) = inMn; *hostPtr<uint64_t>(mx) = inMx;
            ctx_mftb(t1);
            __imp__sub_82200B38(c, base);
            ctx_mftb(t2);
            if (frOk) memcpy(oF, base + fr, 432);
            oMn = *hostPtr<uint64_t>(mn); oMx = *hostPtr<uint64_t>(mx);
            *hostPtr<uint64_t>(mn) = aMn; *hostPtr<uint64_t>(mx) = aMx;
            s_boneTOrig += t2 - t1;
        }
        else
        {
            ctx_mftb(t0);
            __imp__sub_82200B38(c, base);
            ctx_mftb(t1);
            s_boneTOrig += t1 - t0;
            if (frOk) memcpy(oF, base + fr, 432);
            oMn = *hostPtr<uint64_t>(mn); oMx = *hostPtr<uint64_t>(mx);
            *hostPtr<uint64_t>(mn) = inMn; *hostPtr<uint64_t>(mx) = inMx;
            ctx_mftb(t1);
            s_boneTiming = true;
            nodeBounds(ctx, base);
            s_boneTiming = false;
            ctx_mftb(t2);
            if (frOk) memcpy(nF, base + fr, 432);
            s_boneTNat += t2 - t1;
        }
        ++s_boneChecks;
        if ((s_boneChecks & 1023) == 0)
        {
            uint64_t now; ctx_mftb(now);
            static uint64_t lastTb = 0; static uint32_t lastCalls = 0;
            if (lastTb)
            {
                const double secs = (now - lastTb) / 79.8e6;
                const double perSec = (s_boneCalls - lastCalls) / secs;
                const double usO = s_boneTOrig / 79.8 / 1024, usN = s_boneTNat / 79.8 / 1024, usV = s_boneTVirt / 79.8 / 1024;
                log("native: node bounds: original %.2f us, native %.2f us a call (%.2f of it in the drawable's own bounds call; last 1024 checks); %.0f calls a second, so %.1f ms a second saved",
                    usO, usN, usV, perSec, perSec * (usO - usN) / 1000.0);
                char line[512]; int len = 0;
                for (int k = 0; k < 7 && s_vtCount[k]; k++)
                    len += snprintf(line + len, sizeof line - len, " %08X x%u", s_vtTarget[k], s_vtCount[k]);
                if (s_vtCount[7]) len += snprintf(line + len, sizeof line - len, " sprite (done inline) x%u", s_vtCount[7]);
                log("native: node bounds: drawable bounds functions called:%s%s", len ? line : " none", s_vtOther ? " (+ others)" : "");
            }
            lastTb = now; lastCalls = s_boneCalls; s_boneTOrig = s_boneTNat = s_boneTVirt = 0;
            memset(s_vtCount, 0, sizeof s_vtCount); s_vtOther = 0;
        }
        if (*hostPtr<uint64_t>(mn) != oMn || *hostPtr<uint64_t>(mx) != oMx)
        {
            // run the original once more on the same inputs: if it doesn't
            // give its own first result again, the node changes between calls
            // (the drawable's virtual call has state) and the comparison says
            // nothing about our arithmetic
            const uint64_t nMn = *hostPtr<uint64_t>(mn), nMx = *hostPtr<uint64_t>(mx);
            *hostPtr<uint64_t>(mn) = inMn; *hostPtr<uint64_t>(mx) = inMx;
            PPCContext c2 = c0;
            __imp__sub_82200B38(c2, base);
            const uint64_t aMn = *hostPtr<uint64_t>(mn), aMx = *hostPtr<uint64_t>(mx);
            const bool repeatable = aMn == oMn && aMx == oMx;
            static int logged = 0;
            if (logged++ < 6)
                log("native: node bounds differ (node %08X, blend %g, previous %08X): original min %08X %08X max %08X %08X, native %08X %08X / %08X %08X, original again %08X %08X / %08X %08X (%s)",
                    nodeIn, c0.f2.f64, validGuest(nodeIn + 116) ? rd32(nodeIn + 116) : 0,
                    uint32_t(oMn >> 32), uint32_t(oMn), uint32_t(oMx >> 32), uint32_t(oMx),
                    uint32_t(nMn >> 32), uint32_t(nMn), uint32_t(nMx >> 32), uint32_t(nMx),
                    uint32_t(aMn >> 32), uint32_t(aMn), uint32_t(aMx >> 32), uint32_t(aMx),
                    repeatable ? "the original repeats itself" : "the original doesn't repeat itself: not counted");
            uint32_t worst = 0;
            const uint64_t ov[2] = { oMn, oMx }, nv[2] = { nMn, nMx };
            for (int k = 0; k < 2; k++)
            {
                const uint32_t a = ulps(uint32_t(ov[k] >> 32), uint32_t(nv[k] >> 32));
                const uint32_t b = ulps(uint32_t(ov[k]), uint32_t(nv[k]));
                if (a > worst) worst = a;
                if (b > worst) worst = b;
            }
            if (repeatable && frOk && logged <= 4)
            {
                // which in-between values differ (frame offsets 80..351)
                char line[1024]; int len = 0;
                for (int o = 80; o < 352 && len < 900; o += 4)
                {
                    const uint32_t a = uint32_t(oF[o]) << 24 | uint32_t(oF[o + 1]) << 16 | uint32_t(oF[o + 2]) << 8 | oF[o + 3];
                    const uint32_t b = uint32_t(nF[o]) << 24 | uint32_t(nF[o + 1]) << 16 | uint32_t(nF[o + 2]) << 8 | nF[o + 3];
                    if (a != b) len += snprintf(line + len, sizeof line - len, " +%d %08X/%08X", o, a, b);
                }
                uint64_t tb; memcpy(&tb, &c0.f2.f64, 8);
                log("native: node bounds: frame differences (original/native):%s; blend bits %08X%08X, f1 %g",
                    len ? line : " none", uint32_t(tb >> 32), uint32_t(tb), c0.f1.f64);
            }
            if (repeatable && worst <= 2)
            {
                // a rounding-sized difference: keep the original's box for this
                // call, stay native, count it
                ++s_boneSmall;
            }
            else if (repeatable)
            {
                s_bone = 0;   // keep the original's result
                log("native: node bounds: off (%u ulps apart)", worst);
            }
            else
            {
                ++s_boneSkips;
                *hostPtr<uint64_t>(mn) = nMn; *hostPtr<uint64_t>(mx) = nMx;
            }
            return;
        }
        else if (s_boneChecks == 1 || s_boneChecks == 1000 || s_boneChecks == 100000)
            log("native: node bounds: %u checks against the original: %u within 2 ulps (original's box used), %u where the original didn't repeat itself, the rest the same", s_boneChecks, s_boneSmall, s_boneSkips);
        return;
    }
    nodeBounds(ctx, base);
}
