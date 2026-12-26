#!/usr/bin/env bash
# RPCS3 (PS3 emulator) — install the locally built aarch64 package.
#
# Build it with packages/rpcs3/build.sh first; this package intentionally does
# not compile during the rootfs build (it takes hours).
set -euo pipefail
: "${RDIR:?RDIR not set}"
: "${ROOT_DIR:?ROOT_DIR not set}"
. "$ROOT_DIR/scripts/common.sh" 2>/dev/null || {
  log(){ echo "$*"; }; ok(){ :; }; warn(){ echo "WARN: $*" >&2; }; die(){ echo "$*" >&2; exit 1; }
}

PKG="$(find "$ROOT_DIR/packages/rpcs3/out" -maxdepth 1 -name 'rpcs3*.pkg.tar.*' 2>/dev/null | sort -V | tail -1)"
if [[ -z "$PKG" ]]; then
  warn "rpcs3 package not built yet; skipping (run packages/rpcs3/build.sh)"
  exit 0
fi

log "installing $(basename "$PKG")"
$PACMAN -U --needed --noconfirm "$PKG"

# Taiji maps Terminal=false to "auto" and then runs ldd; RPCS3 links
# libncursesw (via LLVM), so Taiji mistakes it for a TUI and wraps it in
# konsole. Launch through a shell wrapper: ldd sees a script, not a dynamic
# executable, so Taiji keeps it as a normal GUI app. Also survives Taiji's
# periodic .desktop rescan, which would otherwise overwrite a manual setting.
install -d -m 0755 "$RDIR/usr/local/bin"
cat > "$RDIR/usr/local/bin/rpcs3-gui" <<'EOF'
#!/bin/sh
exec /usr/bin/rpcs3 "$@"
EOF
chmod 0755 "$RDIR/usr/local/bin/rpcs3-gui"
sed -i 's|^Exec=rpcs3 %f|Exec=/usr/local/bin/rpcs3-gui %f|' \
  "$RDIR/usr/share/applications/rpcs3.desktop"

ok "RPCS3 installed (GUI wrapper, no terminal)"
