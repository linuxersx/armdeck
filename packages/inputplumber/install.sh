#!/usr/bin/env bash
# InputPlumber（ShadowBlip 0.83.0 + ArmDeck switch-pro target 补丁）：
#   统一提供 switch-pro / deck-uhid / xbox360 / ps5 等虚拟手柄 target；
#   把物理手柄事件路由到对应的 uhid/evdev target。
set -euo pipefail
: "${RDIR:?RDIR not set}"
: "${ROOT_DIR:?ROOT_DIR not set}"
. "$ROOT_DIR/scripts/common.sh" 2>/dev/null || {
  log(){ echo "$*"; }; ok(){ :; }; warn(){ echo "WARN: $*" >&2; }; die(){ echo "$*" >&2; exit 1; }
}

SRC="$ROOT_DIR/packages/inputplumber"

[[ -x "$SRC/prebuilt/inputplumber" ]] || die "missing prebuilt inputplumber"
[[ -d "$SRC/prebuilt/rootfs" ]] || die "missing prebuilt inputplumber rootfs"

install -Dm755 "$SRC/prebuilt/inputplumber" "$RDIR/usr/bin/inputplumber"

# 修复 InputPlumber v0.83.0 早期隐藏规则的悬空 GOTO：它指向的 label 只存在于
# 单独的 late 规则文件，udev 会报 "has no matching label" 并丢弃整行。
# 预编译 binary 已打补丁；这里再兜底一次，重新从上游构建后也不会回归。
# Fix the dangling GOTO in InputPlumber v0.83.0's early hide-event rule
# template (the label only exists in the separate late rule file). The
# prebuilt binary is already patched; re-apply idempotently as a safety net.
if command -v python3 >/dev/null 2>&1; then
  python3 "$SRC/fix-early-rule.py" "$RDIR/usr/bin/inputplumber" || \
    warn "could not patch inputplumber early udev rule template"
else
  warn "python3 missing; skipping inputplumber early udev rule check"
fi

# binary 自带的数据（devices/schema/capability_maps/profiles）、dbus、polkit、
# udev 和 systemd unit。
cp -a "$SRC/prebuilt/rootfs/." "$RDIR/"

# 当前内核未启用 CONFIG_IIO_HRTIMER_TRIGGER，模块不存在；删除上游模块加载
# 配置，避免 systemd-modules-load 启动时报 "Failed to find module"。
# The kernel does not enable CONFIG_IIO_HRTIMER_TRIGGER, so the module does not
# exist; drop the upstream modules-load entry to avoid a boot-time error.
rm -f "$RDIR/usr/lib/modules-load.d/inputplumber-hrtimer.conf"

# macOS 的 AppleDouble（._*）如果混进来，dbus-broker 会把它当 XML 解析并
# 拒绝启动整个系统总线；统一清掉并修正属主。
find "$RDIR/usr/share/inputplumber" "$RDIR/usr/share/dbus-1" \
     "$RDIR/usr/lib/udev" "$RDIR/usr/share/polkit-1" \
     -name '._*' -delete 2>/dev/null || true
chown -R root:root "$RDIR/usr/share/inputplumber" \
  "$RDIR/usr/share/dbus-1/system.d" "$RDIR/usr/share/dbus-1/system-services" \
  "$RDIR/usr/share/polkit-1" "$RDIR/usr/lib/udev" 2>/dev/null || true
chown root:root "$RDIR/usr/bin/inputplumber"

# InputPlumber 的 uhid target 需要 /dev/uhid，uinput target 需要 /dev/uinput；
# 两个模块都按需加载。
install -d -m 0755 "$RDIR/etc/modules-load.d"
printf 'uhid\nuinput\n' > "$RDIR/etc/modules-load.d/inputplumber-devices.conf"

# Odin 2 / 2P：保留 gpio-keys-paddles 背键 source（由 rsinput1 映射为背键），
# 默认 target deck-uhid。
install -Dm644 "$SRC/50-ayn_odin2.yaml" \
  "$RDIR/usr/share/inputplumber/devices/50-ayn_odin2.yaml"
# Odin 3：保留 gpio-keys-paddles 背键 source（由 rsinput1 映射为背键），
# 默认 target deck-uhid。Odin 3 Portal：去掉 paddles，默认 target deck-uhid。
install -Dm644 "$SRC/50-ayn_odin3.yaml" \
  "$RDIR/usr/share/inputplumber/devices/50-ayn_odin3.yaml"
install -Dm644 "$SRC/50-ayn_odin3portal.yaml" \
  "$RDIR/usr/share/inputplumber/devices/50-ayn_odin3portal.yaml"

# KPA（MTK，任天堂丝印；原厂 GPIO 按丝印 A=82/B=83/X=84/Y=85）与自定义
# capability map；Air Mini（MTK，任天堂丝印）使用 airmini map。
install -Dm644 "$SRC/capability_maps/kpa1.yaml" \
  "$RDIR/usr/share/inputplumber/capability_maps/kpa1.yaml"
