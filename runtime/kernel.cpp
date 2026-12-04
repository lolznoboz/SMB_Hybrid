// The first real xboxkrnl / xam imports: the ones a game's startup can't
// get past without (memory, TLS, critical sections, timing). Everything
// else is a logging stub from imports_auto.cpp until it's needed.
//
// Calling convention: arguments in r3..r10, result in r3. Pointers are
// guest addresses.
#include "rt.h"
#include "threads.h"
#include "loader.h"
#include <string.h>
#include <stdlib.h>
#ifdef __PPU__
#include <unistd.h>
#endif

using namespace rt;

static const uint32_t STATUS_SUCCESS = 0;
static const uint32_t STATUS_NO_MEMORY = 0xC0000017;

// ---- memory --------------------------------------------------------------

// NTSTATUS NtAllocateVirtualMemory(void** base, size_t* size, u32 type, u32 protect, ...)
GUEST_IMPORT(NtAllocateVirtualMemory)
{
    const uint32_t pBase = ctx.r3.u32, pSize = ctx.r4.u32;
    const uint32_t want = rd32(pBase);
    const uint32_t size = (rd32(pSize) + 0xFFF) & ~0xFFFu;
    if (size >= (1u << 20))
        log("NtAllocateVirtualMemory(base %08X, %u KB, type %X, protect %X) lr=%08X",
            want, size >> 10, ctx.r5.u32, ctx.r6.u32, uint32_t(ctx.lr));
    if (want != 0)
    {
        // committing part of an earlier reservation: it's already there
        wr32(pSize, size);
        ctx.r3.u64 = STATUS_SUCCESS;
        return;
    }
    const uint32_t a = (size >= (512u << 20)) ? 0 : heapAlloc(size, 0x10000);
    if (!a)
    {
        // a request this size is a wrong number somewhere upstream: say who asked
        log("NtAllocateVirtualMemory: failing %u KB for thread %u (r7 %08X r8 %08X)",
            size >> 10, currentThreadId(), ctx.r7.u32, ctx.r8.u32);
        backtrace(ctx);
        char buf[4096];
        formatTrace(buf, sizeof(buf));
        log("last runtime calls:\n%s", buf);
        ctx.r3.u64 = STATUS_NO_MEMORY;
        return;
    }
    wr32(pBase, a);
    wr32(pSize, size);
    ctx.r3.u64 = STATUS_SUCCESS;
}

// NTSTATUS NtFreeVirtualMemory(void** base, size_t* size, u32 type, ...)
// MEM_RELEASE (0x8000) gives the whole allocation back; MEM_DECOMMIT
// (0x4000) keeps the address range, so there's nothing to do for it
GUEST_IMPORT(NtFreeVirtualMemory)
{
    const uint32_t a = rd32(ctx.r3.u32);
    if (ctx.r5.u32 & 0x8000)
    {
        const uint32_t freed = heapFree(a);
        if (freed >= (1u << 20))
            log("NtFreeVirtualMemory(%08X, %u KB) lr=%08X", a, freed >> 10, uint32_t(ctx.lr));
        if (freed && ctx.r4.u32) wr32(ctx.r4.u32, freed);
    }
    ctx.r3.u64 = STATUS_SUCCESS;
}

// void* MmAllocatePhysicalMemoryEx(u32 flags, size_t size, u32 protect, min, max, align)
GUEST_IMPORT(MmAllocatePhysicalMemoryEx)
{
    uint32_t align = ctx.r8.u32 < 0x1000 ? 0x1000 : ctx.r8.u32;
    if (ctx.r4.u32 >= (1u << 20))
        log("MmAllocatePhysicalMemoryEx(%u KB, flags %X, protect %X) lr=%08X",
            ctx.r4.u32 >> 10, ctx.r3.u32, ctx.r5.u32, uint32_t(ctx.lr));
    ctx.r3.u64 = heapAlloc(ctx.r4.u32, align);
}

// void MmFreePhysicalMemory(u32 type, void* address)
GUEST_IMPORT(MmFreePhysicalMemory) { heapFree(ctx.r4.u32); ctx.r3.u64 = 0; }
// "physical" addresses are just the guest addresses here
GUEST_IMPORT(MmGetPhysicalAddress) { ctx.r3.u64 = ctx.r3.u32; }
GUEST_IMPORT(MmQueryAddressProtect) { ctx.r3.u64 = 4; /* PAGE_READWRITE */ }

// u32 XamAlloc(u32 flags, u32 size, void** out)
GUEST_IMPORT(XamAlloc)
{
    const uint32_t a = heapAlloc(ctx.r4.u32, 16);
    wr32(ctx.r5.u32, a);
    ctx.r3.u64 = a ? 0 : 0x8007000E; // E_OUTOFMEMORY
}
GUEST_IMPORT(XamFree) { heapFree(ctx.r3.u32); ctx.r3.u64 = 0; }

// ---- thread-local storage -------------------------------------------------

static uint32_t s_tlsNext = 0;

GUEST_IMPORT(KeTlsAlloc) { ctx.r3.u64 = s_tlsNext < 64 ? s_tlsNext++ : 0xFFFFFFFFu; }
GUEST_IMPORT(KeTlsFree) { ctx.r3.u64 = 1; }

