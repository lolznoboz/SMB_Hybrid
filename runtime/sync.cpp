// Threads and synchronisation imports.
//
// Kernel objects use the 360's DISPATCHER_HEADER layout in guest memory, so
// objects the game builds itself (KEVENTs inside its own structures) and
// handles we create work the same way:
//   +0 u8  type: 0 notification event, 1 synchronization event,
//              5 semaphore, 6 thread
//   +4 s32 SignalState (event: 0/1, semaphore: count, thread: finished)
//   +16 s32 semaphore limit (ours)
// A handle is the guest address of its object.
//
// Waits poll with short sleeps. Simple, and good enough to find out what the
// game needs; a real wait list can come later if it shows up in a profile.
#include "rt.h"
#include "threads.h"
#include <string.h>
#ifdef __PPU__
#include <sys/thread.h>
#endif

using namespace rt;

static const uint32_t STATUS_SUCCESS = 0;
static const uint32_t STATUS_TIMEOUT = 0x102;
static const uint32_t kCurrentThreadHandle = 0xFFFFFFFEu;

static volatile int32_t* signalState(uint32_t object) { return (volatile int32_t*)host(object + 4); }

static uint32_t resolveHandle(uint32_t h)
{
    if (h == kCurrentThreadHandle)
    {
        GuestThread* t = currentThread();
        return t ? t->threadObject : 0;
    }
    return h;
}

// try once to satisfy a wait on `object`; consumes sync events / semaphores
static bool tryAcquire(uint32_t object)
{
    if (!object) return true;
    if (!validGuest(object, 8)) { log("wait on bad object %08X", object); return true; }
    volatile int32_t* s = signalState(object);
    switch (*host(object))
    {
    case 1:     // synchronization event: auto-reset
        return __sync_bool_compare_and_swap(s, 1, 0);
    case 5:     // semaphore
        for (;;)
        {
            const int32_t n = *s;
            if (n <= 0) return false;
            if (__sync_bool_compare_and_swap(s, n, n - 1)) return true;
        }
    default:    // notification event, thread, anything else: just signalled
        return *s != 0;
    }
}

// timeout: guest pointer to a LARGE_INTEGER in 100 ns units (negative =
// relative), or 0 = wait forever. Returns microseconds, or -1 = forever.
static int64_t timeoutMicros(uint32_t pTimeout)
{
    if (!pTimeout) return -1;
    const int64_t t = (int64_t)(((uint64_t)rd32(pTimeout) << 32) | rd32(pTimeout + 4));
    if (t >= 0) return 0;          // absolute times: treat as "now"
    return -t / 10;
}

static bool waitOne(uint32_t object, int64_t timeoutUs)
{
    uint32_t waited = 0;
    for (;;)
    {
        if (tryAcquire(object)) return true;
        if (timeoutUs >= 0 && (int64_t)waited >= timeoutUs) return false;
        sleepMicros(100);
        waited += 100;
    }
}

static void signal(uint32_t object)
{
    volatile int32_t* s = signalState(object);
    if (*host(object) == 5)
    {
        const int32_t limit = (int32_t)rd32(object + 16);
        for (;;)
        {
            const int32_t n = *s;
            if (limit > 0 && n >= limit) break;
            if (__sync_bool_compare_and_swap(s, n, n + 1)) break;
        }
    }
    else
    {
        *s = 1;
        __sync_synchronize();
    }
}

static uint32_t newObject(uint8_t type, int32_t state, int32_t limit = 0)
{
    const uint32_t o = systemAlloc(32, 16);
    *host(o) = type;
    wr32(o + 4, (uint32_t)state);
    wr32(o + 16, (uint32_t)limit);
    return o;
}

// ---- events ----------------------------------------------------------------

// NTSTATUS NtCreateEvent(HANDLE* out, attributes, EVENT_TYPE type, BOOLEAN initial)
GUEST_IMPORT(NtCreateEvent)
{
    wr32(ctx.r3.u32, newObject(ctx.r5.u32 ? 1 : 0, ctx.r6.u32 & 0xFF ? 1 : 0));
    ctx.r3.u64 = STATUS_SUCCESS;
}

GUEST_IMPORT(NtSetEvent)
{
    const uint32_t o = resolveHandle(ctx.r3.u32);
    if (ctx.r4.u32) wr32(ctx.r4.u32, *signalState(o));
    signal(o);
    ctx.r3.u64 = STATUS_SUCCESS;
}

