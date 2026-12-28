#!/usr/bin/env bash
# 拉取 Heroic Games Launcher 2.22.4（ARM64 官方 tarball）并解压到 out/app。
# 大体积 tarball 不进入 git，缓存在 packages/heroic/out/（已忽略）。
# Fetch Heroic Games Launcher 2.22.4 (official ARM64 tarball) and extract
# it into out/app. The large tarball is cached in out/ and not tracked.
set -euo pipefail

DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
OUT="${OUT_DIR:-$DIR/out}"
VER="2.22.4"
TARBALL="$OUT/Heroic-${VER}-linux-arm64.tar.xz"
URL="https://github.com/Heroic-Games-Launcher/HeroicGamesLauncher/releases/download/v${VER}/Heroic-${VER}-linux-arm64.tar.xz"
SHA256="f1129cb27f21337a2fc8dd24a0e849b133e5f6e2766aedcd9180f56a8675179c"

if [[ -x "$OUT/app/heroic" && "${1:-}" != "force" ]]; then
    echo ">> Heroic 已解压：$OUT/app"
    exit 0
fi

mkdir -p "$OUT"
if [[ ! -f "$TARBALL" ]]; then
    echo ">> 下载 Heroic ${VER} ARM64"
    curl -fL --retry 3 -o "$TARBALL.tmp" "$URL"
    mv -f "$TARBALL.tmp" "$TARBALL"
fi
if command -v sha256sum >/dev/null 2>&1; then
    echo "$SHA256  $TARBALL" | sha256sum -c - >/dev/null
else
    echo "$SHA256  $TARBALL" | shasum -a 256 -c - >/dev/null
fi
rm -rf "$OUT/app"
mkdir -p "$OUT/app"
tar -xJf "$TARBALL" --strip-components=1 -C "$OUT/app"
[[ -x "$OUT/app/heroic" ]] || { echo "Heroic 解压失败" >&2; exit 1; }
echo ">> Heroic 就绪：$OUT/app"
