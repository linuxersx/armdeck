#!/usr/bin/env bash
# Build a clean Arch Linux ARM + Taiji rootfs for Konkr (MT6785).
#
# Run inside the aarch64 Arch Linux ARM container. Expected paths:
#   /kernel                 patched kernel source (7.3.0)
#   /out                    host packages/linux/out
#   /work                   this repo root
#   taiji/                  taiji-bin package + theme/session assets (repo-local)
#   wiliwili/               wiliwili (GLES2) package (repo-local)
#
# Output:
#   rootfs directory at $ROOTFS_DIR (default /tmp/armdeck-rootfs)
#   /out/armdeck/manifest.txt
#   optional: /out/armdeck/armdeck-rootfs.img.zst (only when SKIP_ROOTFS_IMG != 1)
#
# The rootfs directory is consumed by `make image` (two partitions:
# p1 ESP + p2 ARMDECK btrfs with rootfs A/B and @home/@var/@overlayA/B).
# The direct ext4 image is only kept as a debug path and is not used by the SD image target.
set -euo pipefail

ROOT_DIR="${ROOT_DIR:-/work}"
TAIJI_DIR="${TAIJI_DIR:-$ROOT_DIR/packages/taiji}"
WILIWILI_DIR="${WILIWILI_DIR:-$ROOT_DIR/packages/wiliwili}"
# 基础包放在仓库里，全新构建时若缺失则自动从镜像站拉取
ALARM_TARBALL="${ALARM_TARBALL:-$ROOT_DIR/packages/archlinuxarm/ArchLinuxARM-aarch64-latest.tar.gz}"
ALARM_URL="${ALARM_URL:-https://mirrors.tuna.tsinghua.edu.cn/archlinuxarm/os/ArchLinuxARM-aarch64-latest.tar.gz}"
# 基础包过期会导致 -Syu 变成大规模升级；默认超过 7 天就重新下载。
ALARM_MAX_AGE_DAYS="${ALARM_MAX_AGE_DAYS:-7}"
KERNEL_SRC="${KERNEL_SRC:-/kernel}"
# 中间产物一律落在容器内 /tmp，避免撑大 Docker 虚拟磁盘/占用主机空间。
# 需要留存的东西最后用 docker cp 拷出来。
OUT_DIR="${OUT_DIR:-/tmp/rootfs-out}"
RDIR="${ROOTFS_DIR:-/tmp/armdeck-rootfs}"
CACHE="${PACMAN_CACHE_DIR:-/tmp/armdeck-pacman-cache}"
PKG_LIST="${PKG_LIST:-$ROOT_DIR/distributions/armdeck/packages-taiji.txt}"
IMG="${IMAGE:-/tmp/armdeck-rootfs.img}"
IMG_SIZE_MB="${IMG_SIZE_MB:-9000}"
TARGET_USER="${TARGET_USER:-armdeck}"
TARGET_PASS="${TARGET_USER_PASS:-armdeck}"
TARGET_HOST="${TARGET_HOSTNAME:-armdeck}"
# 系统版本：优先环境变量，其次仓库根目录 VERSION（与更新包版本保持一致）。
# System version: env override, then repo-root VERSION (matches update bundles).
SYSTEM_VERSION="${ARMDECK_VERSION:-$(cat "$ROOT_DIR/VERSION" 2>/dev/null | head -n1 | tr -d '[:space:]')}"
SYSTEM_VERSION="${SYSTEM_VERSION:-1.0.0}"
BUILD_TIMESTAMP="${ARMDECK_BUILD_TIMESTAMP:-$(TZ=Asia/Shanghai date '+%Y-%m-%d %H:%M CST' 2>/dev/null || date '+%Y-%m-%d %H:%M')}"
KEEP_ROOTFS_DIR="${KEEP_ROOTFS_DIR:-1}"

