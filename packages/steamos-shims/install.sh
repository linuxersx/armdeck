#!/usr/bin/env bash
set -euo pipefail
: "${RDIR:?RDIR not set}"
: "${ROOT_DIR:?ROOT_DIR not set}"
. "$ROOT_DIR/scripts/common.sh" 2>/dev/null || {
  log(){ echo "$*"; }; ok(){ :; }; warn(){ echo "WARN: $*" >&2; }; die(){ echo "$*" >&2; exit 1; }
}

SRC="$ROOT_DIR/packages/steamos-shims"

# SteamOS 兼容命令（Steam 大屏 / OOBE 会调用这些固定命令名）
for f in usr/bin/steamos-update usr/bin/steamos-select-branch \
         usr/bin/steamos-set-timezone usr/bin/steamos-format-device \
         usr/bin/steamos-format-sdcard usr/bin/steamos-mandatory-update \
         usr/bin/jupiter-biosupdate usr/bin/jupiter-initial-firmware-update \
         usr/bin/jupiter-dock-updater usr/bin/steamos-devkit-mode \
         usr/bin/steamos-session-select; do
  if [ -f "$SRC/$f" ]; then
    install -Dm755 "$SRC/$f" "$RDIR/$f"
  fi
done

# Steam 实际会走 /usr/bin/steamos-polkit-helpers/<helper> 完整路径；
# 只装 /usr/bin/<helper> 会让 OOBE 的更新检查返回 127 并跳过 OOBE。
install -d -m 0755 "$RDIR/usr/bin/steamos-polkit-helpers"
for h in steamos-update steamos-select-branch steamos-set-timezone \
         steamos-mandatory-update jupiter-biosupdate \
         jupiter-initial-firmware-update jupiter-dock-updater \
         steamos-devkit-mode; do
  if [ -f "$RDIR/usr/bin/$h" ]; then
    ln -sf "../$h" "$RDIR/usr/bin/steamos-polkit-helpers/$h"
  fi
done

# 升级/会话/OOBE 辅助程序
for f in "$SRC"/usr/lib/armdeck-osp/*; do
  [ -f "$f" ] || continue
  install -Dm755 "$f" "$RDIR/usr/lib/armdeck-osp/$(basename "$f")"
done
install -Dm755 "$SRC/usr/local/bin/armdeck-session-select" \
  "$RDIR/usr/local/bin/armdeck-session-select"
install -Dm644 "$SRC/etc/xdg/autostart/armdeck-session-reset.desktop" \
  "$RDIR/etc/xdg/autostart/armdeck-session-reset.desktop"
install -Dm644 "$SRC/usr/lib/udev/hwdb.d/10-ayaneo.hwdb" \
  "$RDIR/usr/lib/udev/hwdb.d/10-ayaneo.hwdb"
install -Dm644 "$SRC/usr/share/applications/return-to-gamemode.desktop" \
  "$RDIR/usr/share/applications/return-to-gamemode.desktop"
install -Dm644 "$SRC/usr/share/applications/steam.desktop" \
  "$RDIR/usr/share/applications/steam.desktop"

# systemd units（OOBE stage1 标记必须在 display-manager 前同步）
install -d -m 0755 "$RDIR/usr/lib/systemd/system"
for u in "$SRC"/usr/lib/systemd/system/armdeck-*.service; do
  [ -f "$u" ] || continue
  install -Dm644 "$u" "$RDIR/usr/lib/systemd/system/$(basename "$u")"
done

for u in armdeck-oobe-mark.service armdeck-pm-async-off.service \
         armdeck-ayaneo-mcu.service; do
  if [ -f "$RDIR/usr/lib/systemd/system/$u" ]; then
    systemctl --root "$RDIR" enable "$u" 2>/dev/null || warn "could not enable $u"
  fi
done

# SteamOS 系统更新桥接：steamos-update -> pkexec -> armdeck-update 在线更新。
install -Dm755 "$SRC/usr/libexec/armdeck-steam-update" \
  "$RDIR/usr/libexec/armdeck-steam-update"

# Steam 亮度校准 helper（C 编译；Odin3 Portal 等面板需要 gamma/范围映射）
install -Dm755 "$SRC/steamos-priv-write" "$RDIR/usr/bin/steamos-polkit-helpers/steamos-priv-write"
install -Dm755 "$SRC/armdeck-backlight-acl" "$RDIR/usr/libexec/armdeck-backlight-acl"
install -Dm755 "$SRC/armdeck-backlight-apply" "$RDIR/usr/libexec/armdeck-backlight-apply"
install -d -m 0755 "$RDIR/etc/sudoers.d"
cat > "$RDIR/etc/sudoers.d/20-armdeck-backlight" <<'EOF'
%wheel ALL=(root) NOPASSWD: /usr/libexec/armdeck-backlight-apply
EOF
chmod 0440 "$RDIR/etc/sudoers.d/20-armdeck-backlight"
install -Dm644 "$SRC/etc/udev/rules.d/62-armdeck-backlight.rules" \
  "$RDIR/etc/udev/rules.d/62-armdeck-backlight.rules"
CC_BIN="$(command -v gcc || command -v cc || true)"
if [[ -n "$CC_BIN" ]]; then
  install -d "$RDIR/usr/libexec"
  if "$CC_BIN" -O2 -o "$RDIR/usr/libexec/armdeck-backlight-value" \
       "$SRC/steam-backlight-value.c" -lm; then
    chmod 0755 "$RDIR/usr/libexec/armdeck-backlight-value"
  else
    rm -f "$RDIR/usr/libexec/armdeck-backlight-value"
    warn "could not build armdeck-backlight-value"
  fi
else
  warn "gcc/cc missing; armdeck-backlight-value not built"
fi

# 其它固定路径 shim
install -Dm644 "$SRC/etc/udev/rules.d/60-uinput.rules" \
  "$RDIR/etc/udev/rules.d/60-uinput.rules"
install -Dm644 "$SRC/etc/polkit-1/rules.d/50-armdeck-osp.rules" \
  "$RDIR/etc/polkit-1/rules.d/50-armdeck-osp.rules"
install -Dm644 "$SRC/etc/systemd/coredump.conf.d/10-ace-no-dump.conf" \
  "$RDIR/etc/systemd/coredump.conf.d/10-ace-no-dump.conf"

ok "steamos-shims installed (OOBE mark, update helpers, session switch)"
