#!/usr/bin/env bash
set -euo pipefail
: "${RDIR:?RDIR not set}"
: "${ROOT_DIR:?ROOT_DIR not set}"
. "$ROOT_DIR/scripts/common.sh" 2>/dev/null || {
  log(){ echo "$*"; }; ok(){ :; }; warn(){ echo "WARN: $*" >&2; }; die(){ echo "$*" >&2; exit 1; }
}

# 本地预编译包：官方仓库没有 armdeck-osk。
PKG="$(find "$ROOT_DIR/packages/armdeck-osk" -maxdepth 1 \
       -name 'armdeck-osk-*.pkg.tar.zst' | sort -V | tail -1)"
[[ -n "$PKG" ]] || die "missing armdeck-osk package in $ROOT_DIR/packages/armdeck-osk"

# 旧的 taiji-osk 已被 armdeck-osk 取代；升级 rootfs 时顺手移除。
if $PACMAN -Q taiji-osk >/dev/null 2>&1; then
  $PACMAN -R --noconfirm taiji-osk || warn "could not remove old taiji-osk"
fi

log "installing ArmDeck OSK package: $(basename "$PKG")"
$PACMAN -U --needed "$PKG"
ok "armdeck-osk installed"