log()  { printf '\033[1;34m==>\033[0m %s\n' "$*"; }
ok()   { printf '\033[1;32m[+]\033[0m %s\n' "$*"; }
warn() { printf '\033[1;33m[!]\033[0m %s\n' "$*" >&2; }
die()  { printf '\033[1;31m[x]\033[0m %s\n' "$*" >&2; exit 1; }

[[ "$(uname -s)" == "Linux" ]] || die "must run inside the aarch64 Linux container"
[[ -f "$PKG_LIST" ]] || die "missing package list: $PKG_LIST"
[[ -d "$TAIJI_DIR" ]] || die "missing Taiji assets: $TAIJI_DIR"
[[ -d "$KERNEL_SRC" ]] || die "missing kernel source: $KERNEL_SRC"

mkdir -p "$(dirname "$ALARM_TARBALL")"
refresh_alarm=0
if [[ ! -f "$ALARM_TARBALL" ]]; then
  refresh_alarm=1
elif [[ "$ALARM_MAX_AGE_DAYS" != "0" ]] && \
     [[ -n "$(find "$ALARM_TARBALL" -mtime +"$ALARM_MAX_AGE_DAYS" -print -quit 2>/dev/null)" ]]; then
  log "ALARM base tarball older than ${ALARM_MAX_AGE_DAYS}d, refreshing"
  refresh_alarm=1
fi
if [[ "$refresh_alarm" == "1" ]]; then
  log "downloading ALARM rootfs"
  curl -4 -fL --retry 3 -o "$ALARM_TARBALL.part" "$ALARM_URL"
  mv "$ALARM_TARBALL.part" "$ALARM_TARBALL"
fi
[[ -s "$ALARM_TARBALL" ]] || die "ALARM base tarball is empty: $ALARM_TARBALL"

mkdir -p "$OUT_DIR" "$CACHE"
rm -rf "$RDIR" "$IMG"
mkdir -p "$RDIR"

log "extracting ALARM rootfs -> $RDIR"
tar --numeric-owner --delay-directory-restore -xpf "$ALARM_TARBALL" -C "$RDIR"
ok "rootfs extracted"

# ---------------------------------------------------------------------------
# pacman in the target root
# ---------------------------------------------------------------------------
cat > "$RDIR/etc/pacman.d/mirrorlist" <<'MIRRORS'
Server = https://mirrors.nju.edu.cn/archlinuxarm/$arch/$repo
Server = https://mirrors.bfsu.edu.cn/archlinuxarm/$arch/$repo
Server = https://mirrors.aliyun.com/archlinuxarm/$arch/$repo
Server = https://mirrors.tuna.tsinghua.edu.cn/archlinuxarm/$arch/$repo
MIRRORS

if grep -q '^\[aur\]' "$RDIR/etc/pacman.conf"; then
  awk '/^\[aur\]/{skip=1;next} /^\[/{skip=0} !skip' \
    "$RDIR/etc/pacman.conf" > "$RDIR/etc/pacman.conf.new"
  mv "$RDIR/etc/pacman.conf.new" "$RDIR/etc/pacman.conf"
fi

sed -i -E 's/^#\s*DisableSandbox(Filesystem|Syscalls)/DisableSandbox\1/' \
  "$RDIR/etc/pacman.conf"

# 使用 pacman 内置下载器 + ParallelDownloads（pacman.conf 里默认 5），
# 不再注入单连接 XferCommand；单连接在慢镜像下会把 rootfs 构建拖成半小时。
sed -i 's/^ParallelDownloads.*/ParallelDownloads = 8/' "$RDIR/etc/pacman.conf"

sed -i 's/^DownloadUser[[:space:]]*=.*/DownloadUser = root/' "$RDIR/etc/pacman.conf"

LOCAL_CONF="$(mktemp)"
sed -E "s#^Include[[:space:]]*=[[:space:]]*/etc/#Include = $RDIR/etc/#" \
  "$RDIR/etc/pacman.conf" > "$LOCAL_CONF"

PAC=(pacman --config "$LOCAL_CONF" --root "$RDIR" \
     --dbpath "$RDIR/var/lib/pacman" --cachedir "$CACHE" --noconfirm)

