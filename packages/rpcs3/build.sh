#!/usr/bin/env bash
# Build RPCS3 for aarch64 using the AUR rpcs3-git PKGBUILD.
#
# This is intentionally NOT part of `make packages`: it takes hours and needs a
# dedicated Arch Linux ARM container with the full dependency set.
#
#   ./packages/rpcs3/build.sh
#
# Output: packages/rpcs3/out/rpcs3-git-*.pkg.tar.*
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
CTR="${CTR:-rpcs3-builder}"
IMAGE="${IMAGE:-abl-builder:aarch64}"
OUT="$ROOT/packages/rpcs3/out"

mkdir -p "$OUT"

if ! docker inspect "$CTR" >/dev/null 2>&1; then
    echo ">> creating container $CTR"
    docker run -d --name "$CTR" --platform linux/arm64 "$IMAGE" sleep infinity >/dev/null
elif [ "$(docker inspect -f '{{.State.Running}}' "$CTR")" != "true" ]; then
    docker start "$CTR" >/dev/null
fi

echo ">> installing build dependencies (if missing)"
docker exec "$CTR" bash -lc '
set -e
pacman -S --needed --noconfirm \
  base-devel clang lld cmake git ninja python \
  qt6-base qt6-declarative qt6-multimedia qt6-svg sdl3 \
  vulkan-icd-loader vulkan-headers glew glu libevdev libglvnd \
  libice libpng libpulse libsm libx11 libxext openal pugixml \
  llvm opencv ffmpeg alsa-lib curl zlib >/tmp/rpcs3-deps.log 2>&1
'

docker cp "$ROOT/packages/rpcs3/build-container.sh" "$CTR:/tmp/rpcs3-build-container.sh"
docker exec "$CTR" bash /tmp/rpcs3-build-container.sh

PKG="$(docker exec "$CTR" bash -lc 'ls /home/builder/rpcs3-git/*.pkg.tar.* | head -1')"
docker cp "$CTR:$PKG" "$OUT/"
echo ">> package: $OUT/$(basename "$PKG")"
