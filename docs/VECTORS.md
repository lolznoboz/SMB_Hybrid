# Vector code on the PS3

Super Meat Boy's 360 code uses VMX/VMX128 heavily: about 28,000 vector
instructions of 88 kinds in 726 functions (maths, animation, audio, D3D).

## Why XenonRecomp's own vector code can't be used

XenonRecomp targets little-endian PCs. It loads each 16-byte vector
*byte-reversed*, so on an x86 host lane `i` of every element size holds the
guest's element `N-1-i` with the right value, and every lane-sensitive
instruction (splats, merges, permutes, dot products, element stores) has
that reversal baked into its indices. On a big-endian host no single byte
order makes that work for bytes, halfwords and words at once.

## What the PS3 build does instead

`big_endian_host = true` (patch 3) switches every vector instruction to a
call to a `vbe_*` helper in `runtime/ppc_vector_be.h`. Registers hold the
bytes exactly as the guest has them in memory, so element `i` is element `i`
for every width and the helpers follow the PowerPC manuals directly. Scalar
code is unaffected (it only needed the byte swaps removed and the register
union laid out big-endian, in `runtime/ppc_context.h`).

The helpers are plain C++ for now. Later, the hot ones move to AltiVec
intrinsics: the PPU's VMX unit is the same IBM design as the Xenon's, so
that is both faster and closer to the original (estimate instructions,
denormal flushing).

Checked on a PC: multiply-add, 3-element dot product, `vpermwi128`,
`vrlimi128`, compare + CR6, and the float16 pack give the expected values.
Instructions with no big-endian form yet are reported by XenonRecomp
("big_endian_host: no big-endian form for ...").
