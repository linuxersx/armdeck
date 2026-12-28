#!/usr/bin/env bash
# 准备 FEX 的 Arch Linux x86_64 RootFS 压缩包（缓存在 packages/fex/out/）。
# RootFS 会在首次启动时由 armdeck-fex-unpack.service 按 Steam 客户端相同的
# 流程解压到用户 home，不直接解压进 rootfs 镜像。
# Prepare the FEX Arch Linux x86_64 RootFS squashfs image under
# packages/fex/out/. The image is unpacked on first boot by
# armdeck-fex-unpack.service, not extracted into the rootfs image.
set -euo pipefail

DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
OUT="${OUT_DIR:-$DIR/out}"
ROOTFS_NAME=ArchLinux
ROOTFS_URL="https://rootfs.fex-emu.gg/ArchLinux/2026-08-11/ArchLinux.sqsh"
ROOTFS_SQSH="${FEX_ROOTFS_SQSH:-$OUT/$ROOTFS_NAME.sqsh}"

if [[ -f "$ROOTFS_SQSH" && "${1:-}" != "force" ]]; then
    echo ">> FEX RootFS 压缩包已存在：$ROOTFS_SQSH"
    exit 0
fi
if [[ "${FEX_ROOTFS_SKIP:-0}" = "1" ]]; then
    echo ">> FEX_ROOTFS_SKIP=1，跳过 RootFS 下载"
    exit 0
fi

mkdir -p "$(dirname "$ROOTFS_SQSH")"
echo ">> 下载 FEX Arch Linux RootFS（约 1.3 GB，保留 squashfs 不在构建机解压）"
curl -fL --retry 3 -o "$ROOTFS_SQSH.tmp" "$ROOTFS_URL"
mv -f "$ROOTFS_SQSH.tmp" "$ROOTFS_SQSH"
echo ">> FEX RootFS 就绪：$ROOTFS_SQSH ($(stat -f %z "$ROOTFS_SQSH" 2>/dev/null || stat -c %s "$ROOTFS_SQSH") bytes)"
