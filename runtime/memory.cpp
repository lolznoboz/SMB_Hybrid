// Guest memory: one host block standing in for the 360's address space.
#include "rt.h"
#include <stdlib.h>
#include <string.h>
#include <malloc.h>
#include <map>
#include <iterator>
#ifdef __PPU__
#include <sys/thread.h>
#endif

namespace rt {

static void yieldThread()
{
#ifdef __PPU__
    sysThreadYield();
#endif
}

uint8_t* g_base = 0;
uint32_t g_arenaEnd = kArenaStart;
static uint8_t* s_arena = 0;
static uint32_t s_heapTop = kHeapStart;
static uint32_t s_systemTop = kSystemStart + 0x10000;   // keep guest address 0x80000000 unused

bool memoryInit()
{
    // take the biggest arena that still leaves kArenaHeadroom for host
    // thread stacks and the runtime's own allocations
    uint32_t size = 0;
    for (uint32_t s = kArenaMax; s >= kArenaMin; s -= 4u << 20)
    {
        s_arena = (uint8_t*)memalign(0x10000, s);
        if (!s_arena) continue;
        void* spare = malloc(kArenaHeadroom);
        if (spare) { free(spare); size = s; break; }
        free(s_arena);
        s_arena = 0;
    }
    if (!s_arena)
        return false;
    memset(s_arena, 0, size);
    g_arenaEnd = kArenaStart + size;
    // base + guest lands in the arena; the subtraction wraps (see ppc_context.h)
    g_base = (uint8_t*)((uintptr_t)s_arena - (uintptr_t)kArenaStart);
    log("arena: %u MB at host %p, guest %08X..%08X", size >> 20, s_arena, kArenaStart, kArenaEnd);
    return true;
}

// a spin lock: the guest threads allocate from several host threads
static volatile int s_lock = 0;
struct Lock
{
    Lock() { while (__sync_lock_test_and_set(&s_lock, 1)) { yieldThread(); } }
    ~Lock() { __sync_lock_release(&s_lock); }
};

static uint32_t bump(uint32_t& top, uint32_t limit, uint32_t size, uint32_t align)
{
    if (align < 16) align = 16;
    const uint32_t a = (top + align - 1) & ~(align - 1);
    if (a + size < a || a + size > limit)
        return 0;
    top = a + size;
    memset(host(a), 0, size);
    return a;
}

// The game heap: first fit over a free list kept sorted by address, with
// neighbours merged on free. The 360 frees what it allocates (big temporary
// buffers while loading, for one), so a bump allocator runs out.
static std::map<uint32_t, uint32_t> s_free;    // address -> size
static std::map<uint32_t, uint32_t> s_used;    // address -> size
static uint32_t s_usedBytes = 0, s_peakBytes = 0;

static void heapInitLocked()
{
    static bool done = false;
    if (done) return;
    done = true;
    s_free[kSystemEnd] = kLowHeapEnd - kSystemEnd;   // 24 MB below the image
    s_free[kHeapStart] = kArenaEnd - kHeapStart;
}

uint32_t heapAlloc(uint32_t size, uint32_t align)
{
    if (align < 16) align = 16;
    size = (size + 15) & ~15u;
    if (!size) size = 16;
    uint32_t a = 0;
    {
        Lock l;
        heapInitLocked();
        for (auto it = s_free.begin(); it != s_free.end(); ++it)
        {
            const uint32_t fa = it->first, fs = it->second;
            const uint32_t aligned = (fa + align - 1) & ~(align - 1);
            if (aligned < fa || aligned - fa > fs || fs - (aligned - fa) < size)
                continue;
            s_free.erase(it);
            if (aligned > fa) s_free[fa] = aligned - fa;                    // front remainder
            const uint32_t tail = fs - (aligned - fa) - size;
            if (tail) s_free[aligned + size] = tail;                         // back remainder
            s_used[aligned] = size;
            s_usedBytes += size;
            if (s_usedBytes > s_peakBytes) s_peakBytes = s_usedBytes;
            a = aligned;
            break;
        }
    }
    if (!a)
    {
        log("heapAlloc: out of guest memory (%u bytes asked, %u MB used, %u MB largest free block)",
            size, s_usedBytes >> 20, heapLargestFree() >> 20);
        return 0;
    }
    memset(host(a), 0, size);
    return a;
}

// returns the size freed (0 when addr isn't the start of an allocation)
uint32_t heapFree(uint32_t addr)
{
    Lock l;
    auto u = s_used.find(addr);
    if (u == s_used.end())
        return 0;
    const uint32_t a = addr, freedSize = u->second;
    uint32_t size = freedSize;
    s_used.erase(u);
    s_usedBytes -= size;
    auto next = s_free.lower_bound(a);
    if (next != s_free.end() && a + size == next->first)        // merge with the block after
    {
        size += next->second;
        next = s_free.erase(next);
    }
    if (next != s_free.begin())                                   // and the one before
    {
        auto prev = std::prev(next);
        if (prev->first + prev->second == a)
        {
            prev->second += size;
            return freedSize;
        }
    }
    s_free[a] = size;
    return freedSize;
}

uint32_t heapSizeOf(uint32_t addr)
{
    Lock l;
    auto u = s_used.find(addr);
    return u == s_used.end() ? 0 : u->second;
}

uint32_t heapLargestFree()
{
    uint32_t m = 0;
    for (auto& f : s_free) if (f.second > m) m = f.second;
    return m;
}

uint32_t systemAlloc(uint32_t size, uint32_t align)
{
    Lock l;
    const uint32_t a = bump(s_systemTop, kSystemEnd, size, align);
    if (!a)
        log("systemAlloc: system area full (%u bytes asked)", size);
    return a;
}

uint32_t heapUsed() { return s_usedBytes; }
uint32_t heapPeak() { return s_peakBytes; }

} // namespace rt