GUEST_IMPORT(NtPulseEvent)
{
    const uint32_t o = resolveHandle(ctx.r3.u32);
    if (ctx.r4.u32) wr32(ctx.r4.u32, *signalState(o));
    signal(o);   // waiters poll, so a pulse just leaves it set for one of them
    ctx.r3.u64 = STATUS_SUCCESS;
}

GUEST_IMPORT(NtClearEvent)
{
    *signalState(resolveHandle(ctx.r3.u32)) = 0;
    ctx.r3.u64 = STATUS_SUCCESS;
}

// LONG KeSetEvent(KEVENT*, increment, wait) -> previous state
GUEST_IMPORT(KeSetEvent)
{
    const int32_t prev = *signalState(ctx.r3.u32);
    signal(ctx.r3.u32);
    ctx.r3.u64 = (uint32_t)prev;
}

GUEST_IMPORT(KeResetEvent)
{
    const int32_t prev = __sync_lock_test_and_set(signalState(ctx.r3.u32), 0);
    ctx.r3.u64 = (uint32_t)prev;
}

// ---- semaphores --------------------------------------------------------------

// NTSTATUS NtCreateSemaphore(HANDLE* out, attributes, LONG initial, LONG maximum)
GUEST_IMPORT(NtCreateSemaphore)
{
    wr32(ctx.r3.u32, newObject(5, (int32_t)ctx.r5.u32, (int32_t)ctx.r6.u32));
    ctx.r3.u64 = STATUS_SUCCESS;
}

// NTSTATUS NtReleaseSemaphore(HANDLE, LONG count, LONG* previous)
GUEST_IMPORT(NtReleaseSemaphore)
{
    const uint32_t o = resolveHandle(ctx.r3.u32);
    const int32_t prev = __sync_fetch_and_add(signalState(o), (int32_t)ctx.r4.u32);
    if (ctx.r5.u32) wr32(ctx.r5.u32, (uint32_t)prev);
    ctx.r3.u64 = STATUS_SUCCESS;
}

// ---- waits -------------------------------------------------------------------

// NTSTATUS NtWaitForSingleObjectEx(HANDLE, mode, alertable, LARGE_INTEGER* timeout)
GUEST_IMPORT(NtWaitForSingleObjectEx)
{
    ctx.r3.u64 = waitOne(resolveHandle(ctx.r3.u32), timeoutMicros(ctx.r6.u32)) ? STATUS_SUCCESS : STATUS_TIMEOUT;
}

// NTSTATUS KeWaitForSingleObject(object, reason, mode, alertable, LARGE_INTEGER* timeout)
GUEST_IMPORT(KeWaitForSingleObject)
{
    ctx.r3.u64 = waitOne(ctx.r3.u32, timeoutMicros(ctx.r7.u32)) ? STATUS_SUCCESS : STATUS_TIMEOUT;
}

static uint32_t waitMany(uint32_t count, uint32_t list, bool any, bool listHoldsHandles, int64_t timeoutUs)
{
    uint32_t waited = 0;
    for (;;)
    {
        if (any)
        {
            for (uint32_t i = 0; i < count; i++)
            {
                uint32_t o = rd32(list + i * 4);
                if (listHoldsHandles) o = resolveHandle(o);
                if (tryAcquire(o)) return i;
            }
        }
        else
        {
            // wait-all, approximated: take them one after another
            for (uint32_t i = 0; i < count; i++)
            {
                uint32_t o = rd32(list + i * 4);
                if (listHoldsHandles) o = resolveHandle(o);
                if (!waitOne(o, timeoutUs)) return STATUS_TIMEOUT;
            }
            return 0;
        }
        if (timeoutUs >= 0 && (int64_t)waited >= timeoutUs) return STATUS_TIMEOUT;
        sleepMicros(100);
        waited += 100;
    }
}

// NTSTATUS NtWaitForMultipleObjectsEx(count, HANDLE* handles, WAIT_TYPE (0 all, 1 any), mode, alertable, timeout*)
GUEST_IMPORT(NtWaitForMultipleObjectsEx)
{
    ctx.r3.u64 = waitMany(ctx.r3.u32, ctx.r4.u32, ctx.r5.u32 == 1, true, timeoutMicros(ctx.r8.u32));
}

