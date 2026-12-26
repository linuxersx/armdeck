#!/usr/bin/env python3
import logging
import os
import sys

BASE = "/Users/mizichao/armdeck"
MTKCLIENT = os.path.join(BASE, "kernel/mtkclient")
sys.path.insert(0, MTKCLIENT)

from mtk_api import init, connect  # noqa: E402
from mtkclient.Library.Partitions.gpt import GptSettings  # noqa: E402

LK = os.path.join(BASE, "LK/out/lk_fbreg2.img")
BOOT = os.path.join(BASE, "kernel/out/boot_airmini_timing.img")


def main():
    logging.basicConfig(level=logging.INFO)

    mtk = init(preloader=None, loader=None)
    # Do not let mtkclient reconnect/reset the target after the DA handshake.
    mtk.config.reconnect = False
    # Same defaults as the mtk.py CLI (ArgHandler).
    mtk.config.gpt_settings = GptSettings(0, 0, 0)

    mtk, _da = connect(mtk=mtk, directory="/tmp", loglevel=logging.INFO)
    if mtk is None:
        print("CONNECT_FAILED")
        return 1

    pagesize = mtk.config.pagesize
    _data, gpt = mtk.daloader.get_gpt()
    if gpt is None:
        print("GPT_FAILED")
        return 1

    parts = {p.name: p for p in gpt.partentries}
    required = ("lk_a", "lk_b", "boot_a", "boot_b", "misc")
    for name in required:
        if name not in parts:
            print("MISSING_PART", name, sorted(parts))
            return 1

    # misc: keep the BCB/A-B header, clear only the last 4 KiB (LK profile/guard).
    p = parts["misc"]
    misc_addr = p.sector * pagesize
    misc_len = p.sectors * pagesize
    print(f"misc: sector={p.sector} bytes={misc_len}")
    misc = mtk.daloader.readflash(
        addr=misc_addr, length=misc_len, filename="", parttype="user", display=False
    )
    if not misc or len(misc) != misc_len:
        print("MISC_READ_FAILED", len(misc) if misc else 0)
        return 1

    misc = bytearray(misc)
    misc[-0x1000:] = b"\x00" * 0x1000
    misc_path = "/tmp/misc_airmini_cleared.img"
    with open(misc_path, "wb") as f:
        f.write(misc)
    print("MISC_TAIL_CLEARED", misc_path)

    # Write boot/LK first, misc last.
    jobs = (
        ("lk_a", LK),
        ("lk_b", LK),
        ("boot_a", BOOT),
        ("boot_b", BOOT),
        ("misc", misc_path),
    )
    for name, path in jobs:
        p = parts[name]
        addr = p.sector * pagesize
        length = p.sectors * pagesize
        fsize = os.path.getsize(path)
        print(f"write {name}: sector={p.sector} part={length} file={fsize}")
        ok = mtk.daloader.writeflash(
            addr=addr, length=length, filename=path, parttype="user", display=True
        )
        print(f"write {name}: {'OK' if ok else 'FAIL'}")
        if not ok:
            return 1

    print("ALL_DONE_NO_RESET")
    return 0


if __name__ == "__main__":
    sys.exit(main())
