#!/usr/bin/env python3
"""Wrap a file in a COFF object (.obj) as `extern "C" const unsigned char sk_pack_begin[]`.

    pack-coff.py <file> <out.obj> <x64|ARM64>

For Visual Studio, whose compiler can't include a binary file and takes
minutes and gigabytes over an array of megabytes. Other compilers use .incbin
(cmake/embed.cmake).
"""
import struct
import sys

MACHINES = {"x64": 0x8664, "ARM64": 0xAA64}


def main():
    src, out, arch = sys.argv[1:4]
    if arch not in MACHINES:
        sys.exit("pack-coff.py: no object format for architecture %r" % arch)
    with open(src, "rb") as f:
        data = f.read()
    raw = 20 + 40                       # file header, one section header
    symbols = raw + len(data)
    flags = 0x40000000 | 0x40 | 0x00500000   # readable, initialised data, 16-byte aligned
    name = b"sk_pack_begin\0"
    strings = struct.pack("<I", 4 + len(name)) + name
    with open(out, "wb") as f:
        f.write(struct.pack("<HHIIIHH", MACHINES[arch], 1, 0, symbols, 1, 0, 0))
        f.write(struct.pack("<8sIIIIIIHHI", b".rdata", 0, 0, len(data), raw, 0, 0, 0, 0, flags))
        f.write(data)
        # One external symbol at the section's start; its name is in the string table.
        f.write(struct.pack("<IIIhHBB", 0, 4, 0, 1, 0, 2, 0))
        f.write(strings)


if __name__ == "__main__":
    main()
