#!/usr/bin/env bash
# Build the unified (MTK + QCOM) initramfs in the unified builder.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
CTR="${CTR:-armdeck-unified-builder}"
KERNEL_TREE="${KERNEL_TREE:-linux-mtk-qcom}"

bash "$ROOT/scripts/ensure-unified-builder.sh"

echo ">> building unified initramfs (MTK + QCOM)"
docker exec "$CTR" bash -lc '
set -e
STUB=/out/mtkqcom-rootfs-stub
rm -rf "$STUB"
mkdir -p "$STUB/usr/lib/firmware"
ln -sfn usr/lib "$STUB/lib"
ln -sfn /out/mtkqcom-modules/usr/lib/modules "$STUB/usr/lib/modules"
for f in regulatory.db regulatory.db.p7s; do
    [ -f "/out/$f" ] && cp -a "/out/$f" "$STUB/usr/lib/firmware/"
done
ROOT_DIR=/work \
ROOTFS_DIR="$STUB" \
KERNEL_SRC=/kernel \
OUT=/out/INITRAMFS-qcom \
INCLUDE_QCOM=1 \
QCOM_MODBASE=/out/mtkqcom-modules/usr \
bash /work/packages/initramfs/build-initramfs.sh
'

bash "$ROOT/scripts/make-unified-assets.sh"

# LK MT6785（KPA / Air Mini）的 ramdisk 窗口只有 64MB
# （LK_RAMDISK_MAX_SIZE = 0x4000000，顶到 LK_DT_BASE），超过会在
# boot_linux 前 memcpy 越界挂死。这里用 60MB 留余量，构建即失败。
IR="$ROOT/packages/linux/out/unified-assets/initramfs.gz"
sz=$(stat -f %z "$IR" 2>/dev/null || stat -c %s "$IR")
limit=$((60 * 1024 * 1024))
if [ "$sz" -gt "$limit" ]; then
    echo "ERROR: initramfs.gz = $((sz / 1024 / 1024)) MB，超过 LK MT6785 的 60MB 安全线" >&2
    echo "       检查 packages/initramfs/build-initramfs.sh 是否又把大固件/模块带进来了" >&2
    exit 1
fi
echo ">> initramfs.gz: $((sz / 1024 / 1024)) MB（LK MT6785 上限 64MB）"
