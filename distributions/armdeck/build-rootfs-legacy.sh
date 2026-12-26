#!/usr/bin/env bash
# [已弃用] 旧的最小 KDE 镜像构建脚本，保留仅作参考；当前使用 build-rootfs.sh。
#
# Run this script INSIDE an aarch64 Arch Linux ARM container. The expected
# container mounts are:
#   /alarm  -> host archlinux-arm64-ayan/rootfs (read-only)
#   /kernel -> host armdeck/kernel-7.3/linux
#   /out    -> host armdeck/kernel-7.3/out
#   /work   -> host armdeck
#
# It produces:
#   /out/konkr-arch/ARMDECKSYS       squashfs root filesystem
#   /out/konkr-arch/manifest.txt     package/version manifest
#
# The SD card is intentionally NOT created or partitioned here. The initramfs
# expects:
#   p1 ext4, label ARMDECK, containing the file ARMDECKSYS
#   p2 ext4, label ARMDECK_OVERLAY, containing armdeck_overlay/{upper,work}
# A raw squashfs p1 is also accepted by the initramfs.
set -euo pipefail

ROOT_DIR="${ROOT_DIR:-/work/archlinux-konkr}"
ALARM_TARBALL="${ALARM_TARBALL:-/alarm/ArchLinuxARM-aarch64-latest.tar.gz}"
KERNEL_SRC="${KERNEL_SRC:-/kernel}"
OUT_DIR="${OUT_DIR:-/out/konkr-arch}"
RDIR="${ROOTFS_DIR:-/tmp/armdeck-rootfs}"
CACHE="${PACMAN_CACHE_DIR:-/tmp/armdeck-pacman-cache}"
PKG_LIST="${ROOT_DIR}/packages.txt"
USER_NAME="${TARGET_USER:-konkr}"
USER_PASS="${TARGET_USER_PASS:-konkr}"
HOSTNAME="${TARGET_HOSTNAME:-konkr}"

log()  { printf '\033[1;34m==>\033[0m %s\n' "$*"; }
ok()   { printf '\033[1;32m[+]\033[0m %s\n' "$*"; }
warn() { printf '\033[1;33m[!]\033[0m %s\n' "$*" >&2; }
die()  { printf '\033[1;31m[x]\033[0m %s\n' "$*" >&2; exit 1; }

[[ "$(uname -s)" == "Linux" ]] || die "must run inside the aarch64 Linux container"
[[ -f "$ALARM_TARBALL" ]] || die "missing ALARM rootfs: $ALARM_TARBALL"
[[ -f "$PKG_LIST" ]] || die "missing package list: $PKG_LIST"

mkdir -p "$OUT_DIR" "$CACHE"
rm -rf "$RDIR"
mkdir -p "$RDIR"

log "extracting ALARM rootfs -> $RDIR"
tar --numeric-owner --delay-directory-restore -xpf "$ALARM_TARBALL" -C "$RDIR"
ok "rootfs extracted"

# ---------------------------------------------------------------------------
# Pacman source / sandbox. The ALARM tarball includes a keyring and pacman.
# ---------------------------------------------------------------------------
cat > "$RDIR/etc/pacman.d/mirrorlist" <<'MIRRORS'
# USTC is fastest on this build network; keep the others as fallbacks.
Server = https://mirrors.ustc.edu.cn/archlinuxarm/$arch/$repo
Server = https://mirrors.bfsu.edu.cn/archlinuxarm/$arch/$repo
Server = https://mirrors.tuna.tsinghua.edu.cn/archlinuxarm/$arch/$repo
MIRRORS

# Remove the invalid [aur] section inherited from ALARM.
if grep -q '^\[aur\]' "$RDIR/etc/pacman.conf"; then
  awk '/^\[aur\]/{skip=1;next} /^\[/{skip=0} !skip' \
    "$RDIR/etc/pacman.conf" > "$RDIR/etc/pacman.conf.new"
  mv "$RDIR/etc/pacman.conf.new" "$RDIR/etc/pacman.conf"
fi

# Landlock/seccomp cannot be applied under Docker Desktop; disable in target.
sed -i -E 's/^#\s*DisableSandbox(Filesystem|Syscalls)/DisableSandbox\1/' \
  "$RDIR/etc/pacman.conf"

