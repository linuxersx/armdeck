#!/usr/bin/env bash
# Verify that a built ArmDeck rootfs contains the components we expect.
#
# Usage (normally called by distributions/armdeck/build-rootfs.sh):
#   RDIR=/tmp/armdeck-rootfs KREL=7.3.0 TARGET_USER=armdeck \
#     scripts/verify-rootfs.sh
#
# Required components fail the build. Optional components are reported as
# warnings so their absence is visible instead of silently ignored.
set -euo pipefail

RDIR="${RDIR:?RDIR not set}"
KREL="${KREL:?KREL not set}"
TARGET_USER="${TARGET_USER:-armdeck}"

missing=()
optional_missing=()
unexpected=()

require_file() {
    [ -e "$RDIR/$1" ] || [ -L "$RDIR/$1" ] || missing+=("$1")
}

require_any() {
    local p
    for p in "$@"; do
        { [ -e "$RDIR/$p" ] || [ -L "$RDIR/$p" ]; } && return 0
    done
    missing+=("$1 (or alternatives)")
}

optional_file() {
    [ -e "$RDIR/$1" ] || [ -L "$RDIR/$1" ] || optional_missing+=("$1")
}

require_absent() {
    if [ -e "$RDIR/$1" ] || [ -L "$RDIR/$1" ]; then
        unexpected+=("$1")
    fi
}

# 检查预编译 ELF 的 NEEDED 动态库都能在 rootfs 中找到，避免滚动仓库升级
# 导致 soname 变化而二进制仍能通过“文件存在”检查。
# Verify NEEDED shared libraries of prebuilt ELFs resolve inside rootfs.
require_shared_libs() {
    local bin="$1" lib dir found
    [ -e "$RDIR/$bin" ] || { missing+=("$bin"); return; }
    while IFS= read -r lib; do
        [ -n "$lib" ] || continue
        found=0
        for dir in usr/lib lib usr/lib64 lib64; do
            if [ -e "$RDIR/$dir/$lib" ] || [ -L "$RDIR/$dir/$lib" ]; then
                found=1
                break
            fi
        done
        [ "$found" = 1 ] || missing+=("$bin: missing shared library $lib")
    done < <(readelf -d "$RDIR/$bin" 2>/dev/null | \
        sed -n 's/.*Shared library: \[\(.*\)\]/\1/p')
}

# --- core desktop / session -------------------------------------------------
require_file usr/bin/taiji
require_file usr/libexec/taiji/taiji-compositor-session
# 新版资源在 /usr/share/taiji/assets（旧 taiji-mum 3D 模型已随新 UI 移除）。
require_file usr/share/taiji/assets/fonts/TaijiCJK.ttf
require_file usr/share/taiji/assets/images/splash.jpg
require_file usr/share/xdg-desktop-portal/portals/taiji.portals
# SDDM 从 /usr/share/wayland-sessions 读取会话；缺了它登录界面就看不到太极。
require_file usr/share/wayland-sessions/taiji-compositor.desktop
# MinUI：只读 seed + 首次开机由 minui-seed.service 建到 /home/armdeck/minui。
require_file usr/share/minui/version
require_file usr/share/minui/bin/minui.elf
require_file usr/share/minui/res/ResourceHanRoundedCN-Regular.ttf
require_file usr/local/bin/minui-session
require_file usr/share/wayland-sessions/minui.desktop
require_file usr/libexec/minui-seed
require_file etc/systemd/system/minui-seed.service
require_file usr/bin/armdeck-osk
require_any usr/bin/armdeck-oskd usr/libexec/armdeck-oskd
# System browser (Chromium on Arch Linux ARM)
require_file usr/bin/chromium
# 只保留自定义 gamescope Steam 和太极两个会话入口。
require_file usr/share/wayland-sessions/armdeck-steam.desktop
require_absent usr/share/wayland-sessions/sway.desktop
require_absent usr/share/wayland-sessions/weston.desktop
require_absent usr/share/wayland-sessions/gamescope-session-steam.desktop
# 默认会话是 Steam 大屏（gamescope）；sway/weston 已从依赖移除。
require_file usr/bin/gamescope
require_file usr/bin/gamescope-session-plus
require_shared_libs usr/bin/gamescope
# taiji-bin 自带的 taiji.conf 会被 install.sh 改写成统一配置。
require_file etc/sddm.conf.d/taiji.conf
grep -q '^DefaultSession=armdeck-steam\.desktop$' \
  "$RDIR/etc/sddm.conf.d/taiji.conf" 2>/dev/null || \
  missing+=("sddm default session (expected armdeck-steam.desktop)")
