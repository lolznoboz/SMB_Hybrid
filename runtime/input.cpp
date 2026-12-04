// XInput through Xam: the PS3 pad on port 0 as the 360's controller 0.
// Cross = A, Circle = B, Square = X, Triangle = Y, Select = Back (the same
// mapping as the PS3 rewrite).
#include "rt.h"
#include <string.h>
#ifdef __PPU__
#include <io/pad.h>
#endif

using namespace rt;

namespace {

const uint32_t kNotConnected = 0x48F;   // ERROR_DEVICE_NOT_CONNECTED
const uint32_t kEmpty = 0x10D2;         // ERROR_EMPTY

struct Pad { bool connected; uint16_t buttons; uint8_t lt, rt; int16_t lx, ly, rx, ry; };

int16_t axis(uint16_t v, bool flip)
{
    // 0..255, centre 128, with a small dead zone
    int d = (int)v - 128;
    if (d > -12 && d < 12) d = 0;
    int s = d * 32767 / 127;
    if (flip) s = -s;
    if (s > 32767) s = 32767;
    if (s < -32768) s = -32768;
    return (int16_t)s;
}

bool readPad(Pad& p)
{
    memset(&p, 0, sizeof(p));
#ifdef __PPU__
    static bool inited = false;
    static Pad last;
    if (!inited) { ioPadInit(7); inited = true; memset(&last, 0, sizeof(last)); }
    padInfo info;
    const int gi = ioPadGetInfo(&info);
    static uint32_t s_infoLogs = 0;
    if (s_infoLogs < 3 || (gi == 0 && info.status[0] != (last.connected ? 1 : 0) && s_infoLogs < 20))
    {
        ++s_infoLogs;
        log("input: ioPadGetInfo = %d, %u connected, port 0 status %u", gi, gi == 0 ? info.connected : 0, gi == 0 ? info.status[0] : 0);
    }
    if (gi != 0 || !info.status[0]) return false;
    padData d;
    if (ioPadGetData(0, &d) != 0) return false;
    if (d.len == 0) { p = last; p.connected = true; return true; }
    uint16_t b = 0;
    if (d.BTN_UP) b |= 0x0001;
    if (d.BTN_DOWN) b |= 0x0002;
    if (d.BTN_LEFT) b |= 0x0004;
    if (d.BTN_RIGHT) b |= 0x0008;
    if (d.BTN_START) b |= 0x0010;
    if (d.BTN_SELECT) b |= 0x0020;
    if (d.BTN_L3) b |= 0x0040;
    if (d.BTN_R3) b |= 0x0080;
    if (d.BTN_L1) b |= 0x0100;
    if (d.BTN_R1) b |= 0x0200;
    if (d.BTN_CROSS) b |= 0x1000;
    if (d.BTN_CIRCLE) b |= 0x2000;
    if (d.BTN_SQUARE) b |= 0x4000;
    if (d.BTN_TRIANGLE) b |= 0x8000;
    p.connected = true;
    p.buttons = b;
    p.lt = d.BTN_L2 ? 255 : 0;
    p.rt = d.BTN_R2 ? 255 : 0;
    p.lx = axis(d.ANA_L_H, false);
    p.ly = axis(d.ANA_L_V, true);    // XInput: +y is up
    p.rx = axis(d.ANA_R_H, false);
    p.ry = axis(d.ANA_R_V, true);
    last = p;
    return true;
#else
    return false;
#endif
}

void writeGamepad(uint32_t a, const Pad& p)
{
    wr16(a + 0, p.buttons);
    wr8(a + 2, p.lt);
    wr8(a + 3, p.rt);
    wr16(a + 4, (uint16_t)p.lx);
    wr16(a + 6, (uint16_t)p.ly);
    wr16(a + 8, (uint16_t)p.rx);
    wr16(a + 10, (uint16_t)p.ry);
}

} // namespace

// u32 XamInputGetState(u32 user, u32 flags, X_INPUT_STATE* state)
// X_INPUT_STATE: u32 packet number, then the 12-byte gamepad
GUEST_IMPORT(XamInputGetState)
{
    const uint32_t user = ctx.r3.u32, out = ctx.r5.u32;
    Pad p;
    static uint32_t s_calls = 0;
    const bool ok = user == 0 && readPad(p);
    if (s_calls++ < 3 || (user == 0 && !ok && (s_calls % 600) == 0))
        log("input: XamInputGetState(user %u) -> %s", user, ok ? "pad" : "not connected");
    if (!ok) { ctx.r3.u64 = kNotConnected; return; }
    static uint32_t s_packet = 1;
    static Pad s_prev;
    if (memcmp(&p, &s_prev, sizeof(p)) != 0)
    {
        ++s_packet;
        if (p.buttons != s_prev.buttons)
        {
            if ((p.buttons & 0x80) && !(s_prev.buttons & 0x80)) frameDumpRequest();   // R3
            static uint32_t logged = 0;
            if (logged++ < 40) log("input: buttons %04X (sticks %d %d)", p.buttons, p.lx, p.ly);
        }
        s_prev = p;
    }
    if (validGuest(out, 16))
    {
        wr32(out, s_packet);
        writeGamepad(out + 4, p);
    }
    ctx.r3.u64 = 0;
}

// u32 XamInputGetCapabilities(u32 user, u32 flags, X_INPUT_CAPABILITIES* caps)
GUEST_IMPORT(XamInputGetCapabilities)
{
    const uint32_t user = ctx.r3.u32, out = ctx.r5.u32;
    Pad p;
    if (user != 0 || !readPad(p)) { ctx.r3.u64 = kNotConnected; return; }
    if (validGuest(out, 20))
    {
        memset(host(out), 0, 20);
        wr8(out + 0, 1);    // XINPUT_DEVTYPE_GAMEPAD
        wr8(out + 1, 1);    // XINPUT_DEVSUBTYPE_GAMEPAD
        Pad all;
        memset(&all, 0xFF, sizeof(all));
        writeGamepad(out + 4, all);
    }
    ctx.r3.u64 = 0;
}

GUEST_IMPORT(XamInputGetKeystrokeEx) { ctx.r3.u64 = kEmpty; }
GUEST_IMPORT(XamInputSetState) { ctx.r3.u64 = 0; }
