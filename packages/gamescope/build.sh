#!/usr/bin/env bash
# 构建 gamescope（Steam 大屏合成器），产物落到 packages/gamescope/out/usr。
#
# 用独立的 aarch64 容器 gs-builder，工作目录挂 armdeck/gs（不污染太极项目目录）。
# 基线是 ROCKNIX 3.16.31 使用的 upstream commit 6867f50；补丁固定放在
# packages/gamescope/patches，构建时只应用这里的内容，不再从其他项目目录拷贝。
#
#   ./packages/gamescope/build.sh [clean]
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
CTR="${CTR:-gs-builder}"
IMAGE="${GS_IMAGE:-abl-builder:aarch64}"
COMMIT="${GAMESCOPE_COMMIT:-6867f509874f9bc52e12d6f4c4596cdf0d5be6b4}"
PATCHES="$ROOT/packages/gamescope/patches"
GS_DIR="$ROOT/gs"
DEST="$ROOT/packages/gamescope/out"

# 独立的构建容器：/work 指向 armdeck/gs，源码、补丁、安装产物都留在 armdeck 里。
if ! docker inspect "$CTR" >/dev/null 2>&1; then
  echo ">> 创建 gamescope 构建容器 ${CTR}（${IMAGE}）"
  mkdir -p "$GS_DIR"
  docker run -d --name "$CTR" --platform linux/arm64 \
    -v "$GS_DIR:/work" -w /work "$IMAGE" sleep infinity >/dev/null
elif [ "$(docker inspect -f '{{.State.Running}}' "$CTR")" != "true" ]; then
  echo ">> 启动已存在的构建容器 $CTR"
  docker start "$CTR" >/dev/null
fi

if [[ "${1:-}" == "clean" ]]; then
  docker exec "$CTR" rm -rf /work/gs-base/build /work/gs-install
fi

mkdir -p "$PATCHES"

docker exec "$CTR" bash -lc "set -e
  export https_proxy=http://host.docker.internal:7890 http_proxy=http://host.docker.internal:7890
  pacman -Sy --noconfirm >/dev/null 2>&1 || true
  pacman -S --noconfirm --needed git meson ninja cmake pkgconf glslang vulkan-headers \
    wayland-protocols python libxkbcommon wayland libdrm libinput pixman luajit libdecor \
    libx11 libxext libxfixes libxdamage libxcomposite libxrender libxxf86vm libxtst libxi \
    libxcursor libxmu libxres libxcb xcb-util-wm xcb-util-errors xcb-util-renderutil \
    xcb-util-image xcb-util-keysyms seatd hwdata sdl2 pipewire vulkan-icd-loader \
    libdisplay-info xorg-xwayland libcap lcms2 >/dev/null 2>&1 || true
"

docker exec "$CTR" rm -rf /work/gs-patches
tar cf - -C "$PATCHES" . | docker exec -i "$CTR" mkdir -p /work/gs-patches
tar cf - -C "$PATCHES" . | docker exec -i "$CTR" tar xf - -C /work/gs-patches

docker exec "$CTR" bash -lc "set -e
  export https_proxy=http://host.docker.internal:7890 http_proxy=http://host.docker.internal:7890
  git config --global http.proxy \$https_proxy || true
  GSRC=/work/gs-base
  if [ ! -d \$GSRC/.git ]; then
    echo '首次构建：拉取源码（之后走缓存，不再重复下载）'
    for try in 1 2 3; do
      rm -rf \$GSRC
      if git clone --filter=blob:none https://github.com/ValveSoftware/gamescope \$GSRC >/dev/null 2>&1; then
        break
      fi
      echo \"clone failed (try \$try), retrying...\"
      sleep 3
    done
    cd \$GSRC
    git checkout -q $COMMIT
    if ! git -c http.proxy=\$https_proxy submodule update --init --recursive --depth 1 >/dev/null 2>&1; then
      echo 'submodules via proxy failed, retrying direct'
      env -u https_proxy -u http_proxy git -c http.proxy= submodule update --init --recursive --depth 1 >/dev/null 2>&1 || \
      git -c http.proxy=\$https_proxy submodule update --init --recursive --depth 1 >/dev/null 2>&1 || \
      env -u https_proxy -u http_proxy git -c http.proxy= submodule update --init --recursive --depth 1 >/dev/null 2>&1
    fi
  fi
  cd \$GSRC
  echo '还原源码（保留 build/ 以做增量编译）'
  git reset --hard -q $COMMIT
  git clean -fdq -e build
  git submodule update --init --recursive --depth 1 >/dev/null 2>&1 || true
  # 固定顺序应用补丁；0014 是 PanVK 上传 UBO 读全 0 的修复。
  for p in /work/gs-patches/*.patch; do
    echo \"应用 \$(basename \$p)\"
    patch -p1 -N -s < \"\$p\"
  done
  if [ ! -f build/build.ninja ]; then
    rm -rf build
    # wlroots 的 -Werror 会被新版 libinput 新增枚举打挂，构建时关闭子项目 werror。
    # Disable wlroots subproject -Werror: newer libinput adds switch enum values.
    meson setup build --prefix=/usr --buildtype=release -Db_lto=false \
      -Ddrm_backend=enabled -Dpipewire=enabled -Denable_openvr_support=false \
      -Davif_screenshots=disabled -Dbenchmark=disabled -Dinput_emulation=disabled \
      -Drt_cap=enabled -Denable_tests=false -Dsdl2_backend=enabled \
      -Dwlroots:werror=false >/dev/null
  fi
  ninja -C build -j 3 >/dev/null
  rm -rf /work/gs-install
  DESTDIR=/work/gs-install meson install -C build >/dev/null
  echo GAMESCOPE_BUILD_OK
"

rm -rf "$DEST"
mkdir -p "$DEST"
docker cp "$CTR:/work/gs-install/usr" "$DEST/" >/dev/null
echo ">> gamescope -> $DEST/usr/bin/gamescope"
ls -l "$DEST/usr/bin/gamescope"
