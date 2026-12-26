#!/usr/bin/env bash
# Pack the LK/Android-v2 boot.img used by the current Konkr Linux port.
# Run on the host (macOS), not inside the Arch container.
set -euo pipefail

BASE="${BASE:-/Users/mizichao/armdeck}"
KOUT="${KOUT:-$BASE/kernel-7.3/out}"
ART="${ART:-$KOUT/konkr-arch}"
KERNEL="${KERNEL:-$KOUT/kernel-konkr/Image.gz}"
DTB="${DTB:-$KOUT/kernel-konkr/board.dtb}"
INITRAMFS="${INITRAMFS:-$ART/INITRAMFS}"
DTBO="${DTBO:-$KOUT/vulkan-dtbo.img}"
OUT="${OUT:-$ART/boot_konkr_arch_kde.img}"
PACK="$BASE/kernel-7.3/tools/pack_bootimg.py"
CONTAINER="${CONTAINER:-kernel-builder-7.3}"

for f in "$KERNEL" "$DTB" "$INITRAMFS" "$PACK"; do
    [[ -f "$f" ]] || { echo "missing: $f" >&2; exit 1; }
done
[[ -f "$DTBO" ]] || DTBO=""

# regulator_ignore_unused: 必须保留。late_initcall 的 regulator 清理会在几毫秒内
# 一次性关断 7 路未使用的 PMIC regulator（vmodem/vbif28/va09/vrf18/vsram_md/
# vufs/vapu），这个突发操作会把 eMMC 打进永久 busy 状态，表现为启动约 33 秒后
# 所有 eMMC 读写超时（Card stuck being busy）。逐路间隔 4 秒关断则完全正常，
# 说明是瞬时扰动而非某一路电源。
CMDLINE="${CMDLINE:-bootopt=64S3,32N2,64N2 buildvariant=user console=tty0 console=ttyGS0,115200 quiet loglevel=3 fbcon=rotate:1 rootwait mem_sleep_default=s2idle initdebug=1 regulator_ignore_unused}"

python3 "$PACK" \
    --kernel "$KERNEL" \
    --ramdisk "$INITRAMFS" \
    --dtb "$DTB" \
    --dtb-table \
    ${DTBO:+--dtbo "$DTBO"} \
    --cmdline "$CMDLINE" \
    --max-size 0x2200000 \
    -o "$OUT"

# The MTK LK accepts the same AVB footer layout as the existing images.
WORK="/tmp/konkr-boot.img"
docker cp "$OUT" "$CONTAINER:$WORK" >/dev/null
docker exec "$CONTAINER" avbtool add_hash_footer \
    --image "$WORK" --partition_name boot --partition_size 33554432 \
    --algorithm NONE
docker cp "$CONTAINER:$WORK" "$OUT" >/dev/null

echo "boot image: $OUT"
md5 "$OUT"
