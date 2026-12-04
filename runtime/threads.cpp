// Guest threads: each 360 thread runs on its own PS3 PPU thread with its
// own PPCContext, guest stack and PCR (what r13 points to).
#include "rt.h"
#include "threads.h"
#include "loader.h"
#include <string.h>
#include <stdio.h>
#include <malloc.h>
#include <new>
#ifdef __PPU__
#include <sys/thread.h>
#include <unistd.h>
#endif

namespace rt {

// PS3 thread stacks come out of the same ~20 MB that's left after the code
// and the 164 MB guest block, so keep them modest: recompiled code nests
// guest calls on the host stack, but its frames are small.
static const uint32_t kHostStack = 1u << 20;        // game threads
static const uint32_t kMainHostStack = 2u << 20;    // the game's main thread
static const uint32_t kServiceHostStack = 256u << 10;  // vblank
static const int kMaxThreads = 64;
static GuestThread* volatile s_threads[kMaxThreads];
static volatile int s_threadCount = 0;
static volatile uint32_t s_nextThreadId = 1;
static volatile uint32_t s_listLock = 0;

void spinLock(volatile uint32_t* l)
{
    while (!__sync_bool_compare_and_swap(l, 0u, 1u))
        yieldThread();
}

void spinUnlock(volatile uint32_t* l)
{
    __sync_synchronize();
    *l = 0;
}

void yieldThread()
{
#ifdef __PPU__
    sysThreadYield();
#endif
}

void sleepMicros(uint32_t us)
{
#ifdef __PPU__
    usleep(us);
#else
    (void)us;
#endif
}

#ifdef __PPU__
static uint64_t hostThreadId()
{
    sys_ppu_thread_t id = 0;
    sysThreadGetId(&id);
    return (uint64_t)id;
}
#else
static uint64_t hostThreadId() { return 0; }
#endif

int guestThreadSlots() { return s_threadCount; }
GuestThread* guestThreadAt(int slot) { return slot >= 0 && slot < s_threadCount ? s_threads[slot] : 0; }

GuestThread* currentThread()
{
    const uint64_t id = hostThreadId();
    const int n = s_threadCount;
    for (int i = 0; i < n; i++)
        if (s_threads[i]->running && s_threads[i]->hostThread == id)
            return s_threads[i];
    return 0;
}

GuestThread* threadByObject(uint32_t object)
{
    const int n = s_threadCount;
    for (int i = 0; i < n; i++)
        if (s_threads[i]->threadObject == object)
            return s_threads[i];
    return 0;
}

uint32_t currentThreadId()
{
    GuestThread* t = currentThread();
    return t ? t->id : 0xFFFFu;
}

static GuestThread* createThread(uint32_t entry, uint32_t r3, uint32_t r4, uint32_t stackSize)
{
    void* mem = memalign(64, sizeof(GuestThread));
    GuestThread* t = new (mem) GuestThread();
    t->ctx = PPCContext();
    t->entry = entry;
    t->id = __sync_fetch_and_add(&s_nextThreadId, 1u);

    if (stackSize < 0x10000) stackSize = 0x10000;
    // from the heap, so it can be given back when the thread ends (the
    // game starts a new loader thread for every batch it loads)
    t->stackBase = heapAlloc(stackSize, 0x1000);
    if (!t->stackBase)
        fatal("no guest memory for a %u KB thread stack", stackSize >> 10);
    t->stackSize = stackSize;

    // PCR: +0 points at this thread's static TLS block (the compiler's
    // __declspec(thread) data), +0x100 the current thread object
    t->pcr = systemAlloc(0x1000, 0x1000);
    if (g_xex.tlsDataSize)
    {
        t->tlsData = systemAlloc(g_xex.tlsDataSize, 16);
        if (g_xex.tlsRawData && g_xex.tlsRawSize)
            memcpy(host(t->tlsData), host(g_xex.tlsRawData), g_xex.tlsRawSize);
    }
    // the thread object is a dispatcher object too: type 6, signalled
    // (SignalState at +4) once the thread has finished
    t->threadObject = systemAlloc(0x200, 16);
    *host(t->threadObject) = 6;
    wr32(t->pcr + 0x000, t->tlsData);
    wr32(t->pcr + 0x100, t->threadObject);

    t->ctx.r1.u64 = (t->stackBase + stackSize - 0x100) & ~0xFu;
    t->ctx.r3.u64 = r3;
    t->ctx.r4.u64 = r4;
    t->ctx.r13.u64 = t->pcr;

    spinLock(&s_listLock);
    if (s_threadCount < kMaxThreads)
    {
        s_threads[s_threadCount] = t;
        __sync_synchronize();
        s_threadCount = s_threadCount + 1;
    }
    else
    {
        // full: take the slot of a thread that has ended (its GuestThread
        // stays allocated, in case anything still holds the pointer)
        int i = 0;
        while (i < kMaxThreads && !(s_threads[i]->finished && !s_threads[i]->running)) i++;
        if (i == kMaxThreads)
        {
            spinUnlock(&s_listLock);
            fatal("more than %d live guest threads", kMaxThreads);
        }
        s_threads[i] = t;
        __sync_synchronize();
    }
    spinUnlock(&s_listLock);
    return t;
}

void finishCurrentThread(uint32_t exitCode)
{
    GuestThread* t = currentThread();
    if (!t) return;
    log("thread %u: exit (%08X)", t->id, exitCode);
    t->finished = true;
    __sync_synchronize();
    wr32(t->threadObject + 4, 1);
    // nothing runs on the guest stack any more (we're in the runtime now)
    heapFree(t->stackBase);
    t->stackBase = 0;
}

// The graphics interrupt callback runs as an interrupt on the 360: never
// two at once. Ours come from two threads (vblank, GPU), so they take turns.
static volatile int s_interruptLock = 0;
void interruptLock() { while (__sync_lock_test_and_set(&s_interruptLock, 1)) {
#ifdef __PPU__
    sysThreadYield();
#endif
} }
void interruptUnlock() { __sync_lock_release(&s_interruptLock); }

// The handler reads the processor it runs on from the PCR (+0x10C, as the
// 360 kernel keeps it) and picks per-CPU state with it.
void setInterruptProcessor(GuestThread* t, uint32_t cpu) { *host(t->pcr + 0x10C) = (uint8_t)cpu; }

void markCurrentThreadStopped()
{
    GuestThread* t = currentThread();
    if (t) t->running = false;
}

static void runGuest(GuestThread* t)
{
    PPCFunc* fn = PPC_LOOKUP_FUNC(g_base, t->entry);
    if (!fn)
        fatal("thread %u: no recompiled function at %08X", t->id, t->entry);
    log("thread %u: start at %08X (r3 %08X, r4 %08X)", t->id, t->entry, t->ctx.r3.u32, t->ctx.r4.u32);
    fn(t->ctx, g_base);
    finishCurrentThread(t->ctx.r3.u32);
}

#ifdef __PPU__
static void hostEntry(void* arg)
{
    GuestThread* t = (GuestThread*)arg;
    t->hostThread = hostThreadId();
    __sync_synchronize();
    t->running = true;
    while (t->suspended)
        usleep(1000);
    runGuest(t);
    t->running = false;
    sysThreadExit(0);
}
#endif

uint32_t startGuestThread(uint32_t entry, uint32_t r3, uint32_t r4, uint32_t stackSize, bool suspended, GuestThread** out)
{
    GuestThread* t = createThread(entry, r3, r4, stackSize);
    t->suspended = suspended;
    if (out) *out = t;
#ifdef __PPU__
    sys_ppu_thread_t id;
    char name[] = "guest";
    const uint32_t stack = (t->id == 1) ? kMainHostStack : kHostStack;
    if (sysThreadCreate(&id, hostEntry, t, 1000, stack, 0 /* not joinable: its stack is freed when it exits */, name) != 0)
        fatal("can't create a PPU thread for guest %08X (out of memory for its %u KB stack?)", entry, stack >> 10);
#endif
    return t->id;
}

// ---- graphics interrupt (vblank) -------------------------------------------
// The 360 calls the routine registered with VdSetGraphicsInterruptCallback
// on every vertical blank (source 0) with its context in r4; Direct3D counts
// vblanks there and waits on them. A guest context of its own calls it at
// 60 Hz.
static volatile uint32_t s_vblankFn = 0, s_vblankData = 0;
volatile uint32_t g_vblankCount = 0;

#ifdef __PPU__
static void vblankEntry(void* arg)
{
    GuestThread* t = (GuestThread*)arg;
    t->hostThread = hostThreadId();
    __sync_synchronize();
    t->running = true;
    const uint64_t top = t->ctx.r1.u64;
    for (;;)
    {
        t->ctx.lastFn = "[rt] vblank: sleeping";
        usleep(16667);
        const uint32_t fn = s_vblankFn;
        if (!fn) continue;
        PPCFunc* host = PPC_LOOKUP_FUNC(g_base, fn);
        if (!host) continue;
        updateTimeStamp();
        interruptLock();
        setInterruptProcessor(t, 2);  // vblanks go to CPU 2 (as in Xenia)
        t->ctx.r1.u64 = top;
        t->ctx.r3.u64 = 0;            // source: vblank
        t->ctx.r4.u64 = s_vblankData;
        host(t->ctx, g_base);
        interruptUnlock();
        g_vblankCount = g_vblankCount + 1;
    }
}
#endif

// A guest context for a runtime service thread (vblank, GPU): registered as
// the current guest thread of the calling PS3 thread.
GuestThread* adoptServiceThread(const char* name)
{
    GuestThread* t = createThread(0, 0, 0, 0x10000);
    t->hostThread = hostThreadId();
    __sync_synchronize();
    t->running = true;
    log("service thread %s: guest thread %u", name, t->id);
    return t;
}

void callGuest(GuestThread* t, uint32_t fn, uint32_t r3, uint32_t r4)
{
    PPCFunc* host = fn ? PPC_LOOKUP_FUNC(g_base, fn) : 0;
    if (!host) return;
    t->ctx.r1.u64 = (t->stackBase + t->stackSize - 0x100) & ~0xFu;
    t->ctx.r3.u64 = r3;
    t->ctx.r4.u64 = r4;
    host(t->ctx, g_base);
}

void graphicsInterrupt(uint32_t& fn, uint32_t& data) { fn = s_vblankFn; data = s_vblankData; }

void setGraphicsInterrupt(uint32_t fn, uint32_t data)
{
    s_vblankData = data;
    __sync_synchronize();
    s_vblankFn = fn;
    static bool started = false;
    if (started || !fn) return;
    started = true;
    GuestThread* t = createThread(fn, 0, data, 0x10000);
    t->suspended = false;
#ifdef __PPU__
    sys_ppu_thread_t id;
    char name[] = "vblank";
    if (sysThreadCreate(&id, vblankEntry, t, 900, kServiceHostStack, 0, name) != 0)
        fatal("can't create the vblank thread");
#endif
    log("graphics interrupt: %08X (context %08X), 60 Hz, guest thread %u", fn, data, t->id);
}

// Every 20 ms, where each guest thread is, rewritten in place in
// USRDIR/hybrid_last.txt. When the game takes the whole emulator (or the
// console) down with it, there's no log line for the crash; this file still
// says what each thread was doing at most 20 ms before.
static void writeSnapshot(uint32_t ms)
{
    static FILE* f = 0;
#ifdef __PPU__
    if (!f) f = fopen("/dev_hdd0/game/SMBH00001/USRDIR/hybrid_last.txt", "w");
#endif
    if (!f) return;
    static char buf[12288];
    int n = snprintf(buf, sizeof(buf), "at %u ms: heap %u KB, gpu %s\n", ms, heapUsed() >> 10, gpuStatus());
    for (int i = 0; i < s_threadCount && n < (int)sizeof(buf) - 700; i++)
    {
        GuestThread* g = s_threads[i];
        if (g->finished || !g->ctx.lastFn) continue;
        n += snprintf(buf + n, sizeof(buf) - n, "thread %u: in %s, lr %08X r1 %08X r3 %08X r4 %08X r5 %08X\n",
            g->id, g->ctx.lastFn, uint32_t(g->ctx.lr), g->ctx.r1.u32, g->ctx.r3.u32, g->ctx.r4.u32, g->ctx.r5.u32);
        n += formatBacktrace(g->ctx, buf + n, sizeof(buf) - n - 2);
        buf[n++] = '\n';
    }
    n += snprintf(buf + n, sizeof(buf) - n, "last runtime calls:\n");
    n += formatTrace(buf + n, sizeof(buf) - n - 2);
    while (n < 6144) buf[n++] = ' ';     // overwrite whatever a longer snapshot left
    fseek(f, 0, SEEK_SET);
    fwrite(buf, 1, n, f);
    fflush(f);
}

// its own thread, above the guests' priority, so a busy game can't hold
// it back (on the main loop it fell seconds behind under RPCS3)
static void snapshotEntry(void*)
{
    uint32_t ms = 0;
    for (;;)
    {
        sleepMicros(20000);
        writeSnapshot(ms += 20);
    }
}

void runMainThread(uint32_t entry)
{
#ifdef __PPU__
    {
        sys_ppu_thread_t id;
        char name[] = "snapshot";
        sysThreadCreate(&id, snapshotEntry, 0, 200, 64u << 10, 0, name);
    }
#endif
    startProfiler();
    GuestThread* t = 0;
    startGuestThread(entry, 0, 0, g_xex.stackSize, false, &t);
    // the guest main thread returning doesn't end the game on the 360
    // (other threads keep going); wait until it has, then for the rest
    uint32_t ticks = 0;
    while (!t->finished)
    {
        sleepMicros(100000);
        gfxCheckQuit();
        if (++ticks % 50 == 0)
        {
            log("heartbeat: %u s, %u vblanks, heap %u KB (peak %u KB), gpu %s", ticks / 10, g_vblankCount, heapUsed() >> 10, heapPeak() >> 10, gpuStatus());
            for (int i = 0; i < s_threadCount; i++)
            {
                GuestThread* g = s_threads[i];
                if (!g->finished)
                {
                    log("  thread %u: in %s", g->id, g->ctx.lastFn ? g->ctx.lastFn : "(not started)");
                    if (ticks <= 150 && g->ctx.lastFn) backtrace(g->ctx);
                }
            }
            if (ticks <= 150) gpuDebug();
        }
    }
    for (;;)
    {
        bool any = false;
        for (int i = 0; i < s_threadCount; i++)
            if (!s_threads[i]->finished && !s_threads[i]->suspended) any = true;
        if (!any) break;
        sleepMicros(100000);
    }
}

} // namespace rt