// NTSTATUS KeWaitForMultipleObjects(count, objects*, WAIT_TYPE, reason, mode, alertable, timeout*, waitBlocks)
GUEST_IMPORT(KeWaitForMultipleObjects)
{
    ctx.r3.u64 = waitMany(ctx.r3.u32, ctx.r4.u32, ctx.r5.u32 == 1, false, timeoutMicros(ctx.r9.u32));
}

// NTSTATUS NtSignalAndWaitForSingleObjectEx(HANDLE signal, HANDLE wait, mode, alertable, timeout*)
GUEST_IMPORT(NtSignalAndWaitForSingleObjectEx)
{
    signal(resolveHandle(ctx.r3.u32));
    ctx.r3.u64 = waitOne(resolveHandle(ctx.r4.u32), timeoutMicros(ctx.r7.u32)) ? STATUS_SUCCESS : STATUS_TIMEOUT;
}

// ---- handles -----------------------------------------------------------------

// NTSTATUS ObReferenceObjectByHandle(HANDLE, objectType, void** object)
GUEST_IMPORT(ObReferenceObjectByHandle)
{
    if (ctx.r5.u32) wr32(ctx.r5.u32, resolveHandle(ctx.r3.u32));
    ctx.r3.u64 = STATUS_SUCCESS;
}
GUEST_IMPORT(ObDereferenceObject) { ctx.r3.u64 = 0; }

// NTSTATUS NtDuplicateObject(HANDLE source, HANDLE* target, options)
GUEST_IMPORT(NtDuplicateObject)
{
    if (ctx.r4.u32) wr32(ctx.r4.u32, resolveHandle(ctx.r3.u32));
    ctx.r3.u64 = STATUS_SUCCESS;
}

GUEST_IMPORT(NtClose) { closeFileHandle(ctx.r3.u32); ctx.r3.u64 = STATUS_SUCCESS; }

// ---- threads -------------------------------------------------------------------

// NTSTATUS ExCreateThread(HANDLE* handle, stackSize, DWORD* threadId,
//                         XapiThreadStartup, startAddress, startContext, flags)
// With an XapiThreadStartup the thread starts there with (start, context).
GUEST_IMPORT(ExCreateThread)
{
    const uint32_t startup = ctx.r6.u32, start = ctx.r7.u32, param = ctx.r8.u32;
    const bool suspended = (ctx.r9.u32 & 1) != 0;
    GuestThread* t = 0;
    if (startup)
        startGuestThread(startup, start, param, ctx.r4.u32, suspended, &t);
    else
        startGuestThread(start, param, 0, ctx.r4.u32, suspended, &t);
    log("ExCreateThread: thread %u at %08X (startup %08X, context %08X)%s", t->id, start, startup, param,
        suspended ? ", suspended" : "");
    if (ctx.r3.u32) wr32(ctx.r3.u32, t->threadObject);
    if (ctx.r5.u32) wr32(ctx.r5.u32, t->id);
    ctx.r3.u64 = STATUS_SUCCESS;
}

// NTSTATUS NtResumeThread(HANDLE, DWORD* previousSuspendCount)
GUEST_IMPORT(NtResumeThread)
{
    GuestThread* t = threadByObject(resolveHandle(ctx.r3.u32));
    if (ctx.r4.u32) wr32(ctx.r4.u32, t && t->suspended ? 1 : 0);
    if (t) t->suspended = false;
    ctx.r3.u64 = STATUS_SUCCESS;
}

GUEST_IMPORT(NtSuspendThread)
{
    if (ctx.r4.u32) wr32(ctx.r4.u32, 0);
    ctx.r3.u64 = STATUS_SUCCESS;   // not honoured (only at creation)
}

GUEST_IMPORT(ExTerminateThread)
{
    finishCurrentThread(ctx.r3.u32);
    markCurrentThreadStopped();
#ifdef __PPU__
    sysThreadExit(0);
#endif
}

GUEST_IMPORT(KeSetAffinityThread) { ctx.r3.u64 = 0; }
GUEST_IMPORT(KeSetBasePriorityThread) { ctx.r3.u64 = 0; }
GUEST_IMPORT(KeQueryBasePriorityThread) { ctx.r3.u64 = 0; }
GUEST_IMPORT(KeSetDisableBoostThread) { ctx.r3.u64 = 0; }
GUEST_IMPORT(KeEnterCriticalRegion) {}
GUEST_IMPORT(KeLeaveCriticalRegion) {}
GUEST_IMPORT(KeLockL2) { ctx.r3.u64 = 0; }
GUEST_IMPORT(KeUnlockL2) {}
GUEST_IMPORT(KeEnableFpuExceptions) {}