# Air Mini 合并设备：kpa1 按钮 + ADC 摇杆/扳机。
install -Dm644 "$SRC/capability_maps/airmini.yaml" \
  "$RDIR/usr/share/inputplumber/capability_maps/airmini.yaml"
# Odin 2/2P/3/3P 的 rsinput1：BTN_BACK -> QuickAccess（Steam Deck 右侧栏）。
# 显式覆盖上游同名 map，保证全机型 QuickAccess 映射一致。
install -Dm644 "$SRC/capability_maps/rsinput_type1.yaml" \
  "$RDIR/usr/share/inputplumber/capability_maps/rsinput_type1.yaml"
install -Dm644 "$SRC/50-konkr_kpa.yaml" \
  "$RDIR/usr/share/inputplumber/devices/50-konkr_kpa.yaml"
install -Dm644 "$SRC/50-ayaneo_pocketair_mini.yaml" \
  "$RDIR/usr/share/inputplumber/devices/50-ayaneo_pocketair_mini.yaml"

# 新机型本地覆盖/新增配置与 capability map（按丝印适配，盲适配待验证）。
# New-model local overrides/additions and capability maps (silkscreen-based, blind support pending verification).
for f in "$SRC"/50-*.yaml; do
  [[ -f "$f" ]] || continue
  install -Dm644 "$f" "$RDIR/usr/share/inputplumber/devices/$(basename "$f")"
done
for f in "$SRC"/capability_maps/*.yaml; do
  [[ -f "$f" ]] || continue
  install -Dm644 "$f" "$RDIR/usr/share/inputplumber/capability_maps/$(basename "$f")"
done

# 切换虚拟手柄身份（switch-pro / xbox360 / ps5 -> InputPlumber targets）。
install -Dm755 "$SRC/armdeck-gamepad-profile" \
  "$RDIR/usr/local/bin/armdeck-gamepad-profile"
install -Dm644 "$SRC/72-armdeck-switch-pro.rules" \
  "$RDIR/etc/udev/rules.d/72-armdeck-switch-pro.rules"
install -Dm644 "$SRC/73-armdeck-switch-pro-hide-imu.rules" \
  "$RDIR/etc/udev/rules.d/73-armdeck-switch-pro-hide-imu.rules"
install -Dm644 "$SRC/74-armdeck-hide-paddles.rules" \
  "$RDIR/etc/udev/rules.d/74-armdeck-hide-paddles.rules"
install -d -m 0755 "$RDIR/etc/sudoers.d"
cat > "$RDIR/etc/sudoers.d/20-armdeck-gamepad-profile" <<'EOF'
%wheel ALL=(root) NOPASSWD: /usr/local/bin/armdeck-gamepad-profile
EOF
chmod 0440 "$RDIR/etc/sudoers.d/20-armdeck-gamepad-profile"

install -d -m 0755 "$RDIR/etc/systemd/system/inputplumber.service.d"
cat > "$RDIR/etc/systemd/system/inputplumber.service.d/50-armdeck.conf" <<'EOF'
[Service]
# 休眠时保留虚拟手柄，避免 Steam 唤醒后误判手柄断开。
Environment=SUSPEND_TARGET_DEVICES_ON_SLEEP=0
EOF
cat > "$RDIR/etc/systemd/system/inputplumber.service.d/20-armdeck-device-quirks.conf" <<'EOF'
[Service]
# 启动 InputPlumber 前完成 AYANEO MCU 模式等设备 quirk。
ExecStartPre=-/usr/bin/armdeck-device-quirks
EOF

# 休眠/唤醒 Hook 加超时兜底，InputPlumber 卡住时不要拖住整个 sleep 流程。
install -d -m 0755 "$RDIR/etc/systemd/system/inputplumber-suspend.service.d"
cat > "$RDIR/etc/systemd/system/inputplumber-suspend.service.d/50-armdeck-timeout.conf" <<'EOF'
[Service]
ExecStart=
ExecStart=-/usr/bin/busctl --timeout=5 call org.shadowblip.InputPlumber /org/shadowblip/InputPlumber/Manager org.shadowblip.InputManager HookSleep
ExecStop=
ExecStop=/usr/bin/busctl --timeout=5 call org.shadowblip.InputPlumber /org/shadowblip/InputPlumber/Manager org.shadowblip.InputManager HookWake
EOF

systemctl --root "$RDIR" enable inputplumber.service 2>/dev/null || \
  warn "could not enable inputplumber.service"
systemctl --root "$RDIR" enable inputplumber-suspend.service 2>/dev/null || \
  warn "could not enable inputplumber-suspend.service"

ok "inputplumber installed (switch-pro/deck-uhid targets)"
