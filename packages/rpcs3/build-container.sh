#!/usr/bin/env bash
# Runs inside the aarch64 build container (as root).
set -euo pipefail

export https_proxy=http://host.docker.internal:7890
export http_proxy=$https_proxy

id builder >/dev/null 2>&1 || useradd -m -s /bin/bash builder

runuser -u builder -- env \
  https_proxy="$https_proxy" http_proxy="$http_proxy" \
  bash -lc '
set -e
cd "$HOME"
rm -rf rpcs3-git
git clone https://aur.archlinux.org/rpcs3-git.git
cd rpcs3-git
export MAKEFLAGS=-j2
makepkg --nodeps --noconfirm
'
