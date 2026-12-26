#!/usr/bin/env python3
"""fbcon 画面采样器（读 /dev/vcsaN 文本显存）。

用途：当某个 TUI 程序（例如 gptest_tui）画在控制台上时，
把画面里“高亮（反显）”的标签记录下来，方便远程确认按键是否被点亮。

用法：
    sudo python3 vcsa_sampler.py [秒数] [tty编号]

默认监视 tty1（/dev/vcsa1），默认采样 150 秒。
"""
import sys
import time

# 需要识别的标签（与 gptest_tui 的显示文本对应）
LABELS = ["A", "B", "X", "Y", "LB", "RB", "L2", "R2", "SELECT", "START",
          "AYA", "LC", "RC", "EQ", "UP", "DOWN", "LEFT", "RIGHT"]


def read_screen(tty: int):
    """读取一屏字符与属性，返回 [[(字符, 属性), ...], ...]"""
    data = open(f"/dev/vcsa{tty}", "rb").read()
    rows, cols = data[0], data[1]
    off = 4
    grid = []
    for r in range(rows):
        line = []
        for c in range(cols):
            ch = data[off + (r * cols + c) * 2]
            attr = data[off + (r * cols + c) * 2 + 1]
            line.append((chr(ch) if 32 <= ch < 127 else " ", attr))
        grid.append(line)
    return grid


def pressed_labels(grid):
    """找出处于反显状态、且位于 [ ... ] 内的标签"""
    found = []
    for line in grid:
        text = "".join(ch for ch, _ in line)
        for label in LABELS:
            idx = text.find(label)
            while idx != -1:
                # 标签必须紧跟在 "[" 后面
                end = idx + len(label)
                # 标签必须在 "[ ... ]" 内，且后面是空格或 "]"，避免把 "AYA" 误判成 "A"
                if (idx > 0 and text[idx - 1] == "["
                        and end < len(text) and text[end] in " ]"):
                    attrs = [line[i][1] for i in range(idx, end)]
                    # 反显时背景色半字节非 0
                    if any(a & 0x70 for a in attrs):
                        found.append(label)
                idx = text.find(label, idx + 1)
    return sorted(set(found))


def main() -> int:
    seconds = float(sys.argv[1]) if len(sys.argv) > 1 else 150.0
    tty = int(sys.argv[2]) if len(sys.argv) > 2 else 1

    prev = None
    end = time.time() + seconds
    while time.time() < end:
        try:
            cur = pressed_labels(read_screen(tty))
        except OSError as e:
            print("读取显存失败：", e, flush=True)
            time.sleep(2)
            continue
        if cur != prev:
            print(time.strftime("%H:%M:%S"), "按下：", cur, flush=True)
            prev = cur
        time.sleep(0.05)
    print("采样结束", flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
