#!/usr/bin/env bash
# 应用 ArmDeck 本地内核补丁到统一内核树。
# 幂等：已应用的补丁通过反向检查后跳过。
set -euo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)"
KERNEL="${1:-$REPO/packages/linux/linux-mtk-qcom}"
PATCH_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/patches"

[ -d "$KERNEL" ] || { echo "kernel dir not found: $KERNEL" >&2; exit 1; }

while IFS= read -r p; do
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
done < <(find "$PATCH_DIR" -maxdepth 1 -type f -name '*.patch' | LC_ALL=C sort)

echo "ArmDeck local kernel patches: done"
