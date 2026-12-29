#!/usr/bin/env bash
# 内置 6 个 Decky 插件到用户 homebrew/plugins：
#   CSS Loader 2.1.3、Decky LSFG-VK 0.15.0、Fantastic 0.5.1、
#   SteamGridDB 1.9.0、Wine Cellar 0.2.1、ProtonDB Badges 1.3.4。
# Fantastic / Wine Cellar 上游商店包只带 x86_64 后端，这里换成对应源码
# 重新编译的 ARM64 后端；Decky LSFG-VK 采用支持 ARM64 的 v0.15.0（内置
# 官方 lsfg-vk 2.0.0 x86 与 virtudude ARM64 归档）。
set -euo pipefail
: "${RDIR:?RDIR not set}"
: "${ROOT_DIR:?ROOT_DIR not set}"
. "$ROOT_DIR/scripts/common.sh" 2>/dev/null || {
  log(){ echo "$*"; }; ok(){ :; }; warn(){ echo "WARN: $*" >&2; }; die(){ echo "$*" >&2; exit 1; }
}

SRC="$ROOT_DIR/packages/decky-plugins/plugins"
TARGET_USER="${TARGET_USER:-armdeck}"
PLUGINS=(
  SDH-CssLoader
  decky-lsfg-vk
  Fantastic
  decky-steamgriddb
  decky-wine-cellar
  protondb-decky
)

ids="$(awk -F: -v u="$TARGET_USER" '$1==u {print $3 ":" $4}' "$RDIR/etc/passwd" 2>/dev/null | head -1)"
[[ -n "$ids" ]] || ids="1000:1000"
uid="${ids%%:*}"
gid="${ids##*:}"
base="$RDIR/home/$TARGET_USER/homebrew"

install -d -m 0755 "$base/plugins"
for name in "${PLUGINS[@]}"; do
  [[ -f "$SRC/$name/plugin.json" ]] || die "missing Decky plugin: $name"
  [[ -f "$SRC/$name/main.py" ]] || die "missing Decky plugin main.py: $name"
  rm -rf "$base/plugins/$name"
  cp -a "$SRC/$name" "$base/plugins/$name"
  if [[ -f "$base/plugins/$name/bin/backend" ]]; then
    chmod 0755 "$base/plugins/$name/bin/backend"
  fi
  chown -R "$uid:$gid" "$base/plugins/$name" 2>/dev/null || true
done

[[ -f "$base/plugins/decky-lsfg-vk/bin/lsfg-vk-2.0.0-aarch64.tar.xz" ]] || \
  die "missing lsfg-vk aarch64 archive"
[[ -f "$base/plugins/decky-lsfg-vk/bin/lsfg-vk-2.0.0.tar.xz" ]] || \
  die "missing lsfg-vk x86_64 archive"

ok "Decky plugins installed: ${PLUGINS[*]}"
