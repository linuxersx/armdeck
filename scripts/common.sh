#!/usr/bin/env bash
# 公共路径和工具函数，被 scripts/ 和 distributions/ 下的脚本 source。
set -euo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DIST="${DIST:-$REPO/distributions/armdeck}"
ARCH="${ARCH:-aarch64}"

# 构建容器（由 make 或手动 docker run 创建）
CTR_KERNEL="${CTR_KERNEL:-armdeck-unified-builder}"

# 常用产物路径（容器内路径）
KERNEL_OUT="${KERNEL_OUT:-/out}"
INITRAMFS_OUT="${INITRAMFS_OUT:-/out/INITRAMFS}"

log()  { printf '\033[1;34m==>\033[0m %s\n' "$*"; }
ok()   { printf '\033[1;32m[+]\033[0m %s\n' "$*"; }
warn() { printf '\033[1;33m[!]\033[0m %s\n' "$*" >&2; }
die()  { printf '\033[1;31m[x]\033[0m %s\n' "$*" >&2; exit 1; }