// ---- spin locks -----------------------------------------------------------------
// The lock is a guest u32: 0 free, else the owner's thread id.

static void guestSpinAcquire(uint32_t lock)
{
    volatile uint32_t* l = hostPtr<volatile uint32_t>(lock);
    const uint32_t me = currentThreadId();
    while (!__sync_bool_compare_and_swap(l, 0u, me))
        yieldThread();
}

static void guestSpinRelease(uint32_t lock)
{
    __sync_synchronize();
    *hostPtr<volatile uint32_t>(lock) = 0;
}

GUEST_IMPORT(KfAcquireSpinLock) { guestSpinAcquire(ctx.r3.u32); ctx.r3.u64 = 0; /* old IRQL */ }
GUEST_IMPORT(KfReleaseSpinLock) { guestSpinRelease(ctx.r3.u32); }
GUEST_IMPORT(KeAcquireSpinLockAtRaisedIrql) { guestSpinAcquire(ctx.r3.u32); }
GUEST_IMPORT(KeReleaseSpinLockFromRaisedIrql) { guestSpinRelease(ctx.r3.u32); }

// ---- critical sections --------------------------------------------------------------
// RTL_CRITICAL_SECTION (28 bytes): +0 dispatcher header (16), +16 LockCount,
// +20 RecursionCount, +24 OwningThread. Owner is our guest thread id.

static const uint32_t CS_LOCK = 16, CS_RECURSION = 20, CS_OWNER = 24;

static bool csTry(uint32_t cs, uint32_t me)
{
    volatile uint32_t* owner = hostPtr<volatile uint32_t>(cs + CS_OWNER);
    if (*owner == me)
    {
        wr32(cs + CS_RECURSION, rd32(cs + CS_RECURSION) + 1);
        return true;
    }
    if (__sync_bool_compare_and_swap(owner, 0u, me))
    {
        wr32(cs + CS_RECURSION, 1);
        wr32(cs + CS_LOCK, 0);
        return true;
    }
    return false;
}

static void csInit(uint32_t cs)
{
    memset(host(cs), 0, 28);
    *host(cs) = 1;                       // synchronization-event-like header
    wr32(cs + CS_LOCK, 0xFFFFFFFFu);     // -1 = free, as on the 360
}

GUEST_IMPORT(RtlInitializeCriticalSection) { CHECK_GUEST("RtlInitializeCriticalSection", "critical section", ctx.r3.u32, 28); csInit(ctx.r3.u32); }
GUEST_IMPORT(RtlInitializeCriticalSectionAndSpinCount) { CHECK_GUEST("RtlInitializeCriticalSectionAndSpinCount", "critical section", ctx.r3.u32, 28); csInit(ctx.r3.u32); ctx.r3.u64 = 1; }

GUEST_IMPORT(RtlEnterCriticalSection)
{
    const uint32_t cs = ctx.r3.u32, me = currentThreadId();
    CHECK_GUEST("RtlEnterCriticalSection", "critical section", cs, 28);
    while (!csTry(cs, me))
        yieldThread();
}

GUEST_IMPORT(RtlTryEnterCriticalSection)
{
    CHECK_GUEST("RtlTryEnterCriticalSection", "critical section", ctx.r3.u32, 28);
    ctx.r3.u64 = csTry(ctx.r3.u32, currentThreadId()) ? 1 : 0;
}

GUEST_IMPORT(RtlLeaveCriticalSection)
{
    const uint32_t cs = ctx.r3.u32;
    CHECK_GUEST("RtlLeaveCriticalSection", "critical section", cs, 28);
    const uint32_t n = rd32(cs + CS_RECURSION);
    if (n > 1)
    {
        wr32(cs + CS_RECURSION, n - 1);
        return;
    }
    wr32(cs + CS_RECURSION, 0);
    wr32(cs + CS_LOCK, 0xFFFFFFFFu);
    __sync_synchronize();
    *hostPtr<volatile uint32_t>(cs + CS_OWNER) = 0;
}

// for Xam's asynchronous calls: signal an XOVERLAPPED's event handle
void rt::signalEventHandle(uint32_t handle)
{
    if (!handle) return;
    signal(resolveHandle(handle));
}
