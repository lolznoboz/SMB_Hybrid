// PS3 (Cell PPU, big-endian) version of XenonRecomp's ppc_context.h.
//
// Pass this file to XenonRecomp as its second argument; it is copied into
// recomp/out and every generated file includes it.
//
// Based on XenonUtils/ppc_context.h from XenonRecomp
// (https://github.com/hedge-dev/XenonRecomp), MIT License,
// Copyright (c) 2025 hedge-dev and contributors. Changes for the PS3:
//   - the guest (Xbox 360) and host (PS3) are both big-endian, so loads and
//     stores don't byte-swap, and PPCRegister's narrow views sit at the low
//     end of the 64-bit register (offset 4 / 6 / 7) as on the real CPU
//   - guest memory is one arena, not a 4 GB reservation: `base` is
//     arena - PPC_GUEST_ARENA_START, and guest addresses wrap into it
//   - FPSCR rounding uses the PPU's own FPSCR (mffs / mtfsf); the VMX
//     "flush mode" switches are no-ops (the PPU's VMX always flushes
//     denormals, its FPU never does, exactly like the Xenon)
//   - __rdtsc reads the time base
//   - GCC stand-ins for the Clang-only builtins the generated code uses
//
// Vector registers: see docs/VECTORS.md (needs big_endian_host = true and
// patches/xenonrecomp-smb-3.patch).

#ifndef PPC_CONTEXT_H_INCLUDED
#define PPC_CONTEXT_H_INCLUDED

#ifndef PPC_CONFIG_H_INCLUDED
#error "ppc_config.h must be included before ppc_context.h"
#endif

#include <climits>
#include <cmath>
#include <csetjmp>
#include <setjmp.h>   // setjmp / longjmp at the call sites (setjmp_addresses in smb.toml)
#include <cstdint>
#include <cstdlib>
#include <cstring>

// No SIMDe: with big_endian_host the vector code doesn't use it, and the
// PS3's C library lacks the <fenv.h> functions SIMDe needs. The only SSE
// calls left in the generated code are the float -> int conversions below.

#if defined(__powerpc__) || defined(__powerpc64__) || defined(__PPU__)
#define PPC_HOST_PPU 1
#else
#define PPC_HOST_PPU 0   // only for syntax checks on a PC; doesn't run there
#endif

// ---- Clang builtins GCC lacks -------------------------------------------
#if !defined(__clang__)
#ifndef __builtin_assume
#define __builtin_assume(x) do { if (!(x)) __builtin_unreachable(); } while (0)
#endif
static inline uint32_t __builtin_rotateleft32(uint32_t x, uint32_t n)
{ n &= 31; return n ? (x << n) | (x >> (32 - n)) : x; }
static inline uint64_t __builtin_rotateleft64(uint64_t x, uint64_t n)
{ n &= 63; return n ? (x << n) | (x >> (64 - n)) : x; }
#endif
#ifndef __builtin_debugtrap
#define __builtin_debugtrap() __builtin_trap()
#endif

// fctiwz / fctidz / fctid: the generated code clamps large positive values
// itself and calls these SSE conversions for the rest. x86 returns the
// "integer indefinite" value (most negative) for NaN and out-of-range
// input, which matches what the PowerPC gives for NaN and large negatives.
static inline double simde_mm_load_sd(const double* p) { return *p; }
static inline int32_t simde_mm_cvttsd_si32(double x)
{ return (x != x || x < -2147483648.0) ? INT32_MIN : int32_t(x); }
static inline int64_t simde_mm_cvttsd_si64(double x)
{ return (x != x || x < -9223372036854775808.0) ? INT64_MIN : int64_t(x); }
static inline int64_t simde_mm_cvtsd_si64(double x)   // current rounding mode
{ return (x != x || x < -9223372036854775808.0) ? INT64_MIN : int64_t(nearbyint(x)); }

