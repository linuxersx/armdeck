#!/usr/bin/env bash
# Create/verify the persistent aarch64 builder used by the unified kernel,
# initramfs, rootfs and SD-image steps.
#
# Mounts:
#   $REPO                                -> /work
#   $REPO/packages/linux/$KERNEL_TREE    -> /kernel
#   $REPO/packages/linux/out             -> /out
#   $REPO/out/.cache/pacman              -> /tmp/armdeck-pacman-cache
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
CTR="${CTR:-armdeck-unified-builder}"
IMG="${IMG:-abl-builder:aarch64}"
KERNEL_TREE="${KERNEL_TREE:-linux-mtk-qcom}"
CACHE="${PACMAN_CACHE_DIR:-$ROOT/out/.cache/pacman}"

mkdir -p "$CACHE"

if docker inspect "$CTR" >/dev/null 2>&1; then
    src="$(docker inspect -f '{{range .Mounts}}{{if eq .Destination "/kernel"}}{{.Source}}{{end}}{{end}}' "$CTR" 2>/dev/null || true)"
    if [ "$src" != "$ROOT/packages/linux/$KERNEL_TREE" ]; then
        echo "!! $CTR 的 /kernel 挂载是 '$src'，期望 '$ROOT/packages/linux/$KERNEL_TREE'" >&2
        echo "   docker rm -f $CTR 后重试（会重建容器）。" >&2
        exit 1
    fi
    if [ "$(docker inspect -f '{{.State.Running}}' "$CTR")" != "true" ]; then
        echo ">> 启动已存在的容器 $CTR"
        docker start "$CTR" >/dev/null
    fi
else
    echo ">> 创建统一构建容器 $CTR"
    docker run -d --name "$CTR" --platform linux/arm64 \
        -v "$ROOT:/work" \
        -v "$ROOT/packages/linux/$KERNEL_TREE:/kernel" \
        -v "$ROOT/packages/linux/out:/out" \
        -v "$CACHE:/tmp/armdeck-pacman-cache" \
        -w /work "$IMG" sleep infinity >/dev/null
fi

docker exec "$CTR" bash -lc 'command -v mkfs.btrfs >/dev/null 2>&1' \
    || docker exec "$CTR" bash -lc '
        set -e
        cat > /etc/pacman.d/mirrorlist <<EOF
Server = https://mirrors.tuna.tsinghua.edu.cn/archlinuxarm/\$arch/\$repo
Server = https://mirrors.ustc.edu.cn/archlinuxarm/\$arch/\$repo
EOF
        pacman -Syy --noconfirm --needed btrfs-progs
    '

docker exec "$CTR" bash -lc 'command -v pacman mksquashfs mkfs.btrfs sfdisk mtools zstd >/dev/null' \
    || { echo "!! $CTR 缺少构建工具（pacman/mksquashfs/...）" >&2; exit 1; }

echo ">> $CTR ready  kernel=$KERNEL_TREE"
