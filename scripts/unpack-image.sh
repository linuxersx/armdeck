#!/usr/bin/env bash
# 解包 ArmDeck 镜像，不要求系统装过 zstd。
#
#   bash scripts/unpack-image.sh                         # .zst -> .img
#   bash scripts/unpack-image.sh 某个.img.zst 输出.img
#   bash scripts/unpack-image.sh 某个.img.zst -          # 写到 stdout（给 dd）
#
# 支持的输入：.zst / .gz / .img（未压缩）
# 解压优先级：
#   1) 系统 zstd / gzip
#   2) python3 + zstandard（pip3 install zstandard）
#   3) python3.14+ 内置 compression.zstd
set -euo pipefail

SRC="${1:-$(cd "$(dirname "$0")/.." && pwd)/out/armdeck/armdeck-sd.img.zst}"
[ -f "$SRC" ] || { echo "缺少镜像: $SRC" >&2; exit 1; }

log() { echo ">> $*" >&2; }

case "$SRC" in
    *.zst) KIND=zst ;;
    *.gz)  KIND=gz ;;
    *.img) KIND=raw ;;
    *)     KIND=raw ;;
esac

if [ "${2-}" = "-" ]; then
    OUT="-"
elif [ "$KIND" = "raw" ] && [ $# -lt 2 ]; then
    log "已经是原始镜像，无需解包: $SRC"
    exit 0
else
    OUT="${2:-${SRC%.zst}}"
    OUT="${OUT%.gz}"
    case "$OUT" in
        *.img) ;;
        *) OUT="$OUT.img" ;;
    esac
    [ "$OUT" = "$SRC" ] && { echo "输入和输出相同: $OUT" >&2; exit 1; }
fi

# 用 python 解 zst；$1 是 python 解释器
py_zst() {
    "$1" - "$SRC" "$OUT" <<'PY'
import sys

src, dst = sys.argv[1], sys.argv[2]
out = sys.stdout.buffer if dst == "-" else open(dst, "wb")

try:
    import zstandard
    with open(src, "rb") as f:
        zstandard.ZstdDecompressor().copy_stream(f, out, read_size=1 << 20)
    ok = True
except ImportError:
    ok = False

if not ok:
    try:
        from compression.zstd import ZstdDecompressor  # Python 3.14+
        import shutil
        with open(src, "rb") as f, ZstdDecompressor().stream_reader(f) as r:
            shutil.copyfileobj(r, out, 1 << 20)
        ok = True
    except ImportError:
        ok = False

if not ok:
    sys.stderr.write("!! python3 里没有 zstandard / compression.zstd\n")
    sys.exit(3)

if out is not sys.stdout.buffer:
    out.close()
else:
    out.flush()
PY
}

find_python() {
    local p
    for p in python3 python3.14 python3.13 python3.12 python3.11; do
        command -v "$p" >/dev/null 2>&1 && { echo "$p"; return 0; }
    done
    return 1
}

case "$KIND" in
    zst)
        if command -v zstd >/dev/null 2>&1; then
            log "zstd -dc: $SRC"
            if [ "$OUT" = "-" ]; then zstd -dc "$SRC"; else zstd -dc "$SRC" > "$OUT"; fi
        else
            PY="$(find_python)" || {
                echo "!! 没有 zstd，也没有 python3。" >&2
                echo "   任选一种装 zstd：" >&2
                echo "     brew install zstd" >&2
                echo "     curl -L https://github.com/facebook/zstd/releases/download/v1.5.7/zstd-1.5.7.tar.gz | tar xz" >&2
                echo "     make -C zstd-1.5.7/programs -j8 && sudo cp zstd-1.5.7/programs/zstd /usr/local/bin/" >&2
                exit 1
            }
            log "没有 zstd，改用 $PY (zstandard): $SRC"
            py_zst "$PY" || {
                echo "!! 解压失败。可以执行：$PY -m pip install --user zstandard" >&2
                exit 1
            }
        fi
        ;;
    gz)
        log "gzip -dc: $SRC"
        if [ "$OUT" = "-" ]; then gzip -dc "$SRC"; else gzip -dc "$SRC" > "$OUT"; fi
        ;;
    raw)
        log "未压缩镜像: $SRC"
        if [ "$OUT" = "-" ]; then cat "$SRC"; else cp -f "$SRC" "$OUT"; fi
        ;;
esac

[ "$OUT" = "-" ] || log "完成: $OUT"