#define PPC_JOIN(x, y) x##y
#define PPC_XSTRINGIFY(x) #x
#define PPC_STRINGIFY(x) PPC_XSTRINGIFY(x)
#define PPC_FUNC(x) void x(PPCContext& __restrict ctx, uint8_t* base)
#define PPC_FUNC_IMPL(x) extern "C" PPC_FUNC(x)
#define PPC_EXTERN_FUNC(x) extern PPC_FUNC(x)
#define PPC_WEAK_FUNC(x) __attribute__((weak,noinline)) PPC_FUNC(x)

// Debugging aid: every recompiled function records its own name in the
// context on entry, so the runtime can report where each guest thread is
// (the heartbeat log). One store per call.
// Every recompiled function records its name on entry (the heartbeat and
// crash reports show it). With rt_traceFunctions set, each entry is also
// written to the log: slow, a switch for chasing a crash nothing else
// catches.
struct PPCContext;
extern "C" volatile int rt_traceFunctions;
extern "C" void rt_traceFunction(const char* name, PPCContext& ctx);
#define PPC_FUNC_PROLOGUE() do { ctx.lastFn = __func__; if (__builtin_expect(rt_traceFunctions, 0)) rt_traceFunction(__func__, ctx); } while (0)

// ---- guest memory --------------------------------------------------------
// All guest addresses the game ever sees lie in
// [PPC_GUEST_ARENA_START, PPC_GUEST_ARENA_START + arena size): the image at
// 0x82000000, the indirect-call table after it, and everything the runtime
// allocates (heaps, stacks, "physical" memory). `base` is the host arena
// minus PPC_GUEST_ARENA_START, so base + guestAddress lands in the arena
// (the sum wraps; build with -fwrapv / -fno-strict-overflow).
#define PPC_GUEST_ARENA_START 0x80000000u

// Big-endian on both sides: plain loads and stores.
#ifndef PPC_LOAD_U8
#define PPC_LOAD_U8(x)  (*(volatile uint8_t*) (base + uint32_t(x)))
#define PPC_LOAD_U16(x) (*(volatile uint16_t*)(base + uint32_t(x)))
#define PPC_LOAD_U32(x) (*(volatile uint32_t*)(base + uint32_t(x)))
#define PPC_LOAD_U64(x) (*(volatile uint64_t*)(base + uint32_t(x)))
#endif

#define PPC_MM_LOAD_U8(x)  PPC_LOAD_U8 (x)
#define PPC_MM_LOAD_U16(x) PPC_LOAD_U16(x)
#define PPC_MM_LOAD_U32(x) PPC_LOAD_U32(x)
#define PPC_MM_LOAD_U64(x) PPC_LOAD_U64(x)

#ifndef PPC_STORE_U8
#define PPC_STORE_U8(x, y)  (*(volatile uint8_t*) (base + uint32_t(x)) = (y))
#define PPC_STORE_U16(x, y) (*(volatile uint16_t*)(base + uint32_t(x)) = (y))
#define PPC_STORE_U32(x, y) (*(volatile uint32_t*)(base + uint32_t(x)) = (y))
#define PPC_STORE_U64(x, y) (*(volatile uint64_t*)(base + uint32_t(x)) = (y))
#endif

#define PPC_MM_STORE_U8(x, y)   PPC_STORE_U8 (x, y)
#define PPC_MM_STORE_U16(x, y)  PPC_STORE_U16(x, y)
#define PPC_MM_STORE_U32(x, y)  PPC_STORE_U32(x, y)
#define PPC_MM_STORE_U64(x, y)  PPC_STORE_U64(x, y)

#ifndef PPC_CALL_FUNC
#define PPC_CALL_FUNC(x) x(ctx, base)
#endif

// Indirect calls: a table of host function pointers, one 8-byte slot per
// guest instruction word of code, placed right after the image (as the
// recompiler lays it out). The runtime fills it from PPCFuncMappings.
#define PPC_LOOKUP_FUNC(x, y) *(PPCFunc**)(x + uint32_t(PPC_IMAGE_BASE + PPC_IMAGE_SIZE + (uint32_t(y) - PPC_CODE_BASE) * 2))

