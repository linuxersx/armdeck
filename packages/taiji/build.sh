#!/usr/bin/env bash
# 从远端 Git 源码构建 taiji-bin 包。
#
# 默认通过 scripts/ensure-git-workspace.sh 拉取
# https://github.com/linuxersx/taiji-desktop（含 armdeck-osk/picker/install-gui）。
# 本仓库同时保留预编译包；默认已有包就跳过，force 时强制从源码重建：
#
#   ./packages/taiji/build.sh force
#
# 本地覆盖（开发调试）：
#   NOVARETRO_DIR=/path/to/taiji-desktop ./packages/taiji/build.sh force
set -euo pipefail

DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$DIR/../.." && pwd)"
OUT="${OUT_DIR:-$DIR}"
PKG="$(find "$OUT" -maxdepth 1 -name 'taiji-bin-*.pkg.tar.zst' 2>/dev/null | sort -V | tail -1)"

if [[ -n "$PKG" && "${1:-}" != "force" && "${1:-}" != "clean" ]]; then
    echo ">> taiji-bin 已存在：$(basename "$PKG")（./build.sh force 从源码重建）"
    exit 0
fi

# 源码解析顺序：NOVARETRO_DIR 本地覆盖 -> git 拉取缓存工作区。
NOVARETRO="${NOVARETRO_DIR:-}"
if [[ -z "$NOVARETRO" ]]; then
    if ! NOVARETRO="$(bash "$ROOT/scripts/ensure-git-workspace.sh")"; then
        if [[ -n "$PKG" ]]; then
            echo ">> git 拉取 Taiji 源码失败，保留已有 $(basename "$PKG")"
            exit 0
        fi
        echo "缺少 Taiji 源码（git 拉取失败）且没有现成 taiji-bin 包" >&2
        exit 1
    fi
fi
if [[ ! -d "$NOVARETRO" ]]; then
    if [[ -n "$PKG" ]]; then
        echo ">> 未找到 Taiji 源码（NOVARETRO_DIR=${NOVARETRO}），保留已有 $(basename "$PKG")"
        exit 0
    fi
    echo "缺少 Taiji 源码（NOVARETRO_DIR=${NOVARETRO}）且没有现成 taiji-bin 包" >&2
    exit 1
fi

echo ">> 从源码构建 taiji-bin（${NOVARETRO}）"
# 1) 编译 aarch64 payload（Docker + taiji-build-env:bookworm）
bash "$NOVARETRO/scripts/make-arch-bin-payload.sh"
# 2) 打成 pacman 包（Docker + taiji-pkgbuild-env:archlinuxarm）
bash "$NOVARETRO/scripts/build-arch-bin-package.sh"

SRC_PKG="$(find "$NOVARETRO/packaging/arch-bin" -maxdepth 1 -name 'taiji-bin-*.pkg.tar.zst' | sort -V | tail -1)"
[[ -n "$SRC_PKG" ]] || { echo "源码构建没有产出 taiji-bin 包" >&2; exit 1; }

mkdir -p "$OUT"
cp -f "$SRC_PKG" "$OUT/"
echo ">> 产物：$OUT/$(basename "$SRC_PKG")"
