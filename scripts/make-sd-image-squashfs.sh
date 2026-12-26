#!/usr/bin/env bash
# Copyright (c) 2026 ArmDeck
# 两分区整卡镜像（新布局）：
#   p1 ESP    FAT32  GPT 名 ESP    ARMDECK/{Image.gz,initramfs.gz,dtbs.img,cmdline.txt,title.txt}
#   p2 ARMDECK btrfs GPT 名 ARMDECK  @home @var @overlayA @overlayB system/ARMDECKSYS.A/B
#
# 在构建容器内运行；DATA_IMG 预先生成，这里只按精确偏移拼装。
# 默认 STREAM=1：按偏移把 GPT/p1/gap/p2/tail 写到 stdout，由调用方管道给 zstd。
set -euo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DATA_IMG="${DATA_IMG:-$REPO/out/.tmp/ARMDECK_DATA.img}"
ASSETS_DIR="${ASSETS_DIR:-/out/unified-assets}"
KERNEL="${KERNEL:-$ASSETS_DIR/Image.gz}"
INITRAMFS="${INITRAMFS:-$ASSETS_DIR/initramfs.gz}"
DTBS_IMG="${DTBS_IMG:-$ASSETS_DIR/dtbs.img}"
CMDLINE_FILE="${CMDLINE_FILE:-$ASSETS_DIR/cmdline.txt}"
if [ -z "${CMDLINE_TXT:-}" ] && [ -f "$CMDLINE_FILE" ]; then
    CMDLINE_TXT="$(tr -d '\r\n' < "$CMDLINE_FILE")"
fi
CMDLINE_TXT="${CMDLINE_TXT:-console=tty0 console=ttyGS0 loglevel=8 ignore_loglevel rootwait panic=10 armdeck.root=sd}"
OUT_IMG="${OUT_IMG:-/tmp/armdeck-sd.img}"
IMG_SIZE="${IMG_SIZE:-7850000384}"
STREAM="${STREAM:-1}"

SECTOR=512
for f in "$DATA_IMG" "$KERNEL" "$INITRAMFS" "$DTBS_IMG"; do
    [ -f "$f" ] || { echo "missing: $f" >&2; exit 1; }
done

p2_size=$(stat -c %s "$DATA_IMG")
esp_start=2048
esp_sectors=$((1024*1024*1024 / SECTOR))
p2_start=$((esp_start + esp_sectors + 2048))
p2_sectors=$(( (p2_size + SECTOR - 1) / SECTOR ))
disk_sectors=$((IMG_SIZE / SECTOR))
tail=$((disk_sectors - (p2_start + p2_sectors)))
[ "$tail" -gt 0 ] || { echo "IMG_SIZE too small" >&2; exit 1; }

log() { echo "$*" >&2; }
log ">> p1=ESP p2=ARMDECK(btrfs) p2=$((p2_size/1048576))MiB tail=$((tail/2048))MiB stream=$STREAM"

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

log ">> GPT"
GPT_IMG="$tmp/gpt.img"
truncate -s "$IMG_SIZE" "$GPT_IMG"
sfdisk --quiet "$GPT_IMG" <<PARTEOF
label: gpt
start=$esp_start, size=$esp_sectors, type=C12A7328-F81F-11D2-BA4B-00A0C93EC93B, name="ESP"
start=$p2_start, size=$p2_sectors, type=0FC63DAF-8483-4772-8E79-3D69D8477DE4, name="ARMDECK"
PARTEOF

log ">> p1 ESP"
P1_IMG="$tmp/p1.img"
truncate -s $((esp_sectors*SECTOR)) "$P1_IMG"
mkfs.vfat -F 32 -n ARMDECK_ESP "$P1_IMG" >/dev/null
ESP="$P1_IMG"
mmd -i "$ESP" ::/ARMDECK
mcopy -i "$ESP" "$KERNEL"    ::/ARMDECK/Image.gz
mcopy -i "$ESP" "$INITRAMFS" ::/ARMDECK/initramfs.gz
mcopy -i "$ESP" "$DTBS_IMG"  ::/ARMDECK/dtbs.img
printf '%s\n' "$CMDLINE_TXT" > "$tmp/cmdline.txt"
mcopy -i "$ESP" "$tmp/cmdline.txt" ::/ARMDECK/cmdline.txt
printf 'ARMDECK\n' > "$tmp/title.txt"
mcopy -i "$ESP" "$tmp/title.txt" ::/ARMDECK/title.txt

magic=$(dd if="$DATA_IMG" bs=1 skip=$((0x10040)) count=8 2>/dev/null || true)
[ "$magic" = "_BHRfS_M" ] || { log "p2 btrfs magic missing ('$magic')"; exit 1; }
log "   p2=btrfs ok"

emit_image() {
python3 - "$GPT_IMG" "$P1_IMG" "$DATA_IMG" \
         "$esp_start" "$esp_sectors" "$p2_start" "$IMG_SIZE" <<'PYEOF'
import os, sys
gpt, p1, p2 = sys.argv[1:4]
esp_start, esp_sectors, p2_start, img_size = (int(x) for x in sys.argv[4:8])
SECTOR = 512
out = sys.stdout.buffer

def copy(f, off, n):
    f.seek(off)
    left = n
    while left > 0:
        b = f.read(min(left, 1 << 20))
        if not b:
            break
        out.write(b)
        left -= len(b)
    if left:
        out.write(b'\0' * left)

def zeros(n):
    blk = b'\0' * (1 << 20)
    while n > 0:
        k = min(n, len(blk))
        out.write(blk[:k])
        n -= k

esp0 = esp_start * SECTOR
p1sz = esp_sectors * SECTOR
p20 = p2_start * SECTOR

with open(gpt, 'rb') as g, open(p1, 'rb') as f1, open(p2, 'rb') as f2:
    copy(g, 0, esp0)
    n1 = os.path.getsize(p1)
    copy(f1, 0, min(n1, p1sz))
    zeros(max(0, p1sz - n1))
    zeros(max(0, p20 - (esp0 + p1sz)))
    n2 = os.path.getsize(p2)
    copy(f2, 0, n2)
    tail_off = p20 + n2
    copy(g, tail_off, max(0, img_size - tail_off))
out.flush()
PYEOF
}

if [ "$STREAM" = "1" ]; then
    log ">> 流式拼接到 stdout（zstd -10）"
    emit_image | zstd -T0 -10 -c
else
    log ">> 落盘拼接 $OUT_IMG（非流式，需要额外 7.85G 空间）"
    rm -f "$OUT_IMG"
    emit_image > "$OUT_IMG"
    zstd -T0 -10 -f "$OUT_IMG" -o "$OUT_IMG.zst"
    ( cd "$(dirname "$OUT_IMG.zst")" && \
      sha256sum "$(basename "$OUT_IMG.zst")" > "$(basename "$OUT_IMG.zst").sha256" )
    rm -f "$OUT_IMG"
    ls -lh "$OUT_IMG.zst" >&2
    cat "$OUT_IMG.zst.sha256" >&2
fi
