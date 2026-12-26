#!/usr/bin/env python3
"""检查某个输入设备是否已被独占（EVIOCGRAB）。

用途：排查“手柄有事件但应用收不到”的问题——
如果某个进程用 EVIOCGRAB 独占了设备，其他进程就读不到事件。

用法：
    sudo python3 grabcheck.py [event编号...]

不带参数时依次检查 event0..event7。
"""
import fcntl
import os
import sys

# EVIOCGRAB = _IOW('E', 0x90, int)
EVIOCGRAB = 0x40044590


def check(path: str) -> None:
    try:
        fd = os.open(path, os.O_RDONLY)
    except OSError as e:
        print(f"{path}: 打不开（{e}）")
        return
    try:
        fcntl.ioctl(fd, EVIOCGRAB, 1)
        print(f"{path}: 空闲（没有进程独占抓取）")
        fcntl.ioctl(fd, EVIOCGRAB, 0)
    except OSError as e:
        print(f"{path}: 已被独占抓取或不可读（{e}）")
    finally:
        os.close(fd)


def main() -> int:
    if len(sys.argv) > 1:
        targets = [f"/dev/input/event{n}" for n in sys.argv[1:]]
    else:
        targets = [f"/dev/input/event{n}" for n in range(8)]
    for t in targets:
        check(t)
    return 0


if __name__ == "__main__":
    sys.exit(main())
