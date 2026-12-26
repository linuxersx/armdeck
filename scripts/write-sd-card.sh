#!/usr/bin/env bash
# 把两分区 ArmDeck 镜像写到 SD 卡。
#
#   sudo bash scripts/write-sd-card.sh /dev/disk4
#   IMG=/path/to/armdeck-sd.img sudo bash scripts/write-sd-card.sh /dev/disk4
#
# 输入：out/armdeck/armdeck-sd.img.zst（make image 的产物）
#       也接受 .img / .gz；解压由 unpack-image.sh 处理，没装 zstd 也能写
# 布局：p1 FAT32 ESP + p2 btrfs ARMDECK（rootfs A/B + @home/@var/@overlayA/B）
set -euo pipefail

DISK="${1:?用法: sudo bash $0 /dev/disk4}"
REPO="$(cd "$(dirname "$0")/.." && pwd)"
IMG="${IMG:-$REPO/out/armdeck/armdeck-sd.img.zst}"

[ -f "$IMG" ] || { echo "缺少镜像: $IMG（先运行 make image）" >&2; exit 1; }
[[ "$DISK" =~ ^/dev/disk[0-9]+$ ]] || { echo "请传整盘设备，例如 /dev/disk4（不要带 s1）" >&2; exit 1; }

if [ "${ASSUME_YES:-0}" != "1" ]; then
    echo "将把 $IMG 写入 $DISK，磁盘上的数据会被清空。"
    printf '输入 WRITE 继续: '
    read -r answer
    [ "$answer" = "WRITE" ] || { echo "已取消"; exit 1; }
fi

RAW="${DISK/\/dev\/disk//dev/rdisk}"

echo ">> 卸载 $DISK"
diskutil unmountDisk "$DISK" >/dev/null 2>&1 || true

echo ">> 写入两分区镜像（解压 -> 尾部补零对齐 4MiB -> dd iflag=fullblock）"
bash "$REPO/scripts/unpack-image.sh" "$IMG" - | python3 -c '
import sys
inp, out = sys.stdin.buffer, sys.stdout.buffer
total = 0
while True:
    b = inp.read(1 << 20)
    if not b:
        break
    out.write(b)
    total += len(b)
pad = (-total) % (4 * 1024 * 1024)
if pad:
    out.write(b"\0" * pad)
out.flush()
' | sudo dd of="$RAW" bs=4m iflag=fullblock status=progress

sync
echo ">> 完成，弹出"
diskutil eject "$DISK" >/dev/null 2>&1 || true
