#!/usr/bin/env bash
set -euo pipefail
: "${RDIR:?RDIR not set}"
: "${ROOT_DIR:?ROOT_DIR not set}"
. "$ROOT_DIR/scripts/common.sh" 2>/dev/null || {
  log(){ echo "$*"; }; ok(){ :; }; warn(){ echo "WARN: $*" >&2; }; die(){ echo "$*" >&2; exit 1; }
}

# wiliwili (Bilibili client, GLES2 build). The package is self-contained; its
# runtime dependencies (mpv, fmt, opencc, ...) are pulled from the mirrors by
# pacman during install.
WILIWILI_PKG="$(find "$WILIWILI_DIR" -maxdepth 1 -name 'wiliwili-*.pkg.tar.zst' 2>/dev/null | sort -V | tail -1)"
if [[ -n "$WILIWILI_PKG" ]]; then
  log "installing wiliwili package: $(basename "$WILIWILI_PKG")"
  $PACMAN -U --needed "$WILIWILI_PKG"
  ok "wiliwili installed"
else
  warn "no wiliwili package in $WILIWILI_DIR (skipping)"
fi
