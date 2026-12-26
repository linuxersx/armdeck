#!/usr/bin/env bash
# 从源码构建 PanVK 27（JimVulkan/mali-panvk，Mesa 27 fork），产物落
# experiments/panvk27/{libvulkan_panfrost.so,panfrost_icd.aarch64.json}。
#
# 真正的编译逻辑在 scripts/build-panvk-mali27.sh；这里只负责准备
# aarch64 构建容器、装依赖、把脚本送进去执行。
#
# 默认复用已有产物；只有传 force/clean 时才重新编译（Mesa 编译较慢）。
set -euo pipefail

DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$DIR/../.." && pwd)"
OUT="$REPO/experiments/panvk27"
SO="$OUT/libvulkan_panfrost.so"
SCRIPT="$REPO/scripts/build-panvk-mali27.sh"
CTR="${CTR:-panvk27-builder}"
IMAGE="${PKG_IMAGE:-abl-builder:aarch64}"
WORK="$REPO/experiments/panvk27-work"

if [[ -f "$SO" && "${1:-}" != "force" && "${1:-}" != "clean" ]]; then
    echo ">> panvk27 产物已存在：${SO}（./build.sh force 重新构建）"
    exit 0
fi

[[ -f "$SCRIPT" ]] || { echo "缺少 $SCRIPT" >&2; exit 1; }

echo ">> 准备 PanVK 27 源码构建"
mkdir -p "$OUT" "$WORK"

if ! docker inspect "$CTR" >/dev/null 2>&1; then
    docker run -d --name "$CTR" --platform linux/arm64 \
        -v "$WORK:/work" -v "$OUT:/out" "$IMAGE" sleep infinity >/dev/null
elif [ "$(docker inspect -f '{{.State.Running}}' "$CTR")" != "true" ]; then
    docker start "$CTR" >/dev/null
fi

docker cp "$SCRIPT" "$CTR:/work/build-panvk-mali27.sh"

docker exec "$CTR" bash -lc '
    set -e
    pacman -Sy --noconfirm >/dev/null 2>&1 || true
    pacman -S --needed --noconfirm --overwrite "*" \
        base-devel meson ninja python-mako python-yaml glslang vulkan-headers \
        llvm clang wayland wayland-protocols libdrm expat zlib \
        libxcb libxshmfence xorgproto >/dev/null 2>&1
    export https_proxy=${https_proxy:-http://host.docker.internal:7890}
    export http_proxy=${http_proxy:-http://host.docker.internal:7890}
    SRC=/work/mali-panvk OUT=/out bash /work/build-panvk-mali27.sh
'

echo ">> 产物：$SO"
ls -lh "$SO"
