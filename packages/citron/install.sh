#!/usr/bin/env bash
# Citron 占位脚本（仓库不包含任何 Citron 二进制/源码）。
#
# 上游 Citron 仓库与 nightly 分发已因任天堂 DMCA 下架，本仓库不再携带
# 相关制品；仅保留此占位脚本。若本机自行放置了合法的本地 payload，
# 脚本会在校验通过后安装；否则只告警并跳过，不中断 rootfs 构建。
#
# 本地 payload 查找顺序（均不随仓库发布）：
#   1. CITRON_PAYLOAD=/path/to/citron-aarch64-<TAG>.tar.zst
#   2. $ROOT_DIR/out/local/citron/citron-aarch64-<TAG>.tar.zst
#   3. 本目录 citron-aarch64-<TAG>.tar.zst（本地临时放入）
#   4. $CITRON_CACHE/citron-aarch64.tar.zst（旧缓存）
set -euo pipefail
: "${RDIR:?RDIR not set}"
: "${ROOT_DIR:?ROOT_DIR not set}"
if [[ -f "$ROOT_DIR/scripts/common.sh" ]]; then
  . "$ROOT_DIR/scripts/common.sh"
else
  log(){ echo "$*"; }; ok(){ :; }; warn(){ echo "WARN: $*" >&2; }; die(){ echo "$*" >&2; exit 1; }
fi

TAG="9e4430cb6364"
SHA="37d24aeabdda33f0f6612ab497d3b25db5245507308177e3cc33162dc7f960fd"
BASE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
CACHE="${CITRON_CACHE:-/tmp/armdeck-citron}"

check_payload() {
  local f="$1"
  [[ -n "$f" && -f "$f" ]] || return 1
  printf '%s  %s\n' "$SHA" "$f" | sha256sum -c - >/dev/null 2>&1
}

TAR=""
for candidate in \
  "${CITRON_PAYLOAD:-}" \
  "$ROOT_DIR/out/local/citron/citron-aarch64-${TAG}.tar.zst" \
  "$BASE/citron-aarch64-${TAG}.tar.zst" \
  "$CACHE/citron-aarch64.tar.zst"
do
  if check_payload "$candidate"; then
    TAR="$candidate"
    break
  fi
done

if [[ -z "$TAR" ]]; then
  warn "Citron payload not found locally (not distributed with this repo); skipping"
  exit 0
fi

log "using local Citron payload: $TAR"
log "extracting Citron payload"
rm -rf "$RDIR/opt/nextendo-citron"
install -d -m 0755 "$RDIR/opt/nextendo-citron"
tar --zstd -xf "$TAR" -C "$RDIR/opt/nextendo-citron"
[[ -x "$RDIR/opt/nextendo-citron/bin/citron" ]] || die "Citron extract failed"

install -d -m 0755 "$RDIR/usr/local/bin" "$RDIR/usr/share/applications" \
  "$RDIR/usr/share/icons/hicolor/256x256/apps"
cat > "$RDIR/usr/local/bin/citron" <<'CITRONEOF'
#!/bin/sh
export SHARUN_DIR=/opt/nextendo-citron
exec /opt/nextendo-citron/bin/citron "$@"
CITRONEOF
chmod 0755 "$RDIR/usr/local/bin/citron"

install -Dm644 "$RDIR/opt/nextendo-citron/org.citron_emu.citron.png" \
  "$RDIR/usr/share/icons/hicolor/256x256/apps/org.citron_emu.citron.png"

cat > "$RDIR/usr/share/applications/org.citron_emu.citron.desktop" <<'EOF2'
[Desktop Entry]
Type=Application
Name=Citron
GenericName=Switch Emulator
Comment=Nintendo Switch emulator (ARM64)
Exec=/usr/local/bin/citron %f
Icon=org.citron_emu.citron
Terminal=false
Categories=Game;Emulator;
Keywords=Nintendo;Switch;
StartupWMClass=org.citron_emu.citron
EOF2
chmod 0644 "$RDIR/usr/share/applications/org.citron_emu.citron.desktop"

ok "Citron nightly installed (local aarch64 payload)"
