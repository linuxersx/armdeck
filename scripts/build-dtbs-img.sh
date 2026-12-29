#!/usr/bin/env bash
# Copyright (c) 2026 ArmDeck
# Build the multi-model DTBO container (dtbs.img).
#
# SM8250+ 批：MTK 2 台 + QCOM 28 台（SM8250/SM8550/SM8650/SM8750），
# 共 30 条，低于 LK SD_DTBO_MAX_ENTRIES=32。新增机型为盲适配，待实机验证。
# SM8250+ batch: 2 MTK + 28 QCOM devices (30 entries, <= LK limit 32).
# New models are blind-adapted and pending on-device verification.
#
# Entry order: id1 apamini / id2 kpa 保持给 LK 旧短码匹配；其余 QCOM 由 ABL
# 按 FDT model 匹配。Source DTBs come from linux-mtk-qcom.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
KERNEL_TREE="${KERNEL_TREE:-linux-mtk-qcom}"
DTB_DIR="$ROOT/packages/linux/$KERNEL_TREE/arch/arm64/boot/dts"
OUT_DIR="$ROOT/packages/linux/out/unified-assets"
OUT="$OUT_DIR/dtbs.img"

ENTRIES=(
	"apamini=$DTB_DIR/mediatek/mt6785-ayaneo-pocketair-mini.dtb"
	"kpa=$DTB_DIR/mediatek/mt6785-kpa-pocket-advance.dtb"
	"odin3=$DTB_DIR/qcom/cq8725s-ayn-odin3.dtb"
	"odin3portal=$DTB_DIR/qcom/cq8725s-ayn-odin3portal.dtb"
	"odin2=$DTB_DIR/qcom/qcs8550-ayn-odin2.dtb"
	"odin2portal=$DTB_DIR/qcom/qcs8550-ayn-odin2portal.dtb"
	"odin2mini=$DTB_DIR/qcom/qcs8550-ayntec-odin2mini.dtb"
	"thor=$DTB_DIR/qcom/qcs8550-ayntec-thor.dtb"
	"pocketace=$DTB_DIR/qcom/qcs8550-ayaneo-pocketace.dtb"
	"pocketdmg=$DTB_DIR/qcom/qcs8550-ayaneo-pocketdmg.dtb"
	"pocketds=$DTB_DIR/qcom/qcs8550-ayaneo-pocket-ds.dtb"
	"pocketevo=$DTB_DIR/qcom/qcs8550-ayaneo-pocketevo.dtb"
	"pockets1k=$DTB_DIR/qcom/qcs8550-ayaneo-pockets1k.dtb"
	"pockets2k=$DTB_DIR/qcom/qcs8550-ayaneo-pockets2k.dtb"
	"pocketsmini=$DTB_DIR/qcom/qcs8550-ayaneo-pocketsmini.dtb"
	"rp6=$DTB_DIR/qcom/qcs8550-retroidpocket-rp6.dtb"
	"rp6top=$DTB_DIR/qcom/qcs8550-retroidpocket-rp6-top-dpad.dtb"
	"nova=$DTB_DIR/qcom/qcs8550-retroidpocket-nova.dtb"
	"pockets2=$DTB_DIR/qcom/sm8650-ayaneo-pocket-s2.dtb"
	"konkrpf=$DTB_DIR/qcom/sm8650-konkr-pf.dtb"
	"konkrpfe=$DTB_DIR/qcom/sm8750-konkr-pf-elite.dtb"
	"thorlite=$DTB_DIR/qcom/sm8250-ayn-thorlite.dtb"
	"airypro=$DTB_DIR/qcom/sm8250-mangmi-air-y-pro.dtb"
	"pocketmax=$DTB_DIR/qcom/sm8250-mangmi-pocket-max.dtb"
	"rp5=$DTB_DIR/qcom/sm8250-retroidpocket-rp5.dtb"
	"rp5vx=$DTB_DIR/qcom/sm8250-retroidpocket-rp5-visionox.dtb"
	"rpflip2=$DTB_DIR/qcom/sm8250-retroidpocket-flip2.dtb"
	"rpflip2vx=$DTB_DIR/qcom/sm8250-retroidpocket-flip2-visionox.dtb"
	"rpmini=$DTB_DIR/qcom/sm8250-retroidpocket-rpmini.dtb"
	"rpminiv2=$DTB_DIR/qcom/sm8250-retroidpocket-rpminiv2.dtb"
)

for spec in "${ENTRIES[@]}"; do
	f="${spec#*=}"
	[[ -f "$f" ]] || { echo "missing DTB: $f (run make dtbs first)" >&2; exit 1; }
done

mkdir -p "$OUT_DIR"

echo ">> dtbs.img: ${#ENTRIES[@]} entries (MTK 2 + QCOM ${#ENTRIES[@]} total)"
python3 "$ROOT/packages/linux/tools/pack_dtbs.py" -o "$OUT" "${ENTRIES[@]}"

# Keep the historical path working for older LK/boot scripts.
cp -f "$OUT" "$ROOT/packages/linux/out/dtbs.img"

# Also refresh the per-device board.dtb files used by the legacy boot-image
# path (LK's board.dtb fallback).
mkdir -p "$ROOT/packages/linux/out/kernel-airmini" "$ROOT/packages/linux/out/kernel-kpa"
install -m644 "$DTB_DIR/mediatek/mt6785-ayaneo-pocketair-mini.dtb" \
	"$ROOT/packages/linux/out/kernel-airmini/board.dtb"
install -m644 "$DTB_DIR/mediatek/mt6785-kpa-pocket-advance.dtb" \
	"$ROOT/packages/linux/out/kernel-kpa/board.dtb"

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
