#!/usr/bin/env bash
# Copyright (c) 2026 ArmDeck
# 从远端 Git 拉取/更新 Taiji 相关源码仓库到本地缓存目录（供 packages/*/build.sh 使用）。
# Fetch/update the remote Taiji source repositories into a local build cache.
#
# 默认 workspace 布局（四个远端仓库）：
#   <workspace>/                          taiji-desktop（主仓库，含 assets / third_party）
#   <workspace>/armdeck-osk               独立仓库
#   <workspace>/armdeck-picker            独立仓库
#   <workspace>/armdeck-install-gui       独立仓库
#
# 可用环境变量覆盖（便于本地开发/镜像源/离线测试）：
#   TAIJI_REPO / TAIJI_REF
#   ARMDECK_OSK_REPO / ARMDECK_OSK_REF
#   ARMDECK_PICKER_REPO / ARMDECK_PICKER_REF
#   ARMDECK_INSTALL_GUI_REPO / ARMDECK_INSTALL_GUI_REF
#   SRC_CACHE（默认 <repo>/out/.cache/src）
#
# 用法：
#   scripts/ensure-git-workspace.sh [workspace-dir]
# 成功时在 stdout 输出 workspace 路径；日志写 stderr。
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
CACHE="${SRC_CACHE:-$ROOT/out/.cache/src}"
WS="${1:-$CACHE/taiji-desktop}"

TAIJI_REPO="${TAIJI_REPO:-https://github.com/linuxersx/taiji-desktop.git}"
TAIJI_REF="${TAIJI_REF:-main}"
ARMDECK_OSK_REPO="${ARMDECK_OSK_REPO:-https://github.com/linuxersx/armdeck-osk.git}"
ARMDECK_OSK_REF="${ARMDECK_OSK_REF:-main}"
ARMDECK_PICKER_REPO="${ARMDECK_PICKER_REPO:-https://github.com/linuxersx/armdeck-picker.git}"
ARMDECK_PICKER_REF="${ARMDECK_PICKER_REF:-main}"
ARMDECK_INSTALL_GUI_REPO="${ARMDECK_INSTALL_GUI_REPO:-https://github.com/linuxersx/armdeck-install-gui.git}"
ARMDECK_INSTALL_GUI_REF="${ARMDECK_INSTALL_GUI_REF:-main}"

log() { echo "[git-src] $*" >&2; }

fetch_repo() {
    local name="$1" url="$2" ref="$3" dest="$4"
    local parent
    parent="$(dirname "$dest")"
    mkdir -p "$parent"
    if [[ ! -d "$dest/.git" ]]; then
        log "$name: clone $url -> $dest"
        git clone --filter=blob:none --no-checkout "$url" "$dest" >/dev/null 2>&1 ||
            git clone --no-checkout "$url" "$dest" >/dev/null
    else
        git -C "$dest" remote set-url origin "$url" >/dev/null 2>&1 || true
    fi
    log "$name: fetch $ref"
    git -C "$dest" fetch --prune --tags --force origin >/dev/null 2>&1 || \
        git -C "$dest" fetch --tags --force origin >/dev/null
    # 分支优先使用 origin/<ref>；否则尝试 tag；否则按 commit/其他 ref 取 FETCH_HEAD。
    if git -C "$dest" show-ref --verify --quiet "refs/remotes/origin/$ref"; then
        git -C "$dest" checkout -q -B "$ref" "origin/$ref"
    elif git -C "$dest" show-ref --verify --quiet "refs/tags/$ref"; then
        git -C "$dest" checkout -q --detach "refs/tags/$ref"
    else
        git -C "$dest" fetch --force origin "$ref" >/dev/null
        git -C "$dest" checkout -q --detach FETCH_HEAD
    fi
    if [[ -f "$dest/.gitmodules" ]]; then
        log "$name: update submodules"
        git -C "$dest" submodule update --init --recursive --depth 1 >/dev/null 2>&1 || true
    fi
}

mkdir -p "$CACHE"
fetch_repo taiji-desktop        "$TAIJI_REPO"                "$TAIJI_REF"                "$WS"
fetch_repo armdeck-osk          "$ARMDECK_OSK_REPO"          "$ARMDECK_OSK_REF"          "$WS/armdeck-osk"
fetch_repo armdeck-picker       "$ARMDECK_PICKER_REPO"       "$ARMDECK_PICKER_REF"       "$WS/armdeck-picker"
fetch_repo armdeck-install-gui  "$ARMDECK_INSTALL_GUI_REPO"  "$ARMDECK_INSTALL_GUI_REF"  "$WS/armdeck-install-gui"
printf '%s\n' "$WS"
