#!/usr/bin/env bash
# 构建 Mesa main（27.0.0-devel）的 PanVK，也就是 KPA / MT6785 上实际使用的
# Vulkan 驱动。与 scripts/build-panvk-mali27.sh（JimVulkan/mali-panvk fork）
# 的区别：这里直接取上游 main tarball，只叠加 packages/panvk-mesa-main/patches
# 里的三个必要改动，不引入 fork 的其它裁剪。
#
# 为什么不用 fork：fork 基于同一份 Mesa 27，但缺少 Mesa main 后续的
# PanVK/Bifrost 修复；KPA 上 Mesa main + 这几个补丁已验证 vkcube 与真实
# Steam 会话均无 GPU page fault。
#
# 在 panvk-mesa-main-builder（aarch64 Arch Linux ARM）容器里执行：
#   SRC=/work/mesa-main OUT=/out bash build-panvk-mesa-main.sh
#
# 产物：$OUT/libvulkan_panfrost.so、$OUT/panfrost_icd.aarch64.json
set -euo pipefail

MESA_URL="${MESA_URL:-https://gitlab.freedesktop.org/mesa/mesa/-/archive/main/mesa-main.tar.gz}"
# 2026-11-27 下载的 main tarball（VERSION 27.0.0-devel），用于核对基线。
MESA_SHA256="${MESA_SHA256:-d6843abdf15cd1b918693e35da6b2e51437f7031d7310654b9fbe15501451753}"
SRC="${SRC:-/work/mesa-main}"
BUILD="${BUILD:-$SRC/build}"
OUT="${OUT:-/out}"
CACHE="${CACHE:-/work/mesa-main.tar.gz}"
PATCHES="${PATCHES:-/work/patches}"

if [ ! -f "$SRC/meson.build" ]; then
    if [ ! -f "$CACHE" ]; then
        echo ">> downloading Mesa main"
        curl -4 -fL --retry 3 --max-time 3600 -o "$CACHE.part" "$MESA_URL"
        mv "$CACHE.part" "$CACHE"
    fi
    if [ -n "$MESA_SHA256" ] && command -v sha256sum >/dev/null; then
        echo "$MESA_SHA256  $CACHE" | sha256sum -c - || {
            echo "!! tarball sha256 不匹配。上游 main 已更新时请重新确认补丁是否仍然适用。" >&2
            exit 1
        }
    fi
    mkdir -p "$SRC"
    tar -xzf "$CACHE" -C "$SRC" --strip-components=1
fi

# meson 以当前目录为源码目录，必须先进源码树再 configure。
cd "$SRC"

# 补丁必须按顺序应用。先用反向 dry-run 判断是否已经打过，避免增量重建时
# `patch -N` 返回非零把脚本打断；真正的应用失败会直接退出。
for p in "$PATCHES"/*.patch; do
    if patch -p1 -R --dry-run -s -d "$SRC" < "$p" >/dev/null 2>&1; then
        echo ">> 已应用：$(basename "$p")"
    else
        echo ">> 应用：$(basename "$p")"
        patch -p1 -N -s -d "$SRC" < "$p"
    fi
done

if [ ! -f "$BUILD/build.ninja" ]; then
    # 上次配置可能被中断，留下半成品目录；meson 无法在非空坏目录上重配。
    rm -rf "$BUILD"
    echo ">> meson setup"
    # 关键选项：
    #   platforms=wayland,x11       —— 两个 WSI 都要（Steam 走 X11/Xwayland）
    #   vulkan-drivers=panfrost     —— 只编 PanVK
    #   gallium-drivers=            —— 本驱动不需要 GL
    #   display-info=disabled       —— 否则依赖 libdisplay-info.so.3，
    #                                  Steam 运行时里没有，loader 会找不到 GPU
    meson setup "$BUILD" \
        --buildtype=release \
        -Dstrip=true \
        -Dllvm=enabled \
        -Dshared-llvm=enabled \
        -Dmesa-clc=enabled \
        -Dprecomp-compiler=enabled \
        -Dplatforms=wayland,x11 \
        -Dvulkan-drivers=panfrost \
        -Dgallium-drivers= \
        -Dglx=disabled \
        -Degl=disabled \
        -Dgles1=disabled \
        -Dgles2=disabled \
        -Dgbm=disabled \
        -Ddisplay-info=disabled \
        -Dvideo-codecs= \
        -Dpanfrost-rust=false \
        -Dgallium-rusticl=false \
        -Dvulkan-beta=false \
        -Db_ndebug=if-release
fi

echo ">> ninja"
ninja -C "$BUILD"

mkdir -p "$OUT"
cp -f "$BUILD/src/panfrost/vulkan/libvulkan_panfrost.so" "$OUT/"
cat > "$OUT/panfrost_icd.aarch64.json" <<'EOF'
{
    "file_format_version": "1.0.0",
    "ICD": {
        "library_path": "/usr/lib/libvulkan_panfrost.so",
        "api_version": "1.3.0"
    }
}
EOF

echo ">> 完成：$OUT/libvulkan_panfrost.so"
ls -lh "$OUT/libvulkan_panfrost.so"
