#!/usr/bin/env bash
# 从 panvk_r2_layer.c 编译 VK_LAYER_KONKR_robustness2。
#
# 产物：packages/panvk-r2-layer/libVkLayer_konkr_robustness2.so
#
# 默认复用已有的 .so；只有源码比产物新，或显式传 force/clean 时才重新编译。
set -euo pipefail

DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$DIR/../.." && pwd)"
SRC="$DIR/panvk_r2_layer.c"
OUT="$DIR/libVkLayer_konkr_robustness2.so"
CTR="${CTR:-armdeck-pkgbuilder}"
IMAGE="${PKG_IMAGE:-abl-builder:aarch64}"

if [[ -f "$OUT" && "$OUT" -nt "$SRC" && "${1:-}" != "force" && "${1:-}" != "clean" ]]; then
    echo ">> panvk-r2-layer 已是最新：${OUT}（./build.sh force 重新编译）"
    exit 0
fi

echo ">> 编译 VK_LAYER_KONKR_robustness2"
if ! docker inspect "$CTR" >/dev/null 2>&1; then
    docker run -d --name "$CTR" --platform linux/arm64 \
        -v "$REPO:/work" -w /work "$IMAGE" sleep infinity >/dev/null
elif [ "$(docker inspect -f '{{.State.Running}}' "$CTR")" != "true" ]; then
    docker start "$CTR" >/dev/null
fi

docker exec "$CTR" bash -lc '
    set -e
    pacman -Sy --noconfirm >/dev/null 2>&1 || true
    pacman -S --needed --noconfirm --overwrite "*" vulkan-headers >/dev/null 2>&1
    gcc -O2 -fPIC -shared -Wall \
        -o /work/packages/panvk-r2-layer/libVkLayer_konkr_robustness2.so \
        /work/packages/panvk-r2-layer/panvk_r2_layer.c
'

echo ">> 产物：$OUT"
ls -l "$OUT"
