// Super Meat Boy PS3 rewrite - basic types and endian helpers.
//
// IMPORTANT: every SMB data file (gamedata.dat contents, .smbl, .tp, .itx,
// .am, .props, ...) is stored LITTLE-ENDIAN, even on Xbox 360. The 360 build
// byte-swaps on every read. The PS3 (Cell PPU) is big-endian too, so it does
// the same swap. PC/x86 hosts (used for the tools) read the data directly.
#pragma once

#include <stdint.h>
#include <stddef.h>

typedef uint8_t  u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int8_t   s8;
typedef int16_t  s16;
typedef int32_t  s32;
typedef int64_t  s64;
typedef float    f32;
typedef double   f64;

// ---- Host endianness detection -------------------------------------------
#if defined(__BIG_ENDIAN__) || defined(__PPU__) || defined(__powerpc__) || defined(_XBOX) || \
    (defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__)
#define SMB_HOST_BIG_ENDIAN 1
#else
#define SMB_HOST_BIG_ENDIAN 0
#endif

namespace smb {

inline u16 bswap16(u16 v) { return (u16)((v >> 8) | (v << 8)); }
inline u32 bswap32(u32 v)
{
    return (v >> 24) | ((v >> 8) & 0x0000FF00u) | ((v << 8) & 0x00FF0000u) | (v << 24);
}

// Convert a little-endian value from file data into host order.
inline u16 fromLE16(u16 v) { return SMB_HOST_BIG_ENDIAN ? bswap16(v) : v; }
inline u32 fromLE32(u32 v) { return SMB_HOST_BIG_ENDIAN ? bswap32(v) : v; }

// Four-character tag as the engine compares it after its swapped 32-bit read.
// The file bytes "10LT" read as a little-endian u32 give 0x544C3031.
#define SMB_FOURCC_LE(a, b, c, d) \
    ((u32)(u8)(a) | ((u32)(u8)(b) << 8) | ((u32)(u8)(c) << 16) | ((u32)(u8)(d) << 24))

} // namespace smb
