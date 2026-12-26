#!/usr/bin/env bash
# 从上游源码构建 PPSSPP（SDL 前端），产物 packages/ppsspp/out/PPSSPPSDL。
#
# 为什么不用 Arch 官方包：官方 PPSSPPSDL 构建时没找到 fontconfig，
# CJK 字符会画成方块。源码构建时只要装了 fontconfig + SDL2_ttf，
# CMake 会自动定义 USE_SDL2_TTF_FONTCONFIG（见上游 CMakeLists.txt）。
#
# 默认复用已有 out/PPSSPPSDL；./build.sh force 强制从源码重建（较慢）。
set -euo pipefail

DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$DIR/../.." && pwd)"
OUT="$DIR/out/PPSSPPSDL"
CTR="${CTR:-ppsspp-builder}"
IMAGE="${PKG_IMAGE:-abl-builder:aarch64}"
WORK="$REPO/ppsspp-work"
TAG="${PPSSPP_TAG:-v1.20.4}"

if [[ -f "$OUT" && "${1:-}" != "force" && "${1:-}" != "clean" ]]; then
    echo ">> PPSSPPSDL 已存在：${OUT}（./build.sh force 从源码重建）"
    exit 0
fi

echo ">> 从源码构建 PPSSPP ${TAG}"
mkdir -p "$WORK" "$DIR/out"

if ! docker inspect "$CTR" >/dev/null 2>&1; then
    docker run -d --name "$CTR" --platform linux/arm64 \
        -v "$WORK:/work" -w /work "$IMAGE" sleep infinity >/dev/null
elif [ "$(docker inspect -f '{{.State.Running}}' "$CTR")" != "true" ]; then
    docker start "$CTR" >/dev/null
fi

docker exec "$CTR" bash -lc '
    set -e
    pacman -Sy --noconfirm >/dev/null 2>&1 || true
    pacman -S --needed --noconfirm --overwrite "*" \
        base-devel cmake ninja git \
        sdl2 sdl2_ttf fontconfig freetype2 libpng libzip zlib snappy zstd \
        miniupnpc ffmpeg glew glslang vulkan-headers mesa libglvnd \
        libx11 libxext libxrandr libxi libxkbcommon wayland wayland-protocols \
        libdecor lz4 >/dev/null 2>&1
'

docker exec "$CTR" bash -lc '
    set -e
    export https_proxy=${https_proxy:-http://host.docker.internal:7890}
    export http_proxy=${http_proxy:-http://host.docker.internal:7890}
    cd /work
    if [ ! -d ppsspp/.git ]; then
        rm -rf ppsspp
        for try in 1 2 3; do
            if git clone --depth 1 --branch "'"$TAG"'" https://github.com/hrydgard/ppsspp.git ppsspp >/dev/null 2>&1; then
                break
            fi
            echo "clone failed (try $try), retrying..."
            sleep 3
        done
    fi
    cd ppsspp
    git submodule update --init --recursive --depth 1 \
        ext/armips ext/glslang ext/SPIRV-Cross ext/cpu_features \
        ext/rcheevos ext/naett ext/libchdr ext/lua ext/aemu_postoffice \
        ext/rapidjson ext/nanosvg ext/OpenXR-SDK
    if [ ! -f build/build.ninja ]; then
        rm -rf build
    fi
    cmake -S . -B build -G Ninja \
        -DCMAKE_BUILD_TYPE=Release \
        -DUSING_QT_UI=OFF \
        -DUSE_SYSTEM_LIBSDL2=ON \
        -DUSE_FFMPEG=OFF \
        -DUSE_SYSTEM_LIBZIP=OFF \
        -DUSE_SYSTEM_LIBPNG=OFF \
        -DUSE_SYSTEM_FREETYPE=ON \
        -DUSE_SYSTEM_SNAPPY=ON \
        -DUSE_SYSTEM_ZSTD=ON \
        -DUSE_SYSTEM_MINIUPNPC=ON \
        -DUSE_DISCORD=OFF \
        -DUSE_WAYLAND_WSI=ON
    cmake --build build --target PPSSPPSDL -j "$(nproc)"
    install -Dm755 build/PPSSPPSDL /work/out/PPSSPPSDL
'

cp -f "$WORK/out/PPSSPPSDL" "$OUT"
echo ">> 产物：$OUT"
ls -lh "$OUT"
