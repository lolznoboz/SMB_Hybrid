// Rtl* runtime-library imports: memory compare/fill, counted strings,
// status codes, time.
#include "rt.h"
#include <string.h>

using namespace rt;

// SIZE_T RtlCompareMemory(src1, src2, length): bytes equal from the start
GUEST_IMPORT(RtlCompareMemory)
{
    const uint8_t* a = host(ctx.r3.u32);
    const uint8_t* b = host(ctx.r4.u32);
    uint32_t n = 0;
    while (n < ctx.r5.u32 && a[n] == b[n]) ++n;
    ctx.r3.u64 = n;
}

// SIZE_T RtlCompareMemoryUlong(source, length, pattern): bytes that match
// the 32-bit pattern from the start, in whole ulongs. The heap uses it to
// check that fresh pages are zero.
GUEST_IMPORT(RtlCompareMemoryUlong)
{
    const uint32_t src = ctx.r3.u32, len = ctx.r4.u32 & ~3u, pattern = ctx.r5.u32;
    CHECK_GUEST("RtlCompareMemoryUlong", "buffer", src, len);
    uint32_t n = 0;
    while (n < len && rd32(src + n) == pattern) n += 4;
    ctx.r3.u64 = n;
}

// void RtlFillMemoryUlong(destination, length, pattern)
GUEST_IMPORT(RtlFillMemoryUlong)
{
    const uint32_t dst = ctx.r3.u32, len = ctx.r4.u32 & ~3u, pattern = ctx.r5.u32;
    CHECK_GUEST("RtlFillMemoryUlong", "buffer", dst, len);
    for (uint32_t n = 0; n < len; n += 4) wr32(dst + n, pattern);
}

// ANSI_STRING / UNICODE_STRING: u16 Length (bytes), u16 MaximumLength, u32 Buffer
GUEST_IMPORT(RtlInitAnsiString)
{
    const uint32_t s = ctx.r3.u32, src = ctx.r4.u32;
    const uint32_t len = src ? (uint32_t)strlen((const char*)host(src)) : 0;
    wr16(s, (uint16_t)len);
    wr16(s + 2, (uint16_t)(src ? len + 1 : 0));
    wr32(s + 4, src);
}

GUEST_IMPORT(RtlInitUnicodeString)
{
    const uint32_t s = ctx.r3.u32, src = ctx.r4.u32;
    uint32_t chars = 0;
    if (src) while (rd16(src + chars * 2)) ++chars;
    wr16(s, (uint16_t)(chars * 2));
    wr16(s + 2, (uint16_t)(src ? chars * 2 + 2 : 0));
    wr32(s + 4, src);
}

GUEST_IMPORT(RtlFreeAnsiString) {}

// NTSTATUS RtlUnicodeStringToAnsiString(ANSI_STRING* dst, UNICODE_STRING* src, BOOLEAN allocate)
GUEST_IMPORT(RtlUnicodeStringToAnsiString)
{
    const uint32_t dst = ctx.r3.u32, src = ctx.r4.u32;
    const uint32_t chars = rd16(src) / 2;
    uint32_t buf = rd32(dst + 4);
    if (ctx.r5.u32 & 0xFF)
    {
        buf = heapAlloc(chars + 1);
        wr32(dst + 4, buf);
        wr16(dst + 2, (uint16_t)(chars + 1));
    }
    const uint32_t max = rd16(dst + 2);
    uint32_t n = 0;
    for (; n < chars && n + 1 < max; n++)
    {
        const uint16_t c = rd16(rd32(src + 4) + n * 2);
        *host(buf + n) = c < 0x80 ? (uint8_t)c : '?';
    }
    if (n < max) *host(buf + n) = 0;
    wr16(dst, (uint16_t)n);
    ctx.r3.u64 = 0;
}

// NTSTATUS RtlUnicodeToMultiByteN(char* mb, ULONG mbMax, ULONG* written, WCHAR* uni, ULONG uniBytes)
GUEST_IMPORT(RtlUnicodeToMultiByteN)
{
    const uint32_t mb = ctx.r3.u32, max = ctx.r4.u32, pWritten = ctx.r5.u32, uni = ctx.r6.u32;
    const uint32_t chars = ctx.r7.u32 / 2;
    uint32_t n = 0;
    for (; n < chars && n < max; n++)
    {
        const uint16_t c = rd16(uni + n * 2);
        *host(mb + n) = c < 0x80 ? (uint8_t)c : '?';
    }
    if (pWritten) wr32(pWritten, n);
    ctx.r3.u64 = 0;
}

GUEST_IMPORT(RtlNtStatusToDosError)
{
    switch (ctx.r3.u32)
    {
    case 0: ctx.r3.u64 = 0; break;
    case 0xC0000017: ctx.r3.u64 = 8; break;    // no memory
    case 0xC000000F:
    case 0xC0000034: ctx.r3.u64 = 2; break;    // file not found
    case 0xC000003A: ctx.r3.u64 = 3; break;    // path not found
    case 0xC0000011: ctx.r3.u64 = 38; break;   // end of file
    case 0xC0000022: ctx.r3.u64 = 5; break;    // access denied
    case 0x00000102: ctx.r3.u64 = 1460; break; // timeout
    default: ctx.r3.u64 = 317; break;          // ERROR_MR_MID_NOT_FOUND
    }
}

// void RtlTimeToTimeFields(LARGE_INTEGER* time, TIME_FIELDS* fields)
// time: 100 ns since 1601-01-01. TIME_FIELDS: u16 year, month, day, hour,
// minute, second, milliseconds, weekday
GUEST_IMPORT(RtlTimeToTimeFields)
{
    const uint64_t t = ((uint64_t)rd32(ctx.r3.u32) << 32) | rd32(ctx.r3.u32 + 4);
    const uint32_t f = ctx.r4.u32;
    uint64_t ms = t / 10000;
    const uint32_t msec = (uint32_t)(ms % 1000); ms /= 1000;
    const uint32_t sec = (uint32_t)(ms % 60); ms /= 60;
    const uint32_t min = (uint32_t)(ms % 60); ms /= 60;
    const uint32_t hour = (uint32_t)(ms % 24);
    int64_t days = (int64_t)(ms / 24);
    const uint32_t weekday = (uint32_t)((days + 1) % 7);     // 1601-01-01 was a Monday
    // civil date from days since 1601-01-01 (proleptic Gregorian)
    int64_t z = days - 134774 + 719468;                      // days since 0000-03-01
    const int64_t era = z / 146097;
    const int64_t doe = z - era * 146097;
    const int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t y = yoe + era * 400;
    const int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const int64_t mp = (5 * doy + 2) / 153;
    const int64_t d = doy - (153 * mp + 2) / 5 + 1;
    const int64_t m = mp < 10 ? mp + 3 : mp - 9;
    if (m <= 2) ++y;
    wr16(f + 0, (uint16_t)y);
    wr16(f + 2, (uint16_t)m);
    wr16(f + 4, (uint16_t)d);
    wr16(f + 6, (uint16_t)hour);
    wr16(f + 8, (uint16_t)min);
    wr16(f + 10, (uint16_t)sec);
    wr16(f + 12, (uint16_t)msec);
    wr16(f + 14, (uint16_t)weekday);
}
