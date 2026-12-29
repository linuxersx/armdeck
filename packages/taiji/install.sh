#!/usr/bin/env bash
set -euo pipefail
: "${RDIR:?RDIR not set}"
: "${ROOT_DIR:?ROOT_DIR not set}"
. "$ROOT_DIR/scripts/common.sh" 2>/dev/null || {
  log(){ echo "$*"; }; ok(){ :; }; warn(){ echo "WARN: $*" >&2; }; die(){ echo "$*" >&2; exit 1; }
}

TAIJI_PKG="$(find "$TAIJI_DIR" -maxdepth 1 -name 'taiji-bin-*.pkg.tar.zst' | sort -V | tail -1)"
[[ -n "$TAIJI_PKG" ]] || die "missing taiji-bin package in $TAIJI_DIR"
log "installing Taiji package: $(basename "$TAIJI_PKG")"
$PACMAN -U --needed "$TAIJI_PKG"
ok "Taiji installed"

# pacman 偶发只更新数据库、没把大资源真正解出来。新版资源在
# /usr/share/taiji/assets（旧 taiji-mum 模型已随新 UI 移除），这里再补一遍并校验。
tar --zstd -xf "$TAIJI_PKG" -C "$RDIR" \
  usr/share/taiji/assets \
  usr/share/xdg-desktop-portal/portals/taiji.portals
[[ -s "$RDIR/usr/share/taiji/assets/fonts/TaijiCJK.ttf" ]] || \
  die "taiji-bin: assets/fonts/TaijiCJK.ttf missing after install"
[[ -s "$RDIR/usr/share/xdg-desktop-portal/portals/taiji.portals" ]] || \
  die "taiji-bin: portal file missing after install"
ok "Taiji assets verified (assets + portal)"

# taiji-bin 自带的 99-taiji-input.rules 在背光规则里用了旧式 shell RUN；
# udev 263 会报 "invalid substitution type" 并整条忽略。背光权限统一由
# steamos-shims 的 62-armdeck-backlight.rules + armdeck-backlight-acl 处理，
# 这里重写规则，仅保留输入/framebuffer 的 uaccess 规则。
# taiji-bin's 99-taiji-input.rules uses a legacy shell RUN for backlight;
# udev 263 rejects it with "invalid substitution type" and drops the rule.
# Backlight permissions are handled by 62-armdeck-backlight.rules +
# armdeck-backlight-acl in steamos-shims, so rewrite the file with only the
# input/framebuffer uaccess rules.
install -d -m 0755 "$RDIR/usr/lib/udev/rules.d"
cat > "$RDIR/usr/lib/udev/rules.d/99-taiji-input.rules" <<'EOF'
# Let the active seat user read controller/input events without root.
# The hotkey daemon only listens, it never grabs the device.
KERNEL=="event*", SUBSYSTEM=="input", TAG+="uaccess"

# Let the seat user read the framebuffer for multitask thumbnails.
KERNEL=="fb0", SUBSYSTEM=="graphics", TAG+="uaccess"

# Backlight permissions are managed by 62-armdeck-backlight.rules.
EOF
chmod 0644 "$RDIR/usr/lib/udev/rules.d/99-taiji-input.rules"

# 新版本太极用自定义合成器会话（taiji-compositor），旧的 taiji-wayland-session 已移除。
[[ -f "$RDIR/usr/share/wayland-sessions/taiji-compositor.desktop" ]] || \
  die "missing /usr/share/wayland-sessions/taiji-compositor.desktop (taiji-bin package incomplete)"
[[ -x "$RDIR/usr/libexec/taiji/taiji-compositor-session" ]] || \
  die "missing /usr/libexec/taiji/taiji-compositor-session (taiji-bin package incomplete)"
