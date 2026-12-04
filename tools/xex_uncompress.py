#!/usr/bin/env python3
"""Turn a decrypted XEX with basic compression into a decrypted, uncompressed
one (XenonAnalyse and XenonRecomp read uncompressed XEXs).
usage: xex_uncompress.py default_dec.xex default_plain.xex"""
import struct
import sys

sys.path.insert(0, __import__("os").path.dirname(__file__))
from find_helpers import load_image   # noqa: E402


def main():
    src, dst = sys.argv[1], sys.argv[2]
    data = open(src, "rb").read()
    image = load_image(data)
    pe = struct.unpack(">I", data[8:12])[0]
    n = struct.unpack(">I", data[20:24])[0]
    hdr = dict(struct.unpack(">II", data[24 + i * 8:32 + i * 8]) for i in range(n))
    fo = hdr[0x3FF]
    head = bytearray(data[:pe])
    # file format info: keep the size field, set encryption 0, compression 0
    struct.pack_into(">HH", head, fo + 4, 0, 0)
    open(dst, "wb").write(bytes(head) + image)
    print("%s: %d bytes of image, uncompressed" % (dst, len(image)))


if __name__ == "__main__":
    main()
