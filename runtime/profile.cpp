// Sampling profiler (USRDIR/profile: an empty file turns it on).
//
// A high-priority host thread wakes every millisecond and notes, for each
// guest thread, where it is: the name of the last recompiled function it
// entered (ctx.lastFn, which every function sets on entry, and which the
// runtime's imports and hooks set to "[import] X" / "[rt] X" / "[gpu] X"
// while they run) and the function containing ctx.lr (the return address of
// the last call made: the caller's side of the picture).
//
// lastFn stays on a function after it returns until the caller enters
// another one, so "self" time leans towards small leaf functions; the lr
// column shows which functions those calls come from. For the save/restore
// register helpers (__savegpr / __restgprlr ...), which every function calls
// at its start and end, the lr function is used instead.
//
// Every 10 s a report is appended to USRDIR/hybrid_prof.txt: per thread, the
// share of samples it was waiting in an import, and the top entries.
#include "rt.h"
#include "threads.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <algorithm>
#include <vector>
#ifdef __PPU__
#include <sys/thread.h>
#include <sys/systime.h>
#include <unistd.h>
#endif

namespace rt {

#ifdef __PPU__
const char* const kRoot = "/dev_hdd0/game/" HYBRID_TITLE_ID "/USRDIR/";
#else
const char* const kRoot = "./";
#endif

namespace {

const int kSlots = 64;            // = threads.cpp kMaxThreads
const int kTable = 1024;          // entries per thread and table (power of 2)
const uint32_t kPeriodUs = 1000;
const uint32_t kReportUs = 10u * 1000 * 1000;

// key: a name pointer, or kFnTag | guest function address
const uint64_t kFnTag = 0xF000000000000000ull;

struct Entry { uint64_t key; uint32_t count; };

struct Table
{
    Entry e[kTable];
    uint32_t overflow;
    void clear() { memset(this, 0, sizeof(*this)); }
    void add(uint64_t key)
    {
        uint32_t h = uint32_t((key ^ (key >> 29)) * 2654435761u) & (kTable - 1);
        for (int probe = 0; probe < 64; probe++, h = (h + 1) & (kTable - 1))
        {
            if (e[h].key == key) { e[h].count++; return; }
            if (!e[h].key) { e[h].key = key; e[h].count = 1; return; }
        }
        overflow++;
    }
};

struct ThreadProfile
{
    uint32_t id;          // guest thread id this slot is counting for
    uint32_t samples;
    uint32_t waiting;     // samples in a blocking import
    Table self, caller;
};

ThreadProfile* s_prof = 0;
std::vector<uint32_t> s_funcs;   // guest function starts, sorted
uint32_t s_totalSamples = 0;

uint32_t functionAt(uint32_t addr)
{
    if (s_funcs.empty() || addr < s_funcs[0]) return 0;
    std::vector<uint32_t>::iterator it = std::upper_bound(s_funcs.begin(), s_funcs.end(), addr);
    return *(it - 1);
}

bool isRegisterHelper(const char* fn)
{
    // "__imp____savegpr_14", "__imp____restgprlr_29", "__imp____savefpr_14_2", ...
    return fn && !strncmp(fn, "__imp____", 9) &&
        (!strncmp(fn + 9, "save", 4) || !strncmp(fn + 9, "rest", 4));
}

// imports that block (their samples count as waiting, not working)
bool isWait(const char* name)
{
    static const char* const waits[] = {
        "[import] KeWaitForSingleObject", "[import] NtWaitForSingleObjectEx",
        "[import] KeWaitForMultipleObjects", "[import] NtWaitForMultipleObjectsEx",
        "[import] NtSignalAndWaitForSingleObjectEx", "[import] KeDelayExecutionThread",
        "[import] NtYieldExecution", "[import] RtlEnterCriticalSection",
        "[import] KfAcquireSpinLock", "[import] KeAcquireSpinLockAtRaisedIrql",
        "[import] XAudioSubmitRenderDriverFrame", "[gpu] idle",
        "[rt] vblank: sleeping", "[rt] gfx: waiting for the RSX", 0 };
    for (int i = 0; waits[i]; i++)
        if (!strcmp(name, waits[i])) return true;
    return false;
}

void sample()
{
    const int n = std::min(guestThreadSlots(), kSlots);
    for (int i = 0; i < n; i++)
    {
        GuestThread* g = guestThreadAt(i);
        if (!g || !g->running || g->finished || g->suspended) continue;
        const char* fn = g->ctx.lastFn;
        if (!fn) continue;
        ThreadProfile& p = s_prof[i];
        if (p.id != g->id) { p.self.clear(); p.caller.clear(); p.samples = p.waiting = 0; p.id = g->id; }
        const uint32_t lr = uint32_t(g->ctx.lr);
        const uint32_t lrFn = functionAt(lr);
        p.samples++;
        if (fn[0] == '[' && isWait(fn)) p.waiting++;
        if (isRegisterHelper(fn) && lrFn) p.self.add(kFnTag | lrFn);
        else p.self.add(uint64_t(uintptr_t(fn)));
        if (lrFn) p.caller.add(kFnTag | lrFn);
    }
    s_totalSamples++;
}

void name(uint64_t key, char* buf, size_t size)
{
    if ((key & kFnTag) == kFnTag) snprintf(buf, size, "sub_%08X", uint32_t(key));
    else
    {
        const char* s = (const char*)uintptr_t(key);
        if (!strncmp(s, "__imp__", 7)) s += 7;
        snprintf(buf, size, "%s", s);
    }
}

void printTop(FILE* f, const Table& t, uint32_t total, int count, const char* title)
{
    std::vector<Entry> v;
    for (int i = 0; i < kTable; i++)
        if (t.e[i].key) v.push_back(t.e[i]);
    std::sort(v.begin(), v.end(), [](const Entry& a, const Entry& b) { return a.count > b.count; });
    fprintf(f, "    %s:\n", title);
    for (int i = 0; i < (int)v.size() && i < count; i++)
    {
        if (v[i].count * 200 < total) break;   // under 0.5%
        char buf[96];
        name(v[i].key, buf, sizeof(buf));
        fprintf(f, "      %5.1f%%  %s\n", 100.0 * v[i].count / total, buf);
    }
    if (t.overflow) fprintf(f, "      (%u samples didn't fit the table)\n", t.overflow);
}

void report(uint32_t seconds)
{
    char path[256];
    snprintf(path, sizeof(path), "%shybrid_prof.txt", kRoot);
    FILE* f = fopen(path, "a");
    if (!f) return;
    fprintf(f, "=== %u s: %u samples (1 ms apart), heap %u KB, gpu %s\n", seconds, s_totalSamples, heapUsed() >> 10, gpuStatus());
    const int n = std::min(guestThreadSlots(), kSlots);
    for (int i = 0; i < n; i++)
    {
        ThreadProfile& p = s_prof[i];
        if (p.samples < 50) continue;
        const uint32_t working = p.samples - p.waiting;
        fprintf(f, "  thread %u: %u samples, %.0f%% waiting, %.0f%% working\n", p.id, p.samples,
            100.0 * p.waiting / p.samples, 100.0 * working / p.samples);
        if (working * 20 >= p.samples || p.samples - p.waiting > 200)
        {
            printTop(f, p.self, p.samples, 30, "where (last function entered)");
            printTop(f, p.caller, p.samples, 15, "calling from (function holding lr)");
        }
        else
            printTop(f, p.self, p.samples, 4, "where");
    }
    fprintf(f, "\n");
    fclose(f);
    for (int i = 0; i < kSlots; i++) { s_prof[i].self.clear(); s_prof[i].caller.clear(); s_prof[i].samples = s_prof[i].waiting = 0; }
    s_totalSamples = 0;
}

#ifdef __PPU__
void profilerEntry(void*)
{
    uint64_t start = sysGetSystemTime(), last = start;
    for (;;)
    {
        usleep(kPeriodUs);
        sample();
        const uint64_t now = sysGetSystemTime();
        if (now - last >= kReportUs)
        {
            report(uint32_t((now - start) / 1000000));
            last = sysGetSystemTime();
        }
    }
}
#endif

} // namespace

void startProfiler()
{
    char path[256];
    snprintf(path, sizeof(path), "%sprofile", kRoot);
    FILE* f = fopen(path, "rb");
    if (!f) return;
    fclose(f);
    s_prof = (ThreadProfile*)calloc(kSlots, sizeof(ThreadProfile));
    if (!s_prof) { log("profiler: out of memory"); return; }
    for (PPCFuncMapping* m = PPCFuncMappings; m->host; ++m)
        s_funcs.push_back(uint32_t(m->guest));
    std::sort(s_funcs.begin(), s_funcs.end());
    snprintf(path, sizeof(path), "%shybrid_prof.txt", kRoot);
    if (FILE* o = fopen(path, "w")) { fprintf(o, "profile: %u functions; a report every 10 s\n\n", (unsigned)s_funcs.size()); fclose(o); }
#ifdef __PPU__
    sys_ppu_thread_t id;
    char tname[] = "profiler";
    // above the game's threads and the snapshot thread
    if (sysThreadCreate(&id, profilerEntry, 0, 150, 64u << 10, 0, tname) != 0)
        log("profiler: can't create its thread");
    else
#endif
        log("profiler on: USRDIR/hybrid_prof.txt every 10 s");
}

} // namespace rt
