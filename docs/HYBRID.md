# Hybrid port: recompiled 360 game code + PS3 platform layer

## Idea

Run Super Meat Boy's **own** game code on the PS3 by statically recompiling
the Xbox 360 executable (`default.xex`, PowerPC) to C++ with XenonRecomp, and
replace everything that talks to 360 hardware or system software with PS3
code. Gameplay, physics, menus, AI and timing are then the original
code, 1-1. The rewrite in `SMB_PS3/` is not thrown away: its renderer, pad,
file and audio code becomes the platform layer underneath.

```
 recompiled game code (out/*.cpp, generated, never edited by hand)
   |-- calls into ------------------------------------------------------.
   |  imports: xboxkrnl / xam (~157 functions)     -> runtime/kernel     |
   |  hooked game functions: D3D, XAudio2, XInput  -> runtime/hooks      |
   v                                                                    v
 guest memory arena (one block, guest address -> host pointer)   SMB_PS3 platform layer
                                                                 (RSX renderer, pads, files, audio)
```

## Why it fits the PS3 unusually well

- Both CPUs are big-endian PowerPC with AltiVec. The recompiler's byte swaps
  (written for x86 hosts) become no-ops, and its integer and float code maps
  1-1 onto the PPU.
- The game is a light 2D game that ran at 60 fps on one or two 360 cores.
- We already know the data formats and have a working PS3 renderer.

## Problems to solve, in the order they bite

1. **Decrypting the XEX.** `default.xex` is AES-encrypted and compressed
   (`tools/xexinfo.py`). First try XenonAnalyse on it as is. If it refuses,
   make a plain copy with XexTool (`xextool -e u -c u -o default_dec.xex
   default.xex`) and point `smb.toml` at that. Keys are never stored in this
   repo.
2. **Toolchain.** XenonRecomp wants Clang 18+ on the build machine (WSL is
   fine). The *generated* code is meant for Clang too; PSL1GHT's ppu-gcc is
   GCC, so some Clang-only constructs may need a compatibility header or a
   post-processing pass. To find out early: compile a handful of generated
   files with ppu-gcc as soon as we have them.
3. **Memory.** The generated code addresses memory as `base + guestAddress`
   and expects a 4 GB reservation. The PS3 has 256 MB and no such reservation,
   so the runtime owns one arena (target: about 128 MB) and the load/store
   macros in our `ppc_context.h` translate `guestAddress - 0x80000000` into it.
   That works because every guest address the game ever sees comes from its
   image (0x82000000, 8.4 MB) or from our own allocator (heap, stacks,
   "physical" allocations). The game's real memory use has to fit; we'll measure it.
4. **Vectors.** XenonRecomp turns VMX/VMX128 into x86 intrinsics. Use SIMDe,
   which implements those intrinsics with AltiVec on PowerPC, and keep the
   recompiler's convention of reversing vector registers on load/store so the
   lane maths stays right. Optimise later if it shows in a profile.
5. **Indirect calls.** The recompiler looks up a function table placed after
   the image (`ppc_config.h`). On the PS3 that table holds 32-bit host
   pointers in its 8-byte slots, inside the arena.
6. **Graphics.** The 360's D3D is statically linked into the game and writes
   GPU packets straight into a ring buffer (the `Vd*` imports). Rather than
   emulate the GPU, hook the game's D3D entry points (device create, set
   texture/state/shaders, draw, present; addresses come from the Ghidra
   export) and send them to the PS3 renderer. The game draws 2D quads with a
   handful of shaders, so each shader maps to one Cg program.
7. **Audio.** XAudio2 is statically linked as well and expects XMA hardware.
   Hook it at the voice level (create, submit buffer, start/stop, volume) and
   play the PCM files that `tools/convert_audio.py` already makes.
8. **Kernel and Xam.** About 157 imports (`docs/IMPORTS.md`): threads, events,
   critical sections, files and memory get real implementations on lv2.
   Profiles, storage and system UI pretend there is one signed-in local
   player with one storage device. Network calls fail.

## Phases

| # | Goal | Done when |
|---|---|---|
| 0 | Tools and config | XenonAnalyse runs, `smb.toml` has every helper address |
| 1 | First recompile | `out/` is generated; a sample of files compiles with ppu-gcc |
| 2 | Runtime skeleton | arena, function table, import stubs that log; the game's entry point runs on the PS3 until it reaches its first missing piece |
| 3 | Kernel | threads, sync, files, memory: the game loads its data and reaches its main loop |
| 4 | Graphics | D3D hooks draw through the RSX: menus and levels on screen |
| 5 | Input, audio, saves | playable |
| 6 | Speed | 60 fps: recompiler optimisations, vector path, hot spots |

## Legal

This repo holds only our own code and notes. The XEX, anything decrypted
from it, the switch-table TOML and the generated C++ are translations of Team
Meat's code and stay on the developer's machine (`.gitignore`). Players
supply their own copy of the game, as with other recompilation projects.
