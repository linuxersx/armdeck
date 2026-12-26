#!/usr/bin/env bash
# 打 armdeck-usb-mtp 的 pacman 包（脚本 + polkit 规则）
#
# 仓库挂载在 macOS 上不允许容器内 chown/写入，所以在容器里复制一份到 /tmp
# 再构建，最后只把 .pkg.tar.zst 拷出来。
set -euo pipefail
DIR="$(cd "$(dirname "$0")" && pwd)"
REPO="$(cd "$DIR/../.." && pwd)"
OUT="$DIR/out"
mkdir -p "$OUT"

docker run --rm -v "$REPO:/work:ro" -v "$OUT:/out" taiji-pkgbuild-env:archlinuxarm bash -lc '
  set -e
  rm -rf /tmp/abuild
  mkdir -p /tmp/abuild/packages
  cp -a /work/packages/armdeck-usb-mtp   /tmp/abuild/packages/
  cp -a /work/packages/armdeck-system    /tmp/abuild/packages/
  chown -R builder:builder /tmp/abuild
  cd /tmp/abuild/packages/armdeck-usb-mtp
  su builder -c "PKGEXT=.pkg.tar.zst makepkg --nodeps -f"
  cp /tmp/abuild/packages/armdeck-usb-mtp/*.pkg.tar.zst /out/
'
ls -lh "$OUT"/*.pkg.tar.zst