# SDDM + Taiji theme / sessions
# ---------------------------------------------------------------------------
install -d -m 0755 "$RDIR/usr/share/sddm/themes/taiji"
cp -a "$TAIJI_DIR/theme/." "$RDIR/usr/share/sddm/themes/taiji/"
# 清掉包内/本地遗留的 macOS 重名副本（qmldir 2 等），避免 SDDM 加载旧文件。
find "$RDIR/usr/share/sddm/themes/taiji" -name '* 2*' -delete 2>/dev/null || true
rm -f "$RDIR/usr/share/sddm/themes/taiji/.DS_Store"
install -d -m 0755 "$RDIR/usr/share/sddm/themes/taiji/assets"
install -Dm644 "$TAIJI_DIR/TaijiCJK.ttf" \
  "$RDIR/usr/share/sddm/themes/taiji/assets/TaijiCJK.ttf"

install -d -m 0755 "$RDIR/etc/sddm.conf.d" "$RDIR/etc/systemd/system/sddm.service.d" \
  "$RDIR/etc/taiji"

# taiji-bin 116 起自带 wlroots 合成器（taiji-compositor），不再用 sway/weston。
# 会话选择交给 pre-SDDM picker + autologin；SDDM greeter 正常不会启动。
# DisplayServer 保持 wayland（发行版默认口径）；若以后真的回落到 greeter，
# 需要另行提供 greeter 合成器（当前 weston 已从依赖移除）。
rm -f "$RDIR/etc/sddm.conf.d/20-wayland.conf" \
      "$RDIR/etc/sddm.conf.d/30-default-session.conf" \
      "$RDIR/etc/systemd/system/sddm.service.d/30-weston-rotation.conf"
rm -rf "$RDIR/etc/xdg/weston"

# taiji-bin 自带的 /etc/sddm.conf.d/taiji.conf 会写 DisplayServer=wayland 和
# DefaultSession=taiji-compositor.desktop，且按字母序排在其它 drop-in 之后。
# 这里直接改写它，统一成：wayland + 主题保留 + 默认会话覆盖为 Steam 大屏
# （运行时 picker / armdeck-install 可通过更高优先级 drop-in 覆盖）。
cat > "$RDIR/etc/sddm.conf.d/taiji.conf" <<'EOF'
[General]
DisplayServer=wayland

[Theme]
Current=taiji

[Users]
DefaultSession=armdeck-steam.desktop
RememberLastSession=false
EOF

# 首启直接进入 Steam 大屏，不要求用户在 SDDM 里手选一次。
# picker 里选了别的会话会覆盖这个文件（picker 写的是同一个路径）。
if [[ ! -f "$RDIR/etc/sddm.conf.d/10-armdeck-autologin.conf" ]]; then
cat > "$RDIR/etc/sddm.conf.d/10-armdeck-autologin.conf" <<'EOF'
[Autologin]
User=armdeck
Session=armdeck-steam
Relogin=true
EOF
fi

# picker 仍会重写 10-armdeck-autologin.conf（其中 Relogin=false）；
# 更高优先级的 drop-in 保证会话退出后 SDDM 自动重新登录当前会话。
cat > "$RDIR/etc/sddm.conf.d/99-armdeck-relogin.conf" <<'EOF'
[Autologin]
Relogin=true
EOF

cat > "$RDIR/etc/systemd/system/sddm.service.d/20-load-drm.conf" <<'EOF'
[Service]
ExecStartPre=/usr/local/bin/armdeck-gpu-setup
EOF

# ---------------------------------------------------------------------------

# User-level helpers: PipeWire sockets.
# NOTE: taiji-hotkeyd 只由 taiji-compositor-session 在 Taiji 会话内启动，
# 不做 user 级 autostart —— 否则 MinUI / Steam 会话里 Home 键会被它抢走。
install -d -m 0755 "$RDIR/home/$TARGET_USER/.config/systemd/user/default.target.wants"
rm -f "$RDIR/home/$TARGET_USER/.config/systemd/user/default.target.wants/taiji-hotkeyd.service"
for u in pipewire.socket pipewire-pulse.socket wireplumber.service; do
  if [[ -e "$RDIR/usr/lib/systemd/user/$u" ]]; then
    ln -sf "/usr/lib/systemd/user/$u" \
      "$RDIR/home/$TARGET_USER/.config/systemd/user/default.target.wants/$u"
  fi
done

chown -R "$KUID:$KGID" "$RDIR/home/$TARGET_USER" 2>/dev/null || true

# ---------------------------------------------------------------------------
