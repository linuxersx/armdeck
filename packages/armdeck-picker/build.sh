#!/usr/bin/env bash
# 从远端 Git 源码构建 armdeck-picker 包。
#
# 默认通过 scripts/ensure-git-workspace.sh 拉取
# https://github.com/linuxersx/armdeck-picker 及其依赖的 taiji-desktop 资源。
#
#   ./packages/armdeck-picker/build.sh force
#
# 本地覆盖（开发调试）：
#   NOVARETRO_DIR=/path/to/workspace ./packages/armdeck-picker/build.sh force
#
# 默认已有包就跳过（make packages 不会因此变慢）。
set -euo pipefail

DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$DIR/../.." && pwd)"
OUT="${OUT_DIR:-$DIR}"
PKG="$(find "$OUT" -maxdepth 1 -name 'armdeck-picker-*.pkg.tar.zst' 2>/dev/null | sort -V | tail -1)"
CTR="${CTR:-taiji-arch-build}"
IMAGE="${PKG_IMAGE:-menci/archlinuxarm:latest}"

if [[ -n "$PKG" && "${1:-}" != "force" && "${1:-}" != "clean" ]]; then
    echo ">> armdeck-picker 包已存在：$(basename "$PKG")（./build.sh force 从源码重建）"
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
        echo "缺少 armdeck-picker 源码（git 拉取失败）且没有现成包" >&2
        exit 1
    fi
fi
SRC="$NOVARETRO/armdeck-picker"
if [[ ! -d "$SRC" ]]; then
    if [[ -n "$PKG" ]]; then
        echo ">> 未找到 armdeck-picker 源码（NOVARETRO_DIR=$NOVARETRO），保留已有 $(basename "$PKG")"
        exit 0
    fi
    echo "缺少 armdeck-picker 源码（NOVARETRO_DIR=$NOVARETRO）且没有现成包" >&2
    exit 1
fi

mkdir -p "$OUT"
echo ">> 从源码构建 armdeck-picker"

# 复用已有容器前确认 /work 挂载的确实是当前源码工作区（避免旧本地路径残留）。
WANT_SRC="$(cd "$NOVARETRO" && pwd -P)"
if docker inspect "$CTR" >/dev/null 2>&1; then
    CUR_SRC="$(docker inspect -f '{{range .Mounts}}{{if eq .Destination "/work"}}{{.Source}}{{end}}{{end}}' "$CTR" 2>/dev/null || true)"
    CUR_REAL=""
    if [[ -n "$CUR_SRC" && -d "$CUR_SRC" ]]; then
        CUR_REAL="$(cd "$CUR_SRC" && pwd -P)"
    fi
    if [[ "$CUR_REAL" != "$WANT_SRC" ]]; then
        echo ">> 容器 $CTR 源码挂载已过期（${CUR_SRC:-无}），重建以使用 $WANT_SRC"
        docker rm -f "$CTR" >/dev/null
    fi
fi

if ! docker inspect "$CTR" >/dev/null 2>&1; then
    docker run -d --name "$CTR" --privileged --security-opt seccomp=unconfined \
        -v "$NOVARETRO:/work" "$IMAGE" sleep infinity >/dev/null
    docker exec "$CTR" bash -lc '
        set -e
        pacman -Syu --noconfirm --needed base-devel fakeroot \
            cmake pkgconf sdl2 libpng
        useradd -m builder
    '
elif [ "$(docker inspect -f '{{.State.Running}}' "$CTR")" != "true" ]; then
    docker start "$CTR" >/dev/null
fi

# 1) 生成自包含源码 tarball（含 vendored LVGL + CJK 字体）
docker exec "$CTR" sh /work/armdeck-picker/packaging/make-source-tarball.sh

# 2) 用最新 tarball 的 sha256 更新 PKGBUILD 副本，再 makepkg
docker exec "$CTR" bash -lc '
    set -e
    SRC=/work/armdeck-picker/packaging/arch-bin
    rm -rf /tmp/ap-build && mkdir -p /tmp/ap-build
    cp "$SRC/PKGBUILD" "$SRC/armdeck-picker.install" "$SRC"/*.tar.gz /tmp/ap-build/
    cd /tmp/ap-build
    TARBALL=$(ls -1 *.tar.gz | head -1)
    SHA=$(sha256sum "$TARBALL" | awk "{print \$1}")
    sed -i "s|^sha256sums=.*|sha256sums=(\"$SHA\")|" PKGBUILD
    chown -R builder:builder /tmp/ap-build
    su builder -c "cd /tmp/ap-build && PKGEXT=.pkg.tar.zst makepkg -f"
'

BUILT="$(docker exec "$CTR" bash -lc 'ls -1 /tmp/ap-build/*.pkg.tar.zst 2>/dev/null | head -1')"
[[ -n "$BUILT" ]] || { echo "源码构建没有产出 armdeck-picker 包" >&2; exit 1; }
docker cp "$CTR:$BUILT" "$OUT/"
echo ">> 产物：$OUT/$(basename "$BUILT")"
