#!/usr/bin/env bash
# Copyright (c) 2026 ArmDeck
# Rootfs 构建前准备二进制产物：
#   1. 本地 packages/<name>/ 已有包/二进制 → 直接使用（复制进 rootfs 时由 install.sh 安装）
#   2. 本地缺失 → 调用该目录 build.sh，从远端 Git 拉取源码编译出产物
#
# 由 Makefile 的 rootfs 目标在宿主机（有 docker 的一侧）调用，
# 不依赖 build-rootfs.sh 容器内的 docker。
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"

ensure_pkg() {
    local name="$1" glob="$2" dir="$ROOT/packages/$1"
    local pkg=""
    pkg="$(find "$dir" -maxdepth 1 -name "$glob" 2>/dev/null | sort -V | tail -1 || true)"
    if [[ -n "$pkg" ]]; then
        echo ">> $name: 使用本地二进制包 $(basename "$pkg")"
        return 0
    fi
    [[ -x "$dir/build.sh" ]] || {
        echo "!! $name: 本地没有二进制包，也没有 build.sh" >&2
        return 1
    }
    echo ">> $name: 本地没有二进制包，拉取 Git 源码编译 ..."
    (cd "$dir" && ./build.sh)
    pkg="$(find "$dir" -maxdepth 1 -name "$glob" 2>/dev/null | sort -V | tail -1 || true)"
    [[ -n "$pkg" ]] || {
        echo "!! $name: 源码编译后仍未找到 $glob" >&2
        return 1
    }
    echo ">> $name: 构建完成 $(basename "$pkg")"
}

ensure_bins() {
    local name="$1" dir="$ROOT/packages/$1"; shift
    local missing=0 p
    for p in "$@"; do
        [[ -e "$dir/$p" ]] || missing=1
    done
    if [[ "$missing" = 0 ]]; then
        echo ">> $name: 使用本地二进制"
        return 0
    fi
    [[ -x "$dir/build.sh" ]] || {
        echo "!! $name: 本地缺少二进制，也没有 build.sh" >&2
        return 1
    }
    echo ">> $name: 本地缺少二进制，拉取 Git 源码/本地源码编译 ..."
    (cd "$dir" && ./build.sh)
    for p in "$@"; do
        [[ -e "$dir/$p" ]] || {
            echo "!! $name: 编译后仍缺少 $p" >&2
            return 1
        }
    done
    echo ">> $name: 构建完成"
}

# 太极相关独立 Git 仓库包：本地已有 pkg 直接用，否则 build.sh 自动拉取远端源码。
ensure_pkg taiji               'taiji-bin-*.pkg.tar.zst'
ensure_pkg armdeck-osk         'armdeck-osk-*.pkg.tar.zst'
ensure_pkg armdeck-picker      'armdeck-picker-*.pkg.tar.zst'
ensure_pkg armdeck-install-gui 'armdeck-install-gui-*.pkg.tar.zst'

# armdeck-system / adbd 的本地二进制：存在则直接用，缺失时编译。
ensure_bins armdeck-system armdeck-update armdeck-reboot-syscall
ensure_bins armdeck-adbd   adbd
