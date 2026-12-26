#!/usr/bin/env bash
# 安装 armdeck-powerd Arch 包，并清理旧的 screen-off/dozed 安装。
set -euo pipefail
: "${RDIR:?RDIR not set}"
: "${ROOT_DIR:?ROOT_DIR not set}"
. "$ROOT_DIR/scripts/common.sh" 2>/dev/null || {
  log(){ echo "$*"; }; ok(){ :; }; warn(){ echo "WARN: $*" >&2; }; die(){ echo "$*" >&2; exit 1; }
}

PKG="$(find "$ROOT_DIR/packages/armdeck-powerd" -maxdepth 1 \
       -name 'armdeck-powerd-*.pkg.tar.zst' | sort -V | tail -1)"
[[ -n "$PKG" ]] || die "missing armdeck-powerd package"

log "installing armdeck-powerd: $(basename "$PKG")"
$PACMAN -U --needed "$PKG"

# 旧的 per-session screen-off / dozed 不再使用；Taiji wrapper 里的
# [ -x ] 判断会让它自动跳过，不需要改太极。
systemctl --root "$RDIR" disable armdeck-dozed.service 2>/dev/null || true
rm -f "$RDIR/usr/libexec/armdeck-dozed" \
      "$RDIR/usr/libexec/armdeck-screen-off" \
      "$RDIR/etc/systemd/system/armdeck-dozed.service" \
      "$RDIR/etc/tmpfiles.d/armdeck-dozed.conf" \
      "$RDIR/etc/armdeck/doze.conf"
rm -f "$RDIR/etc/systemd/system/multi-user.target.wants/armdeck-dozed.service"

systemctl --root "$RDIR" enable armdeck-powerd.service 2>/dev/null || \
  warn "could not enable armdeck-powerd.service"
systemctl --root "$RDIR" enable armdeck-powermgr.service 2>/dev/null || \
  warn "could not enable armdeck-powermgr.service"
# org.freedesktop.UPower.PowerProfiles 由 armdeck-powermgr 提供；关闭上游 PPD。
install -Dm644 "$ROOT_DIR/packages/armdeck-powerd/org.freedesktop.UPower.PowerProfiles.service" \
  "$RDIR/usr/share/dbus-1/system-services/org.freedesktop.UPower.PowerProfiles.service"
install -Dm644 "$ROOT_DIR/packages/armdeck-system/armdeck-ppd.conf" \
  "$RDIR/usr/share/dbus-1/system.d/org.freedesktop.UPower.PowerProfiles.conf" 2>/dev/null || true
systemctl --root "$RDIR" disable power-profiles-daemon.service 2>/dev/null || true
systemctl --root "$RDIR" mask power-profiles-daemon.service 2>/dev/null || true
systemctl --root "$RDIR" daemon-reload 2>/dev/null || true
ok "armdeck-powerd installed"
