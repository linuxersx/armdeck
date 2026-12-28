#!/usr/bin/env bash
# 安装 Box64 v0.4.4（ARM64 + Box32）到 /usr/local/bin/box64。
# 默认 binfmt 仍由 FEX 提供，使用 armdeck-x86-backend 切换后端。
# Install Box64 v0.4.4 (ARM64 + Box32) to /usr/local/bin/box64.
# FEX remains the default binfmt backend; switch with armdeck-x86-backend.
set -euo pipefail
: "${RDIR:?RDIR not set}"
: "${ROOT_DIR:?ROOT_DIR not set}"
. "$ROOT_DIR/scripts/common.sh" 2>/dev/null || {
  log(){ echo "$*"; }; ok(){ :; }; warn(){ echo "WARN: $*" >&2; }; die(){ echo "$*" >&2; exit 1; }
}

DIR="$ROOT_DIR/packages/box64"
ASSET="$DIR/box64-v0.4.4-arm64.tar.xz"

[[ -f "$ASSET" ]] || die "missing $ASSET"
log "installing Box64: $(basename "$ASSET")"
tar --no-same-owner -xJf "$ASSET" -C "$RDIR"
chmod 0755 "$RDIR/usr/local/bin/box64"
chown 0:0 "$RDIR/usr/local/bin/box64"
ok "Box64 installed (/usr/local/bin/box64)"
