#!/bin/sh
# armdeck-probe-device.sh — 只读探测，收集驱动/固件缺口
#
# 用法（设备上，root）:
#   sh probe-device.sh
# 或（宿主机）:
#   adb push probe-device.sh /tmp/ && adb shell sh /tmp/probe-device.sh
#   adb pull /tmp/armdeck-probe-*.tar.gz
#
# 只读：不改配置、不加载模块、不写 sysfs。唯一副作用是在 /tmp 生成探测包，
# 以及 debugfs 未挂载时临时挂一次 /sys/kernel/debug。

set -u
export PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin:$PATH

STAMP=$(date +%Y%m%d-%H%M%S 2>/dev/null || echo unknown)
OUT=/tmp/armdeck-probe-$STAMP
rm -rf "$OUT"; mkdir -p "$OUT" || exit 1
S="$OUT/summary.txt"
log() { echo "$*" >>"$S"; echo "$*"; }

[ "$(id -u 2>/dev/null)" = 0 ] || log "WARN: not root; some files (dmesg/debugfs) will be missing"

MODEL=""
COMPAT=""
[ -r /proc/device-tree/model ] && MODEL=$(tr -d '\0' < /proc/device-tree/model 2>/dev/null)
[ -r /proc/device-tree/compatible ] && COMPAT=$(tr '\0' '\n' < /proc/device-tree/compatible 2>/dev/null)

# debugfs：deferred probes / gpio / clk_summary 都在这里
if [ ! -e /sys/kernel/debug/devices_deferred ]; then
    mount -t debugfs debugfs /sys/kernel/debug 2>/dev/null || true
fi

# --- 1. 系统信息 -----------------------------------------------------------
{
    date; echo; uname -a; echo; cat /etc/os-release 2>/dev/null; echo
    echo "hostname: $(hostname 2>/dev/null)"
    echo "--- model"; printf '%s\n' "$MODEL"
    echo "--- compatible"; printf '%s\n' "$COMPAT"
    echo "--- cmdline"; cat /proc/cmdline
    echo "--- uptime"; uptime
    echo "--- init-version"; cat /run/init-version 2>/dev/null
} > "$OUT/sysinfo.txt" 2>&1 || true

# --- 2. dmesg / journal / 失败项 --------------------------------------------
dmesg > "$OUT/dmesg.txt" 2>&1 || true
dmesg 2>/dev/null | grep -iE "firmware|probe|defer|error|fail|timeout|not found" \
    > "$OUT/dmesg-failures.txt" 2>&1 || true
journalctl -b --no-pager 2>/dev/null | tail -n 20000 > "$OUT/journal.txt" || true
cat /sys/kernel/debug/devices_deferred > "$OUT/deferred.txt" 2>&1 || true
cat /sys/kernel/debug/gpio > "$OUT/gpio.txt" 2>&1 || true
grep -i pcie /sys/kernel/debug/clk/clk_summary > "$OUT/clk-pcie.txt" 2>&1 || true

