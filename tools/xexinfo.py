#!/usr/bin/env python3
"""Print an Xbox 360 XEX2's headers: load address, entry point, image size,
encryption/compression and imported libraries.   usage: xexinfo.py default.xex"""
import struct
import sys

HEADER_NAMES = {
    0x2FF: "resource info", 0x3FF: "file format info", 0x10100: "entry point",
    0x10201: "image base address", 0x103FF: "import libraries", 0x18002: "checksum/timestamp",
    0x183FF: "original PE name", 0x200FF: "static libraries", 0x20104: "TLS info",
    0x20200: "default stack size", 0x30000: "system flags", 0x40006: "execution info",
    0x40310: "game ratings", 0x40404: "LAN key", 0x405FF: "multidisc media ids",
}


def main():
    d = open(sys.argv[1], "rb").read()
    be = lambda o: struct.unpack(">I", d[o:o + 4])[0]
    magic, flags, pe, _, sec, n = struct.unpack(">4sIIIII", d[:24])
    if magic != b"XEX2":
        sys.exit("not an XEX2 file")
    print("module flags 0x%X, PE data at file offset 0x%X" % (flags, pe))
    hdr = {}
    for i in range(n):
        k, v = struct.unpack(">II", d[24 + i * 8:32 + i * 8])
        hdr[k] = v
        print("  header 0x%05X %-20s 0x%X" % (k, HEADER_NAMES.get(k, ""), v))
    print("image size 0x%X" % be(sec + 4))
    if 0x3FF in hdr:
        o = hdr[0x3FF]
        _, enc, comp = struct.unpack(">IHH", d[o:o + 8])
        print("encryption: %s, compression: %s" % (
            {0: "none", 1: "AES (retail)"}.get(enc, enc),
            {0: "none", 1: "basic", 2: "normal (LZX)", 3: "delta"}.get(comp, comp)))
    if 0x103FF in hdr:
        o = hdr[0x103FF]
        _, strsz, cnt = struct.unpack(">III", d[o:o + 12])
        names = [x.decode() for x in d[o + 12:o + 12 + strsz].split(b"\0") if x]
        o += 12 + strsz
        for _ in range(cnt):
            length = be(o)
            idx, count = struct.unpack(">HH", d[o + 0x24:o + 0x28])
            print("imports from %s: %d records" % (names[idx] if idx < len(names) else idx, count))
            o += length


if __name__ == "__main__":
    main()
