#!/usr/bin/env bash
# 拉取 Epic Games Launcher Linux Preview（x86_64 AppImage）并解包到 out/squashfs-root。
# 运行依赖 packages/fex 提供的 FEX/Arch Linux RootFS；AppImage 本体不进入 git。
# Fetch the official Epic Games Launcher Linux Preview (x86_64 AppImage) and
# extract it to out/squashfs-root. Runtime needs FEX + Arch Linux RootFS from
# packages/fex; the AppImage itself is cached in out/ and not tracked.
set -euo pipefail

DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
OUT="${OUT_DIR:-$DIR/out}"
APPIMAGE="$OUT/EpicGamesLauncher-x86_64.AppImage"
URL="https://launcher-public-service-prod06.ol.epicgames.com/launcher/api/installer/download/EpicGamesLauncher-x86_64.AppImage"

if [[ -x "$OUT/squashfs-root/AppRun" && "${1:-}" != "force" ]]; then
    echo ">> Epic Launcher 已解包：$OUT/squashfs-root"
    exit 0
fi

mkdir -p "$OUT"
if [[ ! -f "$APPIMAGE" ]]; then
    echo ">> 下载 Epic Games Launcher（x86_64 AppImage）"
    curl -fL --retry 3 -o "$APPIMAGE.tmp" "$URL"
    mv -f "$APPIMAGE.tmp" "$APPIMAGE"
fi
chmod +x "$APPIMAGE"

# AppImage 是 x86_64 静态 ELF，不能保证在构建机/模拟环境里直接执行；
# 直接定位其中的 SquashFS 超级块并用 unsquashfs 解包，跨平台更稳。
OFFSET="$(python3 - "$APPIMAGE" <<'PY'
import os, struct, sys
path = sys.argv[1]
size = os.path.getsize(path)
with open(path, "rb") as f:
    data = f.read()
needle = b"hsqs"
pos = 0
while True:
    i = data.find(needle, pos)
    if i < 0:
        break
    if i + 48 <= len(data):
        inodes, mtime, bs, frags, comp, blog, flags, noids, maj, minr, root, used = \
            struct.unpack("<IIIIHHHHHHQQ", data[i+4:i+48])
        if maj == 4 and minr == 0 and 4096 <= bs <= 1 << 20 and (bs & (bs - 1)) == 0 and 0 < used <= size:
            print(i)
            break
    pos = i + 1
PY
)"
[[ -n "$OFFSET" ]] || { echo "找不到 AppImage 内的 SquashFS 偏移" >&2; exit 1; }

if command -v unsquashfs >/dev/null 2>&1; then
    rm -rf "$OUT/squashfs-root"
    unsquashfs -no-xattrs -f -o "$OFFSET" -d "$OUT/squashfs-root" "$APPIMAGE" >/dev/null
else
    echo ">> 使用 alpine 容器解包 AppImage（SquashFS offset=${OFFSET}）"
    docker run --rm -v "$OUT:/out" alpine:latest sh -lc "
        set -e
        apk add --no-cache squashfs-tools >/dev/null
        rm -rf /out/squashfs-root
        unsquashfs -no-xattrs -f -o $OFFSET -d /out/squashfs-root /out/EpicGamesLauncher-x86_64.AppImage >/dev/null
    "
fi
[[ -x "$OUT/squashfs-root/AppRun" ]] || { echo "Epic AppImage 解包失败" >&2; exit 1; }
echo ">> Epic Launcher 就绪：$OUT/squashfs-root"
