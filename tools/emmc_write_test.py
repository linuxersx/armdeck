#!/usr/bin/env python3
# 用途：把指定 boot 镜像刷入设备 boot_a，重启进入 initramfs，
#      然后只做一次 4KB 随机写测试，打印结果和关键内核日志。
# 说明：每次测试前后都会重启，避免上一次写失败留下的 busy 状态干扰结论。
import glob
import os
import subprocess
import sys
import time

import serial

FASTBOOT = "/Users/mizichao/commandline/adb/fastboot"
TARGET = "/dev/mmcblk0p50"   # flashinfo 分区，两台设备都是 p50


def ports():
    return sorted(glob.glob("/dev/cu.usbmodem*"))


def wait_port(timeout=120):
    end = time.time() + timeout
    while time.time() < end:
        p = ports()
        if p and os.path.exists(p[0]):
            # 等端口稳定：连续 3 次能打开
            ok = 0
            for _ in range(3):
                try:
                    s = serial.Serial(p[0], 115200, timeout=0.2)
                    s.close()
                    ok += 1
                except Exception:
                    pass
                time.sleep(1)
            if ok == 3:
                return ports()[0]
        time.sleep(2)
    return None


def serial_cmd(cmd, wait=8, prompt_timeout=60):
    """发送命令并收集输出直到出现结束标记。"""
    p = wait_port()
    if not p:
        return "<no serial port>"
    s = serial.Serial(p, 115200, timeout=0.3)
    buf = b""
    end = time.time() + prompt_timeout
    while time.time() < end:
        try:
            x = s.read(4096)
        except Exception:
            break
        if x:
            buf += x
            if b"# " in buf[-300:]:
                break
        else:
            time.sleep(0.1)
    time.sleep(0.5)
    s.write(b"\r")
    time.sleep(0.3)
    s.write((cmd + "\r").encode())
    time.sleep(wait)
    out = s.read(60000)
    s.close()
    return out.decode(errors="replace")


def enter_fastboot_and_flash(img):
    # 从 initramfs/系统里写 bootloader 标志位后重启进 fastboot
    d = ports()
    if d:
        try:
            s = serial.Serial(d[0], 115200, timeout=0.3)
            time.sleep(0.5)
            s.write(b"\r")
            time.sleep(0.3)
            s.write(b"echo 1 > /sys/devices/platform/battery/bootloader; sync; reboot -f\r")
            time.sleep(5)
            s.close()
        except Exception:
            pass
    dev = None
    for _ in range(60):
        out = subprocess.run([FASTBOOT, "devices"], capture_output=True, text=True).stdout
        if out.strip():
            dev = out.split()[0]
            break
        time.sleep(1)
    if not dev:
        print("!! 没进 fastboot")
        return False
    r = subprocess.run([FASTBOOT, "flash", "boot_a", img], capture_output=True, text=True)
    print(r.stdout.strip().splitlines()[-2:] if r.stdout else r.stderr)
    subprocess.run([FASTBOOT, "reboot"], capture_output=True, text=True)
    return True


def main():
    img = sys.argv[1]
    label = os.path.basename(img)
    print(f"=== 测试 {label} ===")
    if not enter_fastboot_and_flash(img):
        sys.exit(1)
    # 等系统起来
    time.sleep(45)
    cmd = (
        f"dmesg -c >/dev/null 2>&1; "
        f"echo TEST_WRITE; "
        f"dd if=/dev/urandom of={TARGET} bs=4096 count=1 conv=fsync 2>&1; echo RC=$?; "
        f"echo TEST_READ; "
        f"dd if={TARGET} bs=4096 count=1 2>&1 | md5sum; "
        f"echo TEST_DMESG; dmesg | tail -25; "
        f"echo TEST_END"
    )
    out = serial_cmd(cmd, wait=10)
    print(out)


if __name__ == "__main__":
    main()
