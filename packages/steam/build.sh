#!/usr/bin/env bash
# 如果 Steam 客户端 bundle 不存在，就在 aarch64 构建容器里生成。
#
# 正常路径是复用已经验证过的
# packages/steam/core/steam-arm64-client.tar.zst；
# 只有它缺失时才下载运行时/客户端并重新打包。
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
BUNDLE="$ROOT/packages/steam/core/steam-arm64-client.tar.zst"
CTR="${CTR:-armdeck-unified-builder}"

if [[ -f "$BUNDLE" ]]; then
    echo ">> Steam bundle 已存在，跳过：$(basename "$BUNDLE")"
    exit 0
fi

echo ">> Steam bundle 缺失，在 $CTR 里生成"
CTR="$CTR" KERNEL_TREE="${KERNEL_TREE:-linux-mtk-qcom}" \
    bash "$ROOT/scripts/ensure-unified-builder.sh"

docker exec \
    ${http_proxy:+-e http_proxy="$http_proxy"} \
    ${https_proxy:+-e https_proxy="$https_proxy"} \
    ${all_proxy:+-e all_proxy="$all_proxy"} \
    "$CTR" bash -lc \
    "ROOT=/work OUT=/work/packages/steam/core/steam-arm64-client.tar.zst bash /work/packages/steam/build-bundle.sh"

ls -lh "$BUNDLE"
