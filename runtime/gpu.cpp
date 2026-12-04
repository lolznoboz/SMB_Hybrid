// A "null GPU": just enough of the Xenos command processor for the 360's
// own Direct3D to run. It draws nothing (drawing goes to the PS3 renderer
// through hooks on Direct3D's output functions, later); it only consumes
// the command stream so Direct3D's waits finish:
//   - the ring buffer's read pointer follows the write pointer, and is
//     written back to the address Direct3D gave VdEnableRingBufferRPtrWriteBack
//   - register writes land in the GPU register block (0x7FC80000 + reg*4,
//     plain guest memory), with the scratch-register write-back and the
//     coherency-status handshake Direct3D polls
//   - packets that write memory (fences: MEM_WRITE, EVENT_WRITE_SHD,
//     COND_WRITE) are carried out; INTERRUPT calls the graphics interrupt
//   - indirect buffers are followed
// Packet and register numbers as in Xenia's command processor.
#include "rt.h"
#include "threads.h"
#include <string.h>
#include <vector>
#include <stdio.h>
#ifdef __PPU__
#include <sys/thread.h>
#include <unistd.h>
#endif

using namespace rt;

namespace {

const uint32_t kRegBase = 0x7FC80000u;
const uint32_t REG_CP_RB_RPTR = 0x01C4, REG_CP_RB_WPTR = 0x01C5;
const uint32_t REG_SCRATCH_UMSK = 0x01DC, REG_SCRATCH_ADDR = 0x01DD;
const uint32_t REG_SCRATCH_REG0 = 0x0578;
const uint32_t REG_COHER_STATUS_HOST = 0x0A2F;

volatile uint32_t s_ringBase = 0;      // guest address
volatile uint32_t s_ringDwords = 0;
volatile uint32_t s_writeBack = 0;     // guest address of the read-pointer copy
uint32_t s_rptr = 0;
GuestThread* s_thread = 0;
uint32_t s_packets = 0, s_unknownPhys = 0;
uint32_t s_opCount[128];              // type-3 packets seen, by opcode (diagnostics)
uint32_t s_lastFenceAddr = 0, s_lastFenceValue = 0;
volatile uint32_t s_swaps = 0;   // frames presented (swap packets run)

// the last GPU events, for the report when something goes wrong
struct GpuEvent { char kind; uint32_t a, b, c, d; };
GpuEvent s_events[256];
uint32_t s_curPacket = 0, s_curHeader = 0;   // guest address and header of the packet being run
uint32_t s_eventPos = 0;
inline void event(char kind, uint32_t a, uint32_t b = 0, uint32_t c = 0, uint32_t d = 0)
{
    GpuEvent& e = s_events[s_eventPos++ % 256];
    e.kind = kind; e.a = a; e.b = b; e.c = c; e.d = d;
}

inline uint32_t reg(uint32_t r) { return rd32(kRegBase + r * 4); }

// "physical" addresses Direct3D gives the GPU are our guest addresses with
// the top bits masked off (everything we hand out lies in 0x80000000..)
uint32_t fromPhys(uint32_t p)
{
    p &= 0x1FFFFFFFu;
    if (p >= (kArenaEnd - 0x80000000u))
    {
        if (s_unknownPhys++ < 8) log("gpu: physical address %08X outside guest memory", p);
        return 0;
    }
    return p | 0x80000000u;
}

uint32_t gpuSwap(uint32_t v, uint32_t endian)
{
    switch (endian & 3)
    {
    case 1: return ((v & 0x00FF00FFu) << 8) | ((v & 0xFF00FF00u) >> 8);   // 8 in 16
    case 2: return __builtin_bswap32(v);                                   // 8 in 32
    case 3: return (v << 16) | (v >> 16);                                  // 16 in 32
    default: return v;
    }
}

// A value the GPU writes to memory (fences, MEM_WRITE). The GPU is
// little-endian: it stores gpuSwap(value) as little-endian bytes, and the
// endian mode Direct3D picks (normally 8-in-32) makes the CPU read back the
// plain value. Our memory is big-endian, so the same bytes are the
// byte-reverse of gpuSwap(value). (Command dwords, the read-pointer copy and
// the scratch write-back are big-endian already and don't go through here.)
void gpuStore(uint32_t a, uint32_t v, uint32_t endian)
{
    wr32(a, __builtin_bswap32(gpuSwap(v, endian)));
}

void writeReg(uint32_t r, uint32_t v)
{
    if (r >= 0x8000) return;
    if (r == REG_SCRATCH_UMSK || r == REG_SCRATCH_ADDR)
    {
        event('U', r, v, s_curPacket, s_curHeader);
        static uint32_t logged = 0;
        if (logged++ < 16)
            log("gpu: %s = %08X (packet at %08X, header %08X)", r == REG_SCRATCH_UMSK ? "SCRATCH_UMSK" : "SCRATCH_ADDR",
                v, s_curPacket, s_curHeader);
    }
    wr32(kRegBase + r * 4, v);
    if (r >= REG_SCRATCH_REG0 && r < REG_SCRATCH_REG0 + 8)
    {
        const uint32_t i = r - REG_SCRATCH_REG0;
        event('S', i, v, reg(REG_SCRATCH_UMSK));
        if (reg(REG_SCRATCH_UMSK) & (1u << i))
        {
            const uint32_t a = fromPhys(reg(REG_SCRATCH_ADDR) + i * 4);
            if (a) wr32(a, v);
        }
    }
    else if (r == REG_COHER_STATUS_HOST && (v & 0x80000000u))
    {
        wr32(kRegBase + r * 4, v & ~0x80000000u);   // "flushed"
    }
}

void raiseInterrupt(uint32_t source, uint32_t cpu)
{
    uint32_t fn, data;
    graphicsInterrupt(fn, data);
    if (!fn || !s_thread) return;
    static uint32_t logged = 0;
    if (logged < 6 && data)
    {
        // Direct3D's handler calls the function at +16 of the block at
        // device+0x2A94 (scratch registers 0-7 written back there) with +20
        ++logged;
        const uint32_t blk = rd32(data + 0x2A94);
        if (validGuest(blk, 32))
            log("gpu: interrupt (cpu %u): block %08X = %08X %08X %08X %08X %08X %08X %08X %08X", cpu, blk,
                rd32(blk), rd32(blk + 4), rd32(blk + 8), rd32(blk + 12), rd32(blk + 16), rd32(blk + 20), rd32(blk + 24), rd32(blk + 28));
    }
    {
        const uint32_t blk = data ? rd32(data + 0x2A94) : 0;
        if (validGuest(blk, 32)) event('I', cpu, rd32(blk), rd32(blk + 16), rd32(blk + 20));
        else event('I', cpu, 0xFFFFFFFF);

        // Direct3D sets the callback (scratch 4/5) just before the INTERRUPT
        // and resets scratch 4 to 0BADF00D after it. Sometimes the command
        // buffer we run lacks the scratch 4/5 write, so the handler would
        // call 0BADF00D. Show the commands as they are in memory now (to
        // tell a race with the CPU from a parsing problem), then deliver the
        // last good callback instead.
        static uint32_t s_goodFn = 0, s_goodArg = 0, s_bad = 0;
        if (validGuest(blk, 32))
        {
            const uint32_t cb = rd32(blk + 16);
            if (cb - 0x820D0000u < 0x00660000u)
            {
                s_goodFn = cb;
                s_goodArg = rd32(blk + 20);
            }
            else if (s_goodFn)
            {
                if (s_bad++ < 4)
                {
                    log("gpu: interrupt with callback %08X (arg %08X); the INTERRUPT packet is at %08X; using %08X(%08X) instead",
                        cb, rd32(blk + 20), s_curPacket, s_goodFn, s_goodArg);
                    for (uint32_t row = 0; row < 4; row++)
                    {
                        const uint32_t from = s_curPacket - 0x60 + row * 0x20;
                        char buf[200];
                        int n = snprintf(buf, sizeof(buf), "  %08X:", from);
                        for (uint32_t i = 0; i < 8; i++)
                            n += snprintf(buf + n, sizeof(buf) - n, " %08X", validGuest(from + i * 4, 4) ? rd32(from + i * 4) : 0xFFFFFFFF);
                        log("%s", buf);
                    }
                    gpuDumpRecent();
                }
                wr32(blk + 16, s_goodFn);
                wr32(blk + 20, s_goodArg);
            }
        }
    }
    interruptLock();
    setInterruptProcessor(s_thread, cpu);
    callGuest(s_thread, fn, source, data);
    s_thread->ctx.lastFn = "[gpu] running commands";
    interruptUnlock();
}

void execute(uint32_t base, uint32_t dwords, bool ring, uint32_t start, uint32_t end);

// one packet at `at` (index into the buffer); returns its length in dwords
uint32_t packet(uint32_t base, uint32_t size, bool ring, uint32_t at)
{
    auto rdw = [&](uint32_t i) { return rd32(base + ((ring ? (at + i) % size : at + i) * 4)); };
    const uint32_t h = rdw(0);
    ++s_packets;
    s_curPacket = base + ((ring ? at % size : at) * 4);
    s_curHeader = h;
    switch (h >> 30)
    {
    case 0:
    {
        const uint32_t count = ((h >> 16) & 0x3FFF) + 1;
        const uint32_t r0 = h & 0x7FFF;
        const bool oneReg = (h >> 15) & 1;
        for (uint32_t i = 0; i < count; i++)
            writeReg(oneReg ? r0 : r0 + i, rdw(1 + i));
        return 1 + count;
    }
    case 1:
        writeReg(h & 0x7FF, rdw(1));
        writeReg((h >> 11) & 0x7FF, rdw(2));
        return 3;
    case 2:
        return 1;
    default:
        break;
    }
    const uint32_t op = (h >> 8) & 0x7F;
    const uint32_t count = ((h >> 16) & 0x3FFF) + 1;
    ++s_opCount[op];
    switch (op)
    {
    case 0x3F:   // INDIRECT_BUFFER
    case 0x37:   // INDIRECT_BUFFER_PFD
    {
        const uint32_t a = fromPhys(rdw(1));
        const uint32_t n = rdw(2) & 0xFFFFF;
        event('B', a, n, op);
        if (a) execute(a, n, false, 0, n);
        break;
    }
    case 0x3D:   // MEM_WRITE: address (with endian), values
    {
        const uint32_t addr = rdw(1);
        const uint32_t a = fromPhys(addr & ~3u);
        for (uint32_t i = 1; a && i < count; i++)
            gpuStore(a + (i - 1) * 4, rdw(1 + i), addr & 3);
        s_lastFenceAddr = a; s_lastFenceValue = a ? rd32(a) : 0;
        break;
    }
    case 0x58:   // EVENT_WRITE_SHD: initiator, address, value
    {
        const uint32_t addr = rdw(2);
        const uint32_t a = fromPhys(addr & ~3u);
        if (a) gpuStore(a, rdw(3), addr & 3);
        s_lastFenceAddr = a; s_lastFenceValue = a ? rd32(a) : 0;
        break;
    }
    case 0x45:   // COND_WRITE: wait info, poll addr, ref, mask, write addr, write data
    {
        const uint32_t addr = rdw(5);
        const uint32_t a = fromPhys(addr & ~3u);
        if (a && count >= 6) gpuStore(a, rdw(6), addr & 3);
        break;
    }
    case 0x21:   // REG_RMW: reg, and-mask, or-mask
    {
        const uint32_t r = rdw(1) & 0x1FFF;
        writeReg(r, (reg(r) & rdw(2)) | rdw(3));
        break;
    }
    case 0x64:   // our "swap" packet, written by VdSwap: a frame is done
    {
        // the real GPU flips at a vblank, which is what holds the game to
        // 60 frames a second; without this it presents as fast as it can
        static uint32_t s_lastSwapVblank = 0;
#ifdef __PPU__
        // with the RSX renderer up, its flip already waits for the real
        // vblank (in VdSwap, on the game's thread); waiting here as well
        // stacked a second, unsynchronised 60 Hz wait on top of it
        if (!gfxPaces())
            for (uint32_t spin = 0; g_vblankCount == s_lastSwapVblank && spin < 100; spin++)
                usleep(500);
#endif
        s_lastSwapVblank = g_vblankCount;
    }
        ++s_swaps;
        event('P', rdw(2), rdw(3), s_swaps);
        break;
    case 0x54:   // INTERRUPT: one per CPU in the mask
    {
        const uint32_t mask = rdw(1);
        for (uint32_t cpu = 0; cpu < 6; cpu++)
            if (mask & (1u << cpu)) raiseInterrupt(1, cpu);
        break;
    }
    case 0x2D:   // SET_CONSTANT: type in bits 16-23, index; type 4 = registers
    {
        const uint32_t ot = rdw(1);
        const uint32_t type = (ot >> 16) & 0xFF;
        uint32_t index = ot & 0x7FF;
        static const uint32_t typeBase[5] = { 0x4000, 0x4800, 0x4900, 0x4908, 0x2000 };
        if (type <= 4)
        {
            index += typeBase[type];
            for (uint32_t i = 1; i < count; i++) writeReg(index++, rdw(1 + i));
        }
        break;
    }
    case 0x55:   // SET_CONSTANT2: register index, values
    {
        uint32_t index = rdw(1) & 0xFFFF;
        for (uint32_t i = 1; i < count; i++) writeReg(index++, rdw(1 + i));
        break;
    }
    default:     // draws, constants, waits, state: nothing to do without a GPU
        break;
    }
    return 1 + count;
}

// a packet's length in dwords, from its header alone
static uint32_t packetLength(uint32_t h)
{
    switch (h >> 30)
    {
    case 0: return 1 + ((h >> 16) & 0x3FFF) + 1;
    case 1: return 3;
    case 2: return 1;
    default: return 1 + ((h >> 16) & 0x3FFF) + 1;
    }
}

// walks the packets of words[0..n); returns where the first packet that
// runs past the end starts (n when they fit exactly)
static uint32_t checkPackets(const std::vector<uint32_t>& words, uint32_t n)
{
    uint32_t at = 0;
    while (at < n)
    {
        const uint32_t len = packetLength(words[at]);
        if (len > n - at) return at;
        at += len;
    }
    return n;
}

static void readWords(std::vector<uint32_t>& words, uint32_t base, uint32_t n)
{
    words.resize(n);
    for (uint32_t i = 0; i < n; i++) words[i] = rd32(base + i * 4);
}

// An indirect buffer whose packets don't add up to its length: show the
// packets leading up to the break, then look again a little later to tell
// commands still being written (a race with the CPU) from a packet we size
// wrongly. Returns how many dwords are safe to run.
static uint32_t checkIndirectBuffer(uint32_t base, uint32_t n)
{
    std::vector<uint32_t> words;
    readWords(words, base, n);
    const uint32_t bad = checkPackets(words, n);
    if (bad == n) return n;

    static uint32_t logged = 0;
    const bool show = logged++ < 6;
    if (show)
    {
        log("gpu: indirect buffer %08X (%u dwords) breaks at +%u (%08X, header %08X); packets before it:",
            base, n, bad, base + bad * 4, words[bad]);
        // list the last 16 packets before the break
        std::vector<uint32_t> starts;
        for (uint32_t at = 0; at < bad; at += packetLength(words[at])) starts.push_back(at);
        const size_t from = starts.size() > 16 ? starts.size() - 16 : 0;
        for (size_t i = from; i < starts.size(); i++)
        {
            const uint32_t at = starts[i];
            char buf[160];
            int k = snprintf(buf, sizeof(buf), "  +%05X %08X:", at, words[at]);
            for (uint32_t j = 1; j < 5 && at + j < n; j++) k += snprintf(buf + k, sizeof(buf) - k, " %08X", words[at + j]);
            log("%s%s", buf, packetLength(words[at]) > 5 ? " ..." : "");
        }
    }
#ifdef __PPU__
    usleep(3000);
#endif
    std::vector<uint32_t> later;
    readWords(later, base, n);
    uint32_t changed = 0, first = n;
    for (uint32_t i = 0; i < n; i++)
        if (later[i] != words[i]) { if (!changed) first = i; ++changed; }
    const uint32_t badLater = checkPackets(later, n);
    if (show)
        log("gpu:   3 ms later %u dwords had changed (first at +%u); the buffer now %s",
            changed, first, badLater == n ? "parses cleanly" : "still breaks");
    if (badLater == n) return n;   // it was still being written: run it as it is now
    return bad;                     // run the packets that fit, skip the rest
}

void execute(uint32_t base, uint32_t size, bool ring, uint32_t start, uint32_t end)
{
    if (!ring)
    {
        end = checkIndirectBuffer(base + start * 4, end - start) + start;
        if (end == start) return;
    }
    uint32_t at = start;
    uint32_t guard = 0;
    // dwords still to run; a packet that claims to run past the end means
    // we've lost the packet boundaries, so stop instead of running on into
    // whatever follows (for the ring: wrapping round into old commands)
    uint32_t left = ring ? (end + size - start) % size : end - start;
    while (left && guard++ < 1000000)
    {
        uint32_t n = packet(base, size, ring, at);
        if (n > left)
        {
            static uint32_t logged = 0;
            if (logged++ < 8)
                log("gpu: packet at %08X (header %08X) runs %u dwords past the end of its %s",
                    base + (at % size) * 4, rd32(base + (at % size) * 4), n - left, ring ? "ring batch" : "buffer");
            break;
        }
        left -= n;
        at = ring ? (at + n) % size : at + n;
    }
}

#ifdef __PPU__
void gpuMain(void*)
{
    s_thread = adoptServiceThread("gpu");
    uint32_t idle = 0;
    for (;;)
    {
        const uint32_t base = s_ringBase, size = s_ringDwords;
        if (!base || !size) { usleep(1000); continue; }
        const uint32_t wptr = reg(REG_CP_RB_WPTR) % size;
        if (wptr != s_rptr)
        {
            event('R', s_rptr, wptr);
            if (wptr < s_rptr)
            {
                // the write pointer went backwards: a wrap at the end of the
                // ring, or Direct3D restarting the ring. Show what's there.
                static uint32_t logged = 0;
                if (logged++ < 4)
                {
                    log("gpu: write pointer %u -> %u (ring %u dwords); CP_RB_RPTR reg %u, read-pointer copy %u",
                        s_rptr, wptr, size, reg(REG_CP_RB_RPTR), s_writeBack ? rd32(s_writeBack) : 0xFFFFFFFF);
                    log("  CP_RB regs 1C0-1CF: %08X %08X %08X %08X %08X %08X %08X %08X  %08X %08X %08X %08X %08X %08X %08X %08X",
                        reg(0x1C0), reg(0x1C1), reg(0x1C2), reg(0x1C3), reg(0x1C4), reg(0x1C5), reg(0x1C6), reg(0x1C7),
                        reg(0x1C8), reg(0x1C9), reg(0x1CA), reg(0x1CB), reg(0x1CC), reg(0x1CD), reg(0x1CE), reg(0x1CF));
                    for (uint32_t row = 0; row < 3; row++)
                    {
                        const uint32_t from = row == 0 ? (s_rptr >= 8 ? s_rptr - 8 : 0) : row == 1 ? s_rptr + 8 : 0;
                        char buf[200];
                        int n = snprintf(buf, sizeof(buf), "  ring[%04X]:", from);
                        for (uint32_t i = 0; i < 8; i++)
                            n += snprintf(buf + n, sizeof(buf) - n, " %08X", rd32(base + ((from + i) % size) * 4));
                        log("%s", buf);
                    }
                    char buf[200];
                    int n = snprintf(buf, sizeof(buf), "  ring[end-8]:");
                    for (uint32_t i = size - 8; i < size; i++)
                        n += snprintf(buf + n, sizeof(buf) - n, " %08X", rd32(base + i * 4));
                    log("%s", buf);
                }
            }
            s_thread->ctx.lastFn = "[gpu] running commands";
            execute(base, size, true, s_rptr, wptr);
            s_thread->ctx.lastFn = "[gpu] idle";
            s_rptr = wptr;
            writeReg(REG_CP_RB_RPTR, s_rptr);
            if (s_writeBack) wr32(s_writeBack, s_rptr);
            idle = 0;
        }
        else if (++idle > 50)
            usleep(200);
    }
}
#endif

void startGpu()
{
    static bool started = false;
    if (started) return;
    started = true;
#ifdef __PPU__
    sys_ppu_thread_t id;
    char name[] = "gpu";
    if (sysThreadCreate(&id, gpuMain, 0, 900, 256u << 10, 0, name) != 0)
        fatal("can't create the GPU thread");
#endif
}

} // namespace