GUEST_IMPORT(KeTlsGetValue)
{
    GuestThread* t = currentThread();
    ctx.r3.u64 = (t && ctx.r3.u32 < 64) ? t->tlsSlots[ctx.r3.u32] : 0;
}

GUEST_IMPORT(KeTlsSetValue)
{
    GuestThread* t = currentThread();
    if (t && ctx.r3.u32 < 64) t->tlsSlots[ctx.r3.u32] = ctx.r4.u32;
    ctx.r3.u64 = 1;
}

// ---- time ------------------------------------------------------------------

GUEST_IMPORT(KeQueryPerformanceFrequency) { ctx.r3.u64 = kTimeBaseHz; }

// NTSTATUS KeDelayExecutionThread(mode, alertable, LARGE_INTEGER* interval)
GUEST_IMPORT(KeDelayExecutionThread)
{
    const int64_t interval = (int64_t)(((uint64_t)rd32(ctx.r5.u32) << 32) | rd32(ctx.r5.u32 + 4));
    // negative = relative, in 100 ns units
    if (interval < 0)
    {
#ifdef __PPU__
        usleep((useconds_t)(-interval / 10));
#endif
    }
    ctx.r3.u64 = STATUS_SUCCESS;
}

// ---- system / misc -----------------------------------------------------------

GUEST_IMPORT(DbgPrint)
{
    char buf[256];
    strncpy(buf, (const char*)host(ctx.r3.u32), sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = 0;
    log("DbgPrint: %s", buf);
    ctx.r3.u64 = 0;
}

GUEST_IMPORT(KeBugCheck) { fatal("KeBugCheck(%08X) lr=%08X", ctx.r3.u32, uint32_t(ctx.lr)); }
GUEST_IMPORT(KeBugCheckEx) { fatal("KeBugCheckEx(%08X, %08X, %08X) lr=%08X", ctx.r3.u32, ctx.r4.u32, ctx.r5.u32, uint32_t(ctx.lr)); }
GUEST_IMPORT(RtlRaiseException) { fatal("RtlRaiseException(record %08X: code %08X) lr=%08X", ctx.r3.u32, rd32(ctx.r3.u32), uint32_t(ctx.lr)); }
GUEST_IMPORT(HalReturnToFirmware) { fatal("HalReturnToFirmware(%u): the game asked to quit", ctx.r3.u32); }

GUEST_IMPORT(KeGetCurrentProcessType) { ctx.r3.u64 = 1; /* title process */ }
GUEST_IMPORT(XexCheckExecutablePrivilege) { ctx.r3.u64 = 0; }
GUEST_IMPORT(ExRegisterTitleTerminateNotification) {}
GUEST_IMPORT(XGetLanguage) { ctx.r3.u64 = 1; /* English */ }
GUEST_IMPORT(XGetGameRegion) { ctx.r3.u64 = 0xFFFF; /* all regions */ }

// ---- kernel variables (data imports) -----------------------------------------

namespace rt {
// KeTimeStampBundle (xboxkrnl #173): { u64 InterruptTime, u64 SystemTime,
// u32 TickCount } that the kernel's clock interrupt keeps current. The
// game's GetTickCount reads TickCount straight from it, so left at zero the
// game's clock stands still (its loading screen waits on a timer that never
// runs down). The vblank thread refreshes it 60 times a second.
static uint32_t s_timeStampBundle = 0;

static uint64_t timeBase()
{
#ifdef __PPU__
    uint64_t tb;
    __asm__ __volatile__("mftb %0" : "=r"(tb));
    return tb;
#else
    return 0;
#endif
}

// 100 ns units since boot, and the matching FILETIME (from 2026-01-01)
static uint64_t interruptTime100ns() { static uint64_t t0 = timeBase(); return (timeBase() - t0) * 100 / 798; }
static const uint64_t kFileTimeBase = 134116992000000000ull;   // 2026-01-01 00:00 UTC

void updateTimeStamp()
{
    if (!s_timeStampBundle) return;
    const uint64_t it = interruptTime100ns(), st = kFileTimeBase + it;
    wr32(s_timeStampBundle + 0, uint32_t(it >> 32));
    wr32(s_timeStampBundle + 4, uint32_t(it));
    wr32(s_timeStampBundle + 8, uint32_t(st >> 32));
    wr32(s_timeStampBundle + 12, uint32_t(st));
    wr32(s_timeStampBundle + 16, uint32_t(it / 10000));
}

uint32_t kernelVariable(const char* library, uint32_t ordinal)
{
    const uint32_t block = systemAlloc(0x100, 16);
    if (!strcmp(library, "xboxkrnl.exe") && ordinal == 173)
    {
        s_timeStampBundle = block;
        updateTimeStamp();
        log("variable import %s #%u -> KeTimeStampBundle at %08X (kept current)", library, ordinal, block);
        return block;
    }
    log("variable import %s #%u -> zeroed block %08X", library, ordinal, block);
    return block;
}
}

// void KeQuerySystemTime(u64* time): FILETIME, 100 ns units since 1601
GUEST_IMPORT(KeQuerySystemTime)
{
    const uint64_t st = kFileTimeBase + interruptTime100ns();
    if (validGuest(ctx.r3.u32, 8)) { wr32(ctx.r3.u32, uint32_t(st >> 32)); wr32(ctx.r3.u32 + 4, uint32_t(st)); }
}
