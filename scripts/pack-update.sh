#!/usr/bin/env bash
# Copyright (c) 2026 ArmDeck
# 生成 ArmDeck 更新包 tar（默认约定布局，可选内置 update.sh）。
# Build an ArmDeck update tar bundle (default convention layout, optional update.sh).
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
MODE=""
VERSION=""
OUT=""
BOOT_DIR=""
SYSTEM_FILE=""
IMAGE_FILE=""
SCRIPT_FILE=""
LAYOUT=2
CONFIRM=""
MIN_VERSION=""

usage() {
    echo "usage: $0 --mode esp|armdecksys|image --version VER --out FILE [options]" >&2
    echo "  --boot-dir DIR   目录包含 Image.gz/initramfs.gz/dtbs.img/cmdline.txt/title.txt" >&2
    echo "  --system FILE    新的 ARMDECKSYS squashfs" >&2
    echo "  --image FILE     整卡镜像 .img.zst（USB 更新）" >&2
    echo "  --script FILE    可选自定义 update.sh" >&2
    echo "  --layout N       分区布局版本（默认 2）" >&2
    echo "  --confirm TEXT   破坏性确认文案" >&2
    exit 2
}

while [ $# -gt 0 ]; do
    case "$1" in
        --mode) MODE="$2"; shift 2 ;;
        --version) VERSION="$2"; shift 2 ;;
        --out) OUT="$2"; shift 2 ;;
        --boot-dir) BOOT_DIR="$2"; shift 2 ;;
        --system) SYSTEM_FILE="$2"; shift 2 ;;
        --image) IMAGE_FILE="$2"; shift 2 ;;
        --script) SCRIPT_FILE="$2"; shift 2 ;;
        --layout) LAYOUT="$2"; shift 2 ;;
        --confirm) CONFIRM="$2"; shift 2 ;;
        --min-version) MIN_VERSION="$2"; shift 2 ;;
        -h|--help) usage ;;
        *) echo "unknown arg: $1" >&2; usage ;;
    esac
done

[ -n "$MODE" ] && [ -n "$VERSION" ] && [ -n "$OUT" ] || usage

sha() {
    if command -v sha256sum >/dev/null 2>&1; then sha256sum "$1" | awk '{print $1}';
    else shasum -a 256 "$1" | awk '{print $1}'; fi
}
size() { stat -f %z "$1" 2>/dev/null || stat -c %s "$1"; }
json_esc() { printf '%s' "$1" | sed 's/\\/\\\\/g; s/"/\\"/g'; }

TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT
UP="$TMP/armdeck-update"
mkdir -p "$UP/boot" "$UP/system" "$UP/image"

BOOT_JSON=""
if [ -n "$BOOT_DIR" ]; then
    first=1
    for f in Image.gz initramfs.gz dtbs.img cmdline.txt title.txt; do
        src="$BOOT_DIR/$f"
        [ -f "$src" ] || continue
        cp -a "$src" "$UP/boot/$f"
        h=$(sha "$UP/boot/$f")
        s=$(size "$UP/boot/$f")
        [ "$first" = 1 ] || BOOT_JSON="$BOOT_JSON,"
        first=0
        BOOT_JSON="$BOOT_JSON{\"path\":\"boot/$f\",\"dest\":\"ARMDECK/$f\",\"sha256\":\"$h\",\"size\":$s}"
    done
fi

SYS_JSON=""
if [ -n "$SYSTEM_FILE" ]; then
    [ -f "$SYSTEM_FILE" ] || { echo "missing system file: $SYSTEM_FILE" >&2; exit 1; }
    cp -a "$SYSTEM_FILE" "$UP/system/ARMDECKSYS"
    SYS_JSON="{\"name\":\"system\",\"target\":\"armdecksys\",\"path\":\"system/ARMDECKSYS\",\"sha256\":\"$(sha "$UP/system/ARMDECKSYS")\",\"size\":$(size "$UP/system/ARMDECKSYS")}"
fi

IMG_JSON=""
if [ -n "$IMAGE_FILE" ]; then
    [ -f "$IMAGE_FILE" ] || { echo "missing image file: $IMAGE_FILE" >&2; exit 1; }
    cp -a "$IMAGE_FILE" "$UP/image/armdeck-sd.img.zst"
    uncomp=0
    if command -v zstd >/dev/null 2>&1; then
        # zstd -l 显示的 uncompressed size 取最后一列（失败时保持 0，不中断打包）。
        uncomp=$(zstd -l "$UP/image/armdeck-sd.img.zst" 2>/dev/null | awk 'NF && $1 ~ /^[0-9]+$/ {v=$NF} END {if (v!="") print v}' || true)
        case "$uncomp" in ''|*[!0-9]*) uncomp=0 ;; esac
    fi
    IMG_JSON="{\"name\":\"image\",\"target\":\"usb_image\",\"path\":\"image/armdeck-sd.img.zst\",\"sha256\":\"$(sha "$UP/image/armdeck-sd.img.zst")\",\"size\":$(size "$UP/image/armdeck-sd.img.zst"),\"uncompressed_size\":$uncomp,\"layout\":$LAYOUT}"
fi

COMPONENTS=""
[ -n "$BOOT_JSON" ] && COMPONENTS="{\"name\":\"boot\",\"target\":\"esp\",\"files\":[$BOOT_JSON]}"
[ -n "$SYS_JSON" ] && COMPONENTS="${COMPONENTS:+$COMPONENTS,}$SYS_JSON"
[ -n "$IMG_JSON" ] && COMPONENTS="${COMPONENTS:+$COMPONENTS,}$IMG_JSON"

SCRIPT_JSON=""
if [ -n "$SCRIPT_FILE" ]; then
    [ -f "$SCRIPT_FILE" ] || { echo "missing script: $SCRIPT_FILE" >&2; exit 1; }
    cp -a "$SCRIPT_FILE" "$UP/update.sh"
    chmod 0755 "$UP/update.sh"
    SCRIPT_JSON="\"script\":{\"path\":\"update.sh\",\"sha256\":\"$(sha "$UP/update.sh")\",\"interpreter\":\"/bin/sh\"},"
fi

CONFIRM_ESC="$(json_esc "$CONFIRM")"
MIN_JSON=""
[ -n "$MIN_VERSION" ] && MIN_JSON="\"min_version\":\"$(json_esc "$MIN_VERSION")\","

cat > "$UP/manifest.json" <<EOF
{
  "schema": 1,
  "mode": "$(json_esc "$MODE")",
  "version": "$(json_esc "$VERSION")",
  $MIN_JSON
  "layout": $LAYOUT,
  $SCRIPT_JSON
  "components": [${COMPONENTS}],
  "confirm": "${CONFIRM_ESC}",
  "reboot": "auto",
  "notes": ""
}
EOF
# 移除脚本字段时可能留下的空行（合法 json 允许空行）
python3 - "$UP/manifest.json" <<'PY'
import json, sys
p = sys.argv[1]
with open(p) as f:
    d = json.load(f)
with open(p, 'w') as f:
    json.dump(d, f, ensure_ascii=False, indent=2)
    f.write('\n')
PY

mkdir -p "$(dirname "$OUT")"
OUT_DIR="$(cd "$(dirname "$OUT")" && pwd)"
OUT="$OUT_DIR/$(basename "$OUT")"
( cd "$TMP" && COPYFILE_DISABLE=1 tar --format ustar -cf "$OUT" armdeck-update )
echo ">> $OUT ($(size "$OUT") bytes)"
