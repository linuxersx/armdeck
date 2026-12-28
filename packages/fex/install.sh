#!/usr/bin/env bash
# 安装 FEX 2612.1（armv8.2）、Arch Linux RootFS 默认配置与 FEX binfmt。
# Install FEX 2612.1 (armv8.2), the Arch Linux RootFS default config and
# the default FEX binfmt rules for x86_64 / i386.
set -euo pipefail
: "${RDIR:?RDIR not set}"
: "${ROOT_DIR:?ROOT_DIR not set}"
. "$ROOT_DIR/scripts/common.sh" 2>/dev/null || {
  log(){ echo "$*"; }; ok(){ :; }; warn(){ echo "WARN: $*" >&2; }; die(){ echo "$*" >&2; exit 1; }
}

DIR="$ROOT_DIR/packages/fex"
ASSET="$DIR/fex-2612.1-armv8.2.tar.xz"
ROOTFS_SRC="$DIR/out/ArchLinux"

[[ -f "$ASSET" ]] || die "missing $ASSET"
log "installing FEX 2612.1: $(basename "$ASSET")"
tar --no-same-owner -xJf "$ASSET" -C "$RDIR"
chown -R 0:0 "$RDIR/usr/bin"/FEX* "$RDIR/usr/lib/aarch64-linux-gnu/fex-emu" \
  "$RDIR/usr/share/fex-emu" 2>/dev/null || true

# 默认 x86/x86_64 自动执行后端：FEX。
# 可通过 /usr/local/bin/armdeck-x86-backend 在 FEX / Box64 / off 间切换。
install -d -m 0755 "$RDIR/etc/binfmt.d"
cat > "$RDIR/etc/binfmt.d/armdeck-x86_64.conf" <<'EOF'
:FEX-x86_64:M:0:\x7fELF\x02\x01\x01\x00\x00\x00\x00\x00\x00\x00\x00\x00\x02\x00\x3e\x00:\xff\xff\xff\xff\xff\xfe\xfe\x00\x00\x00\x00\xff\xff\xff\xff\xff\xfe\xff\xff\xff:/usr/bin/FEX:POCF
EOF
cat > "$RDIR/etc/binfmt.d/armdeck-x86.conf" <<'EOF'
:FEX-x86:M:0:\x7fELF\x01\x01\x01\x00\x00\x00\x00\x00\x00\x00\x00\x00\x02\x00\x03\x00:\xff\xff\xff\xff\xff\xfe\xfe\x00\x00\x00\x00\xff\xff\xff\xff\xff\xfe\xff\xff\xff:/usr/bin/FEX:POCF
EOF
chmod 0644 "$RDIR/etc/binfmt.d/armdeck-x86_64.conf" "$RDIR/etc/binfmt.d/armdeck-x86.conf"

USER_HOME="$RDIR/home/$TARGET_USER"
CONF_DIR="$USER_HOME/.config/fex-emu"
install -d -m 0755 "$CONF_DIR"
printf '%s\n' '{"Config":{"RootFS":"ArchLinux"},"ThunksDB":{}}' > "$CONF_DIR/Config.json"
chmod 0644 "$CONF_DIR/Config.json"

if [[ -d "$ROOTFS_SRC" ]]; then
  ROOTFS_DST="$USER_HOME/.local/share/fex-emu/RootFS"
  install -d -m 0755 "$ROOTFS_DST"
  rm -rf "$ROOTFS_DST/ArchLinux"
  log "installing FEX RootFS (Arch Linux): $ROOTFS_SRC"
  cp -a "$ROOTFS_SRC" "$ROOTFS_DST/ArchLinux"
  chown -R "$KUID:$KGID" "$USER_HOME/.local" "$CONF_DIR"
else
  warn "FEX RootFS not staged in $ROOTFS_SRC; run packages/fex/build.sh first"
  warn "FEX auto-run/Epic launcher will not work until ArchLinux RootFS is installed"
  chown -R "$KUID:$KGID" "$CONF_DIR"
fi

ok "FEX installed (default x86 backend)"
