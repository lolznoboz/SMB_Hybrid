// Audio imports: XAudio render-driver registration and XMA decoder contexts.
// Nothing is decoded or played yet; these only hand the game valid objects
// so its audio engine can initialise (as Xenia does with audio disabled).
#include "rt.h"
#include <string.h>

using namespace rt;

// XMA hardware contexts are 64 bytes; the game programs them directly.
static const uint32_t kXmaContextSize = 64;

// u32 XMACreateContext(u32* context_out)
GUEST_IMPORT(XMACreateContext)
{
    const uint32_t out = ctx.r3.u32;
    const uint32_t c = heapAlloc(kXmaContextSize, 256);
    if (!c)
    {
        log("XMACreateContext: out of memory");
        ctx.r3.u64 = 0xC0000017; // STATUS_NO_MEMORY
        return;
    }
    wr32(out, c);
    ctx.r3.u64 = 0;
}

// void XMAReleaseContext(u32 context)
GUEST_IMPORT(XMAReleaseContext)
{
    if (ctx.r3.u32)
        heapFree(ctx.r3.u32);
    ctx.r3.u64 = 0;
}

// u32 XAudioGetSpeakerConfig(u32* config_out)
GUEST_IMPORT(XAudioGetSpeakerConfig)
{
    wr32(ctx.r3.u32, 0x00010001); // stereo, as Xenia reports
    ctx.r3.u64 = 0;
}

// u32 XAudioGetVoiceCategoryVolume(u32 category, float* volume_out)
GUEST_IMPORT(XAudioGetVoiceCategoryVolume)
{
    const float one = 1.0f;
    uint32_t u;
    memcpy(&u, &one, 4);
    wr32(ctx.r4.u32, u);
    ctx.r3.u64 = 0;
}

// u32 XAudioRegisterRenderDriverClient(u32* callback, u32* driver_out)
// The callback is never invoked yet, so the game's mixer stays idle.
GUEST_IMPORT(XAudioRegisterRenderDriverClient)
{
    const uint32_t cb = ctx.r3.u32;
    log("XAudioRegisterRenderDriverClient: callback %08X (arg %08X), not driven yet",
        rd32(cb), rd32(cb + 4));
    wr32(ctx.r4.u32, 0x41550000);
    ctx.r3.u64 = 0;
}

GUEST_IMPORT(XAudioUnregisterRenderDriverClient) { ctx.r3.u64 = 0; }
GUEST_IMPORT(XAudioSubmitRenderDriverFrame) { ctx.r3.u64 = 0; }

// void* MmMapIoSpace(u32 unk, u32 physical, u32 size, u32 protect): XMA maps
// its context registers this way. Physical addresses are guest addresses here.
GUEST_IMPORT(MmMapIoSpace) { ctx.r3.u64 = ctx.r4.u32; }
