#!/usr/bin/env python3
"""Find the register save/restore helpers XenonRecomp needs, in a decrypted
and decompressed Xbox 360 image, and print them as TOML for recomp/smb.toml.

usage: find_helpers.py <file> [load address, default 0x82000000]

<file> is either a decrypted XEX (xextool -e u -c u -o default_dec.xex
default.xex; uncompressed or basic compression) or the plain memory image
(xextool -b image.bin default.xex).
"""
import struct
import sys

# (key, byte pattern) from XenonRecomp's README
PATTERNS = [
    ("restgprlr_14_address", "e9c1ff68"),           # ld   r14, -0x98(r1)
    ("savegprlr_14_address", "f9c1ff68"),           # std  r14, -0x98(r1)
    ("restfpr_14_address",   "c9ccff70"),           # lfd  f14, -0x90(r12)
    ("savefpr_14_address",   "d9ccff70"),           # stfd f14, -0x90(r12)
    ("restvmx_14_address",   "3960fee07dcb60ce"),   # li r11,-0x120 ; lvx  v14,r11,r12
    ("savevmx_14_address",   "3960fee07dcb61ce"),   # li r11,-0x120 ; stvx v14,r11,r12
    ("restvmx_64_address",   "3960fc00100b60cb"),   # li r11,-0x400 ; lvx128  v64,r11,r12
    ("savevmx_64_address",   "3960fc00100b61cb"),   # li r11,-0x400 ; stvx128 v64,r11,r12
]


def find_all(data, pat):
    out, i = [], data.find(pat)
    while i >= 0:
        if i % 4 == 0:
            out.append(i)
        i = data.find(pat, i + 1)
    return out


def load_image(data):
    """Plain memory image from a decrypted XEX, or the file itself."""
    if data[:4] != b"XEX2":
        return data
    pe, n = struct.unpack(">I", data[8:12])[0], struct.unpack(">I", data[20:24])[0]
    hdr = dict(struct.unpack(">II", data[24 + i * 8:32 + i * 8]) for i in range(n))
    fo = hdr.get(0x3FF)
    size, enc, comp = struct.unpack(">IHH", data[fo:fo + 8])
    if enc != 0:
        sys.exit("this XEX is still encrypted: xextool -e u -c u -o default_dec.xex default.xex")
    if comp == 0:
        return data[pe:]
    if comp != 1:
        sys.exit("compression type %d: use xextool -c u (uncompressed) first" % comp)
    # basic compression: blocks of (data size, zero-fill size)
    out, src = bytearray(), pe
    for o in range(fo + 8, fo + size, 8):
        dsz, zsz = struct.unpack(">II", data[o:o + 8])
        out += data[src:src + dsz]
        out += bytes(zsz)
        src += dsz
    return bytes(out)


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 1
    data = load_image(open(sys.argv[1], "rb").read())
    base = int(sys.argv[2], 0) if len(sys.argv) > 2 else 0x82000000
    if data[:2] != b"MZ":
        print("# warning: no MZ header at the start; is this a decrypted, decompressed image?")
    for key, hexpat in PATTERNS:
        hits = find_all(data, bytes.fromhex(hexpat))
        if not hits:
            print("# %s: not found (the game may not use it; leave it out)" % key)
        elif len(hits) == 1:
            print("%s = 0x%08X" % (key, base + hits[0]))
        else:
            print("# %s: %d matches, check which is the helper:" % (key, len(hits)))
            for h in hits:
                print("#   0x%08X" % (base + h))
    # setjmp / longjmp can't be found by a fixed pattern; see docs/HYBRID.md
    return 0


if __name__ == "__main__":
    sys.exit(main())
