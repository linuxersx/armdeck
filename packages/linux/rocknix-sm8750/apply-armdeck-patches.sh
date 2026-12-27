#!/usr/bin/env bash
# 应用 ArmDeck 本地 QCOM/风扇/手柄补丁（0521-0524）到统一内核树。
# 幂等：已应用的补丁通过反向检查后跳过。
set -euo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)"
KERNEL="${1:-$REPO/packages/linux/linux-mtk-qcom}"
PATCH_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/patches"

[ -d "$KERNEL" ] || { echo "kernel dir not found: $KERNEL" >&2; exit 1; }

for p in "$PATCH_DIR"/0521-armdeck-*.patch "$PATCH_DIR"/0522-armdeck-*.patch \
         "$PATCH_DIR"/0523-armdeck-*.patch "$PATCH_DIR"/0524-armdeck-*.patch \
         "$PATCH_DIR"/0525-armdeck-*.patch "$PATCH_DIR"/0526-armdeck-*.patch \
         "$PATCH_DIR"/0527-armdeck-*.patch; do
    [ -f "$p" ] || { echo "missing patch: $p" >&2; exit 1; }
    name="$(basename "$p")"
    if patch -p1 -d "$KERNEL" --dry-run --reverse --silent < "$p" >/dev/null 2>&1; then
        echo "skip (already applied): $name"
        continue
    fi
    if ! patch -p1 -d "$KERNEL" --dry-run --silent < "$p" >/dev/null 2>&1; then
        echo "ERROR: patch does not apply: $name" >&2
        exit 1
    fi
    echo "apply: $name"
    patch -p1 -d "$KERNEL" --silent < "$p"
done
echo "ArmDeck local kernel patches: done"
