// Profiles and storage: one local player, signed in on controller 0, with
// one storage device (the hard disk, device id 1) whose saves live in
// USRDIR/save. That is what the game needs to get past "Press Start": it
// asks for a profile and then a storage device before the main menu.
#include "rt.h"
#include <string.h>

using namespace rt;

namespace {

const uint32_t kNoSuchUser = 0x525;       // ERROR_NO_SUCH_USER
const uint32_t kIoPending = 0x3E5;        // ERROR_IO_PENDING
const uint64_t kXuid = 0xE000000053424D31ull;   // an offline XUID ("SBM1")
const char* kName = "Meat Boy";
const uint32_t kDeviceId = 1;

void wr64(uint32_t a, uint64_t v) { wr32(a, (uint32_t)(v >> 32)); wr32(a + 4, (uint32_t)v); }

// XOVERLAPPED: result, length, context, event, completion routine, ...,
// extended error at +0x18. Completes the call at once.
uint32_t finish(uint32_t overlapped, uint32_t result, uint32_t length = 0)
{
    if (!overlapped || !validGuest(overlapped, 0x1C)) return result;
    wr32(overlapped + 0x00, result);
    wr32(overlapped + 0x04, length);
    wr32(overlapped + 0x18, result);
    signalEventHandle(rd32(overlapped + 0x0C));
    return kIoPending;
}

} // namespace

// u32 XamUserGetSigninState(u32 user): 1 = signed in locally
GUEST_IMPORT(XamUserGetSigninState) { ctx.r3.u64 = ctx.r3.u32 == 0 ? 1 : 0; }

// u32 XamUserGetSigninInfo(u32 user, u32 flags, X_USER_SIGNIN_INFO* info)
// info: u64 xuid, u32 flags, u32 state, u32 guest number, u32 sponsor, char name[16]
GUEST_IMPORT(XamUserGetSigninInfo)
{
    const uint32_t user = ctx.r3.u32, info = ctx.r5.u32;
    if (validGuest(info, 40)) memset(host(info), 0, 40);
    if (user != 0) { ctx.r3.u64 = kNoSuchUser; return; }
    if (validGuest(info, 40))
    {
        wr64(info + 0, kXuid);
        wr32(info + 12, 1);
        strncpy((char*)host(info + 24), kName, 15);
    }
    ctx.r3.u64 = 0;
}

// u32 XamUserGetXUID(u32 user, u32 flags, u64* xuid)
GUEST_IMPORT(XamUserGetXUID)
{
    if (ctx.r3.u32 != 0) { ctx.r3.u64 = kNoSuchUser; return; }
    if (validGuest(ctx.r5.u32, 8)) wr64(ctx.r5.u32, kXuid);
    ctx.r3.u64 = 0;
}

// u32 XamUserGetName(u32 user, char* buffer, u32 size)
GUEST_IMPORT(XamUserGetName)
{
    const uint32_t user = ctx.r3.u32, buf = ctx.r4.u32, size = ctx.r5.u32;
    if (user != 0) { ctx.r3.u64 = kNoSuchUser; return; }
    if (size && validGuest(buf, size))
    {
        memset(host(buf), 0, size);
        strncpy((char*)host(buf), kName, size - 1);
    }
    ctx.r3.u64 = 0;
}

// u32 XamUserCheckPrivilege(u32 user, u32 privilege, u32* result): allowed
GUEST_IMPORT(XamUserCheckPrivilege)
{
    if (validGuest(ctx.r5.u32, 4)) wr32(ctx.r5.u32, 1);
    ctx.r3.u64 = 0;
}

// u32 XamShowSigninUI(u32 panes, u32 flags): already signed in
GUEST_IMPORT(XamShowSigninUI) { ctx.r3.u64 = 0; }
GUEST_IMPORT(XamShowSigninUIp) { ctx.r3.u64 = 0; }

// u32 XamContentGetLicenseMask(u32* mask, XOVERLAPPED*): the full game
GUEST_IMPORT(XamContentGetLicenseMask)
{
    if (validGuest(ctx.r3.u32, 4)) wr32(ctx.r3.u32, 0xFFFFFFFF);
    ctx.r3.u64 = finish(ctx.r4.u32, 0);
}

// u32 XamShowDeviceSelectorUI(u32 user, u32 content type, u32 flags,
//                             u64 bytes wanted, u32* device id, XOVERLAPPED*)
GUEST_IMPORT(XamShowDeviceSelectorUI)
{
    const uint32_t out = ctx.r7.u32, overlapped = ctx.r8.u32;
    log("xam: device selector (user %u, content type %X) -> the hard disk (device %u)",
        ctx.r3.u32, ctx.r4.u32, kDeviceId);
    if (validGuest(out, 4)) wr32(out, kDeviceId);
    ctx.r3.u64 = finish(overlapped, 0);
}

// u32 XamContentGetDeviceState(u32 device, XOVERLAPPED*)
GUEST_IMPORT(XamContentGetDeviceState)
{
    ctx.r3.u64 = finish(ctx.r4.u32, ctx.r3.u32 == kDeviceId ? 0 : 0x48F);
}

