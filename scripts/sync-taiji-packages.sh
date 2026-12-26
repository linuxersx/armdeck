#!/usr/bin/env bash
# 把 novaretro-lvgl 里最新编译好的太极相关包同步到本仓库的 packages/*。
#
# 背景：taiji-bin / armdeck-osk / armdeck-picker / armdeck-install-gui 的源码
# 在 novaretro-lvgl，构建产物也落在那边；本仓库只保存"要打进镜像的那一份"。
# 以前需要手工 cp，容易忘，导致镜像里还是旧版本。
#
# 规则：
#   · 源目录里有更新的版本才覆盖；本地版本更新时保持不动（比如 picker 在
#     本仓库里直接构建，可能比 novaretro 的打包产物还新）
#   · 每个包目录只保留最新一个 .pkg.tar.zst
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
NOVARETRO="${NOVARETRO_DIR:-$ROOT/../novaretro-lvgl}"

sync_one() {
    local name="$1" dstdir="$2"; shift 2
    local srcdir src="" cand dst
    for srcdir in "$@"; do
        [[ -d "$srcdir" ]] || continue
        for cand in "$srcdir/$name"-*.pkg.tar.zst; do
            [[ -e "$cand" ]] || continue
            if [[ -z "$src" ]] ||
               [[ "$(printf '%s\n%s\n' "$(basename "$src")" "$(basename "$cand")" |
                     sort -V | tail -1)" == "$(basename "$cand")" ]]; then
                src="$cand"
            fi
        done
    done
    if [[ -z "$src" ]]; then
        echo ">> $name: 跳过（源目录没有包）"
        return 0
    fi
    mkdir -p "$dstdir"
    dst="$(ls -1 "$dstdir/$name"-*.pkg.tar.zst 2>/dev/null | sort -V | tail -1 || true)"
    # 只比较文件名里的版本，不能拿完整路径比（路径前缀不同会排错）
    if [[ -n "$dst" ]] &&
       [[ "$(printf '%s\n%s\n' "$(basename "$dst")" "$(basename "$src")" |
             sort -V | tail -1)" == "$(basename "$dst")" ]]; then
        echo ">> $name: 本地已是最新（$(basename "$dst")）"
    else
        cp -f "$src" "$dstdir/"
        echo ">> $name: 已同步 $(basename "$src")"
    fi
    # 只保留版本最高的一个包（按文件名排序）
    local newest
    newest="$(ls -1 "$dstdir/$name"-*.pkg.tar.zst 2>/dev/null |
              awk -F/ '{print $NF "\t" $0}' | sort -V | tail -1 | cut -f2-)"
    for old in "$dstdir/$name"-*.pkg.tar.zst; do
        [[ -e "$old" ]] || continue
        [[ "$old" == "$newest" ]] && continue
        echo "   删除旧包 $(basename "$old")"
        rm -f "$old"
    done
}

sync_one taiji-bin            "$ROOT/packages/taiji" \
    "$NOVARETRO/packaging/arch-bin" "$NOVARETRO/out"
sync_one armdeck-osk          "$ROOT/packages/armdeck-osk" \
    "$NOVARETRO/armdeck-osk/packaging/arch-bin" "$NOVARETRO/out"
sync_one armdeck-picker       "$ROOT/packages/armdeck-picker" \
    "$NOVARETRO/armdeck-picker/packaging/arch-bin" "$NOVARETRO/out"
sync_one armdeck-install-gui  "$ROOT/packages/armdeck-install-gui" \
    "$NOVARETRO/armdeck-install-gui/packaging/arch-bin" "$NOVARETRO/out"
