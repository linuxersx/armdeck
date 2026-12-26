#!/usr/bin/env bash
# 构建 adbd（BigfootACA/adbd：AOSP adbd 的 Linux 移植），静态链接。
#
# 产物：packages/armdeck-adbd/adbd（约 800 KB，aarch64 静态，不提交进 git）
#
#   ./packages/armdeck-adbd/build.sh           # 增量（已编译过则跳过）
#   ./packages/armdeck-adbd/build.sh clean     # 强制重新拉源码并编译
#   ADBD_LOCAL_SRC=/path/to/adbd ./build.sh    # 用本地源码树（不联网）
#   CTR=<container> ./build.sh                 # 指定构建容器
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"

CTR="${CTR:-}"
if [ -z "$CTR" ]; then
	for c in taiji-rootfs-builder kernel-builder-mtkqcom armdeck-unified-builder; do
		if docker inspect "$c" >/dev/null 2>&1; then
			CTR="$c"
			break
		fi
	done
fi
[ -n "$CTR" ] || {
	echo "no aarch64 builder container found; set CTR=<name>" >&2
	exit 1
}

REPO="${ADBD_REPO:-https://github.com/BigfootACA/adbd}"
# Pin the known-good upstream commit the ArmDeck patches were written against.
# Override with ADBD_REF=master only when intentionally forward-porting.
REF="${ADBD_REF:-a1b91d7}"
SRC="/tmp/adbd-src"
OUT="$ROOT/packages/armdeck-adbd/adbd"
PATCHDIR="$ROOT/packages/armdeck-adbd/patches"

mkdir -p "$ROOT/packages/armdeck-adbd"

if [[ "${1:-}" == "clean" ]]; then
	docker exec "$CTR" rm -rf "$SRC" >/dev/null 2>&1 || true
fi

if [[ -n "${ADBD_LOCAL_SRC:-}" && -d "$ADBD_LOCAL_SRC" ]]; then
	echo ">> 使用本地 adbd 源码: $ADBD_LOCAL_SRC"
	docker exec "$CTR" rm -rf "$SRC"
	docker cp "$ADBD_LOCAL_SRC" "$CTR:$SRC" >/dev/null
else
	echo ">> 同步 adbd 源码（${REF}）"
	docker exec -i "$CTR" bash -lc "
set -e
export http_proxy=http://host.docker.internal:7890 https_proxy=http://host.docker.internal:7890
if [ ! -d $SRC/.git ]; then
    rm -rf $SRC
    git clone $REPO $SRC
fi
if [ "$REF" != "master" ]; then
    git -C $SRC checkout -f "$REF"
fi
"
fi

# 所有补丁都放进容器；逐个幂等应用（已经应用过的跳过）。
docker exec "$CTR" rm -rf /tmp/adbd-patches
docker exec "$CTR" mkdir -p /tmp/adbd-patches
for p in "$PATCHDIR"/*.patch; do
	[ -f "$p" ] || continue
	docker cp "$p" "$CTR:/tmp/adbd-patches/$(basename "$p")" >/dev/null
done

echo ">> 编译 adbd（${CTR}，静态）"
docker exec -i "$CTR" bash -lc "
set -e
cd $SRC
for p in /tmp/adbd-patches/*.patch; do
    [ -f \"\$p\" ] || continue
    if git apply --reverse --check \"\$p\" >/dev/null 2>&1; then
        echo \"    skip (already applied): \$(basename \"\$p\")\"
    else
        git apply \"\$p\"
        echo \"    applied: \$(basename \"\$p\")\"
    fi
done
make clean >/dev/null 2>&1 || true
make -j\"\$(nproc)\" CC=gcc LDFLAGS=-static LIBS=-lpthread >/dev/null
ls -l adbd
"

docker cp "$CTR:$SRC/adbd" "$OUT" >/dev/null
chmod 0755 "$OUT"
echo ">> 产物: $OUT"
ls -lh "$OUT"
file "$OUT" 2>/dev/null || true