// what Direct3D is waiting for: its device (the VdGlobalDevice variable),
// the fence it has issued (+0x2A9C) and the one the GPU has reached
// (*(+0x2A90)), the swap counters, and the packet types we've seen
void rt::gpuDebug()
{
    const uint32_t dev = rd32(0x80010B00u);   // xboxkrnl #446 VdGlobalDevice
    if (dev && validGuest(dev, 0x6000))
    {
        const uint32_t fp = rd32(dev + 0x2A90);
        log("gpu: device %08X: fence issued %08X, done ptr %08X = %08X, swaps %08X/%08X, flags %08X/%02X",
            dev, rd32(dev + 0x2A9C), fp, validGuest(fp, 4) ? rd32(fp) : 0xDEADDEAD,
            rd32(dev + 0x4188), rd32(dev + 0x4190), rd32(dev + 0x5E88), rd8(dev + 0x2ABD));
        log("gpu: device cmd ptrs +30 %08X +38 %08X, +2A88 owner %08X, +3B30 %08X",
            rd32(dev + 0x30), rd32(dev + 0x38), rd32(dev + 0x2A88), rd32(dev + 0x3B30));
    }
    else
        log("gpu: VdGlobalDevice = %08X", dev);
    char buf[400];
    int n = snprintf(buf, sizeof(buf), "gpu: ops");
    for (int i = 0; i < 128 && n < (int)sizeof(buf) - 16; i++)
        if (s_opCount[i]) n += snprintf(buf + n, sizeof(buf) - n, " %02X:%u", i, s_opCount[i]);
    log("%s; last fence write %08X = %08X; scratch umsk %08X addr %08X",
        buf, s_lastFenceAddr, s_lastFenceValue, reg(REG_SCRATCH_UMSK), reg(REG_SCRATCH_ADDR));
    char rb[200];
    n = snprintf(rb, sizeof(rb), "gpu: ring");
    for (uint32_t i = 0; i < 25 && s_ringBase; i++) n += snprintf(rb + n, sizeof(rb) - n, " %08X", rd32(s_ringBase + i * 4));
    log("%s", rb);
}

