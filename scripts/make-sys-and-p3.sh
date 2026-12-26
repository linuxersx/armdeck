#!/usr/bin/env bash
# Copyright (c) 2026 ArmDeck
# 在构建容器内生成两分区布局所需的中间件：
#   out/.tmp/ARMDECKSYS      squashfs 根文件系统（供更新包/安装器使用）
#   out/.tmp/ARMDECK_DATA.img btrfs 数据+系统镜像（p2，GPT 名 ARMDECK）
#     @home @var @overlayA @overlayB
#     system/ARMDECKSYS.A
set -euo pipefail

ROOTFS_DIR="${ROOTFS_DIR:-/tmp/armdeck-rootfs}"
OUT="${OUT:-/work/out/.tmp}"
DATA_SIZE="${DATA_SIZE:-6500000000}"

[ -d "$ROOTFS_DIR" ] || { echo "missing rootfs dir: $ROOTFS_DIR" >&2; exit 1; }
mkdir -p "$OUT"

echo ">> mksquashfs -> $OUT/ARMDECKSYS"
rm -f "$OUT/ARMDECKSYS"
mksquashfs "$ROOTFS_DIR" "$OUT/ARMDECKSYS" -comp zstd -Xcompression-level 12 \
    -noappend -no-xattrs -quiet

sys_bytes=$(stat -c %s "$OUT/ARMDECKSYS")
# 初始数据分区需要容纳一份 rootfs + @home/@var/overlay 余量。
limit=$((DATA_SIZE - 512 * 1024 * 1024))
if [ "$sys_bytes" -gt "$limit" ]; then
    echo "ARMDECKSYS ($sys_bytes bytes) 超过初始 DATA 限制 ($limit bytes, DATA_SIZE=$DATA_SIZE)" >&2
    exit 1
fi

echo ">> btrfs data/system image -> $OUT/ARMDECK_DATA.img ($((DATA_SIZE/1024/1024)) MiB)"
# 放在 $OUT 下并优先硬链接 ARMDECKSYS，避免容器 /tmp 再拷贝一份 4GB 大文件。
# Keep seed under $OUT and hardlink ARMDECKSYS to avoid another 4GB copy in /tmp.
SEED="$OUT/armdeck-data-seed"
rm -rf "$SEED"
mkdir -p "$SEED/@home" "$SEED/@var" "$SEED/@overlayA" "$SEED/@overlayB" "$SEED/system"
ln "$OUT/ARMDECKSYS" "$SEED/system/ARMDECKSYS.A" 2>/dev/null || \
    cp -f "$OUT/ARMDECKSYS" "$SEED/system/ARMDECKSYS.A"

rm -f "$OUT/ARMDECK_DATA.img"
truncate -s "$DATA_SIZE" "$OUT/ARMDECK_DATA.img"
mkfs.btrfs -q -f -L ARMDECK_DATA \
    -r "$SEED" \
    --subvol rw:@home --subvol rw:@var \
    --subvol rw:@overlayA --subvol rw:@overlayB \
    --inode-flags nodatacow:@overlayA --inode-flags nodatacow:@overlayB \
    --compress zstd "$OUT/ARMDECK_DATA.img"

rm -rf "$SEED"
ls -lh "$OUT/ARMDECKSYS" "$OUT/ARMDECK_DATA.img"
