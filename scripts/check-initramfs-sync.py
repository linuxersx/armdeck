#!/usr/bin/env python3
"""Verify that kernel modules inside an initramfs match the prebuilt module tree.

Usage: check-initramfs-sync.py <initramfs.gz> <usr/lib/modules dir>

The unified builder builds initramfs from /out/mtkqcom-modules; if the kernel
modules were rebuilt afterwards without rebuilding initramfs, the boot initramfs
keeps loading stale modules (for example the old QCOM q6apm/aw88166 audio
modules) even though rootfs /usr/lib/modules has the new files.
"""
import gzip
import hashlib
import os
import sys


def read_exact(f, n):
    buf = f.read(n)
    if len(buf) != n:
        raise EOFError("unexpected end of initramfs")
    return buf


def sha256_stream(f, n):
    h = hashlib.sha256()
    left = n
    while left:
        chunk = f.read(min(1 << 20, left))
        if not chunk:
            raise EOFError("unexpected end of cpio member")
        h.update(chunk)
        left -= len(chunk)
    return h.hexdigest()


def main():
    if len(sys.argv) != 3:
        print(__doc__.strip().splitlines()[0], file=sys.stderr)
        return 2
    initramfs, modroot = sys.argv[1], sys.argv[2]
    if not os.path.isfile(initramfs):
        print(f"missing initramfs: {initramfs}", file=sys.stderr)
        return 2
    if not os.path.isdir(modroot):
        print(f"missing module tree: {modroot}", file=sys.stderr)
        return 2

    compared = 0
    mismatched = []
    missing_local = []
    with gzip.open(initramfs, "rb") as f:
        while True:
            hdr = f.read(110)
            if not hdr:
                break
            if len(hdr) != 110 or hdr[:6] not in (b"070701", b"070702"):
                print(f"unsupported cpio header in {initramfs}", file=sys.stderr)
                return 2
            namesize = int(hdr[94:102], 16)
            filesize = int(hdr[54:62], 16)
            name = read_exact(f, namesize).rstrip(b"\0").decode("utf-8", "replace")
            name = name.lstrip("./")
            pad = (4 - ((110 + namesize) & 3)) & 3
            if pad:
                read_exact(f, pad)
            if name == "TRAILER!!!":
                break
            data_pad = (4 - (filesize & 3)) & 3
            if name.startswith("lib/modules/") and name.endswith(".ko"):
                parts = name.split("/", 3)
                if len(parts) == 4:
                    krel, rel = parts[2], parts[3]
                    local = os.path.join(modroot, krel, rel)
                    if os.path.isfile(local):
                        in_hash = sha256_stream(f, filesize)
                        with open(local, "rb") as lf:
                            local_hash = hashlib.sha256(lf.read()).hexdigest()
                        compared += 1
                        if in_hash != local_hash:
                            mismatched.append(name)
                    else:
                        missing_local.append(name)
                        f.seek(filesize, os.SEEK_CUR)
                else:
                    f.seek(filesize, os.SEEK_CUR)
            else:
                f.seek(filesize, os.SEEK_CUR)
            if data_pad:
                f.seek(data_pad, os.SEEK_CUR)

    if mismatched:
        print(f"[x] initramfs module mismatch ({len(mismatched)} files); rebuild initramfs:", file=sys.stderr)
        for n in mismatched[:20]:
            print(f"    - {n}", file=sys.stderr)
        if len(mismatched) > 20:
            print(f"    ... and {len(mismatched) - 20} more", file=sys.stderr)
        return 1
    if compared == 0:
        print(f"[x] no kernel modules found in {initramfs} to compare", file=sys.stderr)
        return 1
    print(f"[+] initramfs module sync OK ({compared} modules matched, {len(missing_local)} runtime-only skipped)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
