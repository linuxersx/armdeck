#!/usr/bin/env bash
# xemu (original Xbox emulator) — official ARM64 Linux build.
#
# Upstream ships a type-2 AppImage. We extract it at build time so the running
# system never needs FUSE, and install the AppDir payload under /opt/xemu.
# The bundled libs are kept in /opt/xemu/usr/lib (the binary has
# RUNPATH=$ORIGIN/../lib); system Mesa provides GL/EGL/Vulkan.
set -euo pipefail
: "${RDIR:?RDIR not set}"
: "${ROOT_DIR:?ROOT_DIR not set}"
. "$ROOT_DIR/scripts/common.sh" 2>/dev/null || {
  log(){ echo "$*"; }; ok(){ :; }; warn(){ echo "WARN: $*" >&2; }; die(){ echo "$*" >&2; exit 1; }
}

VER="0.8.139"
URL="https://github.com/xemu-project/xemu/releases/download/v${VER}/xemu-${VER}-aarch64.AppImage"
SHA="5f132b3a97c365bf22e8dc286954586ee0cf2202d63958dfcebc8fe9d742ecd4"
CACHE="${XEMU_CACHE:-/tmp/armdeck-xemu}"
APP="$CACHE/xemu.AppImage"
ROOT="$CACHE/squashfs-root"

mkdir -p "$CACHE"

if [[ ! -f "$APP" ]] || ! printf '%s  %s\n' "$SHA" "$APP" | sha256sum -c - >/dev/null 2>&1; then
  log "downloading xemu ${VER} (Linux arm64)"
  curl -4 -fL --retry 3 --max-time 900 "$URL" -o "$APP.part"
  mv "$APP.part" "$APP"
fi
printf '%s  %s\n' "$SHA" "$APP" | sha256sum -c - >/dev/null || die "xemu checksum mismatch"

log "extracting xemu AppImage payload"
rm -rf "$ROOT"
chmod +x "$APP"
(cd "$CACHE" && "$APP" --appimage-extract >/dev/null 2>&1)
[[ -x "$ROOT/usr/bin/xemu" ]] || die "xemu extract failed"

rm -rf "$RDIR/opt/xemu"
install -d -m 0755 "$RDIR/opt/xemu"
cp -a "$ROOT/." "$RDIR/opt/xemu/"
# The AppImage's squashfs root is mode 0700; cp -a applies that to the target,
# which makes /opt/xemu unreadable for the desktop user (apps then "crash").
chmod 0755 "$RDIR/opt/xemu"
chmod -R a+rX "$RDIR/opt/xemu"

install -d -m 0755 "$RDIR/usr/local/bin" "$RDIR/usr/share/applications"
# Taiji resolves icons from hicolor 256/128/64/48/32, not 512.
for size in 256x256 128x128 64x64 48x48 32x32; do
  install -d -m 0755 "$RDIR/usr/share/icons/hicolor/$size/apps"
  install -Dm644 "$ROOT/usr/share/icons/hicolor/256x256/apps/xemu.png" \
    "$RDIR/usr/share/icons/hicolor/$size/apps/xemu.png"
done
install -d -m 0755 "$RDIR/usr/share/icons/hicolor/scalable/apps"
install -Dm644 "$ROOT/usr/share/icons/hicolor/scalable/apps/xemu.svg" \
  "$RDIR/usr/share/icons/hicolor/scalable/apps/xemu.svg"

cat > "$RDIR/usr/local/bin/xemu" <<'EOF'
#!/bin/sh
# xemu 需要 OpenGL 4.0 + geometry shader；Mali/Panfrost 原生 GL 只有 3.1。
# 在 Mali 设备上用 Zink（PanVK）提供 GL 4.0，其他 GPU 保持默认。
gpu=""
for f in /sys/class/drm/card*/device/of_node/compatible; do
    [ -e "$f" ] || continue
    gpu="$gpu $(tr '\0' ' ' < "$f" 2>/dev/null)"
done
case "$gpu" in
    *mali*)
        export MESA_LOADER_DRIVER_OVERRIDE=zink
        export MESA_GL_VERSION_OVERRIDE=4.0
        export MESA_GLSL_VERSION_OVERRIDE=400
        ;;
esac
exec /opt/xemu/usr/bin/xemu "$@"
EOF
chmod 0755 "$RDIR/usr/local/bin/xemu"

cat > "$RDIR/usr/share/applications/xemu.desktop" <<'EOF'
[Desktop Entry]
Type=Application
Name=xemu
GenericName=Xbox Emulator
Comment=Original Xbox emulator (ARM64)
Exec=/usr/local/bin/xemu %f
Icon=xemu
Terminal=false
Categories=Game;Emulator;
Keywords=xbox;original;game;console;emulator;
StartupWMClass=xemu
EOF
chmod 0644 "$RDIR/usr/share/applications/xemu.desktop"

ok "xemu ${VER} installed (native AppDir payload, no AppImage runtime)"
