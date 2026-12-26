#!/usr/bin/env bash
set -euo pipefail
: "${RDIR:?RDIR not set}"
: "${ROOT_DIR:?ROOT_DIR not set}"
. "$ROOT_DIR/scripts/common.sh" 2>/dev/null || {
  log(){ echo "$*"; }; ok(){ :; }; warn(){ echo "WARN: $*" >&2; }; die(){ echo "$*" >&2; exit 1; }
}

# USB MTP 开关作为独立包安装。taiji-bin 的 depends 里有它，必须在
# taiji 之前进 pacman 数据库，否则依赖解析会失败。
MTP_PKG="$(find "$ROOT_DIR/packages/armdeck-usb-mtp" -maxdepth 1 \
    -name 'armdeck-usb-mtp-*.pkg.tar.zst' 2>/dev/null | sort | tail -1)"
if [[ -n "$MTP_PKG" ]]; then
  log "installing armdeck-usb-mtp: $(basename "$MTP_PKG")"
  $PACMAN -U --needed "$MTP_PKG"
  # 包里的脚本可能比 packages/armdeck-system/ 旧（taiji-pkgbuild-env 不可用时
  # 无法重新 makepkg）；以仓库源文件为准覆盖，保证软重配版本进镜像。
  install -Dm755 "$ROOT_DIR/packages/armdeck-system/armdeck-usb-mtp" \
    "$RDIR/usr/libexec/armdeck-usb-mtp"
  ok "armdeck-usb-mtp installed"
else
  warn "missing armdeck-usb-mtp package (pkg/armdeck-usb-mtp/)"
fi
