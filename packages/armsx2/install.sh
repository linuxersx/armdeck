#!/usr/bin/env bash
# ARMSX2 (PS2 emulator, ARM64) — install the official Linux arm64 build.
#
# The upstream release is an AppImage.  We extract it at build time and install
# the AppDir payload under /opt/armsx2, so the running system never executes an
# AppImage and does not need FUSE.  A normal wrapper + .desktop entry is
# installed so Taiji can discover it.
set -euo pipefail
: "${RDIR:?RDIR not set}"
: "${ROOT_DIR:?ROOT_DIR not set}"
. "$ROOT_DIR/scripts/common.sh" 2>/dev/null || {
  log(){ echo "$*"; }; ok(){ :; }; warn(){ echo "WARN: $*" >&2; }; die(){ echo "$*" >&2; exit 1; }
}

VER="2.9.2"
URL="https://github.com/ARMSX2/ARMSX2/releases/download/${VER}/ARMSX2-${VER}-Linux-arm64-4K-pages.AppImage"
SHA="c1749b8ae2c9a698a74735da6d55387f6aca173b5f5809bfa42c506510bd3540"
CACHE="${ARMSX2_CACHE:-/tmp/armdeck-armsx2}"
APP="$CACHE/ARMSX2.AppImage"
ROOT="$CACHE/squashfs-root"

mkdir -p "$CACHE"

if [[ ! -f "$APP" ]] || ! printf '%s  %s\n' "$SHA" "$APP" | sha256sum -c - >/dev/null 2>&1; then
  log "downloading ARMSX2 ${VER} (Linux arm64, 4K pages)"
  curl -4 -fL --retry 3 --max-time 900 "$URL" -o "$APP.part"
  mv "$APP.part" "$APP"
fi
printf '%s  %s\n' "$SHA" "$APP" | sha256sum -c - >/dev/null || die "ARMSX2 checksum mismatch"

log "extracting ARMSX2 AppImage payload"
rm -rf "$ROOT"
chmod +x "$APP"
(cd "$CACHE" && "$APP" --appimage-extract >/dev/null 2>&1)
[[ -x "$ROOT/usr/bin/armsx2-qt" ]] || die "ARMSX2 extract failed"

install -d -m 0755 "$RDIR/opt/armsx2"
cp -a "$ROOT/." "$RDIR/opt/armsx2/"
# squashfs-root is 0700; cp -a keeps that on the target, making the payload
# unreadable for armdeck ("opens then instantly exits"). Normalize it.
chmod 0755 "$RDIR/opt/armsx2"
chmod -R a+rX "$RDIR/opt/armsx2"

install -d -m 0755 "$RDIR/usr/local/bin" "$RDIR/usr/share/applications"
# Taiji resolves icons from hicolor 256/128/64/48/32, not 512.
for size in 256x256 128x128 64x64 48x48 32x32; do
  install -d -m 0755 "$RDIR/usr/share/icons/hicolor/$size/apps"
  install -Dm644 "$ROOT/usr/share/icons/hicolor/512x512/apps/ARMSX2.png" \
    "$RDIR/usr/share/icons/hicolor/$size/apps/ARMSX2.png"
done
cat > "$RDIR/usr/local/bin/armsx2" <<'EOF'
#!/bin/sh
exec /opt/armsx2/usr/bin/armsx2-qt "$@"
EOF
chmod 0755 "$RDIR/usr/local/bin/armsx2"

cat > "$RDIR/usr/share/applications/net.armsx2.ARMSX2.desktop" <<'EOF'
[Desktop Entry]
Type=Application
Name=ARMSX2
GenericName=PlayStation 2 Emulator
Comment=PlayStation 2 emulator (ARM64)
Exec=/usr/local/bin/armsx2 %f
Icon=ARMSX2
Terminal=false
Categories=Game;Emulator;
Keywords=game;emulator;
StartupWMClass=ARMSX2
EOF
chmod 0644 "$RDIR/usr/share/applications/net.armsx2.ARMSX2.desktop"

ok "ARMSX2 ${VER} installed (native payload, no AppImage runtime)"
