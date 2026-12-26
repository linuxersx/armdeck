#!/usr/bin/env python3
"""Wait for the Konkr to be powered on, then flash the BT-enabled normal image.

The device currently runs a known-good initdebug image (serial shell).
We verify the SD rootfs mounts, reboot to LK, flash boot_konkr_bt_normal.img,
then report whether the desktop came back with hci0.
"""
import glob
import os
import re
import subprocess
import sys
import time

LOG = "/Users/mizichao/armdeck/bt-recovery.log"
FB = "/Users/mizichao/commandline/adb/fastboot"
IMG = "/Users/mizichao/armdeck/kernel-7.3/out/konkr-arch/boot_konkr_bt_normal.img"
FALLBACK = "/Users/mizichao/armdeck/kernel-7.3/out/konkr-arch/boot_konkr_normal.img"
MTK_DIR = "/Users/mizichao/.cache/mtk-unlock/mtkclient"
MTK_PY = "/Users/mizichao/.cache/mtkclient-venv/bin/python"


def log(msg):
    line = f"[{time.strftime('%Y-%m-%d %H:%M:%S')}] {msg}"
    print(line, flush=True)
    with open(LOG, "a") as f:
        f.write(line + "\n")


def usb_names():
    try:
        out = subprocess.run(["ioreg", "-p", "IOUSB", "-l", "-w", "0"],
                             capture_output=True, text=True, timeout=10).stdout
    except Exception:
        return []
    return [l.split('"')[3] for l in out.splitlines() if "USB Product Name" in l]


def find_serial(wait):
    t0 = time.time()
    while time.time() - t0 < wait:
        for p in sorted(glob.glob("/dev/cu.usbmodem*")):
            try:
                import serial
                s = serial.Serial(p, 115200, timeout=0.4)
                time.sleep(0.4)
                s.read(65536)
                s.write(b"\r")
                time.sleep(0.6)
                data = s.read(65536)
                s.close()
                if data:
                    return p
            except Exception:
                pass
        time.sleep(1)
    return None


def serial_cmd(port, cmd, wait=8):
    import serial
    s = serial.Serial(port, 115200, timeout=0.3)
    time.sleep(0.3)
    for _ in range(10):
        s.read(65536)
        time.sleep(0.02)
    s.write(cmd.encode() + b"\r")
    buf = b""
    t0 = time.time()
    while time.time() - t0 < wait:
        try:
            x = s.read(65536)
        except Exception:
            break
        if x:
            buf += x
        if b"__DONE__" in buf:
            break
        time.sleep(0.05)
    s.close()
    return re.sub(rb"\x1b\][^\x07]*\x07", b"", buf).decode(errors="replace")


def fastboot_wait(seconds):
    t0 = time.time()
    while time.time() - t0 < seconds:
        d = subprocess.run([FB, "devices"], capture_output=True, text=True).stdout
        if d.strip():
            return d.split()[0]
        time.sleep(1)
    return None


def mtk_write(img):
    if not os.path.isdir(MTK_DIR):
        return False
    log("mtkclient fallback: writing boot_a")
    r = subprocess.run([MTK_PY, "mtk.py", "w", "boot_a", img],
                       cwd=MTK_DIR, capture_output=True, text=True, timeout=600)
    log("mtk write rc=%d: %s" % (r.returncode, r.stdout[-300:].replace("\n", " ")))
    subprocess.run([MTK_PY, "mtk.py", "reset"], cwd=MTK_DIR,
                   capture_output=True, text=True, timeout=60)
    return r.returncode == 0


def main():
    log("watcher started; waiting for Konkr power-on")
    # 1. Wait for the initdebug serial shell (up to 12 h).
    port = find_serial(12 * 3600)
    if not port:
        log("no serial device after 12h; giving up")
        return
    log("serial shell at %s" % port)

    # 2. Verify the SD rootfs mounts cleanly before flashing anything.
    out = serial_cmd(port, "mkdir -p /mnt; mount /dev/mmcblk1p2 /mnt; "
                           "echo MOUNT=$?; ls /mnt/sbin/init; "
                           "umount /mnt; echo UMOUNT=$?; echo __DONE__", 12)
    log("rootfs check: " + out[-400:].replace("\r", " "))
    if "MOUNT=0" not in out:
        log("rootfs mount failed; leaving device in initdebug shell")
        return

    # 3. Reboot to LK and flash the BT-enabled normal image.
    serial_cmd(port, "sync; echo 1 > /sys/devices/platform/battery/bootloader; "
                     "reboot -f", 3)
    dev = fastboot_wait(60)
    if dev:
        log("fastboot device %s; flashing %s" % (dev, IMG))
        r = subprocess.run([FB, "flash", "boot_a", IMG],
                           capture_output=True, text=True, timeout=300)
        log("fastboot flash rc=%d: %s" % (r.returncode, r.stdout.strip()[-200:]))
        subprocess.run([FB, "reboot"], capture_output=True, timeout=60)
    else:
        log("no fastboot; trying mtkclient")
        mtk_write(IMG)
        time.sleep(5)

    # 4. Wait for the desktop (serial getty) and check hci0.
    t0 = time.time()
    while time.time() - t0 < 300:
        p = find_serial(20)
        if p:
            time.sleep(8)
            # serial getty: log in (user konkr / password konkr), then inspect
            serial_cmd(p, "konkr", 2)
            serial_cmd(p, "konkr", 2)
            time.sleep(1)
            out = serial_cmd(p, "echo LOGIN_OK; ls /sys/class/bluetooth/; "
                                "dmesg | grep -iE 'BT: hci0|btbridge' | tail -5; "
                                "echo __DONE__", 8)
            log("desktop check: " + out[-600:].replace("\r", " "))
            if "hci0" not in out:
                log("WARNING: desktop up but hci0 missing")
                return
            # Install/enable BlueZ so the controller is actually usable.
            net = serial_cmd(p, "ping -c1 -W3 archlinuxarm.org >/dev/null 2>&1; "
                                "echo NET=$?; echo __DONE__", 12)
            log("network: " + net[-200:].replace("\r", " "))
            if "NET=0" in net:
                inst = serial_cmd(p, "echo konkr | sudo -S pacman -Sy --noconfirm "
                                     "bluez bluez-utils >/tmp/bt-pacman.log 2>&1; "
                                     "echo PAC=$?; tail -3 /tmp/bt-pacman.log; "
                                     "echo __DONE__", 240)
                log("pacman: " + inst[-500:].replace("\r", " "))
                en = serial_cmd(p, "echo konkr | sudo -S systemctl enable --now "
                                   "bluetooth.service >/dev/null 2>&1; sleep 3; "
                                   "bluetoothctl show | head -8; "
                                   "echo __DONE__", 30)
                log("bluez: " + en[-500:].replace("\r", " "))
                if "Controller" in en or "Powered" in en:
                    log("SUCCESS: Bluetooth is usable")
                else:
                    log("WARNING: bluez started but controller not shown")
            else:
                log("no network; bluez not installed")
            return
        names = usb_names()
        if "MT65xx Preloader" in names:
            log("device is in a boot loop; restoring fallback image")
            mtk_write(FALLBACK)
            return
        time.sleep(5)
    log("device did not come back within 5 min")


if __name__ == "__main__":
    main()