# The ALARM mirrors resolve to IPv6 first; the Docker network here blackholes
# part of that path. Make pacman use curl -4 for both DB sync and packages.
if ! grep -q '^XferCommand' "$RDIR/etc/pacman.conf"; then
  sed -i '/^\[options\]/a XferCommand = /usr/bin/curl -4 -L -C - -f -o %o %u' \
    "$RDIR/etc/pacman.conf"
fi

# pacman 7 defaults to DownloadUser=alpm. With --root the target sync directory
# is root-owned, so the download user cannot create *.part files. Run downloads
# as root in this disposable build root.
sed -i 's/^DownloadUser[[:space:]]*=.*/DownloadUser = root/' "$RDIR/etc/pacman.conf"

# Turn all absolute Include paths into target-root paths for pacman --root.
LOCAL_CONF="$(mktemp)"
sed -E "s#^Include[[:space:]]*=[[:space:]]*/etc/#Include = $RDIR/etc/#" \
  "$RDIR/etc/pacman.conf" > "$LOCAL_CONF"

PAC=(pacman --config "$LOCAL_CONF" --root "$RDIR" \
     --dbpath "$RDIR/var/lib/pacman" --cachedir "$CACHE" --noconfirm)

# The generic ALARM tarball may not ship a populated keyring. pacman-key in
# this build container has no --root option, so reuse the builder's keyring
# (same Arch Linux ARM signing keys) rather than running pacman-key in a
# partially assembled chroot.
if [[ ! -d "$RDIR/etc/pacman.d/gnupg" ]]; then
  log "copying Arch Linux ARM keyring from builder"
  mkdir -p "$RDIR/etc/pacman.d/gnupg"
  cp -a /etc/pacman.d/gnupg/. "$RDIR/etc/pacman.d/gnupg/"
fi

log "syncing target package database"
"${PAC[@]}" -Sy

