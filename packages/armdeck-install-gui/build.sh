#!/usr/bin/env bash
# Build the armdeck-install-gui package from remote Git sources (or local override).
#   ./packages/armdeck-install-gui/build.sh force
#   NOVARETRO_DIR=/path/to/workspace ./packages/armdeck-install-gui/build.sh force
set -euo pipefail
DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$DIR/../.." && pwd)"
OUT="${OUT_DIR:-$DIR}"
CTR="${CTR:-taiji-arch-build}"
PKG="$(find "$OUT" -maxdepth 1 -name 'armdeck-install-gui-*.pkg.tar.zst' 2>/dev/null | sort -V | tail -1)"

if [[ -n "$PKG" && "${1:-}" != "force" && "${1:-}" != "clean" ]]; then
    echo ">> armdeck-install-gui 包已存在：$(basename "$PKG")（./build.sh force 重建）"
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
        echo "缺少 armdeck-install-gui 源码（git 拉取失败）且没有现成包" >&2
        exit 1
    fi
fi
SRC="$NOVARETRO/armdeck-install-gui"
if [[ ! -d "$SRC" ]]; then
    if [[ -n "$PKG" ]]; then
        echo ">> 未找到 armdeck-install-gui 源码（NOVARETRO_DIR=$NOVARETRO），保留已有 $(basename "$PKG")"
        exit 0
    fi
    echo "缺少 armdeck-install-gui 源码（NOVARETRO_DIR=$NOVARETRO）且没有现成包" >&2
    exit 1
fi
mkdir -p "$OUT"

echo ">> 生成源码 tarball"
"$SRC/packaging/make-source-tarball.sh"
TARBALL="$(find "$SRC/packaging/arch-bin" -maxdepth 1 -name '*.tar.gz' | sort -V | tail -1)"
if command -v sha256sum >/dev/null 2>&1; then
    SHA="$(sha256sum "$TARBALL" | awk '{print $1}')"
else
    SHA="$(shasum -a 256 "$TARBALL" | awk '{print $1}')"
fi

if ! docker inspect "$CTR" >/dev/null 2>&1; then
    echo "容器 $CTR 不存在；请先创建（参考 armdeck-picker/build.sh）" >&2
    exit 1
fi
docker start "$CTR" >/dev/null 2>&1 || true
docker exec "$CTR" sh -c 'command -v cmake >/dev/null && command -v makepkg >/dev/null && pkg-config --exists sdl2 && pkg-config --exists libpng' || {
    echo ">> 容器缺少构建依赖，安装 cmake/pkgconf/sdl2/libpng"
    docker exec "$CTR" pacman -S --noconfirm --needed base-devel fakeroot cmake pkgconf sdl2 libpng
}

docker exec "$CTR" rm -rf /tmp/aig-build
docker exec "$CTR" mkdir -p /tmp/aig-build
docker cp "$SRC/packaging/arch-bin/PKGBUILD" "$CTR:/tmp/aig-build/PKGBUILD" >/dev/null
docker cp "$TARBALL" "$CTR:/tmp/aig-build/" >/dev/null
docker exec "$CTR" sh -c '
  set -e
  cd /tmp/aig-build
  sed -i "s|^sha256sums=.*|sha256sums=(\x27'"$SHA"'\x27)|" PKGBUILD
  id builder >/dev/null 2>&1 || useradd -m builder
  chown -R builder:builder /tmp/aig-build
  su builder -c "cd /tmp/aig-build && LANG=C.UTF-8 LC_ALL=C.UTF-8 PKGEXT=.pkg.tar.zst makepkg --nodeps -f"
'
BUILT="$(docker exec "$CTR" sh -c 'ls -1 /tmp/aig-build/*.pkg.tar.zst 2>/dev/null | head -1')"
[[ -n "$BUILT" ]] || { echo "没有产出包" >&2; exit 1; }
docker cp "$CTR:$BUILT" "$OUT/"
echo ">> 产物：$OUT/$(basename "$BUILT")"
