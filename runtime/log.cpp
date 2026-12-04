#include "rt.h"
#include "threads.h"
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <map>
#include <string>

#ifndef HYBRID_TITLE_ID
#define HYBRID_TITLE_ID "SMBH00001"
#endif

#ifdef __PPU__
#include <sys/process.h>
#endif

namespace rt {

static FILE* s_file = 0;

static void writeLine(const char* prefix, const char* fmt, va_list ap)
{
    char buf[1024];
    vsnprintf(buf, sizeof(buf), fmt, ap);
    printf("%s%s\n", prefix, buf);
#ifdef __PPU__
    if (!s_file)
        s_file = fopen("/dev_hdd0/game/" HYBRID_TITLE_ID "/USRDIR/hybrid_log.txt", "w");
#endif
    if (s_file)
    {
        fprintf(s_file, "%s%s\n", prefix, buf);
        fflush(s_file);
    }
}

void log(const char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    writeLine("[rt] ", fmt, ap);
    va_end(ap);
}

void exitNow(int code)
{
    if (s_file) fflush(s_file);   // not closed: another thread logging would reopen (and truncate) it
#ifdef __PPU__
    // straight to the kernel: exit() runs destructors and atexit handlers
    // while the game's threads are still running, and hung there (the PS3
    // then restarts itself when a quit from the system menu times out)
    sysProcessExit(code);
#endif
    exit(code);
}

void fatal(const char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    writeLine("[rt][fatal] ", fmt, ap);
    va_end(ap);
    if (s_file) fclose(s_file);
    exit(1);
}

// Guest call stack: the 360 ABI keeps a back chain at 0(r1), and each
// function's prologue saves its return address 8 bytes below its caller's
// frame (stw r12,-8(r1) before the stwu). Good enough to see who called.
int formatBacktrace(PPCContext& ctx, char* buf, int size)
{
    int n = snprintf(buf, size, "  stack: %08X", uint32_t(ctx.lr));
    uint32_t frame = ctx.r1.u32;
    for (int i = 0; i < 14 && n < size - 12; i++)
    {
        if (frame < kArenaStart || frame + 4 > kArenaEnd) break;
        const uint32_t next = rd32(frame);
        if (next <= frame || next >= kArenaEnd) break;
        const uint32_t ret = rd32(next - 8);
        if (ret < 0x82000000u || ret >= 0x83000000u) break;
        n += snprintf(buf + n, size - n, " <- %08X", ret);
        frame = next;
    }
    return n;
}

struct TraceEntry { const char* name; uint32_t thread, r3, r4, r5, r6, lr; };
static TraceEntry s_trace[64];
static volatile uint32_t s_tracePos = 0;

void traceImport(const char* name, PPCContext& ctx)
{
    TraceEntry& e = s_trace[__sync_fetch_and_add(&s_tracePos, 1) & 63];
    e.name = name;
    e.thread = currentThreadId();
    e.r3 = ctx.r3.u32; e.r4 = ctx.r4.u32; e.r5 = ctx.r5.u32; e.r6 = ctx.r6.u32;
    e.lr = uint32_t(ctx.lr);
    if (g_traceAll)
        log("call t%u %s(%08X, %08X, %08X, %08X, %08X, %08X) lr=%08X", e.thread, name,
            e.r3, e.r4, e.r5, e.r6, ctx.r7.u32, ctx.r8.u32, e.lr);
}

volatile bool g_traceAll = false;

} // namespace rt

// function-entry trace (see PPC_FUNC_PROLOGUE): to the log file only, no
// console, a run of calls to the same function folded into one line, and
// off again after 400000 lines
volatile int rt_traceFunctions = 0;   // extern "C" (declared in ppc_context.h)

namespace rt {
volatile bool g_frameTraceArmed = false;
static volatile uint32_t s_frameTraceThread = 0;
static FILE* s_frameTraceFile = 0;
static uint32_t s_frameTraceSwaps = 0;
}