if [[ ! -d "$RDIR/etc/pacman.d/gnupg" ]]; then
  log "copying ALARM keyring from builder"
  mkdir -p "$RDIR/etc/pacman.d/gnupg"
  cp -a /etc/pacman.d/gnupg/. "$RDIR/etc/pacman.d/gnupg/"
fi

log "syncing/upgrading target package database"
"${PAC[@]}" -Syu --needed

mapfile -t pkgs < <(sed -e 's/#.*//' "$PKG_LIST" | awk '{for (i=1;i<=NF;i++) print $i}')
[[ ${#pkgs[@]} -gt 0 ]] || die "package list is empty"
log "installing ${#pkgs[@]} packages"
"${PAC[@]}" --overwrite '*' --needed -S "${pkgs[@]}"
ok "packages installed"

# ---------------------------------------------------------------------------
# Locales：太极切换中英文时会 setlocale 到 zh_CN.UTF-8 / en_US.UTF-8。
# 任何一个没生成，setlocale() 都会失败并回退到 C.UTF-8，子进程还会刷
# "cannot change locale"。所以两个都必须在镜像里生成好。
# 这里用 localedef --prefix 直接写进目标 rootfs，不需要 chroot。
# ---------------------------------------------------------------------------
log "generating locales (en_US.UTF-8, zh_CN.UTF-8)"
cat > "$RDIR/etc/locale.gen" <<'EOF'
en_US.UTF-8 UTF-8
zh_CN.UTF-8 UTF-8
EOF
mkdir -p "$RDIR/usr/lib/locale"
if command -v localedef >/dev/null 2>&1; then
  for loc in en_US.UTF-8 zh_CN.UTF-8; do
    if ! localedef --prefix="$RDIR" -i "${loc%%.*}" -f UTF-8 "$loc"; then
      die "localedef $loc failed"
    fi
  done
  ok "locales: $(localedef --prefix="$RDIR" --list-archive | tr '\n' ' ')"
else
  warn "localedef not found in builder; locale archive will be incomplete"
fi

# ---------------------------------------------------------------------------
# 包元数据由 packages/<name>/package.mk 声明，构建/安装阶段由 scripts/pkg-run
# 分离执行（类似 LibreELEC/Lakka 的 package.mk + build/install 流程）。
# Package metadata lives in packages/<name>/package.mk; scripts/pkg-run runs
# the build and install phases separately (LibreELEC/Lakka style).
# ---------------------------------------------------------------------------
export RDIR ROOT_DIR TARGET_USER TARGET_PASS TARGET_HOST KUID KGID KREL CACHE
export TAIJI_DIR WILIWILI_DIR
export PACMAN="pacman --config $LOCAL_CONF --root $RDIR --dbpath $RDIR/var/lib/pacman --cachedir $CACHE --noconfirm"

# ---------------------------------------------------------------------------
# Kernel modules and firmware
# ---------------------------------------------------------------------------
# 以内核实际 UTS_RELEASE 为准，避免 kernel.release 在脏树下被追加 '+' 导致
# 模块安装目录（如 7.4.0+）与运行内核（7.4.0）/预编译模块目录不一致。
# Use the actual kernel UTS_RELEASE; a dirty-tree kernel.release suffix ('+')
# would otherwise mismatch the running kernel and prebuilt module directory.
KREL="$(sed -n 's/^#define UTS_RELEASE "\(.*\)"/\1/p' "$KERNEL_SRC/include/generated/utsrelease.h" 2>/dev/null | head -n1 || true)"
if [[ -z "$KREL" ]]; then
  KREL="$(cat "$KERNEL_SRC/include/config/kernel.release" 2>/dev/null || true)"
fi
if [[ -z "$KREL" ]]; then
  KREL="$(LOCALVERSION= make -s -C "$KERNEL_SRC" ARCH=arm64 LLVM=1 kernelrelease)"
fi
export KREL
PREBUILT_MODULES="${PREBUILT_MODULES:-/out/mtkqcom-modules/usr/lib/modules}"
log "installing kernel modules for $KREL"
rm -rf "$RDIR/usr/lib/modules"
if [[ -d "$PREBUILT_MODULES/$KREL" ]]; then
  # 优先使用已按当前内核编好、strip 过的模块树（与设备 OTA/initramfs 一致），
  # 避免重编整棵内核模块时把 rootfs 撑大、也避免污染宿主构建缓存。
  mkdir -p "$RDIR/usr/lib"
  cp -a "$PREBUILT_MODULES" "$RDIR/usr/lib/modules"
  ok "prebuilt kernel modules copied: $PREBUILT_MODULES/$KREL"
else
  LOCALVERSION= make -C "$KERNEL_SRC" ARCH=arm64 LLVM=1 \
    INSTALL_MOD_STRIP=1 INSTALL_MOD_PATH="$RDIR/usr" modules_install >/tmp/armdeck-modules-install.log
  ok "kernel modules installed by make: $KREL"
fi
if command -v depmod >/dev/null 2>&1; then
  depmod -b "$RDIR/usr" -a "$KREL"
fi
[[ -d "$RDIR/usr/lib/modules/$KREL" ]] || \
  die "kernel modules missing for running kernel $KREL (check KREL/prebuilt modules)"
ok "kernel modules installed: $KREL"

FW_SRC="/out/armdeck-initramfs-root/lib/firmware"
if [[ -d "$FW_SRC" ]]; then
  mkdir -p "$RDIR/lib/firmware"
  cp -a "$FW_SRC/." "$RDIR/lib/firmware/"
  ok "device firmware copied"
else
  die "no device firmware found at $FW_SRC (run make initramfs first)"
fi

# Snapdragon Sensor Core (IMU): hexagonrpcd + per-device SSC data.

# ---------------------------------------------------------------------------
# Base system
# ---------------------------------------------------------------------------
printf '%s\n' "$TARGET_HOST" > "$RDIR/etc/hostname"
if grep -q '^127\.0\.1\.1' "$RDIR/etc/hosts" 2>/dev/null; then
  sed -i "s|^127\.0\.1\.1.*|127.0.1.1\t$TARGET_HOST|" "$RDIR/etc/hosts"
else
  printf '127.0.1.1\t%s\n' "$TARGET_HOST" >> "$RDIR/etc/hosts"
fi

if grep -q '^alarm:' "$RDIR/etc/passwd"; then
  userdel --root "$RDIR" --remove alarm 2>/dev/null || {
    sed -i '/^alarm:/d' "$RDIR/etc/passwd" "$RDIR/etc/shadow" \
      "$RDIR/etc/group" "$RDIR/etc/gshadow" 2>/dev/null || true
    rm -rf "$RDIR/home/alarm"
  }
fi
if ! grep -q "^${TARGET_USER}:" "$RDIR/etc/passwd"; then
  useradd --root "$RDIR" --create-home --groups wheel \
    --shell /bin/bash "$TARGET_USER"
fi
HASH="$(openssl passwd -6 "$TARGET_PASS")"
sed -i "s|^${TARGET_USER}:[^:]*:|${TARGET_USER}:${HASH}:|" "$RDIR/etc/shadow"
KUID="$(awk -F: -v u="$TARGET_USER" '$1==u{print $3}' "$RDIR/etc/passwd")"
KGID="$(awk -F: -v u="$TARGET_USER" '$1==u{print $4}' "$RDIR/etc/passwd")"

# taiji-hotkeyd reads controller/volume/power devices as the target user.
# Membership in "input" makes that work regardless of logind's uaccess ACL
# state (ACLs can go missing after udev re-triggers or session restarts).
grep -q '^input:' "$RDIR/etc/group" || groupadd --root "$RDIR" input
usermod --root "$RDIR" -aG input "$TARGET_USER" 2>/dev/null || \
  warn "could not add $TARGET_USER to the input group"

# seatd 的 socket 是 root:seat 0770。组存在时把用户加进去，
# 方便用 LIBSEAT_BACKEND=seatd 的会话/测试打开 seat。
if grep -q '^seat:' "$RDIR/etc/group"; then
  usermod --root "$RDIR" -aG seat "$TARGET_USER" 2>/dev/null || \
    warn "could not add $TARGET_USER to the seat group"
fi

install -d -m 0755 "$RDIR/etc/sudoers.d"
cat > "$RDIR/etc/sudoers.d/10-wheel" <<'EOF'
%wheel ALL=(ALL:ALL) ALL
EOF
chmod 0440 "$RDIR/etc/sudoers.d/10-wheel"

ln -sf /usr/share/zoneinfo/Asia/Shanghai "$RDIR/etc/localtime"
# 默认语言与太极默认界面（language=0，中文）保持一致。
printf 'LANG=zh_CN.UTF-8\n' > "$RDIR/etc/locale.conf"

# /home 与 /var 由 initramfs 从 ARMDECK_DATA 的 @home/@var 子卷直接挂载，
# 这样 root 在 RO 模式下 systemd 仍能正常写入 /var；保留 noauto 条目供工具参考。
# /home and /var are mounted by initramfs from @home/@var so RO root keeps /var writable.
cat > "$RDIR/etc/fstab" <<'EOF'
tmpfs /tmp tmpfs defaults,nosuid,nodev 0 0
LABEL=ARMDECK_DATA /home btrfs subvol=@home,compress=zstd,noatime,nodiscard,nofail,noauto 0 0
LABEL=ARMDECK_DATA /var btrfs subvol=@var,compress=zstd,noatime,nofail,noauto 0 0
EOF
install -d -m 0755 "$RDIR/overlay"

# ---------------------------------------------------------------------------
# Do not use systemd-firstboot on the console.
install -d -m 0755 "$RDIR/etc/systemd/system"
MID=""
[[ -s "$RDIR/etc/machine-id" ]] && MID="$(cat "$RDIR/etc/machine-id" 2>/dev/null || true)"
if [[ -z "$MID" || "$MID" == "uninitialized" ]]; then
  tr -d '-' < /proc/sys/kernel/random/uuid > "$RDIR/etc/machine-id"
  chmod 0444 "$RDIR/etc/machine-id"
fi
# BlueZ: hci0 is created by the initramfs BT bridge before systemd starts.
# Enable the daemon and let it power the controller on automatically.
install -d -m 0755 "$RDIR/etc/systemd/system/multi-user.target.wants"
if [[ -e "$RDIR/usr/lib/systemd/system/bluetooth.service" ]]; then
  ln -sf /usr/lib/systemd/system/bluetooth.service \
    "$RDIR/etc/systemd/system/multi-user.target.wants/bluetooth.service"
fi
if [[ -f "$RDIR/etc/bluetooth/main.conf" ]]; then
  sed -i 's/^#\?AutoEnable=.*/AutoEnable=true/' "$RDIR/etc/bluetooth/main.conf"
fi

ln -sf /dev/null "$RDIR/etc/systemd/system/systemd-firstboot.service"

# ---------------------------------------------------------------------------
# os-release：保留 Arch Linux ARM 基础信息，写入 ArmDeck 系统版本。
# 更新后端 armdeck-update status 的 current_version 即读取这里。
# ---------------------------------------------------------------------------
write_os_release() {
  local dst="$RDIR/usr/lib/os-release" tmp
  install -d -m 0755 "$(dirname "$dst")"
  tmp="$(mktemp)"
  if [[ -f "$dst" ]]; then
    grep -Ev '^(PRETTY_NAME|BUILD_ID|VERSION_ID|VERSION|ARMDECK_VERSION|IMAGE_ID|IMAGE_VERSION)=' "$dst" > "$tmp" || true
  else
    cat > "$tmp" <<'EOF'
NAME="Arch Linux ARM"
ID=archarm
ID_LIKE=arch
ANSI_COLOR="38;2;23;147;209"
HOME_URL="https://archlinuxarm.org/"
DOCUMENTATION_URL="https://archlinuxarm.org/wiki"
SUPPORT_URL="https://archlinuxarm.org/forum"
BUG_REPORT_URL="https://github.com/linuxersx/armdeck/issues"
LOGO=archlinux-logo
EOF
  fi
  cat >> "$tmp" <<EOF
ARMDECK_VERSION="${SYSTEM_VERSION}"
PRETTY_NAME="ArmDeck ${SYSTEM_VERSION} (${BUILD_TIMESTAMP})"
IMAGE_ID=armdeck
IMAGE_VERSION="${SYSTEM_VERSION}"
VERSION="${SYSTEM_VERSION} (${BUILD_TIMESTAMP})"
VERSION_ID="${SYSTEM_VERSION}"
BUILD_ID="${BUILD_TIMESTAMP}"
EOF
  chmod 0644 "$tmp"
  mv -f "$tmp" "$dst"
  ln -sfn ../usr/lib/os-release "$RDIR/etc/os-release"
}
write_os_release
log "system version written to /usr/lib/os-release: $SYSTEM_VERSION"

# ---------------------------------------------------------------------------
# 包安装：自动遍历 packages/*/install（顺序/可选由 install.depends / install.skip 控制）
# Package install: auto-discover packages/*/install.sh (ordering/exclusions via
# install.depends and install.skip).
# ---------------------------------------------------------------------------
"$ROOT_DIR/scripts/pkg-run" install --all

# macOS 宿主上拷进来的 AppleDouble（._*）不能进 rootfs：dbus-broker 会把
# 它当 XML 解析然后拒绝启动系统总线（实测会把整个 D-Bus 打挂）。
find "$RDIR" -name '._*' -delete 2>/dev/null || true

# MTK 默认用 Mesa main 版 PanVK（27.0.0-devel + 三个 Bifrost 补丁），
# 已在 KPA 上验证 vkcube 与真实 Steam 会话无 GPU page fault；
# packages/panvk27（JimVulkan fork）保留作回退/对比，不再默认安装。
# Steam Deck Decky Loader（插件商店）：内置官方 ARM64 webpack/vite 两份二进制。
# Decky Clash（Mihomo ARM64 离线包，商店版会误下 amd64 内核）。
# 其他内置 Decky 插件：CSS Loader、Decky LSFG-VK 0.15.0（ARM64 归档）、
# Fantastic / Wine Cellar（ARM64 后端）、SteamGridDB、ProtonDB Badges。
# Steam Deck 性能叠加需要 mangoapp（Steam 只写 /tmp/mangohud 配置，实际渲染靠它）。
# x86/x86_64 用户态执行后端：FEX 默认自动执行，Box64 作为可切换备选。
# x86/x86_64 user-mode backends: FEX is the default binfmt handler; Box64 is
# installed as an optional backend switchable with armdeck-x86-backend.
# Epic 客户端：Heroic（ARM64 原生）+ 官方 Epic Games Launcher（x86_64 via FEX）。
# Epic clients: Heroic (native ARM64) + official Epic Games Launcher (x86_64 via FEX).
# 系统级电源/休眠策略（C daemon，Arch 包）。
# 内置存储安装向导（依赖 armdeck-system 提供的 /usr/local/bin/armdeck-install）。

# ---------------------------------------------------------------------------
# Cleanup / manifest / ext4 image
# ---------------------------------------------------------------------------
# 会话入口只保留自定义 gamescope Steam、太极和 MinUI。
# taiji-bin 116 自带合成器，sway/weston 已不再安装（这里仍清一次入口，
# 防止仓库依赖变化时又把它们的 desktop 文件带进来）。
rm -f \
  "$RDIR/usr/share/wayland-sessions/sway.desktop" \
  "$RDIR/usr/share/wayland-sessions/weston.desktop" \
  "$RDIR/usr/share/wayland-sessions/gamescope-session-steam.desktop" \
  "$RDIR/usr/share/xsessions/sway.desktop" \
  "$RDIR/usr/share/xsessions/weston.desktop" 2>/dev/null || true

rm -rf "$RDIR/var/cache/pacman/pkg"/* 2>/dev/null || true
: > "$RDIR/var/log/pacman.log" 2>/dev/null || true

# p3 的 @home 会覆盖 /home；把镜像里构建好的 home 作为首启播种源。
install -d -m 0755 "$RDIR/usr/share/armdeck/home-seed"
cp -a "$RDIR/home/." "$RDIR/usr/share/armdeck/home-seed/" 2>/dev/null || true

{
  echo "Konkr Arch Linux ARM + Taiji rootfs"
  echo "kernel: $KREL"
  echo "user: $TARGET_USER"
  echo "hostname: $TARGET_HOST"
  echo "created: $(date -u +%Y-%m-%dT%H:%M:%SZ)"
  echo
  pacman --root "$RDIR" --dbpath "$RDIR/var/lib/pacman" -Q
} > "$OUT_DIR/manifest.txt"

log "verifying rootfs contents"
RDIR="$RDIR" KREL="$KREL" TARGET_USER="$TARGET_USER" \
  bash "$ROOT_DIR/scripts/verify-rootfs.sh"

# SKIP_ROOTFS_IMG=1：只准备 rootfs 目录，不生成 ext4 镜像/压缩包。
# 之后直接拿 $RDIR 给 make-sys-and-p3.sh 打成 squashfs 放进 P2，
# 大小由 make-sys-and-p3.sh 按 P2_SIZE 校验；旧的 ext4 IMG_SIZE_MB 限制仅用于
# 下面的 legacy ext4 调试镜像路径，不能误拦截 squashfs 整卡流程。
if [[ "${SKIP_ROOTFS_IMG:-0}" == "1" ]]; then
  ok "rootfs 目录已就绪: $RDIR（SKIP_ROOTFS_IMG=1，跳过 ext4 镜像）"
  exit 0
fi

USED_MB="$(du -sm "$RDIR" | awk '{print $1}')"
SIZE_MB="$((USED_MB + 1400))"
(( SIZE_MB < 6000 )) && SIZE_MB=6000
(( SIZE_MB > IMG_SIZE_MB )) && SIZE_MB="$IMG_SIZE_MB"
if (( USED_MB + 300 > SIZE_MB )); then
  die "rootfs too large: ${USED_MB}MiB used, image limit ${SIZE_MB}MiB"
fi

log "creating ext4 image (${SIZE_MB}MiB, LABEL=ARMDECK)"
truncate -s "${SIZE_MB}M" "$IMG"
mkfs.ext4 -F -L ARMDECK -m 0 -d "$RDIR" "$IMG"
e2fsck -fn "$IMG" >/tmp/armdeck-e2fsck.log 2>&1 || warn "e2fsck reported issues; see /tmp/armdeck-e2fsck.log"
log "compressing image"
zstd -T0 -10 -f "$IMG" -o "$OUT_DIR/armdeck-rootfs.img.zst"
sha256sum "$OUT_DIR/armdeck-rootfs.img.zst" > "$OUT_DIR/armdeck-rootfs.img.zst.sha256"

ok "rootfs image complete"
ls -lh "$OUT_DIR/armdeck-rootfs.img.zst" "$OUT_DIR/manifest.txt"
# 中间文件都在容器 /tmp：ext4 镜像留给 make-sd-image.sh 当 ROOTFS_IMG，
# 打完整卡镜像后可以一并删掉（rm -f "$IMG" "$OUT_DIR"/*.zst /tmp/armdeck-pacman-cache）。

if [[ "$KEEP_ROOTFS_DIR" != "1" ]]; then
  rm -rf "$RDIR" "$IMG"
fi
