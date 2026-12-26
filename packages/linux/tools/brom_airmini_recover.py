#!/usr/bin/env python3
"""Recover Air Mini via BROM: clear LK misc tail, restore official Android boot.

Does NOT touch lk_a/lk_b, and does NOT send reset.
"""
import logging
import os
import sys
import time

BASE = "/Users/mizichao/armdeck"
MTKCLIENT = os.path.join(BASE, "kernel/mtkclient")
sys.path.insert(0, MTKCLIENT)

from mtk_api import init, connect  # noqa: E402
from mtkclient.Library.Partitions.gpt import GptSettings  # noqa: E402

BOOT = os.path.join(BASE, "kernel/backup/boot_b.img")  # official Air Mini Android 11
POLL_SECONDS = 240


def open_brom():
    mtk = init(preloader=None, loader=None)
    mtk.config.reconnect = False
    mtk.config.gpt_settings = GptSettings(0, 0, 0)
    mtk, _da = connect(mtk=mtk, directory="/tmp", loglevel=logging.INFO)
    return mtk


def main():
    logging.basicConfig(level=logging.INFO, format="%(asctime)s %(levelname)s %(message)s")
    print(f"polling BROM for {POLL_SECONDS}s ...", flush=True)

    deadline = time.time() + POLL_SECONDS
    mtk = None
    while time.time() < deadline:
        try:
            mtk = open_brom()
        except Exception as e:
            print(f"connect failed: {e}", flush=True)
            mtk = None
        if mtk is not None:
            break
        time.sleep(2)

    if mtk is None:
        print("NO_BROM", flush=True)
        return 2

    pagesize = mtk.config.pagesize
    _data, gpt = mtk.daloader.get_gpt()
    if gpt is None:
        print("GPT_FAILED", flush=True)
        return 3

    parts = {p.name: p for p in gpt.partentries}
    required = ("boot_a", "boot_b", "misc")
    for name in required:
        if name not in parts:
            print("MISSING_PART", name, sorted(parts), flush=True)
            return 4

    # Clear only the last 4 KiB of misc (LK profile/guard).  Keep the
    # bootloader message / A-B metadata at the beginning intact.
    p = parts["misc"]
    misc_addr = p.sector * pagesize
    misc_len = p.sectors * pagesize
    print(f"misc: sector={p.sector} bytes={misc_len}", flush=True)
    misc = mtk.daloader.readflash(
        addr=misc_addr, length=misc_len, filename="", parttype="user", display=False
    )
    if not misc or len(misc) != misc_len:
        print("MISC_READ_FAILED", len(misc) if misc else 0, flush=True)
        return 5
    misc = bytearray(misc)
    misc[-0x1000:] = b"\x00" * 0x1000
    misc_path = "/tmp/misc_airmini_cleared.img"
    with open(misc_path, "wb") as f:
        f.write(misc)
    print("MISC_TAIL_CLEARED", misc_path, flush=True)

    # Restore the official Air Mini Android boot to both slots.
    jobs = (
        ("boot_a", BOOT),
        ("boot_b", BOOT),
        ("misc", misc_path),
    )
    for name, path in jobs:
        p = parts[name]
        addr = p.sector * pagesize
        length = p.sectors * pagesize
        fsize = os.path.getsize(path)
        print(f"write {name}: sector={p.sector} part={length} file={fsize}", flush=True)
        ok = mtk.daloader.writeflash(
            addr=addr, length=length, filename=path, parttype="user", display=True
        )
        print(f"write {name}: {'OK' if ok else 'FAIL'}", flush=True)
        if not ok:
            return 6

    print("ALL_DONE_NO_RESET", flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