// With the frame trace armed: from the first swap after 20 s (the menus are
// up by then) to two swaps later, trace the presenting thread only.
void rt::frameTraceSwap()
{
    if (!g_frameTraceArmed) return;
    if (!s_frameTraceThread)
    {
        if (g_vblankCount < 1200) return;
        s_frameTraceFile = fopen("/dev_hdd0/game/" HYBRID_TITLE_ID "/USRDIR/hybrid_trace.txt", "w");
        if (!s_frameTraceFile) { g_frameTraceArmed = false; return; }
        s_frameTraceThread = currentThreadId();
        s_frameTraceSwaps = 0;
        log("frame trace: tracing thread %u for two frames into hybrid_trace.txt", s_frameTraceThread);
        rt_traceFunctions = 1;
        return;
    }
    if (currentThreadId() != s_frameTraceThread) return;
    fprintf(s_frameTraceFile, "---- swap %u ----\n", ++s_frameTraceSwaps);
    if (s_frameTraceSwaps >= 2)
    {
        rt_traceFunctions = 0;
        g_frameTraceArmed = false;
        fclose(s_frameTraceFile);
        s_frameTraceFile = 0;
        log("frame trace: done");
    }
}

extern "C" void rt_traceFunction(const char* name, PPCContext& ctx)
{
    if (rt::s_frameTraceThread)
    {
        // frame trace: every entry on the presenting thread, nothing folded
        if (rt::currentThreadId() != rt::s_frameTraceThread || !rt::s_frameTraceFile) return;
        fprintf(rt::s_frameTraceFile, "%s r1=%08X lr=%08X r3=%08X r4=%08X r5=%08X r6=%08X\n", name,
            ctx.r1.u32, uint32_t(ctx.lr), ctx.r3.u32, ctx.r4.u32, ctx.r5.u32, ctx.r6.u32);
        return;
    }
    static volatile int lock = 0;
    static const char* last = 0;
    static uint32_t repeat = 0, lines = 0;
    while (__sync_lock_test_and_set(&lock, 1)) {}
    if (name == last)
        ++repeat;
    else
    {
        if (rt::s_file)
        {
            if (repeat) fprintf(rt::s_file, "  (x%u more)\n", repeat);
            fprintf(rt::s_file, "fn t%u %s r3=%08X r4=%08X r5=%08X lr=%08X\n", rt::currentThreadId(), name,
                ctx.r3.u32, ctx.r4.u32, ctx.r5.u32, uint32_t(ctx.lr));
            fflush(rt::s_file);
        }
        last = name;
        repeat = 0;
        if (++lines >= 400000) rt_traceFunctions = 0;
    }
    __sync_lock_release(&lock);
}

namespace rt {

int formatTrace(char* buf, int size)
{
    const uint32_t end = s_tracePos;
    int n = 0;
    for (uint32_t i = end > 24 ? end - 24 : 0; i < end && n < size - 120; i++)
    {
        const TraceEntry& e = s_trace[i & 63];
        if (!e.name) continue;
        n += snprintf(buf + n, size - n, "  #%u t%u %s(%08X, %08X, %08X, %08X) lr=%08X\n",
            i, e.thread, e.name, e.r3, e.r4, e.r5, e.r6, e.lr);
    }
    return n;
}

void backtrace(PPCContext& ctx)
{
    char buf[512];
    formatBacktrace(ctx, buf, sizeof(buf));
    log("%s", buf);
}

void badPointer(const char* import, const char* what, uint32_t addr, PPCContext& ctx)
{
    log("%s: bad %s %08X (r3 %08X r4 %08X r5 %08X), last game function %s", import, what, addr,
        ctx.r3.u32, ctx.r4.u32, ctx.r5.u32, ctx.lastFn ? ctx.lastFn : "?");
    backtrace(ctx);
    fatal("stopping on a bad pointer");
}

void unimplemented(const char* name, PPCContext& ctx)
{
    static std::map<std::string, int> s_count;
    int& n = s_count[name];
    if (n < 3)
    {
        log("unimplemented %s(%08X, %08X, %08X, %08X) lr=%08X", name, ctx.r3.u32, ctx.r4.u32,
            ctx.r5.u32, ctx.r6.u32, uint32_t(ctx.lr));
        if (n == 0)
            backtrace(ctx);
    }
    else if (n == 3)
        log("unimplemented %s: further calls not logged", name);
    ++n;
    ctx.r3.u64 = 0;   // STATUS_SUCCESS / ERROR_SUCCESS / NULL
}

} // namespace rt