// An indirect call to an address outside the game's code (a bad function
// pointer: 0, 0x0BADF00D, ...) would index far past the call table; stop
// with a report instead.
extern "C" void rt_badIndirectCall(PPCContext& ctx, uint32_t target);
#ifndef PPC_CALL_INDIRECT_FUNC
#define PPC_CALL_INDIRECT_FUNC(x) do { const uint32_t ppcTarget_ = (x); \
    if (__builtin_expect(ppcTarget_ - uint32_t(PPC_CODE_BASE) >= uint32_t(PPC_CODE_SIZE), 0)) rt_badIndirectCall(ctx, ppcTarget_); \
    else (PPC_LOOKUP_FUNC(base, ppcTarget_))(ctx, base); } while (0)
#endif

typedef void PPCFunc(struct PPCContext& __restrict__ ctx, uint8_t* base);

struct PPCFuncMapping
{
    size_t guest;
    PPCFunc* host;
};

extern PPCFuncMapping PPCFuncMappings[];

// ---- registers -----------------------------------------------------------
// A 64-bit register. On a big-endian host the 32/16/8-bit views must sit at
// the *end* of the 8 bytes so that writing .u64 and reading .u32 gives the
// low word, as the generated code expects. f32 shares the u32 slot (the
// code moves float bits through .u32 -> .f32).
union PPCRegister
{
    int64_t s64;
    uint64_t u64;
    double f64;
    struct { uint32_t _hi32; union { int32_t s32; uint32_t u32; float f32; }; };
    struct { uint16_t _hi16[3]; union { int16_t s16; uint16_t u16; }; };
    struct { uint8_t _hi8[7]; union { int8_t s8; uint8_t u8; }; };
};
static_assert(sizeof(PPCRegister) == 8, "PPCRegister layout");

struct PPCXERRegister
{
    uint8_t so;
    uint8_t ov;
    uint8_t ca;
};

struct PPCCRRegister
{
    uint8_t lt;
    uint8_t gt;
    uint8_t eq;
    union
    {
        uint8_t so;
        uint8_t un;
    };

    template<typename T>
    inline void compare(T left, T right, const PPCXERRegister& xer) noexcept
    {
        lt = left < right;
        gt = left > right;
        eq = left == right;
        so = xer.so;
    }

    inline void compare(double left, double right) noexcept
    {
        un = __builtin_isnan(left) || __builtin_isnan(right);
        lt = !un && (left < right);
        gt = !un && (left > right);
        eq = !un && (left == right);
    }
};

union alignas(0x10) PPCVRegister
{
    int8_t s8[16];
    uint8_t u8[16];
    int16_t s16[8];
    uint16_t u16[8];
    int32_t s32[4];
    uint32_t u32[4];
    int64_t s64[2];
    uint64_t u64[2];
    float f32[4];
    double f64[2];
};

#define PPC_ROUND_NEAREST 0x00
#define PPC_ROUND_TOWARD_ZERO 0x01
#define PPC_ROUND_UP 0x02
#define PPC_ROUND_DOWN 0x03
#define PPC_ROUND_MASK 0x03

// The PPU's FPSCR uses the same rounding encoding (RN, bits 30-31) as the
// Xenon's, so the guest value goes straight in.
struct PPCFPSCRRegister
{
    uint32_t csr;

    static inline uint32_t getcsr() noexcept
    {
#if PPC_HOST_PPU
        union { double d; uint64_t u; } v;
        __asm__ __volatile__("mffs %0" : "=f"(v.d));
        return uint32_t(v.u);
#else
        return 0;
#endif
    }

    static inline void setcsr(uint32_t value) noexcept
    {
#if PPC_HOST_PPU
        union { double d; uint64_t u; } v;
        v.u = value;
        __asm__ __volatile__("mtfsf 0xff, %0" : : "f"(v.d));
#else
        (void)value;
#endif
    }

    inline uint32_t loadFromHost() noexcept
    {
        csr = getcsr();
        return csr & PPC_ROUND_MASK;
    }

    inline void storeFromGuest(uint32_t value) noexcept
    {
        csr = (getcsr() & ~uint32_t(PPC_ROUND_MASK)) | (value & PPC_ROUND_MASK);
        setcsr(csr);
    }

