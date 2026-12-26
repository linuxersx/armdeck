#!/usr/bin/env bash
set -euo pipefail
: "${RDIR:?RDIR not set}"
: "${ROOT_DIR:?ROOT_DIR not set}"
. "$ROOT_DIR/scripts/common.sh" 2>/dev/null || {
  log(){ echo "$*"; }; ok(){ :; }; warn(){ echo "WARN: $*" >&2; }; die(){ echo "$*" >&2; exit 1; }
}

# Steam wrapper（只是启动器，不是安装器）
install -Dm755 "$ROOT_DIR/packages/steam/core/steam" "$RDIR/usr/bin/steam"

# 客户端不再打进 home seed：清掉上一次构建可能残留的 Steam 树，
# 统一由首启 service 解包。
rm -rf "$RDIR/home/$TARGET_USER/.local/share/Steam" "$RDIR/home/$TARGET_USER/.steam"

# 预置的客户端 bundle 放进 rootfs，首启扩分区后由 systemd 解包到 /home。
# 安装器不进入 rootfs。
bundle="$ROOT_DIR/packages/steam/core/steam-arm64-client.tar.zst"
if [[ ! -f "$bundle" ]]; then
  die "missing $bundle（先运行 packages/steam/build.sh 生成客户端包）"
fi

install -d -m 0755 "$RDIR/usr/share/steam"
install -m 0644 "$bundle" "$RDIR/usr/share/steam/steam-arm64-client.tar.zst"

# 首启解包脚本 + service
install -Dm755 "$ROOT_DIR/packages/steam/armdeck-steam-unpack" \
  "$RDIR/usr/libexec/armdeck-steam-unpack"
install -Dm644 "$ROOT_DIR/packages/steam/armdeck-steam-unpack.service" \
  "$RDIR/etc/systemd/system/armdeck-steam-unpack.service"
install -d -m 0755 "$RDIR/var/lib/armdeck"
systemctl --root "$RDIR" enable armdeck-steam-unpack.service 2>/dev/null \
  || warn "could not enable armdeck-steam-unpack.service"

# 通用 gamescope DRM 会话 + 客户端更新入口。
install -Dm755 "$ROOT_DIR/packages/steam/armdeck-steam-session" \
  "$RDIR/usr/local/bin/armdeck-steam-session"
install -Dm644 "$ROOT_DIR/packages/steam/armdeck-steam.desktop" \
  "$RDIR/usr/share/wayland-sessions/armdeck-steam.desktop"
install -Dm755 "$ROOT_DIR/packages/steam/steam-update" \
  "$RDIR/usr/local/bin/steam-update"
install -Dm644 "$ROOT_DIR/packages/steam/steam-update.desktop" \
  "$RDIR/usr/share/applications/steam-update.desktop"

ok "Steam bundle staged in rootfs (unpacked on first boot after growroot)"
