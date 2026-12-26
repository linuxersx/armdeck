#!/bin/sh
# 主机侧 adb server 假死恢复。
# 场景：设备 USB gadget/UDC 正常（macOS 仍能看到 ADB Interface），
#       但旧 adb server 的 `adb devices` 为空（常见于主机睡眠/唤醒或
#       USB 选择性挂起恢复后）。此时重启 adb server 即可。
# 用法：tools/adb-recover.sh [--force]
set -u
ADB="${ADB:-adb}"
FORCE=0
[ "${1:-}" = "--force" ] && FORCE=1

if [ "$FORCE" != 1 ]; then
    "$ADB" devices 2>/dev/null | awk 'NR>1 && $2 == "device" { found=1 } END { exit !found }' && exit 0
fi

# 确认 USB 总线上确实有 ADB interface，避免拔线时无意义重启 server。
if [ "$(uname -s)" = Darwin ]; then
    ioreg -p IOUSB -l -w0 2>/dev/null | grep -q "ADB Interface" || {
        echo "adb-recover: no ADB Interface on USB bus (device unplugged?)" >&2
        exit 1
    }
fi

echo "adb-recover: restarting adb server" >&2
"$ADB" kill-server >/dev/null 2>&1 || true
sleep 1
"$ADB" start-server >/dev/null 2>&1 || true
sleep 1
"$ADB" devices -l
