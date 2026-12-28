#!/usr/bin/env bash
# 构建 Box64 v0.4.4（ARM64 Dynarec + Box32）并打包为 box64-v0.4.4-arm64.tar.xz。
# 仓库已内置该压缩包；仅当删除它或传入 force 时在 arm64 容器里从源码重建。
# Build Box64 v0.4.4 (ARM64 Dynarec + Box32) and package it as
# box64-v0.4.4-arm64.tar.xz. The tarball is vendored; rebuild from source
# in an arm64 container only when it is missing or "force" is passed.
set -euo pipefail

DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ASSET="$DIR/box64-v0.4.4-arm64.tar.xz"

if [[ -f "$ASSET" && "${1:-}" != "force" ]]; then
    echo ">> Box64 包已存在：$(basename "$ASSET")（./build.sh force 重建）"
    exit 0
fi

docker run --rm --platform linux/arm64 -v "$DIR:/out" menci/archlinuxarm:latest bash -lc '
set -e
sed -i "s/^#DisableSandboxSyscalls/DisableSandboxSyscalls/;s/^#DisableSandboxFilesystem/DisableSandboxFilesystem/" /etc/pacman.conf 2>/dev/null || true
pacman -Sy --noconfirm --needed base-devel cmake git >/dev/null
rm -rf /tmp/box64 /tmp/box64pkg
git clone --depth 1 --branch v0.4.4 https://github.com/ptitSeb/box64.git /tmp/box64 >/dev/null 2>&1
cmake -S /tmp/box64 -B /tmp/box64/build \
    -DARM_DYNAREC=ON -DBOX32=ON -DBOX32_BINFMT=ON -DCMAKE_BUILD_TYPE=RelWithDebInfo >/dev/null
cmake --build /tmp/box64/build -j"$(nproc)" >/dev/null
strip --strip-debug /tmp/box64/build/box64
mkdir -p /tmp/box64pkg/usr/local/bin
install -m755 /tmp/box64/build/box64 /tmp/box64pkg/usr/local/bin/box64
tar -cJf /out/box64-v0.4.4-arm64.tar.xz -C /tmp/box64pkg usr
'
echo ">> 产物：$ASSET"