grep -q '^DisplayServer=wayland$' "$RDIR/etc/sddm.conf.d/taiji.conf" 2>/dev/null || \
  missing+=("sddm DisplayServer (expected wayland)")
# pre-SDDM 会话选择器及其启用状态。
require_file usr/bin/armdeck-picker
require_file usr/bin/armdeck-install-gui
require_file usr/share/applications/armdeck-install-gui.desktop
require_file etc/sudoers.d/20-armdeck-install-gui
require_file usr/lib/systemd/system/armdeck-picker.service
require_file etc/systemd/system/multi-user.target.wants/armdeck-picker.service
require_file etc/armdeck-picker.conf
require_file etc/armdeck-picker/default-session

# --- device / system helpers ------------------------------------------------
require_file usr/local/bin/armdeck-install
require_file usr/local/bin/armdeck-reboot-lk
require_file usr/libexec/armdeck-growroot
require_file etc/systemd/system/armdeck-data-init.service
require_file etc/systemd/system/armdeck-audio-setup.service
require_file usr/local/bin/armdeck-audio-setup
require_file etc/wireplumber/wireplumber.conf.d/51-armdeck-audio.conf

# --- gamepad (InputPlumber) -------------------------------------------------
require_file usr/bin/inputplumber
require_file usr/local/bin/armdeck-gamepad-profile
require_file usr/libexec/armdeck-powerd
require_file usr/bin/armdeck-powerd
require_file etc/systemd/system/systemd-suspend.service.d/90-armdeck-suspend.conf
require_file etc/armdeck/powerd.conf
require_file usr/share/dbus-1/system.d/org.armdeck.Power1.conf
require_file usr/share/dbus-1/system-services/org.armdeck.Power1.service
require_file usr/libexec/armdeck-ssc
require_file usr/bin/hexagonrpcd
require_file etc/sudoers.d/20-armdeck-gamepad-profile
require_file usr/share/inputplumber/devices/50-konkr_kpa.yaml
require_file usr/share/inputplumber/capability_maps/airmini.yaml
require_file usr/share/inputplumber/devices/50-ayn_odin2.yaml
require_file usr/share/inputplumber/devices/50-ayn_odin3.yaml
require_file etc/modules-load.d/inputplumber-devices.conf
require_file etc/udev/rules.d/72-armdeck-switch-pro.rules
require_file etc/systemd/network/10-armdeck-wlan0.link
require_file usr/bin/mangoapp
require_file usr/lib/mangohud/libMangoHud.so
require_file usr/share/vulkan/implicit_layer.d/MangoHud.aarch64.json

# --- Decky Loader（Steam Deck 插件商店） ------------------------------------
require_file usr/share/decky-loader/webpack/PluginLoader
require_file usr/share/decky-loader/webpack/.loader.version
require_file usr/share/decky-loader/vite/PluginLoader
require_file usr/share/decky-loader/vite/.loader.version
require_file usr/libexec/armdeck-decky-loader
require_file usr/lib/systemd/system/plugin_loader.service
require_file usr/lib/systemd/system/armdeck-decky-ui.service
require_file usr/lib/systemd/system/armdeck-decky-ui.path
# Decky 仅 Steam 会话按需启动，不允许在 multi-user.target 全局启用。
if [ -e "$RDIR/etc/systemd/system/multi-user.target.wants/plugin_loader.service" ] || \
   [ -e "$RDIR/etc/systemd/system/multi-user.target.wants/armdeck-decky-ui.path" ]; then
    missing+=("unexpected Decky multi-user.target enable (should be Steam-session gated)")
fi
[ -f "$RDIR/home/$TARGET_USER/homebrew/services/PluginLoader" ] || \
    missing+=("home/$TARGET_USER/homebrew/services/PluginLoader")
require_file home/$TARGET_USER/homebrew/plugins/DeckyClash/main.py
require_file home/$TARGET_USER/homebrew/plugins/DeckyClash/bin/mihomo
require_file home/$TARGET_USER/homebrew/data/DeckyClash/GeoIP.dat
require_file home/$TARGET_USER/homebrew/data/DeckyClash/dashboard/metacubexd/index.html
require_file usr/share/armdeck/home-seed/$TARGET_USER/homebrew/plugins/DeckyClash/main.py

