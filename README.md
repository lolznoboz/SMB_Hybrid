# Super Meat Boy: hybrid PS3 port

Runs the Xbox 360 game's own code on the PS3: `default.xex` is statically
recompiled to C++ with [XenonRecomp](https://github.com/hedge-dev/XenonRecomp),
and the 360 system calls, graphics, audio and input are replaced with PS3 code
(reusing `../SMB_PS3`'s platform layer). See `docs/HYBRID.md` for the design
and phases, `docs/IMPORTS.md` for the system functions to implement.

**No game code or data is included.** You need your own copy of the Xbox 360
game. The recompiled output is generated locally and never committed. You're also supposed to decrypt and decompress the original xex file with xextool.exe (CMD: "xextool -e u -c u default.xex")

## Phase 0: recompiler setup (WSL)

```sh
sudo apt install clang-18 cmake ninja-build
git clone --recursive https://github.com/hedge-dev/XenonRecomp ~/XenonRecomp
cd ~/XenonRecomp && cmake -B build -G Ninja -DCMAKE_C_COMPILER=clang-18 -DCMAKE_CXX_COMPILER=clang++-18 \
    -DCMAKE_BUILD_TYPE=Release && cmake --build build
```

Copy the 360 `default.xex` into `SMB_Hybrid/game/`, make a decrypted copy
with XexTool, then an uncompressed one, and find the jump tables:

```sh
xextool -e u -o game/default_dec.xex game/default.xex          # Windows
python3 tools/xex_uncompress.py game/default_dec.xex game/default_plain.xex
python3 tools/find_switches.py game/default_plain.xex recomp/smb_switch_tables.toml
cd recomp && mkdir -p out && ~/XenonRecomp/build/XenonRecomp/XenonRecomp smb.toml ~/XenonRecomp/XenonUtils/ppc_context.h
```

(XenonAnalyse finds no jump tables in this game: its patterns expect a fixed
instruction order that this game's compiler doesn't use, so
`tools/find_switches.py` does that job. The helper addresses in `smb.toml`
are already filled in, from `tools/find_helpers.py`.)

| Path | |
| --- | --- |
| `docs/` | design notes, import list |
| `recomp/smb.toml` | XenonRecomp config |
| `tools/xexinfo.py` | XEX header / import summary |
| `tools/find_helpers.py` | finds the register save/restore helpers XenonRecomp needs |
| `tools/xex_uncompress.py` | decrypted XEX -> uncompressed XEX |
| `tools/find_switches.py` | finds the switch jump tables (replaces XenonAnalyse here) |
