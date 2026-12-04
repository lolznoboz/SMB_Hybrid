// GCC stand-ins for the Clang builtins XenonRecomp's generated code uses.
// PSL1GHT's ppu-gcc is GCC; force-include this before the generated files
// (-include runtime/ppc_compat.h).
#pragma once
#include <stdint.h>

#if !defined(__clang__)
#define __builtin_assume(x) do { if (!(x)) __builtin_unreachable(); } while (0)
static inline uint32_t __builtin_rotateleft32(uint32_t x, uint32_t n)
{ n &= 31; return n ? (x << n) | (x >> (32 - n)) : x; }
static inline uint64_t __builtin_rotateleft64(uint64_t x, uint64_t n)
{ n &= 63; return n ? (x << n) | (x >> (64 - n)) : x; }
#endif