void rt::gpuDumpRecent()
{
    log("gpu: last events (R ring rptr->wptr, B indirect buffer addr/dwords/op, S scratch reg/value/umsk, I interrupt cpu/block+0/+16/+20, U scratch umsk(1DC)/addr(1DD) reg/value/packet/header):");
    const uint32_t end = s_eventPos;
    for (uint32_t i = end > 256 ? end - 256 : 0; i < end; i++)
    {
        const GpuEvent& e = s_events[i % 256];
        log("  %c %08X %08X %08X %08X", e.kind, e.a, e.b, e.c, e.d);
    }
}

const char* rt::gpuStatus()
{
    static char buf[96];
    snprintf(buf, sizeof(buf), "wptr %u rptr %u, %u packets, %u frames", s_ringDwords ? reg(REG_CP_RB_WPTR) : 0, s_rptr, s_packets, s_swaps);
    return buf;
}

// void VdInitializeRingBuffer(void* ring, u32 sizeLog2): size = 2^(log2+3) bytes
GUEST_IMPORT(VdInitializeRingBuffer)
{
    const uint32_t ring = ctx.r3.u32 >= 0x80000000u ? ctx.r3.u32 : fromPhys(ctx.r3.u32);
    s_ringDwords = (1u << (ctx.r4.u32 + 3)) / 4;
    s_rptr = 0;
    __sync_synchronize();
    s_ringBase = ring;
    log("gpu: ring buffer at %08X, %u dwords", ring, s_ringDwords);
    startGpu();
}