# --- 3. PCIe ---------------------------------------------------------------
{
    if command -v lspci >/dev/null 2>&1; then lspci -nnvv; else echo "no lspci"; fi
    for d in /sys/bus/pci/devices/*; do
        [ -e "$d" ] || continue
        echo "== $d"
        for f in vendor device class uevent current_link_speed current_link_width \
                 max_link_speed max_link_width; do
            [ -e "$d/$f" ] && { printf '%s: ' "$f"; cat "$d/$f"; }
        done
        printf 'driver: '; basename "$(readlink "$d/driver" 2>/dev/null)" 2>/dev/null
    done
} > "$OUT/pci.txt" 2>&1 || true

# --- 4. 显示 / DRM ----------------------------------------------------------
{
    cat /proc/fb 2>/dev/null
    ls -l /sys/class/drm/
    for c in /sys/class/drm/card*; do
        [ -e "$c" ] || continue
        case "$(basename "$c")" in card[0-9]*) ;; *) continue ;; esac
        echo "== $c"
        printf 'driver: '; basename "$(readlink "$c/device/driver" 2>/dev/null)" 2>/dev/null
        cat "$c/device/uevent" 2>/dev/null
    done
    for c in /sys/class/drm/card*-*; do
        [ -e "$c" ] || continue
        echo "== $(basename "$c")"
        for f in status enabled dpms modes; do
            [ -e "$c/$f" ] && { printf '%s: ' "$f"; cat "$c/$f"; }
        done
        [ -e "$c/edid" ] && { echo "edid:"; od -An -tx1 "$c/edid" 2>/dev/null | head -40; }
    done
} > "$OUT/drm.txt" 2>&1 || true

# --- 5. 输入设备（含手柄/触摸能力位） ---------------------------------------
{
    cat /proc/bus/input/devices
    for d in /sys/class/input/event*; do
        [ -e "$d" ] || continue
        echo "== $d"
        for f in name phys uniq id/bustype id/vendor id/product id/version \
                 capabilities/key capabilities/abs capabilities/rel capabilities/sw; do
            [ -e "$d/device/$f" ] && { printf '%s: ' "$f"; cat "$d/device/$f"; }
        done
    done
    ls /sys/class/input/ 2>/dev/null
} > "$OUT/input.txt" 2>&1 || true

# --- 6. 音频 / DSP / soundwire ----------------------------------------------
{
    cat /proc/asound/cards 2>/dev/null
    cat /proc/asound/devices 2>/dev/null
    ls -l /sys/class/sound 2>/dev/null
    for r in /sys/class/remoteproc/*; do
        [ -e "$r" ] || continue
        echo "== $(basename "$r")"
        cat "$r/firmware" "$r/state" 2>/dev/null
    done
    ls /sys/bus/soundwire/devices 2>/dev/null
    for d in /sys/bus/soundwire/devices/*; do
        [ -e "$d" ] || continue
        echo "== $(basename "$d")"
        cat "$d/status" 2>/dev/null
    done
    dmesg 2>/dev/null | grep -iE "asoc|soundwire|wcd|wsa|q6|adsp|lpass|snd-" | tail -n 300
    # 统一音频路由服务：这次修复后靠它确认机型识别和路由是否应用
    echo "== armdeck-audio-setup"
    systemctl status armdeck-audio-setup.service --no-pager 2>&1 | head -n 30
    journalctl -u armdeck-audio-setup.service -b --no-pager 2>&1 | tail -n 60
    echo "== mixer route controls"
    if command -v amixer >/dev/null 2>&1; then
        amixer -c 0 scontrols 2>&1
        for n in \
            "PRIMARY_MI2S_RX Audio Mixer MultiMedia1" \
            "SECONDARY_MI2S_RX Audio Mixer MultiMedia1" \
            "I2S3_CH1 DL1_CH1" \
            "I2S3_CH2 DL1_CH2" \
            "I2S3_HD_Mux" \
            "Ext_Speaker_Amp Switch"
        do
            echo "-- $n"
            amixer -c 0 cget "name=$n" 2>&1
        done
    fi
} > "$OUT/sound.txt" 2>&1 || true

# --- 7. 网络 / 蓝牙 ---------------------------------------------------------
{
    ip addr 2>/dev/null; ip link 2>/dev/null
    ls /sys/class/net 2>/dev/null
    for i in /sys/class/net/*; do
        [ -e "$i" ] || continue
        echo "$(basename "$i") addr=$(cat "$i/address" 2>/dev/null)"
    done
    rfkill list 2>/dev/null
    ls /sys/class/bluetooth 2>/dev/null
    if command -v iw >/dev/null 2>&1; then iw dev; fi
    dmesg 2>/dev/null | grep -iE "ath12k|wcn|btqca|hci|bluetooth" | tail -n 200
} > "$OUT/net-bt.txt" 2>&1 || true

# --- 8. USB（手柄） ---------------------------------------------------------
{
    if command -v lsusb >/dev/null 2>&1; then lsusb -nn; lsusb -t; else echo "no lsusb"; fi
    for d in /sys/bus/usb/devices/*; do
        [ -e "$d" ] || continue
        echo "== $(basename "$d")"
        for f in idVendor idProduct product manufacturer busnum devnum speed; do
            [ -e "$d/$f" ] && { printf '%s: ' "$f"; cat "$d/$f"; }
        done
        printf 'driver: '; basename "$(readlink "$d/driver" 2>/dev/null)" 2>/dev/null
    done
} > "$OUT/usb.txt" 2>&1 || true

# --- 9. 视频硬解 ------------------------------------------------------------
{
    ls -l /dev/video* /dev/media* 2>/dev/null
    for v in /sys/class/video4linux/*; do
        [ -e "$v" ] || continue
        echo "== $(basename "$v")"; cat "$v/name" 2>/dev/null
    done
    if command -v v4l2-ctl >/dev/null 2>&1; then
        v4l2-ctl --all -d /dev/video0 2>&1 | head -n 200
    fi
    dmesg 2>/dev/null | grep -iE "iris|venus|vpu|video-codec" | tail -n 100
} > "$OUT/video.txt" 2>&1 || true

# --- 10. 电池 / 风扇 / 传感器 / LED -----------------------------------------
{
    ls /sys/class/power_supply 2>/dev/null
    for p in /sys/class/power_supply/*; do
        [ -e "$p" ] || continue
        echo "== $(basename "$p")"
        for f in capacity status voltage_now current_now power_now; do
            [ -e "$p/$f" ] && { printf '%s: ' "$f"; cat "$p/$f"; }
        done
    done
    for h in /sys/class/hwmon/hwmon*; do
        [ -e "$h" ] || continue
        echo "== $(basename "$h") $(cat "$h/name" 2>/dev/null)"
        for f in pwm1 pwm1_enable temp1_input temp1_label; do
            [ -e "$h/$f" ] && { printf '%s: ' "$f"; cat "$h/$f"; }
        done
    done
    ls /sys/class/thermal/ 2>/dev/null
    ls /sys/class/leds/ 2>/dev/null
    ls /sys/class/backlight/ 2>/dev/null
    for b in /sys/class/backlight/*; do
        [ -e "$b" ] || continue
        echo "$(basename "$b") actual=$(cat "$b/actual_brightness" 2>/dev/null) max=$(cat "$b/max_brightness" 2>/dev/null)"
    done
    ls /sys/bus/iio/devices 2>/dev/null
} > "$OUT/power-sensors.txt" 2>&1 || true

# --- 11. 模块 / 设备树关键节点 ----------------------------------------------
# --- 10b. 手柄维护进程 / 震动 / 加速度计 ------------------------------------
{
    echo "== gamepad profiles"
    if command -v armdeck-gamepad-profile >/dev/null 2>&1; then
        armdeck-gamepad-profile list 2>&1
        armdeck-gamepad-profile status 2>&1
    else
        echo "armdeck-gamepad-profile: missing"
    fi
    echo "== gamepad-xboxd"
    systemctl status gamepad-xboxd.service --no-pager 2>&1 | head -n 15
    journalctl -u gamepad-xboxd.service -b --no-pager 2>&1 | tail -n 40
    echo "== FF caps (physical + virtual)"
    for e in /sys/class/input/event*; do
        [ -e "$e" ] || continue
        n=$(cat "$e/device/name" 2>/dev/null)
        [ -e "$e/device/capabilities/ff" ] || continue
        printf '%s [%s] ff=' "$(basename "$e")" "$n"
        cat "$e/device/capabilities/ff" 2>/dev/null
    done
    echo "== iio devices"
    for d in /sys/bus/iio/devices/iio:device*; do
        [ -e "$d" ] || continue
        echo "$(basename "$d"): $(cat "$d/name" 2>/dev/null)"
        for f in in_accel_x_raw in_accel_y_raw in_accel_z_raw; do
            [ -e "$d/$f" ] && { printf '  %s=' "$f"; cat "$d/$f"; }
        done
    done
    echo "== i2c 0x4c/0x68/0x69 (accel candidates)"
    for bus in /sys/bus/i2c/devices/*; do
        [ -e "$bus/name" ] || continue
        printf '%s: %s\n' "$(basename "$bus")" "$(cat "$bus/name")"
    done | grep -iE "4c|68|69|accel|mc3416|mma|lis" || true
} > "$OUT/gamepad-sensors.txt" 2>&1 || true

lsmod > "$OUT/modules.txt" 2>&1 || true

DT=/proc/device-tree
{
    for p in \
        "soc@0/pcie@1c00000" \
        "soc@0/pcie@1c00000/pcie@0" \
        "soc@0/pcie@1c00000/pcie@0/wifi@0" \
        "soc@0/pcie@1c08000" \
        "wcn7850-pmu" \
        "soc@0/display-subsystem@ae00000/displayport-controller@ae90000" \
        "soc@0/display-subsystem@ae00000/phy@ae95000" \
        "sound"; do
        echo "== /$p"
        if [ ! -e "$DT/$p" ]; then echo missing; continue; fi
        for f in status compatible model num-lanes perst-gpios wake-gpios reset-gpios; do
            if [ -e "$DT/$p/$f" ]; then
                printf '%s: ' "$f"
                tr -d '\0' < "$DT/$p/$f" 2>/dev/null | od -An -c | head -2
            fi
        done
        for c in "$DT/$p"/*; do
            [ -d "$c" ] || continue
            [ -e "$c/status" ] && {
                printf 'child %s status: ' "$(basename "$c")"
                tr -d '\0' < "$c/status"; echo
            }
        done
    done
} > "$OUT/device-tree.txt" 2>&1 || true

# --- 12. 固件清单 -----------------------------------------------------------
{
    for f in \
        renesas_usb_fw.mem \
        qcom/vpu/vpu30_p4.mbn qcom/vpu/vpu35_p4.mbn \
        qcom/a740_sqe.fw qcom/gmu_gen70200.bin qcom/a740_zap.mbn \
        qcom/sm8550/ayaneo/adsp.mdt \
        qcom/sm8550/ayn/odin2/adsp.mdt \
        qcom/sm8550/ayn/odin2portal/adsp.mdt \
        ath12k/WCN7850/hw2.0/amss.bin ath12k/WCN7850/hw2.0/board-2.bin \
        ath12k/WCN7850/hw2.0/m3.bin \
        qca/hmtnv20.bin qca/hmtbtfw20.tlv; do
        if [ -e "/lib/firmware/$f" ]; then echo "OK      $f"; else echo "MISSING $f"; fi
    done
    echo "--- /lib/firmware/qcom/sm8550"
    ls /lib/firmware/qcom/sm8550 2>/dev/null
    echo "--- /lib/firmware/ath12k"
    ls /lib/firmware/ath12k 2>/dev/null
} > "$OUT/firmware.txt" 2>&1 || true

# --- 13. 结论摘要 -----------------------------------------------------------
{
    echo "model: $MODEL"
    echo "kernel: $(uname -r)"
    echo "kernel full: $(cat /proc/version 2>/dev/null)"
    echo "probe: 2026-12-10 (gamepad/ff/accel)"
    echo "cmdline: $(cat /proc/cmdline)"
    echo
    if [ -e /sys/class/drm/card0 ]; then echo "DRM card0: YES"; else echo "DRM card0: NO"; fi
    echo "connectors: $(ls /sys/class/drm/ 2>/dev/null | grep -E '^card[0-9]+-' | tr '\n' ' ')"
    echo "touch: $(grep -iE '^N: Name=.*(touch|synaptics|chipone|ft5|goodix|td4328|icna)' "$OUT/input.txt" 2>/dev/null | head -3 | tr '\n' ' ')"
    echo "wifi ifaces: $(ls /sys/class/net 2>/dev/null | grep -v '^lo$' | tr '\n' ' ')"
    echo "wifi pci: $(lspci -nn 2>/dev/null | grep -iE '17cb|network controller' | tr '\n' ' ')"
    echo "bluetooth: $(ls /sys/class/bluetooth 2>/dev/null | tr '\n' ' ')"
    echo "audio cards: $(grep -cE '^ *[0-9]+ \[' /proc/asound/cards 2>/dev/null || echo 0)"
    echo "audio setup: $(journalctl -u armdeck-audio-setup.service -b --no-pager 2>/dev/null | grep 'machine:' | tail -1)"
    echo "remoteproc: $(for r in /sys/class/remoteproc/*; do [ -e "$r" ] && echo -n "$(basename "$r")=$(cat "$r/state" 2>/dev/null) "; done)"
    echo "video: $(ls /dev/video* 2>/dev/null | tr '\n' ' ')"
    echo "gamepads: $(grep -iE '^N: Name=.*(controller|gamepad|pad)' "$OUT/input.txt" 2>/dev/null | head -5 | tr '\n' ' ')"
    echo "gamepad profile: $(armdeck-gamepad-profile status 2>/dev/null | head -3 | tr '\n' ' ')"
    echo "ff devices: $(grep -E '\[.*\] ff=' "$OUT/gamepad-sensors.txt" 2>/dev/null | head -6 | tr '\n' ' ')"
    echo "accel: $(grep -E '^iio:device[0-9]+:' "$OUT/gamepad-sensors.txt" 2>/dev/null | tr '\n' ' ')"
    echo "accel raw: $(grep -E 'in_accel_[xyz]_raw=' "$OUT/gamepad-sensors.txt" 2>/dev/null | tr '\n' ' ')"
    echo "pcie endpoints: $(ls /sys/bus/pci/devices 2>/dev/null | grep -vE '^(0000|0001):00:00.0$' | tr '\n' ' ')"
    echo "pcie link: $(grep -h 'link up\|Device not found\|Device found' "$OUT/dmesg.txt" 2>/dev/null | tail -4)"
    echo "deferred probes: $(wc -l < "$OUT/deferred.txt" 2>/dev/null)"
    echo "missing firmware lines:"
    grep -iE "direct firmware load.*failed|failed to load firmware|firmware download failed" \
        "$OUT/dmesg-failures.txt" 2>/dev/null | sed 's/^/  /' | head -20
    echo "perst/wlan gpio:"
    grep -E "^ ?gpio(80|81|94|95|96|97|98|99) " "$OUT/gpio.txt" 2>/dev/null | sed 's/^/  /'
} > "$S" 2>&1 || true

# --- 14. 打包 ---------------------------------------------------------------
TAR=/tmp/$(basename "$OUT").tar.gz
tar -C /tmp -czf "$TAR" "$(basename "$OUT")" 2>/dev/null || true
if command -v sha256sum >/dev/null 2>&1; then
    sha256sum "$TAR" > "$TAR.sha256" 2>/dev/null || true
else
    shasum -a 256 "$TAR" > "$TAR.sha256" 2>/dev/null || true
fi

echo
echo "================ SUMMARY ================"
cat "$S"
echo "========================================="
echo "archive: $TAR"
cat "$TAR.sha256" 2>/dev/null
echo
echo "把这个文件发回来:  adb pull $TAR"
