#!/usr/bin/env bash
# Cemu (Wii U emulator) — official Linux ARM64 action build.
#
# Stable Cemu releases are x86_64 only. The official Action Builds page ships
# native Linux arm64 binaries (cemu-bin-linux-arm) built from main. We pin the
# verified build (commit 3b10316) and vendor the 16MB zip in this package so the
# build stays reproducible even when the action build rotates.
set -euo pipefail
: "${RDIR:?RDIR not set}"
: "${ROOT_DIR:?ROOT_DIR not set}"
. "$ROOT_DIR/scripts/common.sh" 2>/dev/null || {
  log(){ echo "$*"; }; ok(){ :; }; warn(){ echo "WARN: $*" >&2; }; die(){ echo "$*" >&2; exit 1; }
}

CEMU_COMMIT="3b10316"
ZIP="$ROOT_DIR/packages/cemu/cemu-bin-linux-arm-${CEMU_COMMIT}.zip"
SHA="2bc7c98e32c9252d87ac23c913623c306e08c4cf13419cd1bf9d364e52ed5723"

[[ -f "$ZIP" ]] || die "missing Cemu arm64 zip: $ZIP"
printf '%s  %s\n' "$SHA" "$ZIP" | sha256sum -c - >/dev/null || die "Cemu zip checksum mismatch"

unzip_zip() {
  # bsdtar handles zip; the Arch build container has no Info-ZIP unzip.
  bsdtar -xf "$1" -C "$2"
}

log "extracting Cemu action build ${CEMU_COMMIT}"
rm -rf "$RDIR/opt/cemu"
install -d -m 0755 "$RDIR/opt/cemu"
unzip_zip "$ZIP" "$RDIR/opt/cemu"
[[ -x "$RDIR/opt/cemu/Cemu" ]] || die "Cemu extract failed"

install -d -m 0755 "$RDIR/usr/local/bin" "$RDIR/usr/share/applications"
for size in 256x256 128x128 64x64 48x48 32x32; do
  install -d -m 0755 "$RDIR/usr/share/icons/hicolor/$size/apps"
  install -Dm644 "$ROOT_DIR/packages/cemu/info.cemu.Cemu.png" \
    "$RDIR/usr/share/icons/hicolor/$size/apps/info.cemu.Cemu.png"
done

cat > "$RDIR/usr/local/bin/cemu" <<'EOF'
#!/bin/sh
exec /opt/cemu/Cemu "$@"
EOF
chmod 0755 "$RDIR/usr/local/bin/cemu"

cat > "$RDIR/usr/share/applications/info.cemu.Cemu.desktop" <<'EOF'
[Desktop Entry]
Type=Application
Name=Cemu
GenericName=Wii U Emulator
Comment=Wii U emulator (ARM64)
Exec=/usr/local/bin/cemu %f
Icon=info.cemu.Cemu
Terminal=false
Categories=Game;Emulator;
Keywords=wiiu;wii u;nintendo;emulator;
StartupWMClass=Cemu
EOF
chmod 0644 "$RDIR/usr/share/applications/info.cemu.Cemu.desktop"

ok "Cemu action build ${CEMU_COMMIT} (Linux arm64) installed"
