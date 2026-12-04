#pragma once
#include "rt.h"

namespace rt {

struct alignas(64) GuestThread
{
    PPCContext ctx;
    uint32_t entry = 0;
    uint32_t id = 0;
    uint32_t stackBase = 0, stackSize = 0;
    uint32_t pcr = 0;            // guest address r13 points to
    uint32_t tlsData = 0;        // static TLS block
    uint32_t threadObject = 0;   // also the thread's handle
    uint32_t tlsSlots[64] = {};  // KeTlsGetValue / KeTlsSetValue
    volatile uint64_t hostThread = 0;
    volatile bool running = false;
    volatile bool suspended = false;
    volatile bool finished = false;
};

uint32_t startGuestThread(uint32_t entry, uint32_t r3, uint32_t r4, uint32_t stackSize, bool suspended, GuestThread** out = 0);
GuestThread* threadByObject(uint32_t object);
uint32_t currentThreadId();
void finishCurrentThread(uint32_t exitCode);
void markCurrentThreadStopped();   // just before its host thread exits
void setGraphicsInterrupt(uint32_t fn, uint32_t data);
void interruptLock();
void interruptUnlock();
void setInterruptProcessor(GuestThread* t, uint32_t cpu);
void graphicsInterrupt(uint32_t& fn, uint32_t& data);
GuestThread* adoptServiceThread(const char* name);
void callGuest(GuestThread* t, uint32_t fn, uint32_t r3, uint32_t r4);
extern volatile uint32_t g_vblankCount;
const char* gpuStatus();   // gpu.cpp
void gpuDebug();           // gpu.cpp
void gpuDumpRecent();      // gpu.cpp: the last GPU events, to the log

void spinLock(volatile uint32_t* l);
void spinUnlock(volatile uint32_t* l);
void yieldThread();
void sleepMicros(uint32_t us);

} // namespace rt