// void VdEnableRingBufferRPtrWriteBack(physical address, u32 blockLog2)
GUEST_IMPORT(VdEnableRingBufferRPtrWriteBack)
{
    s_writeBack = fromPhys(ctx.r3.u32);
    log("gpu: read pointer written back to %08X", s_writeBack);
}

GUEST_IMPORT(VdInitializeEngines) { ctx.r3.u64 = 1; }
GUEST_IMPORT(VdShutdownEngines) {}
GUEST_IMPORT(VdSetSystemCommandBufferGpuIdentifierAddress) {}
GUEST_IMPORT(VdEnableDisableClockGating) {}
GUEST_IMPORT(VdIsHSIOTrainingSucceeded) { ctx.r3.u64 = 1; }
GUEST_IMPORT(VdPersistDisplay) { ctx.r3.u64 = 0; }
GUEST_IMPORT(VdSetDisplayMode) { ctx.r3.u64 = 0; }
GUEST_IMPORT(VdCallGraphicsNotificationRoutines) { ctx.r3.u64 = 0; }
GUEST_IMPORT(KiApcNormalRoutineNop) {}

// void VdSwap(u32* buffer, fetch constant, ..., frontbuffer, format, ...)
// Direct3D leaves 64 dwords in its command buffer at `buffer` for the
// kernel to fill with the swap commands, and kicks the buffer afterwards.
// Unfilled, those dwords are whatever that memory last held, and the GPU
// runs them as commands. Fill them with one packet that covers all 64
// (as Xenia does): our own swap opcode 0x64, which the GPU thread counts as
// a presented frame (and where the PS3 renderer will present, later).
GUEST_IMPORT(VdSwap)
{
    const uint32_t buf = ctx.r3.u32;
    CHECK_GUEST("VdSwap", "buffer", buf, 64 * 4);
    frameTraceSwap();
    frameDumpSwap();
    gfxSwap();
    wr32(buf + 0, 0xC0000000u | ((63u - 1u) << 16) | (0x64u << 8));   // type 3, 63 data dwords
    wr32(buf + 4, 0x53574150u);                                        // 'SWAP'
    wr32(buf + 8, ctx.r4.u32);                                         // fetch constant (front buffer texture)
    wr32(buf + 12, ctx.r5.u32);
    for (uint32_t i = 4; i < 64; i++) wr32(buf + i * 4, 0);
    ctx.r3.u64 = 0;
}

// void VdGetSystemCommandBuffer(u32* out0, u32* out1): values Xenia gives
GUEST_IMPORT(VdGetSystemCommandBuffer)
{
    if (validGuest(ctx.r3.u32, 4)) wr32(ctx.r3.u32, 0xBEEF0000u);
    if (validGuest(ctx.r4.u32, 4)) wr32(ctx.r4.u32, 0xBEEF0001u);
}
