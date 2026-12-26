#!/bin/sh
# Build the fbcon gamepad tester.
#
#   ./build-gptest-tui.sh
#
# Run the binary as root on the device (it draws on /dev/tty0):
#   sudo ./gptest_tui
# Stop with: sudo pkill gptest_tui
set -eu
cd "$(dirname "$0")"
cc -O2 -o gptest_tui gptest_tui.c
echo "built: $(pwd)/gptest_tui"
