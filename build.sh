#!/usr/bin/env bash
# 兼容入口：旧的 ./build.sh abl|lk|all 转发到 Makefile。
set -e
cd "$(dirname "$0")"
case "${1:-all}" in
  abl|ABL) exec make abl ;;
  lk|LK)   exec make lk ;;
  ""|all|both) exec make lk abl ;;
  *) echo "用法: $0 [abl|lk|all]" >&2; exit 1 ;;
esac
