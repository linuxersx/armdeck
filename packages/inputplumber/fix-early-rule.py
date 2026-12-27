#!/usr/bin/env python3
"""Fix InputPlumber v0.83.0 early udev rule template.

The early hide-event rule template contains GOTO="inputplumber_hide_%s_late",
but the matching label only exists in the separate late rule file. udev treats
GOTO as file-local, warns about the missing label and drops the line. Turn the
stray line into a comment (same byte length, no code/relocation changes).
"""
import sys

BAD = b'GOTO="inputplumber_hide_'
GOOD = b'#OTO="inputplumber_hide_'


def main() -> int:
    if len(sys.argv) != 2:
        print(f"usage: {sys.argv[0]} INPUTPLUMBER_BINARY", file=sys.stderr)
        return 2
    path = sys.argv[1]
    with open(path, "rb") as f:
        data = f.read()
    if BAD not in data:
        if GOOD in data:
            return 0
        print(f"{path}: expected InputPlumber early-rule template not found", file=sys.stderr)
        return 1
    if data.count(BAD) != 1:
        print(f"{path}: expected exactly one early-rule template, found {data.count(BAD)}", file=sys.stderr)
        return 1
    data = data.replace(BAD, GOOD, 1)
    with open(path, "wb") as f:
        f.write(data)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
