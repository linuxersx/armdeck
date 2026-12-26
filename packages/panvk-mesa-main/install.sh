#!/usr/bin/env bash
# 把 Mesa main 版 PanVK 装成默认的 panfrost Vulkan ICD。
#
# 只替换 Mesa 自带的 libvulkan_panfrost.so，不碰 Turnip/freedreno：
# 高通机型仍然使用 freedreno_icd + libvulkan_freedreno。
set -euo pipefail
: "${RDIR:?RDIR not set}"
: "${ROOT_DIR:?ROOT_DIR not set}"
. "$ROOT_DIR/scripts/common.sh" 2>/dev/null || {
  log(){ echo "$*"; }; ok(){ :; }; warn(){ echo "WARN: $*" >&2; }; die(){ echo "$*" >&2; exit 1; }
}

SRC="${PANVK_MESA_MAIN_SRC:-$ROOT_DIR/experiments/panvk-mesa-main}"
SO="$SRC/libvulkan_panfrost.so"

[[ -f "$SO" ]] || die "缺少 PanVK 产物：$SO（先运行 packages/panvk-mesa-main/build.sh）"

install -d -m 0755 "$RDIR/usr/lib" "$RDIR/usr/share/vulkan/icd.d"

# 替换 Mesa 自带的 panfrost 驱动。先 rm：Mesa 包可能装的是带版本号的
# 文件或符号链接，install 会跟随链接。
rm -f "$RDIR/usr/lib/libvulkan_panfrost.so"
install -m 0755 "$SO" "$RDIR/usr/lib/libvulkan_panfrost.so"

cat > "$RDIR/usr/share/vulkan/icd.d/panfrost_icd.aarch64.json" <<'EOF'
{
    "file_format_version": "1.0.0",
    "ICD": {
        "library_path": "/usr/lib/libvulkan_panfrost.so",
        "api_version": "1.3.0"
    }
}
EOF

ok "PanVK（Mesa main，MT6785）已装为默认 panfrost ICD"
