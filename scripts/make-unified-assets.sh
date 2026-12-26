#!/usr/bin/env bash
# Assemble the canonical files written to the SD-card ESP:
#   Image.gz initramfs.gz dtbs.img cmdline.txt title.txt SHA256SUMS
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
KERNEL_TREE="${KERNEL_TREE:-linux-mtk-qcom}"
OUT="$ROOT/packages/linux/out"
A="$OUT/unified-assets"

mkdir -p "$A"

[ -f "$ROOT/packages/linux/$KERNEL_TREE/arch/arm64/boot/Image.gz" ] || {
    echo "missing Image.gz; run make kernel first" >&2; exit 1
}
[ -f "$OUT/INITRAMFS-qcom" ] || {
    echo "missing $OUT/INITRAMFS-qcom; run make initramfs first" >&2; exit 1
}

cp -f "$ROOT/packages/linux/$KERNEL_TREE/arch/arm64/boot/Image.gz" "$A/Image.gz"
cp -f "$OUT/INITRAMFS-qcom" "$A/initramfs.gz"

if [ ! -f "$A/dtbs.img" ]; then
    bash "$ROOT/scripts/build-dtbs-img.sh"
fi

# Single source of truth for the SD boot cmdline.  Device-specific arguments
# (fbcon rotation, MTK clk/pd safety) live in each DTB's /chosen/bootargs.
CMDLINE_SRC="$ROOT/distributions/armdeck/cmdline.txt"
if [ -f "$CMDLINE_SRC" ]; then
    cp -f "$CMDLINE_SRC" "$A/cmdline.txt"
else
    printf '%s\n' 'console=tty0 console=ttyGS0 loglevel=8 ignore_loglevel rootwait panic=10 armdeck.root=sd' > "$A/cmdline.txt"
fi

printf 'ARMDECK\n' > "$A/title.txt"

( cd "$A" && sha256sum Image.gz initramfs.gz dtbs.img cmdline.txt title.txt > SHA256SUMS )

echo ">> unified assets: $A"
ls -lh "$A"
cat "$A/SHA256SUMS"