mapfile -t pkgs < <(sed -e 's/#.*//' "$PKG_LIST" | awk '{for (i=1;i<=NF;i++) print $i}')
[[ ${#pkgs[@]} -gt 0 ]] || die "package list is empty"
log "installing ${#pkgs[@]} packages (KDE Plasma)"
"${PAC[@]}" --overwrite '/usr/share/libretro/info/*' --needed -S "${pkgs[@]}"
ok "packages installed"

# ---------------------------------------------------------------------------
# Kernel modules and firmware. Use the exact 7.3.0 kernel that LK boots.
# ---------------------------------------------------------------------------
KREL="$(make -s -C "$KERNEL_SRC" ARCH=arm64 LLVM=1 kernelrelease)"
log "installing kernel modules for $KREL"
rm -rf "$RDIR/usr/lib/modules"
make -C "$KERNEL_SRC" ARCH=arm64 LLVM=1 \
  INSTALL_MOD_PATH="$RDIR/usr" modules_install >/tmp/armdeck-modules-install.log
if command -v depmod >/dev/null 2>&1; then
  # modules are installed under $RDIR/usr/lib/modules
  depmod -b "$RDIR/usr" -a "$KREL"
fi
ok "kernel modules installed: $KREL"

FW_SRC="/out/armdeck-initramfs-root/lib/firmware"
if [[ -d "$FW_SRC" ]]; then
  mkdir -p "$RDIR/lib/firmware"
  cp -a "$FW_SRC/." "$RDIR/lib/firmware/"
  ok "device firmware copied"
else
  warn "no device firmware found at $FW_SRC"
fi

# ---------------------------------------------------------------------------
# Base system configuration
# ---------------------------------------------------------------------------
printf '%s\n' "$HOSTNAME" > "$RDIR/etc/hostname"
if grep -q '^127\.0\.1\.1' "$RDIR/etc/hosts" 2>/dev/null; then
  sed -i "s|^127\.0\.1\.1.*|127.0.1.1\t$HOSTNAME|" "$RDIR/etc/hosts"
else
  printf '127.0.1.1\t%s\n' "$HOSTNAME" >> "$RDIR/etc/hosts"
fi

# Default user: remove alarm, create konkr.
if grep -q '^alarm:' "$RDIR/etc/passwd"; then
  userdel --root "$RDIR" --remove alarm 2>/dev/null || {
    sed -i '/^alarm:/d' "$RDIR/etc/passwd" "$RDIR/etc/shadow" \
      "$RDIR/etc/group" "$RDIR/etc/gshadow" 2>/dev/null || true
    rm -rf "$RDIR/home/alarm"
  }
fi
if ! grep -q "^${USER_NAME}:" "$RDIR/etc/passwd"; then
  useradd --root "$RDIR" --create-home --groups wheel \
    --shell /bin/bash "$USER_NAME"
fi
HASH="$(openssl passwd -6 "$USER_PASS")"
sed -i "s|^${USER_NAME}:[^:]*:|${USER_NAME}:${HASH}:|" "$RDIR/etc/shadow"
install -d -m 0755 "$RDIR/etc/sudoers.d"
cat > "$RDIR/etc/sudoers.d/10-wheel" <<'EOF'
%wheel ALL=(ALL:ALL) ALL
EOF
chmod 0440 "$RDIR/etc/sudoers.d/10-wheel"

# ---------------------------------------------------------------------------
# Services / desktop
# ---------------------------------------------------------------------------
if [[ -d "$RDIR/usr/lib/systemd/system" ]]; then
  systemctl --root "$RDIR" enable sddm.service 2>/dev/null || warn "could not enable sddm"
  systemctl --root "$RDIR" enable NetworkManager.service 2>/dev/null || true
  # sshd 保留安装但默认不启用（调试通道走 adb）
  systemctl --root "$RDIR" disable sshd.service 2>/dev/null || true
  systemctl --root "$RDIR" enable serial-getty@ttyGS0.service 2>/dev/null || \
    warn "could not enable serial-getty@ttyGS0"
  systemctl --root "$RDIR" disable systemd-networkd.service \
    systemd-networkd.socket systemd-networkd-wait-online.service 2>/dev/null || true
  systemctl --root "$RDIR" set-default graphical.target 2>/dev/null || true
fi

# SDDM autologin straight into Plasma Wayland.
install -d -m 0755 "$RDIR/etc/sddm.conf.d"
cat > "$RDIR/etc/sddm.conf.d/10-autologin.conf" <<EOF
[Autologin]
User=${USER_NAME}
Session=plasma
Relogin=true

[General]
DisplayServer=wayland
HaltCommand=/usr/bin/systemctl poweroff
RebootCommand=/usr/bin/systemctl reboot
EOF

# Load the real DRM/KMS driver only when the desktop is requested. The
# console boot keeps simpledrm/fbcon alive for debugging.
install -d -m 0755 "$RDIR/etc/systemd/system/sddm.service.d"
cat > "$RDIR/etc/systemd/system/sddm.service.d/20-load-drm.conf" <<'EOF'
[Service]
ExecStartPre=/usr/bin/modprobe -a mediatek_drm panfrost
EOF

# KWin/Panfrost: avoid dmabuf modifier assumptions while we validate the panel.
install -d -m 0755 "$RDIR/etc/environment.d"
cat > "$RDIR/etc/environment.d/50-konkr-kde.conf" <<'EOF'
KWIN_DRM_USE_MODIFIERS=0
QT_QUICK_BACKEND=rhi
QSG_RHI_BACKEND=opengl
EOF

# Basic locale. We do not install full locale archives here; KDE can be
# switched to Chinese later after a locale-gen pass.
cat > "$RDIR/etc/locale.conf" <<'EOF'
LANG=en_US.UTF-8
EOF

# Minimal KDE defaults for the dedicated user.
SKEL="$RDIR/etc/skel"
install -d -m 0755 "$SKEL/.config"
cat > "$SKEL/.config/kdeglobals" <<'EOF'
[General]
font=Noto Sans,10
fixed=Noto Sans Mono,10
menuFont=Noto Sans,10
toolBarFont=Noto Sans,10
desktopFont=Noto Sans,10
EOF

if [[ -d "$RDIR/home/$USER_NAME" ]]; then
  install -d -m 0755 "$RDIR/home/$USER_NAME/.config"
  cp -f "$SKEL/.config/kdeglobals" "$RDIR/home/$USER_NAME/.config/kdeglobals"
  chown -R 1000:1000 "$RDIR/home/$USER_NAME" 2>/dev/null || true
fi

# RetroArch 默认配置 + 手柄 autoconfig。
# ALARM 的 retroarch 包不带手柄映射数据库；官方数据库在
# libretro/retroarch-joypad-autoconfig，构建时下载最新 master，
# 再叠加我们自己的 Konkr/AYANEO 配置。
RA_SRC="$ROOT_DIR/retroarch"
RA_SKEL="$SKEL/.config/retroarch"
[[ -d "$RA_SRC" ]] || die "missing RetroArch config dir: $RA_SRC"
install -d -m 0755 "$RA_SKEL/autoconfig/udev"
cp -f "$RA_SRC/retroarch.cfg" "$RA_SKEL/retroarch.cfg"
cp -f "$RA_SRC/autoconfig/udev/"*.cfg "$RA_SKEL/autoconfig/udev/"

RA_AUTOCFG_URL="https://codeload.github.com/libretro/retroarch-joypad-autoconfig/tar.gz/refs/heads/master"
RA_AUTOCFG_TAR="$CACHE/retroarch-joypad-autoconfig.tar.gz"
if [[ ! -f "$RA_AUTOCFG_TAR" ]]; then
  if curl -4 -fL --retry 3 -o "$RA_AUTOCFG_TAR.part" "$RA_AUTOCFG_URL"; then
    mv "$RA_AUTOCFG_TAR.part" "$RA_AUTOCFG_TAR"
  else
    rm -f "$RA_AUTOCFG_TAR.part"
    warn "RetroArch joypad autoconfig download failed; custom profiles only"
  fi
fi
if [[ -f "$RA_AUTOCFG_TAR" ]]; then
  RA_TMP="$(mktemp -d)"
  tar -xzf "$RA_AUTOCFG_TAR" -C "$RA_TMP" --wildcards '*/udev/*.cfg' 2>/dev/null || true
  find "$RA_TMP" -path '*/udev/*.cfg' -exec cp -n {} "$RA_SKEL/autoconfig/udev/" \;
  rm -rf "$RA_TMP"
fi

if [[ -d "$RDIR/home/$USER_NAME" ]]; then
  RA_HOME="$RDIR/home/$USER_NAME/.config/retroarch"
  install -d -m 0755 "$RA_HOME"
  cp -a "$RA_SKEL/." "$RA_HOME/"
  chown -R 1000:1000 "$RDIR/home/$USER_NAME" 2>/dev/null || true
fi

# Keep the initramfs root and rootfs handoff explicit; root is mounted by the
# initramfs, so fstab intentionally has no root entry.
cat > "$RDIR/etc/fstab" <<'EOF'
# root is assembled from SD squashfs + ext4 overlay by the initramfs
LABEL=ARMDECK_OVERLAY /armdeck_root ext4 rw,nofail,noatime,x-systemd.device-timeout=5s 0 0
EOF
mkdir -p "$RDIR/armdeck_root"

# Do not delete /etc/machine-id: without it systemd-firstboot prompts on the
# console and blocks multi-user.target. Generate a stable ID at image build time.
install -d -m 0755 "$RDIR/etc/systemd/system"
MID=""
[ -s "$RDIR/etc/machine-id" ] && MID="$(cat "$RDIR/etc/machine-id" 2>/dev/null || true)"
if [ -z "$MID" ] || [ "$MID" = "uninitialized" ]; then
  tr -d '-' < /proc/sys/kernel/random/uuid > "$RDIR/etc/machine-id"
  chmod 0444 "$RDIR/etc/machine-id"
fi
ln -sf /dev/null "$RDIR/etc/systemd/system/systemd-firstboot.service"

# ---------------------------------------------------------------------------
# Cleanup / manifest / squashfs
# ---------------------------------------------------------------------------
rm -rf "$CACHE" "$RDIR/var/cache/pacman/pkg"/* 2>/dev/null || true
: > "$RDIR/var/log/pacman.log" 2>/dev/null || true

{
  echo "Konkr Arch Linux ARM rootfs"
  echo "kernel: $KREL"
  echo "user: $USER_NAME"
  echo "hostname: $HOSTNAME"
  echo "created: $(date -u +%Y-%m-%dT%H:%M:%SZ)"
  echo
  pacman --root "$RDIR" --dbpath "$RDIR/var/lib/pacman" -Q
} > "$OUT_DIR/manifest.txt"

log "creating squashfs -> $OUT_DIR/ARMDECKSYS"
mksquashfs "$RDIR" "$OUT_DIR/ARMDECKSYS" \
  -comp zstd -b 131072 -noappend -no-progress

ok "rootfs complete"
ls -lh "$OUT_DIR/ARMDECKSYS" "$OUT_DIR/manifest.txt"

if [[ "${KEEP_ROOTFS_DIR:-0}" != "1" ]]; then
  rm -rf "$RDIR"
fi
