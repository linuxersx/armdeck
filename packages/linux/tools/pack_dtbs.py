#!/usr/bin/env python3
"""Pack one or more DTB files into an Android DTBO table (dtbs.img).

LK's sd_loader.c reads this container, matches the board name against the
16-byte custom tag, and installs the selected FDT as the main DTB.

Usage:
    pack_dtbs.py -o dtbs.img apamini=path/a.dtb kpa=path/b.dtb odin3=path/c.dtb

Entry ids are assigned from 1 in argument order.  The tag is stored ASCII,
zero padded, in custom[0..15] (same layout as the existing images).
"""
import argparse
import struct
import sys

MAGIC = 0xD7B7AB1E
PAGE = 2048
HDR = 32
ENT = 32


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("-o", "--output", required=True)
    ap.add_argument("entries", nargs="+", metavar="TAG=DTB")
    args = ap.parse_args()

    entries = []
    for i, spec in enumerate(args.entries, 1):
        if "=" not in spec:
            sys.exit("bad entry (want TAG=DTB): %s" % spec)
        tag, path = spec.split("=", 1)
        tagb = tag.encode("ascii")
        if not tagb or len(tagb) > 16:
            sys.exit("tag must be 1..16 ASCII bytes: %s" % tag)
        with open(path, "rb") as f:
            data = f.read()
        if len(data) < 4 or struct.unpack(">I", data[:4])[0] != 0xD00DFEED:
            sys.exit("%s is not a DTB (bad magic)" % path)
        entries.append((tagb, i, data))

    total = HDR + ENT * len(entries) + sum(len(d) for _, _, d in entries)
    out = bytearray()
    out += struct.pack(">8I", MAGIC, total, HDR, ENT, len(entries), HDR, PAGE, 0)

    off = HDR + ENT * len(entries)
    for tagb, eid, data in entries:
        custom = tagb.ljust(16, b"\0")
        out += struct.pack(">4I", len(data), off, eid, 0)
        out += custom
        off += len(data)

    for _, _, data in entries:
        out += data

    if len(out) % PAGE:
        out += b"\0" * (PAGE - len(out) % PAGE)

    with open(args.output, "wb") as f:
        f.write(out)
    print("wrote %s: %d entries, %d bytes" % (args.output, len(entries), len(out)))


if __name__ == "__main__":
    main()
