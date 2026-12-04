// Hybrid runtime: what the recompiled 360 code runs on.
//
// Guest memory is one arena. Layout of the guest addresses
// (PPC_GUEST_ARENA_START = 0x80000000):
//
//   0x7FC00000 .. 0x80000000   GPU register block (plain memory, see below)
//   0x80000000 .. 0x82000000   system area: thread stacks, PCRs, kernel
//                              objects the runtime hands to the game
//   0x82000000 .. image end    the 360 image (default_plain.xex), as loaded
//   image end  .. table end    indirect-call table (8 bytes per code word)
//   0x83600000 .. arena end    heap (NtAllocateVirtualMemory,
//                              MmAllocatePhysicalMemoryEx, XamAlloc)
#pragma once

#include <stdint.h>
#include <stddef.h>
#include <string>
#include "ppc_config.h"
#include "ppc_context.h"

namespace rt {

// The arena starts 4 MB below 0x80000000 so that the GPU's register block
// (0x7FC80000.., which the 360's Direct3D reads and writes directly) is
// plain, zeroed guest memory instead of whatever host memory lies there.
static const uint32_t kArenaStart = 0x7FC00000u;
static const uint32_t kSystemStart = 0x80000000u;
// kernel objects, thread control blocks, kernel variables: 8 MB is plenty
// (thread stacks come from the heap); the rest up to the image is heap too
static const uint32_t kSystemEnd = 0x80800000u;
static const uint32_t kLowHeapEnd = 0x82000000u;   // heap 2: kSystemEnd .. the image
static const uint32_t kHeapStart = 0x83600000u;
// The arena is as big as the PS3 lets us have, between kArenaMin and
// kArenaMax (textures alone run to tens of MB once menus load); g_arenaEnd
// is where it ends. kArenaHeadroom stays free for the runtime itself.
static const uint32_t kArenaMin = 112u << 20;
static const uint32_t kArenaMax = 208u << 20;
static const uint32_t kArenaHeadroom = 56u << 20;
extern uint32_t g_arenaEnd;
#define kArenaEnd (::rt::g_arenaEnd)

// PS3 time base (mftb): 79.8 MHz. The recompiled mftb reads it directly,
// so KeQueryPerformanceFrequency reports the same rate.
static const uint64_t kTimeBaseHz = 79800000ull;

extern uint8_t* g_base;          // host arena - kArenaStart (what `base` is)

inline uint8_t* host(uint32_t guest) { return g_base + guest; }
template<typename T> inline T* hostPtr(uint32_t guest) { return reinterpret_cast<T*>(g_base + guest); }
inline uint32_t guest(const void* p) { return uint32_t(reinterpret_cast<const uint8_t*>(p) - g_base); }

// guest memory reads/writes (big-endian on both sides, so plain)
inline uint32_t rd32(uint32_t a) { return *hostPtr<uint32_t>(a); }
inline uint8_t rd8(uint32_t a) { return *hostPtr<uint8_t>(a); }
inline uint16_t rd16(uint32_t a) { return *hostPtr<uint16_t>(a); }
inline void wr32(uint32_t a, uint32_t v) { *hostPtr<uint32_t>(a) = v; }
inline void wr16(uint32_t a, uint16_t v) { *hostPtr<uint16_t>(a) = v; }
inline void wr8(uint32_t a, uint8_t v) { *hostPtr<uint8_t>(a) = v; }

inline bool validGuest(uint32_t a, uint32_t size = 4) { return a >= kArenaStart && a + size <= kArenaEnd && a + size >= a; }

// memory.cpp
bool memoryInit();
uint32_t heapAlloc(uint32_t size, uint32_t align = 16);       // 0 when full
uint32_t systemAlloc(uint32_t size, uint32_t align = 16);     // stacks, kernel objects
uint32_t heapFree(uint32_t addr);                              // size freed, 0 if not an allocation
uint32_t heapSizeOf(uint32_t addr);
uint32_t heapLargestFree();
uint32_t heapUsed();
void updateTimeStamp();   // kernel.cpp: refresh KeTimeStampBundle (GetTickCount)
uint32_t heapPeak();

// loader.cpp: loads the image, fills the call table, resolves imports
bool loadImage(const char* path, uint32_t& entry);

// log.cpp
void log(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void fatal(const char* fmt, ...) __attribute__((format(printf, 1, 2), noreturn));
// imports nobody has implemented yet: logs the first few calls of each
void unimplemented(const char* name, PPCContext& ctx);
// logs the guest call stack (return addresses) from ctx
void backtrace(PPCContext& ctx);
int formatBacktrace(PPCContext& ctx, char* buf, int size);
void traceImport(const char* name, PPCContext& ctx);
extern volatile bool g_traceAll;   // log every runtime call (a debugging switch)
// Frame trace (USRDIR/trace_frame): once the game has run for a while, every
// game function entered on the thread that presents, for two frames, goes
// to USRDIR/hybrid_trace.txt. See frameTraceSwap() in log.cpp.
extern volatile bool g_frameTraceArmed;
void frameTraceSwap();   // called by VdSwap
// Draw dump (USRDIR/dump_draws, gfx_dump.cpp): one frame of the game's draw
// calls with their full render state, into USRDIR/hybrid_draws.txt
void frameDumpArm();
void frameDumpRequest();   // R3: dump the next frame too (with dump_draws)
void frameDumpSwap();    // called by VdSwap
void frameDumpDraw();
bool frameDumpActive();
void frameDumpPrintf(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void frameDumpConstants(bool pixel, PPCContext& ctx);
// gfx.cpp: the game's draws through the RSX renderer
void signalEventHandle(uint32_t handle);   // sync.cpp
void checkDebugSwitches();   // fs.cpp: trace_frame, dump_draws
void gfxInit();
void gfxSwap();
bool gfxPaces();
void gfxCheckQuit();   // exit if the system asked us to (PS button -> Quit)
void exitNow(int code); // close the log and end the process   // the RSX renderer is up (its flips hold the game to 60 Hz)
// fs.cpp: a game path ("game:\x\y.png", "x\y.png") as a file on the PS3, "" if missing
std::string hostPathFor(const std::string& guestPath);
int formatTrace(char* buf, int size);   // the last calls, oldest first
// stops with a log line + guest backtrace when an import gets a bad pointer
void badPointer(const char* import, const char* what, uint32_t addr, PPCContext& ctx) __attribute__((noreturn));
#define CHECK_GUEST(import, what, addr, size) \
    do { if (!::rt::validGuest((addr), (size))) ::rt::badPointer(import, what, (addr), ctx); } while (0)

// fs.cpp: closes a file handle; false if `h` isn't one
bool closeFileHandle(uint32_t h);

// threads.cpp (see threads.h)
struct GuestThread;
GuestThread* currentThread();
void runMainThread(uint32_t entry);
int guestThreadSlots();                 // threads.cpp: for the profiler
GuestThread* guestThreadAt(int slot);
void startProfiler();                   // profile.cpp: USRDIR/profile

} // namespace rt

// Defines an import (xboxkrnl / xam function). The generated code declares
// each one as `PPC_EXTERN_FUNC(__imp__Name)`; imports_auto.cpp gives every
// one a weak logging stub, and a GUEST_IMPORT anywhere replaces it.
// Each implemented import also leaves a line in a small ring buffer (name,
// first arguments, caller) that hybrid_last.txt shows: the last few calls
// into the runtime before a crash.
#define GUEST_IMPORT(name) \
    static void guestImpl_##name(PPCContext& __restrict ctx, uint8_t* base); \
    PPC_FUNC(__imp__##name) { ::rt::traceImport(#name, ctx); const char* const rtPrevFn = ctx.lastFn; \
        ctx.lastFn = "[import] " #name; guestImpl_##name(ctx, base); ctx.lastFn = rtPrevFn; } \
    static void guestImpl_##name(PPCContext& __restrict ctx, __attribute__((unused)) uint8_t* base)
