#!/usr/bin/env bash
# 从远端 Git 源码构建 armdeck-osk 包。
#
# 默认通过 scripts/ensure-git-workspace.sh 拉取
# https://github.com/linuxersx/armdeck-osk。源码构建入口：
#
#   ./packages/armdeck-osk/build.sh force
#
# 本地覆盖（开发调试）：
#   NOVARETRO_DIR=/path/to/workspace ./packages/armdeck-osk/build.sh force
#
# 容器选择：优先复用已有的 taiji-arch-build（已装好 osk 依赖），
# 否则创建 armdeck-osk-builder 并安装依赖。
# 默认已有包就跳过（make packages 不会因此变慢）。
set -euo pipefail

DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$DIR/../.." && pwd)"
OUT="${OUT_DIR:-$DIR}"
PKG="$(find "$OUT" -maxdepth 1 -name 'armdeck-osk-*.pkg.tar.zst' 2>/dev/null | sort -V | tail -1)"
IMAGE="${OSK_IMAGE:-menci/archlinuxarm:latest}"

CTR="${CTR:-}"
if [[ -z "$CTR" ]]; then
    if docker inspect taiji-arch-build >/dev/null 2>&1; then
        CTR=taiji-arch-build
    else
        CTR=armdeck-osk-builder
    fi
fi

if [[ -n "$PKG" && "${1:-}" != "force" && "${1:-}" != "clean" ]]; then
    echo ">> armdeck-osk 包已存在：$(basename "$PKG")（./build.sh force 从源码重建）"
    exit 0
fi

# 源码解析顺序：NOVARETRO_DIR 本地覆盖 -> git 拉取缓存工作区。
NOVARETRO="${NOVARETRO_DIR:-}"
if [[ -z "$NOVARETRO" ]]; then
    if ! NOVARETRO="$(bash "$ROOT/scripts/ensure-git-workspace.sh")"; then
        if [[ -n "$PKG" ]]; then
            echo ">> git 拉取源码失败，保留已有 $(basename "$PKG")"
            exit 0
        fi
        echo "缺少 armdeck-osk 源码（git 拉取失败）且没有现成包" >&2
        exit 1
    fi
fi
OSK_SRC="$NOVARETRO/armdeck-osk"
if [[ ! -d "$OSK_SRC" ]]; then
    if [[ -n "$PKG" ]]; then
        echo ">> 未找到 armdeck-osk 源码（NOVARETRO_DIR=${NOVARETRO}），保留已有 $(basename "$PKG")"
        exit 0
    fi
    echo "缺少 armdeck-osk 源码（NOVARETRO_DIR=${NOVARETRO}）且没有现成包" >&2
    exit 1
fi

PKGVER="$(sed -n 's/^pkgver=//p' "$OSK_SRC/packaging/arch-bin/PKGBUILD" | head -1)"
[[ -n "$PKGVER" ]] || { echo "无法从 PKGBUILD 读取 pkgver" >&2; exit 1; }

echo ">> 从源码构建 armdeck-osk ${PKGVER}（容器 ${CTR}）"

# 复用已有容器前确认源码挂载确实是当前工作区（/src 或 /work 均可）。
WANT_SRC="$(cd "$NOVARETRO" && pwd -P)"
if docker inspect "$CTR" >/dev/null 2>&1; then
    MOUNT_OK=0
    while IFS= read -r m; do
        [[ -n "$m" && -d "$m" ]] || continue
        if [[ "$(cd "$m" && pwd -P)" == "$WANT_SRC" ]]; then
            MOUNT_OK=1
            break
        fi
    done < <(docker inspect -f '{{range .Mounts}}{{if or (eq .Destination "/src") (eq .Destination "/work")}}{{.Source}}{{"\n"}}{{end}}{{end}}' "$CTR" 2>/dev/null || true)
    if [[ "$MOUNT_OK" != 1 ]]; then
        echo ">> 容器 $CTR 源码挂载已过期，重建以使用 $WANT_SRC"
        docker rm -f "$CTR" >/dev/null
    fi
fi

if ! docker inspect "$CTR" >/dev/null 2>&1; then
    docker run -d --name "$CTR" --privileged --security-opt seccomp=unconfined \
        -v "$NOVARETRO:/src:ro" "$IMAGE" sleep infinity >/dev/null
fi
if [ "$(docker inspect -f '{{.State.Running}}' "$CTR")" != "true" ]; then
    docker start "$CTR" >/dev/null
fi

# 容器的 /src 挂载可能来自其他包（例如 picker 的 taiji-arch-build），
# 先补齐 osk 所需依赖与 builder 用户，再开始构建。
docker exec "$CTR" bash -lc '
    set -e
    missing=0
    for p in fakeroot cmake pkgconf wayland-protocols \
             cairo pango wayland librime librime-data fontconfig freetype2 sdl2 libpng zlib; do
        pacman -Q "$p" >/dev/null 2>&1 || missing=1
    done
    if [ "$missing" = 1 ]; then
        pacman -Syu --noconfirm --needed base-devel fakeroot \
            cmake pkgconf wayland-protocols cairo pango wayland \
            librime librime-data fontconfig freetype2 sdl2 libpng zlib
    fi
    id builder >/dev/null 2>&1 || useradd -m builder
'

docker exec "$CTR" bash -lc '
    set -e
    if [ -d /src/armdeck-osk ]; then SRC=/src/armdeck-osk
    elif [ -d /work/armdeck-osk ]; then SRC=/work/armdeck-osk
    else echo "找不到 armdeck-osk 源码挂载（/src 或 /work）" >&2; exit 1; fi

    rm -rf /tmp/oskbuild
    mkdir -p /tmp/oskbuild/armdeck-osk-'"$PKGVER"'
    cp -a "$SRC/." /tmp/oskbuild/armdeck-osk-'"$PKGVER"'/
    rm -rf /tmp/oskbuild/armdeck-osk-'"$PKGVER"'/.git \
           /tmp/oskbuild/armdeck-osk-'"$PKGVER"'/build \
           /tmp/oskbuild/armdeck-osk-'"$PKGVER"'/.DS_Store
    cp "$SRC/packaging/arch-bin/PKGBUILD" /tmp/oskbuild/
    cp "$SRC"/packaging/arch-bin/*.install /tmp/oskbuild/
    cd /tmp/oskbuild
    tar -czf armdeck-osk-'"$PKGVER"'.tar.gz armdeck-osk-'"$PKGVER"'
    SHA=$(sha256sum armdeck-osk-'"$PKGVER"'.tar.gz | awk "{print \$1}")
    sed -i "s|^sha256sums=.*|sha256sums=(\"$SHA\")|" PKGBUILD
    chown -R builder:builder /tmp/oskbuild
    su builder -c "cd /tmp/oskbuild && PKGEXT=.pkg.tar.zst makepkg --nodeps -f -C"
'

BUILT="$(docker exec "$CTR" bash -lc 'ls -1 /tmp/oskbuild/*.pkg.tar.zst 2>/dev/null | head -1')"
[[ -n "$BUILT" ]] || { echo "源码构建没有产出 armdeck-osk 包" >&2; exit 1; }
mkdir -p "$OUT"
docker cp "$CTR:$BUILT" "$OUT/"
echo ">> 产物：$OUT/$(basename "$BUILT")"