# 内置 Decky 插件（商店包 + ARM64 后端/归档）
require_aarch64() {
    if [ ! -f "$RDIR/$1" ]; then
        missing+=("$1")
        return
    fi
    local mach
    mach="$(od -An -tx1 -j18 -N2 "$RDIR/$1" 2>/dev/null | tr -d ' \n')"
    [ "$mach" = "b700" ] || missing+=("$1 (not aarch64 ELF)")
}
for plugin in SDH-CssLoader decky-lsfg-vk Fantastic decky-steamgriddb decky-wine-cellar protondb-decky; do
    require_file home/$TARGET_USER/homebrew/plugins/$plugin/main.py
    require_file home/$TARGET_USER/homebrew/plugins/$plugin/plugin.json
    require_file home/$TARGET_USER/homebrew/plugins/$plugin/package.json
    require_file usr/share/armdeck/home-seed/$TARGET_USER/homebrew/plugins/$plugin/main.py
done
require_aarch64 home/$TARGET_USER/homebrew/plugins/Fantastic/bin/backend
require_aarch64 home/$TARGET_USER/homebrew/plugins/decky-wine-cellar/bin/backend
require_aarch64 usr/share/armdeck/home-seed/$TARGET_USER/homebrew/plugins/Fantastic/bin/backend
require_aarch64 usr/share/armdeck/home-seed/$TARGET_USER/homebrew/plugins/decky-wine-cellar/bin/backend
require_file home/$TARGET_USER/homebrew/plugins/decky-lsfg-vk/bin/lsfg-vk-2.0.0.tar.xz
require_file home/$TARGET_USER/homebrew/plugins/decky-lsfg-vk/bin/lsfg-vk-2.0.0-aarch64.tar.xz
require_file home/$TARGET_USER/homebrew/plugins/decky-lsfg-vk/dist/index.js
require_file usr/share/armdeck/home-seed/$TARGET_USER/homebrew/plugins/decky-lsfg-vk/bin/lsfg-vk-2.0.0-aarch64.tar.xz

# --- SteamOS shims / Steam OOBE ---------------------------------------------
require_file usr/lib/armdeck-osp/armdeck-oobe-mark
require_file usr/lib/systemd/system/armdeck-oobe-mark.service
require_file etc/systemd/system/multi-user.target.wants/armdeck-oobe-mark.service
require_file usr/bin/steamos-polkit-helpers/steamos-update
require_file usr/bin/steamos-polkit-helpers/jupiter-biosupdate
require_file usr/bin/steamos-polkit-helpers/jupiter-dock-updater
require_file usr/bin/steamos-polkit-helpers/steamos-devkit-mode
require_file usr/bin/steamos-session-select
require_file usr/local/bin/armdeck-session-select

# --- graphics / audio defaults ---------------------------------------------
require_file usr/lib/libvulkan_panfrost.so
require_file usr/share/vulkan/icd.d/panfrost_icd.aarch64.json
require_file etc/wireplumber/wireplumber.conf.d/50-armdeck-default-volume.conf

# --- boot / storage ---------------------------------------------------------
require_file etc/fstab
if [ -f "$RDIR/etc/fstab" ]; then
    grep -q 'LABEL=ARMDECK_DATA' "$RDIR/etc/fstab" || \
        missing+=("etc/fstab: LABEL=ARMDECK_DATA entry")
fi

# --- first-boot home seed ---------------------------------------------------
[ -d "$RDIR/usr/share/armdeck/home-seed/$TARGET_USER" ] || \
    missing+=("usr/share/armdeck/home-seed/$TARGET_USER")

# --- enabled services -------------------------------------------------------
for unit in \
    multi-user.target.wants/armdeck-audio-setup.service \
    multi-user.target.wants/inputplumber.service \
    multi-user.target.wants/armdeck-powerd.service \
    multi-user.target.wants/armdeck-ssc.service \
    multi-user.target.wants/armdeck-growroot.service \
    sysinit.target.wants/armdeck-data-init.service
do
    require_file "etc/systemd/system/$unit"
done

# --- kernel modules / BT deep-idle fix --------------------------------------
MODDIR="$RDIR/usr/lib/modules/$KREL"
if [ -d "$MODDIR" ]; then
    btif="$(find "$MODDIR" -name btif_drv.ko -print -quit 2>/dev/null || true)"
    if [ -z "$btif" ]; then
        missing+=("usr/lib/modules/$KREL/.../btif_drv.ko")
    elif strings "$btif" | grep -qi 'enter deep idle'; then
        missing+=("btif_drv.ko still contains 'enter deep idle'")
    fi
else
    missing+=("usr/lib/modules/$KREL")
fi

# --- device firmware --------------------------------------------------------
if [ ! -d "$RDIR/lib/firmware" ] || [ -z "$(ls -A "$RDIR/lib/firmware" 2>/dev/null)" ]; then
    missing+=("lib/firmware (empty or missing)")
