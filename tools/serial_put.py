#!/usr/bin/env python3
"""Copy a file to the device over the serial console using base64.

Usage: serial_put.py LOCAL REMOTE [--port /dev/tty.usbmodemXXXX] [--baud 921600]

The target side needs busybox base64 and gzip.  Large files are gzipped on
the host and expanded on the device.  The USB gadget console accepts much
higher rates than 115200, which is the default here.
"""
import argparse
import base64
import glob
import gzip
import time

import serial


def pick_port():
    ports = sorted(glob.glob('/dev/tty.usbmodem*'))
    if not ports:
        raise SystemExit('no /dev/tty.usbmodem* found')
    return ports[0]


def send_cmd(ser, cmd, wait=0.4):
    ser.write(cmd.encode() + b'\r\n')
    time.sleep(wait)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('local')
    ap.add_argument('remote')
    ap.add_argument('--port')
    ap.add_argument('--baud', type=int, default=921600)
    ap.add_argument('--chunk', type=int, default=2048)
    ap.add_argument('--no-gzip', action='store_true')
    args = ap.parse_args()

    raw = open(args.local, 'rb').read()
    use_gzip = (not args.no_gzip) and len(raw) > 32768
    payload = gzip.compress(raw, 9) if use_gzip else raw
    data = base64.b64encode(payload)
    port = args.port or pick_port()
    ser = serial.Serial(port, args.baud, timeout=0.2, write_timeout=10)
    time.sleep(0.4)
    ser.reset_input_buffer()

    tmp = args.remote + '.b64'
    send_cmd(ser, 'stty -echo', 0.3)
    send_cmd(ser, f'rm -f {tmp} {args.remote}', 0.3)
    send_cmd(ser, f'base64 -d > {tmp}', 0.3)

    for off in range(0, len(data), args.chunk):
        ser.write(data[off:off + args.chunk] + b'\n')
        time.sleep(0.001)

    # EOF on the base64 decoder (canonical tty).
    time.sleep(0.3)
    ser.write(b'\x04')
    time.sleep(0.5)

    if use_gzip:
        finish = (f'gzip -d -c {tmp} > {args.remote} && rm -f {tmp}; '
                  f'stty echo; sync; ls -l {args.remote}')
    else:
        finish = f'mv {tmp} {args.remote}; stty echo; sync; ls -l {args.remote}'
    send_cmd(ser, finish, 0.6)

    out = b''
    end = time.time() + 8
    while time.time() < end:
        chunk = ser.read(4096)
        if chunk:
            out += chunk
            if b'~ #' in out:
                break
        else:
            time.sleep(0.05)
    print(out.decode('utf-8', 'replace')[-2000:])
    ser.close()


if __name__ == '__main__':
    main()
