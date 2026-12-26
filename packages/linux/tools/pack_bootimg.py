#!/usr/bin/env python3
"""Pack an Android boot image (v2) for the MT6785 LK.

The LK loads the kernel/ramdisk into the addresses from the header and then
boots the DTB appended in the v2 dtb section.  Addresses default to the
MT6785 layout used by this port.

Usage:
    pack_bootimg.py --kernel Image.gz --ramdisk initramfs.gz \\
        --dtb board.dtb -o boot.img
"""
import argparse
import os
import struct
import sys

PAGE = 2048
HDR_MAGIC = b"ANDROID!"
HDR_SIZE = 1660


def round_up(n, page=PAGE):
    return (n + page - 1) // page * page


def dtb_table(dtb):
    """把单个 FDT 包成 MTK dtb table（和 Android 原厂 boot.img 一致）。

    头/表项都是大端：magic 0xd7b7ab1e，header 32B，entry 32B，
    紧接着就是 FDT（offset 64）。LK 对 table 和无包装的裸 FDT 都能
    处理，但原厂走的是 table，这里对齐它。
    """
    hdr = struct.pack(">8I", 0xD7B7AB1E, 64 + len(dtb), 0x20, 0x20,
                      1, 0x20, PAGE, 0)
    ent = struct.pack(">8I", len(dtb), 64, 0, 0, 0, 0, 0, 0)
    return hdr + ent + dtb


def build(args):
    kernel = open(args.kernel, "rb").read()
    ramdisk = open(args.ramdisk, "rb").read()
    dtb = open(args.dtb, "rb").read() if args.dtb else b""
    dtbo = open(args.dtbo, "rb").read() if args.dtbo else b""

    if not kernel.startswith(b"\x1f\x8b") and not args.allow_uncompressed:
        print("warning: kernel does not look like gzip", file=sys.stderr)
    if dtb and struct.unpack_from(">I", dtb, 0)[0] != 0xD00DFEED:
        raise SystemExit("dtb: bad FDT magic")
    if len(kernel) + len(ramdisk) + len(dtb) + len(dtbo) + 5 * PAGE > args.max_size:
        raise SystemExit("image does not fit in %d bytes" % args.max_size)

    cmdline = args.cmdline.encode() + b"\0"
    if len(cmdline) > 512:
        raise SystemExit("cmdline too long")
    name = args.name.encode() + b"\0"

    hdr = bytearray(HDR_SIZE)
    struct.pack_into("<8sIIIIIIIIII", hdr, 0, HDR_MAGIC,
                     len(kernel), args.kernel_addr,
                     len(ramdisk), args.ramdisk_addr,
                     0, 0,
                     args.tags_addr, PAGE, 2, 0)
    hdr[48:48 + min(len(name), 16)] = name[:16]
    hdr[64:64 + len(cmdline)] = cmdline
    out = bytearray()
    out += hdr + b"\0" * (PAGE - len(hdr))
    out += kernel + b"\0" * (round_up(len(kernel)) - len(kernel))
    out += ramdisk + b"\0" * (round_up(len(ramdisk)) - len(ramdisk))
    dtbo_off = 0
    if dtbo:
        dtbo_off = len(out)
        out += dtbo + b"\0" * (round_up(len(dtbo)) - len(dtbo))
    dtb_blob = dtb_table(dtb) if (dtb and args.dtb_table) else dtb
    if dtb_blob:
        out += dtb_blob + b"\0" * (round_up(len(dtb_blob)) - len(dtb_blob))

    # v2 header: recovery_dtbo_size/offset, header_size, dtb_size/addr
    struct.pack_into("<IQIIQ", hdr, 1632, len(dtbo), dtbo_off, HDR_SIZE,
                     len(dtb_blob), args.dtb_addr)
    out[:len(hdr)] = hdr

    with open(args.output, "wb") as f:
        f.write(out)

    print("output : %s (%d bytes)" % (args.output, len(out)))
    print("kernel : %d -> 0x%08x" % (len(kernel), args.kernel_addr))
    print("ramdisk: %d -> 0x%08x" % (len(ramdisk), args.ramdisk_addr))
    print("dtbo   : %d @ 0x%x" % (len(dtbo), dtbo_off))
    print("dtb    : %d%s -> 0x%08x" % (len(dtb_blob),
          " (mtk dtb table)" if (dtb and args.dtb_table) else "", args.dtb_addr))
    print("cmdline: %s" % args.cmdline)


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--kernel", required=True)
    p.add_argument("--ramdisk", required=True)
    p.add_argument("--dtb", default="")
    p.add_argument("--dtbo", default="")
    p.add_argument("--output", "-o", required=True)
    p.add_argument("--cmdline",
                   default="bootopt=64S3,32N2,64N2 buildvariant=user "
                           "console=tty0 console=ttyGS0,115200 "
                           "loglevel=8 ignore_loglevel")
    p.add_argument("--name", default="linux")
    p.add_argument("--kernel-addr", type=lambda x: int(x, 0), default=0x40080000)
    p.add_argument("--ramdisk-addr", type=lambda x: int(x, 0), default=0x47C80000)
    p.add_argument("--tags-addr", type=lambda x: int(x, 0), default=0x4BC80000)
    p.add_argument("--dtb-addr", type=lambda x: int(x, 0), default=0x4BC80000)
    p.add_argument("--max-size", type=lambda x: int(x, 0), default=0x2000000)
    p.add_argument("--dtb-table", action="store_true",
                   help="wrap the DTB in the MTK dtb table format")
    p.add_argument("--allow-uncompressed", action="store_true")
    build(p.parse_args())


if __name__ == "__main__":
    main()
