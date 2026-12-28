#!/usr/bin/env bash
# 准备 FEX 的 Arch Linux x86_64 RootFS（缓存在 packages/fex/out/）。
# FEX 可执行文件本身已内置于 fex-2612.1-armv8.2.tar.xz；
# 这里只下载并解压 RootFS，避免把 4GB+ 的根文件系统提交进仓库。
# Prepare the FEX Arch Linux x86_64 RootFS under packages/fex/out/.
# The FEX binaries are vendored in fex-2612.1-armv8.2.tar.xz; only the
# multi-GB rootfs is fetched at build time and stays untracked.
set -euo pipefail

DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
OUT="${OUT_DIR:-$DIR/out}"
ROOTFS_NAME=ArchLinux
ROOTFS_URL="https://rootfs.fex-emu.gg/ArchLinux/2026-08-11/ArchLinux.sqsh"
ROOTFS_SQSH="${FEX_ROOTFS_SQSH:-$OUT/ArchLinux.sqsh}"
ASSET="$DIR/fex-2612.1-armv8.2.tar.xz"

[[ -f "$ASSET" ]] || { echo "missing $ASSET" >&2; exit 1; }
if [[ -f "$OUT/$ROOTFS_NAME/pkglist.x86_64.txt" && "${1:-}" != "force" ]]; then
    echo ">> FEX RootFS 已存在：$OUT/$ROOTFS_NAME"
    exit 0
fi
if [[ "${FEX_ROOTFS_SKIP:-0}" = "1" ]]; then
    echo ">> FEX_ROOTFS_SKIP=1，跳过 RootFS 下载"
    exit 0
fi

mkdir -p "$OUT"
if [[ ! -f "$ROOTFS_SQSH" ]]; then
    echo ">> 下载 FEX Arch Linux RootFS（约 1.3 GB）"
    curl -fL --retry 3 -o "$ROOTFS_SQSH.tmp" "$ROOTFS_URL"
    mv -f "$ROOTFS_SQSH.tmp" "$ROOTFS_SQSH"
fi

if command -v unsquashfs >/dev/null 2>&1; then
    rm -rf "$OUT/$ROOTFS_NAME"
    unsquashfs -f -d "$OUT/$ROOTFS_NAME" "$ROOTFS_SQSH" >/dev/null
else
    echo ">> 使用 alpine 容器解压 RootFS"
    docker run --rm -v "$OUT:/out" alpine:latest sh -lc '
        set -e
        apk add --no-cache squashfs-tools >/dev/null
        rm -rf /out/ArchLinux
        unsquashfs -f -d /out/ArchLinux /out/ArchLinux.sqsh >/dev/null
    '
fi
if [[ "$ROOTFS_SQSH" = "$OUT/ArchLinux.sqsh" ]]; then
    rm -f "$ROOTFS_SQSH"
fi
echo ">> FEX RootFS 就绪：$OUT/$ROOTFS_NAME"
