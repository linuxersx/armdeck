#!/usr/bin/env bash
# Pack the canonical ESP payload into a standalone FAT32 image.
# Layout matches p1 of the SD image:
#   ARMDECK/{Image.gz,initramfs.gz,dtbs.img,cmdline.txt,title.txt,SHA256SUMS}
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
CTR="${CTR:-armdeck-unified-builder}"
KERNEL_TREE="${KERNEL_TREE:-linux-mtk-qcom}"
ASSETS="${ASSETS_DIR:-/out/unified-assets}"
OUT_HOST="${OUT_IMG:-$ROOT/packages/linux/out/esp-armdeck.img}"
OUT_BASE="$(basename "$OUT_HOST")"
ESP_SIZE="${ESP_SIZE:-1073741824}"

case "$OUT_HOST" in
    "$ROOT/packages/linux/out/"*) ;;
    *) echo "OUT_IMG must live under packages/linux/out (shared with the builder)" >&2; exit 1 ;;
esac

CTR="$CTR" KERNEL_TREE="$KERNEL_TREE" bash "$ROOT/scripts/ensure-unified-builder.sh"

docker exec "$CTR" bash -lc "
set -e
ASSETS='$ASSETS'
IMG='/out/$OUT_BASE'
for f in Image.gz initramfs.gz dtbs.img; do
    [ -f \"\$ASSETS/\$f\" ] || { echo \"missing: \$ASSETS/\$f\" >&2; exit 1; }
done
rm -f \"\$IMG\"
truncate -s $ESP_SIZE \"\$IMG\"
mkfs.vfat -F 32 -n ARMDECK_ESP \"\$IMG\" >/dev/null
mmd -i \"\$IMG\" ::/ARMDECK
for f in Image.gz initramfs.gz dtbs.img cmdline.txt title.txt SHA256SUMS; do
    [ -f \"\$ASSETS/\$f\" ] || continue
    mcopy -i \"\$IMG\" \"\$ASSETS/\$f\" \"::/ARMDECK/\$f\"
done
echo '>> ESP image:'
mdir -i \"\$IMG\" ::/ARMDECK
ls -lh \"\$IMG\"
"

echo ">> $OUT_HOST"
