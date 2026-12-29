#!/usr/bin/env bash
# 安装 Decky Loader（Steam Deck 插件商店）到 rootfs：内置 ARM64 webpack/vite
# 两份官方 PluginLoader，启动时按 Steam UI 类型自动选择。
set -euo pipefail
: "${RDIR:?RDIR not set}"
: "${ROOT_DIR:?ROOT_DIR not set}"
. "$ROOT_DIR/scripts/common.sh" 2>/dev/null || {
  log(){ echo "$*"; }; ok(){ :; }; warn(){ echo "WARN: $*" >&2; }; die(){ echo "$*" >&2; exit 1; }
}

SRC="$ROOT_DIR/packages/decky-loader"

# 校验内置官方 ARM64 二进制没被替换/损坏。
ensure_sha() {
  local path="$1" want="$2" got
  got="$(sha256sum "$path" | awk '{print $1}')"
  [[ "$got" == "$want" ]] || die "decky-loader sha256 mismatch: $path ($got != $want)"
}
ensure_sha "$SRC/usr/share/decky-loader/webpack/PluginLoader" \
  6320bcf990aacc1c7a8aff67e17c98ece66601d1a7cc3d21d4259c7273adb2bb
ensure_sha "$SRC/usr/share/decky-loader/vite/PluginLoader" \
  2c448e6610275d649f94e0e8c55b1b48b8f3cc49c591a7083e0a929d1ec2e5d6

for ui in webpack vite; do
  install -Dm755 "$SRC/usr/share/decky-loader/$ui/PluginLoader" \
    "$RDIR/usr/share/decky-loader/$ui/PluginLoader"
  install -Dm644 "$SRC/usr/share/decky-loader/$ui/.loader.version" \
    "$RDIR/usr/share/decky-loader/$ui/.loader.version"
done

log "building armdeck-decky-loader helper"
CC_BIN="${CC:-$(command -v gcc || command -v cc || true)}"
[[ -n "$CC_BIN" ]] || die "gcc/cc not found; cannot build armdeck-decky-loader"
install -d -m 0755 "$RDIR/usr/libexec"
"$CC_BIN" -O2 -Wall -Wextra -o "$RDIR/usr/libexec/armdeck-decky-loader" \
  "$SRC/armdeck-decky-loader.c"
chmod 0755 "$RDIR/usr/libexec/armdeck-decky-loader"

install -Dm644 "$SRC/plugin_loader.service" \
  "$RDIR/usr/lib/systemd/system/plugin_loader.service"
install -Dm644 "$SRC/armdeck-decky-ui.service" \
  "$RDIR/usr/lib/systemd/system/armdeck-decky-ui.service"
install -Dm644 "$SRC/armdeck-decky-ui.path" \
  "$RDIR/usr/lib/systemd/system/armdeck-decky-ui.path"

# 首启 home seed：预置 webpack 版 Loader（当前 Steam 镜像正是 webpack UI）；
# plugin_loader.service 的 ExecStartPre=apply 会在每次启动时再校正。
TARGET_USER="${TARGET_USER:-armdeck}"
ids="$(awk -F: -v u="$TARGET_USER" '$1==u {print $3 ":" $4}' "$RDIR/etc/passwd" 2>/dev/null | head -1)"
[[ -n "$ids" ]] || ids="1000:1000"
uid="${ids%%:*}"
gid="${ids##*:}"
hb="$RDIR/home/$TARGET_USER/homebrew"
install -d -m 0755 "$hb/services" "$hb/plugins" "$hb/settings"
install -m 0755 "$SRC/usr/share/decky-loader/webpack/PluginLoader" \
  "$hb/services/PluginLoader"
install -m 0644 "$SRC/usr/share/decky-loader/webpack/.loader.version" \
  "$hb/services/.loader.version"
chown -R "$uid:$gid" "$hb" 2>/dev/null || true

# plugin_loader / armdeck-decky-ui.path 只在 Steam 会话按需启动，不再随
# multi-user.target 自启；清理旧镜像里已启用的 symlink。
systemctl --root "$RDIR" disable plugin_loader.service 2>/dev/null || true
systemctl --root "$RDIR" disable armdeck-decky-ui.path 2>/dev/null || true
rm -f "$RDIR/etc/systemd/system/multi-user.target.wants/plugin_loader.service" \
      "$RDIR/etc/systemd/system/multi-user.target.wants/armdeck-decky-ui.path"

ok "decky-loader installed (Decky Loader ARM64 webpack/vite + store)"
