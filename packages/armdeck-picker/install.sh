#!/usr/bin/env bash
# 安装 pre-SDDM 会话选择器，并确保它在 SDDM 之前启动。
set -euo pipefail
: "${RDIR:?RDIR not set}"
: "${ROOT_DIR:?ROOT_DIR not set}"
. "$ROOT_DIR/scripts/common.sh" 2>/dev/null || {
  log(){ echo "$*"; }; ok(){ :; }; warn(){ echo "WARN: $*" >&2; }; die(){ echo "$*" >&2; exit 1; }
}

PKG="$(find "$ROOT_DIR/packages/armdeck-picker" -maxdepth 1 \
       -name 'armdeck-picker-*.pkg.tar.zst' | sort -V | tail -1)"
[[ -n "$PKG" ]] || die "missing armdeck-picker package in $ROOT_DIR/packages/armdeck-picker"

log "installing ArmDeck session picker: $(basename "$PKG")"
$PACMAN -U --needed "$PKG"

# 目标用户固定为 armdeck；Timeout 不写死，使用 picker 新版默认（15 秒），
# 运行时改超时会由 picker 自己写回这个文件。
install -d -m 0755 "$RDIR/etc"
if [[ ! -f "$RDIR/etc/armdeck-picker.conf" ]]; then
  printf 'User=armdeck\n' > "$RDIR/etc/armdeck-picker.conf"
fi

# 首次开机默认选 Steam 大屏；没有这个文件时 picker 会选第一个 Wayland 会话。
install -d -m 0755 "$RDIR/etc/armdeck-picker"
if [[ ! -f "$RDIR/etc/armdeck-picker/default-session" ]]; then
  printf 'armdeck-steam\n' > "$RDIR/etc/armdeck-picker/default-session"
fi

# 包内 preset 默认 disable；在 /etc 放更高优先级的 preset 并显式 enable。
# unit 本身已带 Before=sddm.service / Wants=sddm.service，保证先于 SDDM 运行。
install -d -m 0755 "$RDIR/etc/systemd/system-preset"
cat > "$RDIR/etc/systemd/system-preset/90-armdeck-picker.preset" <<'EOF'
enable armdeck-picker.service
EOF

# 新版 unit 已自带 After/Wants=armdeck-steam-unpack.service，且没有会与
# Before=sddm.service 互相等待的 ExecStopPost，因此不再需要额外 drop-in。
# 包内 preset 仍是 disable，这里用 /etc preset + 显式 enable 覆盖。
systemctl --root "$RDIR" enable armdeck-picker.service 2>/dev/null || \
  warn "could not enable armdeck-picker.service"

# picker 0.1.0-13 起 unit 用 StandardInput=null，不再在 exec 前卡 /dev/tty1；
# 之前的 systemd 硬超时（TimeoutStartSec=30）已移除。
# 旧 rootfs 里可能残留这个 drop-in，安装时一并清掉。
rm -f "$RDIR/etc/systemd/system/armdeck-picker.service.d/10-hard-timeout.conf"

# picker 是 SDL 程序且 unit 关闭了 SDL_JOYSTICK_HIDAPI，只能读取 evdev/js；
# Steam 大屏的 InputPlumber target 是 deck-uhid（仅 hidraw）。启动 picker 前
# 按机型 layout 切到 switch-pro（任天堂布局）或 xbox360（Xbox 布局）。
install -Dm755 "$ROOT_DIR/packages/armdeck-picker/armdeck-picker-input" \
  "$RDIR/usr/local/bin/armdeck-picker-input"
install -d -m 0755 "$RDIR/etc/systemd/system/armdeck-picker.service.d"
cat > "$RDIR/etc/systemd/system/armdeck-picker.service.d/20-armdeck-gamepad.conf" <<'EOF'
[Service]
ExecStartPre=/usr/local/bin/armdeck-picker-input
EOF

ok "armdeck-picker installed and enabled (pre-SDDM picker on tty1)"