    // Denormal flushing: the x86 build toggles MXCSR between FPU-like and
    // VMX-like behaviour. On the PPU the FPU and VMX units already behave
    // like the Xenon's, so there is nothing to switch.
    inline void enableFlushModeUnconditional() noexcept {}
    inline void disableFlushModeUnconditional() noexcept {}
    inline void enableFlushMode() noexcept {}
    inline void disableFlushMode() noexcept {}
};

struct alignas(0x40) PPCContext
{
    PPCRegister r3;
#ifndef PPC_CONFIG_NON_ARGUMENT_AS_LOCAL
    PPCRegister r0;
#endif
    PPCRegister r1;
#ifndef PPC_CONFIG_NON_ARGUMENT_AS_LOCAL
    PPCRegister r2;
#endif
    PPCRegister r4;
    PPCRegister r5;
    PPCRegister r6;
    PPCRegister r7;
    PPCRegister r8;
    PPCRegister r9;
    PPCRegister r10;
#ifndef PPC_CONFIG_NON_ARGUMENT_AS_LOCAL
    PPCRegister r11;
    PPCRegister r12;
#endif
    PPCRegister r13;
#ifndef PPC_CONFIG_NON_VOLATILE_AS_LOCAL
    PPCRegister r14, r15, r16, r17, r18, r19, r20, r21, r22,
                r23, r24, r25, r26, r27, r28, r29, r30, r31;
#endif

#ifndef PPC_CONFIG_SKIP_LR
    uint64_t lr;
#endif
#ifndef PPC_CONFIG_CTR_AS_LOCAL
    PPCRegister ctr;
#endif
#ifndef PPC_CONFIG_XER_AS_LOCAL
    PPCXERRegister xer;
#endif
#ifndef PPC_CONFIG_RESERVED_AS_LOCAL
    PPCRegister reserved;
#endif
#ifndef PPC_CONFIG_SKIP_MSR
    uint32_t msr = 0x200A000;
#endif
#ifndef PPC_CONFIG_CR_AS_LOCAL
    PPCCRRegister cr0, cr1, cr2, cr3, cr4, cr5, cr6, cr7;
#endif
    PPCFPSCRRegister fpscr;

#ifndef PPC_CONFIG_NON_ARGUMENT_AS_LOCAL
    PPCRegister f0;
#endif
    PPCRegister f1, f2, f3, f4, f5, f6, f7, f8, f9, f10, f11, f12, f13;
#ifndef PPC_CONFIG_NON_VOLATILE_AS_LOCAL
    PPCRegister f14, f15, f16, f17, f18, f19, f20, f21, f22,
                f23, f24, f25, f26, f27, f28, f29, f30, f31;
#endif

    PPCVRegister v0, v1, v2, v3, v4, v5, v6, v7, v8, v9,
                 v10, v11, v12, v13, v14, v15, v16, v17, v18, v19,
                 v20, v21, v22, v23, v24, v25, v26, v27, v28, v29,
                 v30, v31, v32, v33, v34, v35, v36, v37, v38, v39,
                 v40, v41, v42, v43, v44, v45, v46, v47, v48, v49,
                 v50, v51, v52, v53, v54, v55, v56, v57, v58, v59,
                 v60, v61, v62, v63, v64, v65, v66, v67, v68, v69,
                 v70, v71, v72, v73, v74, v75, v76, v77, v78, v79,
                 v80, v81, v82, v83, v84, v85, v86, v87, v88, v89,
                 v90, v91, v92, v93, v94, v95, v96, v97, v98, v99,
                 v100, v101, v102, v103, v104, v105, v106, v107, v108, v109,
                 v110, v111, v112, v113, v114, v115, v116, v117, v118, v119,
                 v120, v121, v122, v123, v124, v125, v126, v127;

    const char* lastFn = 0;    // set by PPC_FUNC_PROLOGUE
};

// ---- vector helpers (big_endian_host code path) --------------------------
#include "ppc_vector_be.h"

#if PPC_HOST_PPU
static inline uint64_t __rdtsc()
{
    uint64_t tb;
    __asm__ __volatile__("mftb %0" : "=r"(tb));
    return tb;
}
#endif

#endif
