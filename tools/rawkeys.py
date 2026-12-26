#!/usr/bin/env python3
"""原始 evdev 事件记录器。

用途：不依赖 SDL/GLFW/太极，直接读出各个 /dev/input/event* 上报的
原始按键与坐标轴事件，用来确认“某个物理按键到底有没有被内核识别”。

用法：
    python3 rawkeys.py [秒数]

需要当前用户能读 /dev/input/event*（已加入 input 组即可）。
"""
import os
import select
import struct
import sys
import time


def main() -> int:
    seconds = float(sys.argv[1]) if len(sys.argv) > 1 else 90.0

    paths = {}
    for i in range(8):
        p = f"/dev/input/event{i}"
        try:
            paths[os.open(p, os.O_RDONLY | os.O_NONBLOCK)] = p
        except OSError:
            pass

    if not paths:
        print("没有可读的 /dev/input/event*（检查 input 组权限）")
        return 1

    print("监听：", list(paths.values()), flush=True)
    end = time.time() + seconds
    while time.time() < end:
        ready, _, _ = select.select(list(paths), [], [], 0.5)
        for fd in ready:
            data = os.read(fd, 8192)
            # struct input_event 在 64 位平台上固定 24 字节
            for off in range(0, len(data), 24):
                chunk = data[off:off + 24]
                if len(chunk) < 24:
                    break
                _sec, _usec, typ, code, val = struct.unpack("llHHi", chunk)
                if typ == 1:  # EV_KEY
                    print(f"{paths[fd]} 按键 code={code} 值={val}", flush=True)
                elif typ == 3:  # EV_ABS
                    print(f"{paths[fd]} 轴   code={code} 值={val}", flush=True)
    print("结束", flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