// u32 XamContentGetDeviceData(u32 device, XDEVICE_DATA* data)
// data: u32 id, u32 type, u64 total bytes, u64 free bytes, wchar name[28]
GUEST_IMPORT(XamContentGetDeviceData)
{
    const uint32_t d = ctx.r4.u32;
    if (ctx.r3.u32 != kDeviceId) { ctx.r3.u64 = 0x48F; return; }
    if (validGuest(d, 0x50))
    {
        memset(host(d), 0, 0x50);
        wr32(d + 0, kDeviceId);
        wr32(d + 4, 1);                       // hard disk
        wr64(d + 8, 4ull << 30);
        wr64(d + 16, 2ull << 30);
        const char* name = "Hard Drive";
        for (int i = 0; name[i]; i++) wr16(d + 24 + i * 2, (uint8_t)name[i]);
    }
    ctx.r3.u64 = 0;
}

// u32 XamContentCreateEx(u32 user, const char* root, XCONTENT_DATA* data,
//     u32 flags, u32* disposition, u32* license mask, u32 cache size,
//     u64 content size, XOVERLAPPED*)
// The root ("save") becomes a drive the game opens files on; ours always is
// USRDIR/save, so there's nothing to mount.
GUEST_IMPORT(XamContentCreateEx)
{
    const uint32_t root = ctx.r4.u32, disp = ctx.r7.u32, lic = ctx.r8.u32;
    const uint32_t overlapped = rd32(ctx.r1.u32 + 0x54);   // 9th argument, on the stack
    static uint32_t logged = 0;
    if (logged++ < 4)
        log("xam: content create \"%s\" (flags %X) -> USRDIR/save",
            validGuest(root, 1) ? (const char*)host(root) : "?", ctx.r6.u32);
    if (validGuest(disp, 4)) wr32(disp, 2);    // opened (1 would be "created")
    if (validGuest(lic, 4)) wr32(lic, 0xFFFFFFFF);
    ctx.r3.u64 = finish(validGuest(overlapped, 0x1C) ? overlapped : 0, 0);
}

GUEST_IMPORT(XamContentClose) { ctx.r3.u64 = finish(ctx.r4.u32, 0); }
GUEST_IMPORT(XamContentFlush) { ctx.r3.u64 = finish(ctx.r4.u32, 0); }

// u32 XamUserReadProfileSettings(u32 title id, u32 user, u32 xuid count,
//     u64* xuids, u32 setting count, u32* setting ids, u32* buffer size,
//     X_USER_READ_PROFILE_SETTINGS* buffer, XOVERLAPPED* overlapped (stack))
// The buffer: u32 count, u32 pointer to the settings, then the settings,
// 40 bytes each: u32 source (0 = default, nothing stored), u32 user index,
// u32, u32, u32 setting id, u32, then the value (type byte + data). We have
// no profile data, so every setting comes back as "not set": the game then
// uses its defaults.
GUEST_IMPORT(XamUserReadProfileSettings)
{
    const uint32_t user = ctx.r4.u32, count = ctx.r7.u32, ids = ctx.r8.u32;
    const uint32_t sizePtr = ctx.r9.u32, buf = ctx.r10.u32;
    const uint32_t overlapped = rd32(ctx.r1.u32 + 0x54);
    const uint32_t ov = validGuest(overlapped, 0x1C) ? overlapped : 0;
    const uint32_t need = 8 + count * 40;
    static uint32_t logged = 0;
    if (logged++ < 4)
        log("xam: read profile settings (user %u, %u settings, buffer %08X size %u)", user, count, buf,
            validGuest(sizePtr, 4) ? rd32(sizePtr) : 0);
    if (!validGuest(sizePtr, 4) || count > 64) { ctx.r3.u64 = finish(ov, 0x57); return; }   // invalid parameter
    if (!buf || rd32(sizePtr) < need)
    {
        wr32(sizePtr, need);
        ctx.r3.u64 = finish(ov, 0x7A);   // ERROR_INSUFFICIENT_BUFFER
        return;
    }
    if (!validGuest(buf, need) || (count && !validGuest(ids, count * 4))) { ctx.r3.u64 = finish(ov, 0x57); return; }
    memset(host(buf), 0, need);
    wr32(buf + 0, count);
    wr32(buf + 4, buf + 8);
    for (uint32_t i = 0; i < count; i++)
    {
        const uint32_t s = buf + 8 + i * 40, id = rd32(ids + i * 4);
        wr32(s + 4, user);
        wr32(s + 16, id);
        wr8(s + 24, (id >> 28) & 0xF);   // the value's type is in the id's top bits
    }
    ctx.r3.u64 = finish(ov, 0);
}

GUEST_IMPORT(XamUserWriteProfileSettings)
{
    const uint32_t overlapped = ctx.r7.u32;
    ctx.r3.u64 = finish(validGuest(overlapped, 0x1C) ? overlapped : 0, 0);
}