fi

# --- 内置存储安装向导（GUI + armdeck-system 提供的命令行安装器）-----------
require_file usr/bin/armdeck-install-gui
require_file etc/sudoers.d/20-armdeck-install-gui
require_file usr/local/bin/armdeck-install

# --- FEX / Box64 x86 backends ----------------------------------------------
require_file usr/bin/FEX
require_file usr/share/fex-emu/ThunksDB.json
require_file usr/share/fex-emu/ArchLinux.sqsh
require_file usr/libexec/fex-unsquashfs
require_shared_libs usr/libexec/fex-unsquashfs
require_file usr/libexec/armdeck-fex-unpack
require_file etc/systemd/system/armdeck-fex-unpack.service
require_file etc/systemd/system/multi-user.target.wants/armdeck-fex-unpack.service
require_file usr/local/bin/box64
require_file etc/box64.box64rc
require_file home/$TARGET_USER/.config/fex-emu/Config.json
require_file etc/environment.d/90-armdeck-fex.conf
require_file usr/share/armdeck/fex/ThunksDB.json
require_file usr/local/bin/armdeck-steam-session
if [ ! -L "$RDIR/usr/share/guestos/fex-mesa" ]; then
    missing+=("usr/share/guestos/fex-mesa (symlink)")
fi
if [ -f "$RDIR/etc/environment.d/90-armdeck-fex.conf" ]; then
    grep -q 'ThunksDB_GL:1' "$RDIR/etc/environment.d/90-armdeck-fex.conf" || \
        missing+=("90-armdeck-fex.conf: ThunksDB_GL missing")
    grep -q 'ThunksDB_Vulkan:1' "$RDIR/etc/environment.d/90-armdeck-fex.conf" || \
        missing+=("90-armdeck-fex.conf: ThunksDB_Vulkan missing")
fi
if [ -f "$RDIR/usr/share/armdeck/fex/ThunksDB.json" ]; then
    grep -q '"/usr/lib/libGL.so.1"' "$RDIR/usr/share/armdeck/fex/ThunksDB.json" || \
        missing+=("armdeck ThunksDB: /usr/lib GL overlay missing")
    grep -q '"/usr/lib/libvulkan.so.1"' "$RDIR/usr/share/armdeck/fex/ThunksDB.json" || \
        missing+=("armdeck ThunksDB: /usr/lib Vulkan overlay missing")
fi
if [ -f "$RDIR/usr/local/bin/armdeck-steam-session" ]; then
    grep -q 'FEX_APP_CONFIG' "$RDIR/usr/local/bin/armdeck-steam-session" || \
        missing+=("armdeck-steam-session: FEX_APP_CONFIG injection missing")
fi
if [ -f "$RDIR/etc/sddm.conf.d/99-armdeck-relogin.conf" ]; then
    grep -q '^Relogin=true$' "$RDIR/etc/sddm.conf.d/99-armdeck-relogin.conf" || \
        missing+=("99-armdeck-relogin.conf: Relogin=true missing")
else
    missing+=("etc/sddm.conf.d/99-armdeck-relogin.conf")
fi

# --- emulators we always ship ----------------------------------------------
require_file usr/local/bin/cemu
require_file usr/local/bin/xemu
require_file usr/local/bin/armsx2
# Citron 仓库只保留占位脚本（上游已 DMCA 下架，仓库不再分发制品）；
# 本机 out/local/citron 提供 payload 时才会安装，否则跳过，不让整次构建失败。
if [[ ! -e "$RDIR/usr/local/bin/citron" ]]; then
  echo "WARN: citron not installed (bundled nightly missing or extraction failed); skipping"
else
  require_file usr/local/bin/citron
fi

# --- optional components ----------------------------------------------------
optional_file usr/local/bin/rpcs3-gui
optional_file usr/bin/wiliwili
optional_file usr/share/applications/taiji.desktop

if [ ${#optional_missing[@]} -gt 0 ]; then
    printf '[!] optional components missing:\n'
    printf '    - %s\n' "${optional_missing[@]}"
fi

if [ ${#missing[@]} -gt 0 ]; then
    printf '[x] rootfs verification failed, missing:\n' >&2
    printf '    - %s\n' "${missing[@]}" >&2
    exit 1
fi

if [ ${#unexpected[@]} -gt 0 ]; then
    printf '[x] rootfs verification failed, unexpected session files:\n' >&2
    printf '    - %s\n' "${unexpected[@]}" >&2
    exit 1
fi

printf '[+] rootfs verification passed (%s)\n' "$RDIR"
