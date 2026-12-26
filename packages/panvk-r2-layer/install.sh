#!/usr/bin/env bash
set -euo pipefail
: "${RDIR:?RDIR not set}"
: "${ROOT_DIR:?ROOT_DIR not set}"
. "$ROOT_DIR/scripts/common.sh" 2>/dev/null || {
  log(){ echo "$*"; }; ok(){ :; }; warn(){ echo "WARN: $*" >&2; }; die(){ echo "$*" >&2; exit 1; }
}

vk="${VULKAN_SRC:-}"
if [[ -z "$vk" ]]; then
  if [[ -f /out/libvulkan_panfrost.so ]]; then
    vk=/out
  else
    vk="$ROOT_DIR/packages/linux/out"
  fi
fi


# Vulkan ICD（我们验证过的 PanVK 构建）
  if [[ -f "$vk/libvulkan_panfrost.so" ]]; then
    install -Dm755 "$vk/libvulkan_panfrost.so" "$RDIR/usr/lib/libvulkan_panfrost.so"
    install -Dm644 "$vk/panfrost_icd.aarch64.json" \
      "$RDIR/usr/share/vulkan/icd.d/panfrost_icd.aarch64.json"
    log "installed PanVK ICD"
  else
    die "no libvulkan_panfrost.so at $vk — run make packages first"
  fi
