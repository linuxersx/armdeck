#!/usr/bin/env bash
# 从 Mesa main 源码构建 PanVK（KPA / MT6785 当前实际使用的 Vulkan 驱动），
# 产物落 experiments/panvk-mesa-main/{libvulkan_panfrost.so,panfrost_icd.aarch64.json}。
#
# 与 packages/panvk27/build.sh 的区别：那个构建的是 JimVulkan/mali-panvk fork；
# 这个直接取上游 main + packages/panvk-mesa-main/patches 的三个补丁。真正
# 的编译逻辑在 scripts/build-panvk-mesa-main.sh。
#
# 默认复用已有产物；只有传 force/clean 时才重新编译（Mesa 编译较慢）。
set -euo pipefail

DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$DIR/../.." && pwd)"
OUT="$REPO/experiments/panvk-mesa-main"
SO="$OUT/libvulkan_panfrost.so"
SCRIPT="$REPO/scripts/build-panvk-mesa-main.sh"
PATCHES="$DIR/patches"
CTR="${CTR:-panvk-mesa-main-builder}"
IMAGE="${PKG_IMAGE:-abl-builder:aarch64}"
WORK="$REPO/experiments/panvk-mesa-main-work"

if [[ -f "$SO" && "${1:-}" != "force" && "${1:-}" != "clean" ]]; then
    echo ">> panvk-mesa-main 产物已存在：${SO}（./build.sh force 重新构建）"
    exit 0
fi

[[ -f "$SCRIPT" ]] || { echo "缺少 $SCRIPT" >&2; exit 1; }
[[ -d "$PATCHES" ]] || { echo "缺少补丁目录 $PATCHES" >&2; exit 1; }

echo ">> 准备 Mesa main PanVK 构建"
mkdir -p "$OUT" "$WORK"

if ! docker inspect "$CTR" >/dev/null 2>&1; then
    docker run -d --name "$CTR" --platform linux/arm64 \
        -v "$WORK:/work" -v "$OUT:/out" "$IMAGE" sleep infinity >/dev/null
elif [[ "$(docker inspect -f '{{.State.Running}}' "$CTR")" != "true" ]]; then
    docker start "$CTR" >/dev/null
fi

docker cp "$SCRIPT" "$CTR:/work/build-panvk-mesa-main.sh"
docker exec "$CTR" rm -rf /work/patches
docker exec "$CTR" mkdir -p /work/patches
for p in "$PATCHES"/*.patch; do
    docker cp "$p" "$CTR:/work/patches/$(basename "$p")"
done

docker exec "$CTR" bash -lc '
    set -e
    pacman -Sy --noconfirm >/dev/null 2>&1 || true
    pacman -S --needed --noconfirm --overwrite "*" \
        base-devel meson ninja python-mako python-yaml glslang vulkan-headers \
        llvm clang libdrm expat zlib libxcb libxshmfence xorgproto \
        wayland wayland-protocols libx11 libxrandr libxfixes >/dev/null 2>&1
    export https_proxy=${https_proxy:-http://host.docker.internal:7890}
    export http_proxy=${http_proxy:-http://host.docker.internal:7890}
    SRC=/work/mesa-main OUT=/out PATCHES=/work/patches \
        bash /work/build-panvk-mesa-main.sh
'

echo ">> 产物：$SO"
ls -lh "$SO"
