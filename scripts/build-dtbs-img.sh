#!/usr/bin/env bash
# Build the multi-model DTBO container (dtbs.img).
#
# Entries (order/id are informational for ABL; LK uses id 1/2 and the custom
# tag):
#   id1  apamini   AYANEO Pocket Air Mini
#   id2  kpa       Konkr Pocket Advance
#   id3  odin3     AYN Odin 3
#   id4  odin2     AYN Odin 2
#   id5  odin2portal  AYN Odin 2 Portal
#   id6  odin3portal  AYN Odin 3 Portal
#   id7  pocketace    AYANEO Pocket ACE (SM8550)
#
# Source DTBs come from the unified kernel tree (linux-mtk-qcom), not from the
# old per-device output dirs.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
KERNEL_TREE="${KERNEL_TREE:-linux-mtk-qcom}"
DTB_DIR="$ROOT/packages/linux/$KERNEL_TREE/arch/arm64/boot/dts"
OUT_DIR="$ROOT/packages/linux/out/unified-assets"
OUT="$OUT_DIR/dtbs.img"

APA="$DTB_DIR/mediatek/mt6785-ayaneo-pocketair-mini.dtb"
KPA="$DTB_DIR/mediatek/mt6785-kpa-pocket-advance.dtb"
ODIN="$DTB_DIR/qcom/cq8725s-ayn-odin3.dtb"
ODIN2="$DTB_DIR/qcom/qcs8550-ayn-odin2.dtb"
ODIN2P="$DTB_DIR/qcom/qcs8550-ayn-odin2portal.dtb"
ODIN3P="$DTB_DIR/qcom/cq8725s-ayn-odin3portal.dtb"
POCKETACE="$DTB_DIR/qcom/qcs8550-ayaneo-pocketace.dtb"

for f in "$APA" "$KPA" "$ODIN" "$ODIN2" "$ODIN2P" "$ODIN3P" "$POCKETACE"; do
    [[ -f "$f" ]] || { echo "missing DTB: $f (run make dtbs first)" >&2; exit 1; }
done

mkdir -p "$OUT_DIR"

echo ">> dtbs.img: apamini(id1) + kpa(id2) + odin3(id3) + odin2(id4) + odin2portal(id5) + odin3portal(id6) + pocketace(id7)"
python3 "$ROOT/packages/linux/tools/pack_dtbs.py" -o "$OUT" \
    "apamini=$APA" \
    "kpa=$KPA" \
    "odin3=$ODIN" \
    "odin2=$ODIN2" \
    "odin2portal=$ODIN2P" \
    "odin3portal=$ODIN3P" \
    "pocketace=$POCKETACE"

# Keep the historical path working for older LK/boot scripts.
cp -f "$OUT" "$ROOT/packages/linux/out/dtbs.img"

# Also refresh the per-device board.dtb files used by the legacy boot-image
# path (LK's board.dtb fallback).
# macOS 的 BSD install 没有 -D（它的 -D 是 -D dest），统一用 mkdir + install -m。
mkdir -p "$ROOT/packages/linux/out/kernel-airmini" "$ROOT/packages/linux/out/kernel-kpa"
install -m644 "$APA" "$ROOT/packages/linux/out/kernel-airmini/board.dtb"
install -m644 "$KPA" "$ROOT/packages/linux/out/kernel-kpa/board.dtb"

echo ">> 产物: $OUT"
ls -lh "$OUT"
python3 - "$OUT" <<'PY'
import struct, sys
d = open(sys.argv[1], 'rb').read()
magic, total, hsz, esz, cnt, eoff, page, ver = struct.unpack_from('>8I', d, 0)
print(f"magic=0x{magic:08x} total={total} header={hsz} entry={esz} count={cnt} eoff={eoff}")
for i in range(cnt):
    off = eoff + i * esz
    sz, doff, tid, rev = struct.unpack_from('>4I', d, off)
    cust = d[off + 16: off + 32].split(b'\0')[0].decode('latin-1')
    print(f"  [{i}] id={tid} size={sz} off={doff} tag={cust!r}")
PY
