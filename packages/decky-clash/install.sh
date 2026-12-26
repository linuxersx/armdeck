#!/usr/bin/env bash
# 内置 Decky Clash（v1.4.1 ARM64 离线包）：插件本体 + Mihomo ARM64 内核、
# dashboard 与 Geo 数据。Decky 商店 1.3.0 在 arm64 上会下载 amd64 的 mihomo，
# 因此镜像直接预置官方离线 arm64 包。
set -euo pipefail
: "${RDIR:?RDIR not set}"
: "${ROOT_DIR:?ROOT_DIR not set}"
. "$ROOT_DIR/scripts/common.sh" 2>/dev/null || {
  log(){ echo "$*"; }; ok(){ :; }; warn(){ echo "WARN: $*" >&2; }; die(){ echo "$*" >&2; exit 1; }
}

SRC="$ROOT_DIR/packages/decky-clash"
TARGET_USER="${TARGET_USER:-armdeck}"
ids="$(awk -F: -v u="$TARGET_USER" '$1==u {print $3 ":" $4}' "$RDIR/etc/passwd" 2>/dev/null | head -1)"
[[ -n "$ids" ]] || ids="1000:1000"
uid="${ids%%:*}"
gid="${ids##*:}"
base="$RDIR/home/$TARGET_USER/homebrew"

[[ -f "$SRC/plugin/main.py" ]] || die "missing DeckyClash plugin source"
[[ -x "$SRC/plugin/bin/mihomo" ]] || die "missing DeckyClash arm64 mihomo"
[[ -d "$SRC/data/dashboard" ]] || die "missing DeckyClash dashboard data"

install -d -m 0755 "$base/plugins" "$base/data"
rm -rf "$base/plugins/DeckyClash" "$base/data/DeckyClash"
install -d -m 0755 "$base/plugins/DeckyClash" "$base/data/DeckyClash"
cp -a "$SRC/plugin/." "$base/plugins/DeckyClash/"
cp -a "$SRC/data/." "$base/data/DeckyClash/"
chmod 0755 "$base/plugins/DeckyClash/bin/mihomo"
chown -R "$uid:$gid" "$base/plugins/DeckyClash" "$base/data/DeckyClash" 2>/dev/null || true

ok "DeckyClash v1.4.1 (arm64 mihomo + data) installed"
