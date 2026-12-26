#!/usr/bin/env bash
# Install the MinUI frontend into the target rootfs.
#
# Runtime tree lives under /home/<user>/minui (writable, on the data partition)
# and is created/populated on first boot by minui-seed.service from the
# read-only seed in /usr/share/minui. MinUI runs as an SDDM session
# (KMSDRM + evdev), not a systemd service.
#
# The seed payload is prebuilt under packages/minui/payload (from
# armdeck-experiments/minui); run ./build.sh to refresh it from that source.
set -euo pipefail
: "${RDIR:?RDIR not set}"
: "${ROOT_DIR:?ROOT_DIR not set}"
. "$ROOT_DIR/scripts/common.sh" 2>/dev/null || {
  log(){ echo "$*"; }; ok(){ :; }; warn(){ echo "WARN: $*" >&2; }; die(){ echo "$*" >&2; exit 1; }
}

SRC="$ROOT_DIR/packages/minui"
TARGET_USER="${TARGET_USER:-armdeck}"
SEED="$RDIR/usr/share/minui"

[[ -x "$SRC/payload/bin/minui.elf" ]]   || die "missing packages/minui/payload/bin/minui.elf (run packages/minui/build.sh)"
[[ -x "$SRC/payload/bin/minarch.elf" ]] || die "missing packages/minui/payload/bin/minarch.elf"
[[ -f "$SRC/payload/lib/libmsettings.so" ]] || die "missing packages/minui/payload/lib/libmsettings.so"
[[ -d "$SRC/payload/res" ]]             || die "missing packages/minui/payload/res"

log "installing MinUI (seed -> /usr/share/minui, runtime tree via minui-seed.service)"
install -d -m 0755 "$SEED"
cp -a "$SRC/payload/bin"   "$SEED/"
cp -a "$SRC/payload/lib"   "$SEED/"
cp -a "$SRC/payload/res"   "$SEED/"
cp -a "$SRC/payload/paks"  "$SEED/"
cp -a "$SRC/payload/tools" "$SEED/"
cp -a "$SRC/payload/base"  "$SEED/"
install -m 0644 "$SRC/version" "$SEED/version"

# First-boot / upgrade seeder.
install -Dm755 "$SRC/minui-seed.sh"        "$RDIR/usr/libexec/minui-seed"
install -Dm644 "$SRC/minui-seed.service"   "$RDIR/etc/systemd/system/minui-seed.service"
systemctl --root "$RDIR" enable minui-seed.service 2>/dev/null || \
  warn "could not enable minui-seed.service"

# SDDM session + vtconsole/cpufreq helpers.
install -Dm755 "$SRC/deploy/minui-session"            "$RDIR/usr/local/bin/minui-session"
install -Dm644 "$SRC/deploy/minui.desktop"            "$RDIR/usr/share/wayland-sessions/minui.desktop"
install -Dm644 "$SRC/deploy/99-minui-vtconsole.rules" "$RDIR/etc/udev/rules.d/99-minui-vtconsole.rules"
install -Dm644 "$SRC/deploy/minui-vtconsole.conf"     "$RDIR/etc/tmpfiles.d/minui-vtconsole.conf"
install -Dm644 "$SRC/deploy/minui-cpufreq.conf"       "$RDIR/etc/tmpfiles.d/minui-cpufreq.conf"

install -d -m 0755 "$RDIR/usr/share/doc/minui"
[ -f "$SRC/README.md" ] && install -m 0644 "$SRC/README.md" "$RDIR/usr/share/doc/minui/README.md" || true

# Runtime tree is created on first boot; make sure the home parent exists and
# is owned by the session user so the seeder can populate it.
install -d -m 0755 -o "$TARGET_USER" -g "$TARGET_USER" "$RDIR/home/$TARGET_USER" 2>/dev/null || \
  install -d -m 0755 "$RDIR/home/$TARGET_USER"

ok "MinUI installed (seed /usr/share/minui; runtime /home/$TARGET_USER/minui on first boot)"
