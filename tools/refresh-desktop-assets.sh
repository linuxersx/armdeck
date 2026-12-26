#!/usr/bin/env bash
# Refresh the repo-local desktop payloads from a novaretro-lvgl checkout.
#
#   ./refresh-desktop-assets.sh [path-to-novaretro-lvgl]
#
# Copies the newest taiji-bin package, the SDDM theme, fonts, session files,
# sway/openbox configs and the wiliwili package into:
#   archlinux-konkr/taiji/
#   archlinux-konkr/wiliwili/
#
# build-rootfs-taiji.sh consumes those directories, so the rootfs build no
# longer depends on an external /work/taiji mount.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SRC="${1:-${TAIJI_SRC:-/Users/mizichao/Desktop/novaretro-lvgl}}"

[[ -d "$SRC" ]] || { echo "missing source checkout: $SRC" >&2; exit 1; }

TDIR="$ROOT/taiji"
WDIR="$ROOT/wiliwili"
mkdir -p "$TDIR" "$WDIR"

PKG="$(find "$SRC/packaging/arch-bin" -maxdepth 1 -name 'taiji-bin-*.pkg.tar.zst' | sort | tail -1)"
[[ -n "$PKG" ]] || { echo "no taiji-bin package in $SRC/packaging/arch-bin" >&2; exit 1; }

echo ">> taiji package: $(basename "$PKG")"
rm -f "$TDIR"/taiji-bin-*.pkg.tar.zst
cp -f "$PKG" "$TDIR/"

echo ">> SDDM theme + font + session files"
rm -rf "$TDIR/theme"
cp -a "$SRC/packaging/sddm/themes/taiji" "$TDIR/theme"
cp -f "$SRC/assets/fonts/TaijiCJK.ttf" "$TDIR/TaijiCJK.ttf"
cp -f "$SRC/packaging/sessions/taiji-wayland.desktop" "$TDIR/"
cp -f "$SRC/packaging/sessions/taiji-x11.desktop" "$TDIR/"
cp -f "$SRC/packaging/wayland/sway.conf" "$TDIR/sway.conf"
cp -f "$SRC/packaging/x11/openbox-rc.xml" "$TDIR/openbox-rc.xml"

if compgen -G "$WDIR/wiliwili-*.pkg.tar.zst" >/dev/null; then
  echo ">> wiliwili package already present: $(basename "$(ls -1t "$WDIR"/wiliwili-*.pkg.tar.zst | head -1)")"
else
  echo ">> NOTE: no wiliwili package in $WDIR"
  echo "   build one from the GLES2 tree and drop it there, e.g.:"
  echo "   pacman -Qip $WDIR/wiliwili-<version>-aarch64.pkg.tar.zst"
fi

echo
echo "Staged assets:"
ls -1sh "$TDIR" | tail -n +2
ls -1sh "$WDIR"
