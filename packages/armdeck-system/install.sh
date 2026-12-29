#!/usr/bin/env bash
# Copyright (c) 2026 ArmDeck
set -euo pipefail
: "${RDIR:?RDIR not set}"
: "${ROOT_DIR:?ROOT_DIR not set}"
. "$ROOT_DIR/scripts/common.sh" 2>/dev/null || {
  log(){ echo "$*"; }; ok(){ :; }; warn(){ echo "WARN: $*" >&2; }; die(){ echo "$*" >&2; exit 1; }
}

# Target kernel release for out-of-tree pieces (bt_drv_6785.ko).  Never
# hardcode it: the kernel version changes with every stable upgrade.
KREL="$(cat "$ROOT_DIR/packages/linux/linux-mtk-qcom/include/config/kernel.release" 2>/dev/null || true)"
[[ -n "$KREL" ]] || KREL="$(uname -r)"

# Services
# ---------------------------------------------------------------------------
if [[ -d "$RDIR/usr/lib/systemd/system" ]]; then
  systemctl --root "$RDIR" enable sddm.service 2>/dev/null || warn "could not enable sddm"
  # NetworkManager owns WiFi on this image: Taiji's WiFi panel drives it via
  # nmcli. wpa_supplicant.service must stay enabled and unmasked because
  # NetworkManager activates it over D-Bus; masking it breaks WiFi bring-up.
  # No SSID/password is ever written into the image; profiles created at
  # runtime live in /etc/NetworkManager/system-connections on the device.
  systemctl --root "$RDIR" enable NetworkManager.service 2>/dev/null || true
  systemctl --root "$RDIR" enable wpa_supplicant.service 2>/dev/null || true
  # rfkill 只由 armdeck-powerd 管理：systemd-rfkill 会在唤醒后重放睡前保存的
  # rfkill is managed only by armdeck-powerd: systemd-rfkill replays saved pre-sleep
  # rfkill 状态，把 armdeck-powerd 刚恢复的 WiFi/BT 再次 soft-block。
  # rfkill state after wake, soft-blocking WiFi/BT that armdeck-powerd just restored.
  # 同时 mask service 与 socket（socket 激活路径），并清掉旧状态文件。
  # Also mask both the service and socket (socket activation path), and remove old state files.
  systemctl --root "$RDIR" mask systemd-rfkill.service systemd-rfkill.socket 2>/dev/null || true
  rm -f "$RDIR"/var/lib/systemd/rfkill/* 2>/dev/null || true
  # ath12k 自管 regdomain：扫描随机 MAC 会让接口反复 down/up，把 5GHz 打回
  # ath12k manages regdomain itself: random MAC during scanning causes the interface to flap and pushes 5GHz back to
  # WORLD/passive，Steam 里看不到 5G。详见该文件里的说明。
  # WORLD/passive, so 5G is not visible in Steam. See the notes in that file for details.
  install -Dm644 "$ROOT_DIR/packages/armdeck-system/99-armdeck-wifi.conf" \
    "$RDIR/etc/NetworkManager/conf.d/99-armdeck-wifi.conf"
  # root 只读时，/usr/lib/tmpfiles.d 里对 / 和 /usr/lib/utempter/utempter
  # 的 z 规则必然报 EROFS；用 /etc/tmpfiles.d 同名空配置屏蔽。
  # On a read-only root, the z rules for / and /usr/lib/utempter/utempter in
  # /usr/lib/tmpfiles.d always fail with EROFS; mask them via /etc/tmpfiles.d.
  install -d -m 0755 "$RDIR/etc/tmpfiles.d"
  ln -sfn /dev/null "$RDIR/etc/tmpfiles.d/root.conf"
  ln -sfn /dev/null "$RDIR/etc/tmpfiles.d/libutempter.conf"
  # BlueZ 的 HOG/HIDP/RFCOMM/BNEP 依赖：旧镜像只加载 crypto_user，
  # BlueZ HOG/HIDP/RFCOMM/BNEP dependencies: older images only load crypto_user,
  # 配对 BLE HID/经典蓝牙设备会因缺 /dev/uhid 或协议模块失败。
  # pairing BLE HID/classic Bluetooth devices fails due to missing /dev/uhid or protocol modules.
  install -Dm644 "$ROOT_DIR/packages/armdeck-system/armdeck-bluetooth.conf" \
    "$RDIR/etc/modules-load.d/armdeck-bluetooth.conf"
  # 调试通道已换成 adb（armdeck-adbd）；sshd 保留安装但不默认启用
  # Debug channel has switched to adb (armdeck-adbd); sshd is still installed but not enabled by default
  systemctl --root "$RDIR" disable sshd.service 2>/dev/null || true
  systemctl --root "$RDIR" enable serial-getty@ttyGS0.service 2>/dev/null || true
  # PPD 接口改由 armdeck-powermgr 在系统总线提供。
  # The PPD interface is now provided on the system bus by armdeck-powermgr.
  systemctl --root "$RDIR" disable power-profiles-daemon.service 2>/dev/null || true
  systemctl --root "$RDIR" mask power-profiles-daemon.service 2>/dev/null || true
  install -Dm644 "$ROOT_DIR/packages/armdeck-system/armdeck-ppd.conf" \
    "$RDIR/usr/share/dbus-1/system.d/org.freedesktop.UPower.PowerProfiles.conf"

  # First boot: the image is flashed with a fixed-size root partition. Grow the
  # last partition and the ext4 filesystem once so the SD card is fully used.
  install -Dm755 "$ROOT_DIR/packages/armdeck-system/armdeck-growroot" \
    "$RDIR/usr/libexec/armdeck-growroot"
  install -Dm644 "$ROOT_DIR/packages/armdeck-system/armdeck-growroot.service" \
    "$RDIR/etc/systemd/system/armdeck-growroot.service"
  install -Dm755 "$ROOT_DIR/packages/armdeck-system/armdeck-data-init" \
    "$RDIR/usr/libexec/armdeck-data-init"
  install -Dm644 "$ROOT_DIR/packages/armdeck-system/armdeck-data-init.service" \
    "$RDIR/etc/systemd/system/armdeck-data-init.service"
  # 在线更新后端与启动成功 commit 服务 / online update backend and boot commit
  if [[ -x "$ROOT_DIR/packages/armdeck-system/armdeck-update" ]]; then
    install -Dm755 "$ROOT_DIR/packages/armdeck-system/armdeck-update" \
      "$RDIR/usr/bin/armdeck-update"
    install -Dm644 "$ROOT_DIR/packages/armdeck-system/armdeck-update-commit.service" \
      "$RDIR/etc/systemd/system/armdeck-update-commit.service"
    systemctl --root "$RDIR" enable armdeck-update-commit.service 2>/dev/null || \
      warn "could not enable armdeck-update-commit"
  else
    warn "missing packages/armdeck-system/armdeck-update; update backend not installed"
  fi
  install -Dm755 "$ROOT_DIR/packages/armdeck-system/armdeck-readonly" \
    "$RDIR/usr/local/bin/armdeck-readonly"
  install -Dm755 "$ROOT_DIR/packages/armdeck-system/armdeck-x86-backend" \
    "$RDIR/usr/local/bin/armdeck-x86-backend"
  install -d "$RDIR/usr/bin"
  ln -sf /usr/local/bin/armdeck-readonly "$RDIR/usr/bin/armdeck-readonly"
  ln -sf /usr/local/bin/armdeck-x86-backend "$RDIR/usr/bin/armdeck-x86-backend"
  # 启动 trace：Steam 解包后、picker/SDDM 之前记录 DRM/fb/deferred probe 状态，
  # Boot trace: after Steam unpacking and before picker/SDDM, record DRM/fb/deferred probe state,
  # 写到持久分区，卡住时拔线也能事后读。
  # written to the persistent partition so it can be read afterwards even if unplugged during a hang.
  install -Dm755 "$ROOT_DIR/packages/armdeck-system/armdeck-boot-trace" \
    "$RDIR/usr/libexec/armdeck-boot-trace"
  install -Dm644 "$ROOT_DIR/packages/armdeck-system/armdeck-boot-trace.service" \
    "$RDIR/etc/systemd/system/armdeck-boot-trace.service"
  systemctl --root "$RDIR" enable armdeck-boot-trace.service 2>/dev/null || \
    warn "could not enable armdeck-boot-trace.service"
  # 旧的 75s 启动看门狗已移除：picker 卡 tty 的问题由 StandardInput=null
  # The old 75s boot watchdog has been removed: the picker tty hang issue is fixed by StandardInput=null
  # 修复，不再需要强拉 display-manager。顺手清理旧 rootfs 里的残留。
  # and no longer needs force-starting display-manager. Also clean up leftovers in old rootfs.
  rm -f "$RDIR/usr/libexec/armdeck-boot-watchdog" \
        "$RDIR/etc/systemd/system/armdeck-boot-watchdog.service" \
        "$RDIR/etc/systemd/system/multi-user.target.wants/armdeck-boot-watchdog.service"
  systemctl --root "$RDIR" disable armdeck-boot-watchdog.service 2>/dev/null || true
  # 平台感知的早期 GPU 服务：脚本按 DTB 分支，MTK 在 picker 之前拉起
  # Platform-aware early GPU service: the script branches on DTB; MTK brings up
  # mediatek_drm/panfrost；QCOM 直接跳过（由 sddm ExecStartPre 写 freedreno ICD）。
  # mediatek_drm/panfrost before picker; QCOM skips it (sddm ExecStartPre writes the freedreno ICD).
  # 旧的独立脚本和 QCOM 音频 unit 已合并，顺手清理旧 rootfs 残留。
  # The old standalone script and QCOM audio unit have been merged; also clean up old rootfs leftovers.
  rm -f "$RDIR/usr/libexec/armdeck-gpu-early" \
        "$RDIR/etc/systemd/system/armdeck-qcom-audio.service" \
        "$RDIR/etc/systemd/system/multi-user.target.wants/armdeck-qcom-audio.service"
  install -Dm644 "$ROOT_DIR/packages/armdeck-system/armdeck-gpu.service" \
    "$RDIR/etc/systemd/system/armdeck-gpu.service"
  systemctl --root "$RDIR" enable armdeck-gpu.service 2>/dev/null || \
    warn "could not enable armdeck-gpu.service"

  # 首启 Steam 解包阶段需要把 "Steam client" 画到开机画面上，
  # First-boot Steam unpacking needs to draw "Steam client" on the boot splash,
  # 因此 rootfs 里恢复 splashdraw（与 initramfs 同一份源码）。
  # so restore splashdraw in rootfs (same source as initramfs).
  # 只由 armdeck-steam-unpack 调用；data-init 仍只写 journal。
  # Only called by armdeck-steam-unpack; data-init still only writes to the journal.
  SPLASH_SRC="$ROOT_DIR/tools/splashdraw.c"
  CC_BIN="$(command -v gcc || command -v cc || true)"
  if [[ -n "$CC_BIN" && -f "$SPLASH_SRC" ]]; then
    install -d "$RDIR/usr/bin"
    if "$CC_BIN" -O2 -static -o "$RDIR/usr/bin/splashdraw" "$SPLASH_SRC"; then
      chmod 0755 "$RDIR/usr/bin/splashdraw"
    else
      rm -f "$RDIR/usr/bin/splashdraw"
      warn "could not build splashdraw (gcc -static failed)"
    fi
  else
    warn "gcc/cc or tools/splashdraw.c missing; splash progress disabled"
  fi
  SPLASH_ASSETS="$ROOT_DIR/packages/initramfs/assets"
  install -d "$RDIR/usr/share/armdeck/splash"
  for f in "$SPLASH_ASSETS/font8x16.raw" "$SPLASH_ASSETS/splash.raw"; do
    [[ -f "$f" ]] || continue
    install -m644 "$f" "$RDIR/usr/share/armdeck/splash/" || \
      warn "could not install $(basename "$f")"
  done
  for f in "$SPLASH_ASSETS"/splash-*.raw; do
    [[ -e "$f" ]] || continue
    install -m644 "$f" "$RDIR/usr/share/armdeck/splash/" || \
      warn "could not install $(basename "$f")"
  done

  # 内部 eMMC 在 udev 批量 blkid 探测时会卡死，导致 udevadm settle 永不返回。
  # Internal eMMC hangs during udev bulk blkid probing, causing udevadm settle to never return.
  # Linux 侧不读写 eMMC，直接跳过持久化存储探测。
  # Linux does not read/write the eMMC; skip persistent storage probing directly.
  install -Dm644 "$ROOT_DIR/packages/armdeck-system/60-armdeck-emmc-no-runtime-pm.rules" \
    "$RDIR/etc/udev/rules.d/60-armdeck-emmc-no-runtime-pm.rules"
  # Odin3/WCN7860：PCIe 根端口 wake GPIO 在 s2idle 中会自唤醒（WiFi/modem
  # Odin3/WCN7860: the PCIe root port wake GPIO self-wakes in s2idle (WiFi/modem
  # 端点），导致本该睡到电源键/RTC 的系统约 8 秒就醒；关闭根端口 wakeup。
  # endpoints), waking the system ~8 seconds after sleep instead of waiting for power key/RTC; disable root port wakeup.
  install -Dm644 "$ROOT_DIR/packages/armdeck-system/61-armdeck-pcie-no-wake.rules" \
    "$RDIR/etc/udev/rules.d/61-armdeck-pcie-no-wake.rules"
  # 同一 rootfs 支持 MTK/QCOM：QCOM ath12k 的 wlp1s0 固定回 wlan0。
  # Same rootfs supports MTK/QCOM: QCOM ath12k's wlp1s0 is fixed back to wlan0.
  install -Dm644 "$ROOT_DIR/packages/armdeck-system/70-armdeck-net.rules" \
    "$RDIR/etc/udev/rules.d/70-armdeck-net.rules"
  # 70 udev 规则在 add 事件拿到的 KERNEL 仍是内核名 wlan0，拦不住
  # The 70 udev rule gets the kernel name wlan0 as KERNEL on add events, so it cannot prevent
  # 80-net-setup-link 的可预测命名；用 systemd .link 明确固定为 wlan0。
  # predictable naming by 80-net-setup-link; explicitly pin it to wlan0 with a systemd .link file.
  install -Dm644 "$ROOT_DIR/packages/armdeck-system/10-armdeck-wlan0.link" \
    "$RDIR/etc/systemd/network/10-armdeck-wlan0.link"
  # 物理手柄分类/隐藏由 InputPlumber 运行时处理，清理旧静态规则。
  # Physical gamepad classification/hiding is handled at runtime by InputPlumber; remove old static rules.
  rm -f "$RDIR/etc/udev/rules.d/71-armdeck-gamepad.rules"
  # 太极/MinUI/picker 会话入口按机型自动选 profile（armdeck-gamepad-profile auto）：
  # Taiji/MinUI/picker session entry auto-selects profile by model (armdeck-gamepad-profile auto):
  # 任天堂布局→switch-pro（057e:2009，hidraw + hid-nintendo evdev/js），
  # Nintendo layout → switch-pro (057e:2009, hidraw + hid-nintendo evdev/js),
  # Xbox 布局→xbox360（045e:0b12，evdev/js）。
  # Xbox layout → xbox360 (045e:0b12, evdev/js).
  install -Dm755 "$ROOT_DIR/packages/armdeck-system/armdeck-taiji-session" \
    "$RDIR/usr/local/bin/armdeck-taiji-session"
  install -Dm644 "$ROOT_DIR/packages/armdeck-system/taiji-compositor.desktop" \
    "$RDIR/usr/share/wayland-sessions/taiji-compositor.desktop"
  # 默认控制器是 InputPlumber 内置 switch-pro target；xbox360/ps5
  # The default controller is InputPlumber's built-in switch-pro target; xbox360/ps5
  # 也由 InputPlumber target 提供。gamepad-xboxd/独立 switchp 已归档。
  # are also provided by InputPlumber targets. gamepad-xboxd/standalone switchp are archived.
  install -Dm644 "$ROOT_DIR/packages/armdeck-system/10-power-profiles-privateusers.conf" \
    "$RDIR/etc/systemd/system/power-profiles-daemon.service.d/10-privateusers.conf"
  # 旧 initramfs 的 chroot 会让 userns 全系统不可用；保底让 upower 不空转。
  # The old initramfs chroot makes userns unavailable system-wide; fallback to keep upower from spinning.
  install -Dm644 "$ROOT_DIR/packages/armdeck-system/10-upower-privateusers.conf" \
    "$RDIR/etc/systemd/system/upower.service.d/10-privateusers.conf"
  # 统一镜像同时支持 MTK/QCOM：按 DTB 选择 GPU/Vulkan 驱动。
  # Unified image supports both MTK/QCOM: select GPU/Vulkan driver by DTB.
  install -Dm755 "$ROOT_DIR/packages/armdeck-system/armdeck-gpu-setup" \
    "$RDIR/usr/local/bin/armdeck-gpu-setup"
  # MediaTek DRM/GPU is a platform device; armdeck-gpu.service calls
  # armdeck-gpu-setup --early before picker/sddm on MTK, while QCOM exits
  # that branch immediately.  Do not put panfrost in modules-load.d for the
  # unified rootfs: QCOM must never load MediaTek GPU drivers.
  rm -f "$RDIR/etc/modules-load.d/armdeck-gpu.conf"
  # 统一音频路由：脚本按 DTB/声卡名识别机型（KPA/Odin2P/Odin3/Air Mini），
  # Unified audio routing: the script identifies the model by DTB/sound card name (KPA/Odin2P/Odin3/Air Mini),
  # 只应用本机存在的 ALSA 路由控件。旧的分机型 service 在这里清理掉。
  # and applies only ALSA routing controls present on this device. Old per-model services are removed here.
  install -Dm755 "$ROOT_DIR/packages/armdeck-system/armdeck-audio-setup.sh" \
    "$RDIR/usr/local/bin/armdeck-audio-setup"
  install -Dm644 "$ROOT_DIR/packages/armdeck-system/armdeck-audio-setup.service" \
    "$RDIR/etc/systemd/system/armdeck-audio-setup.service"
  systemctl --root "$RDIR" enable armdeck-audio-setup.service 2>/dev/null || \
    warn "could not enable armdeck-audio-setup"
  rm -f "$RDIR/etc/systemd/system/armdeck-audio-routes.service" \
        "$RDIR/etc/systemd/system/armdeck-audio-routes-odin3.service" \
        "$RDIR/etc/systemd/system/multi-user.target.wants/armdeck-audio-routes.service" \
        "$RDIR/etc/systemd/system/multi-user.target.wants/armdeck-audio-routes-odin3.service"
  # zram zstd swap：小内存机型（Air Mini/KPA）降低内存压力。
  # zram zstd swap: reduces memory pressure on low-RAM models (Air Mini/KPA).
  install -Dm644 "$ROOT_DIR/packages/armdeck-system/zram-generator.conf" \
    "$RDIR/etc/systemd/zram-generator.conf"
  # 所有机型默认 sink 音量 80%（立方曲线值 0.8^3 = 0.512）。
  # Default sink volume is 80% on all models (cubic curve value 0.8^3 = 0.512).
  install -Dm644 "$ROOT_DIR/packages/armdeck-system/50-armdeck-default-volume.conf" \
    "$RDIR/etc/wireplumber/wireplumber.conf.d/50-armdeck-default-volume.conf"
  # 无 UCM 的 Qualcomm 声卡统一强制 pro-audio profile（Odin3/Odin2P）。
  # Qualcomm sound cards without UCM are forced to the pro-audio profile (Odin3/Odin2P).
  install -Dm644 "$ROOT_DIR/packages/armdeck-system/51-armdeck-audio.conf" \
    "$RDIR/etc/wireplumber/wireplumber.conf.d/51-armdeck-audio.conf"
  rm -f "$RDIR/etc/wireplumber/wireplumber.conf.d/51-armdeck-odin3-audio.conf"
  # QCOM SM8250+ 新机型盲适配：UCM2、WirePlumber、PipeWire 缓冲、udev/hwdb。
  # QCOM SM8250+ blind adaptation: UCM2, WirePlumber, PipeWire buffers, udev/hwdb.
  if [[ -d "$ROOT_DIR/packages/armdeck-system/qcom/ucm2" ]]; then
    install -d -m 0755 "$RDIR/usr/share/alsa/ucm2"
    cp -a "$ROOT_DIR/packages/armdeck-system/qcom/ucm2/." "$RDIR/usr/share/alsa/ucm2/"
  fi
  if [[ -d "$ROOT_DIR/packages/armdeck-system/qcom/wireplumber" ]]; then
    install -d -m 0755 "$RDIR/etc/wireplumber/wireplumber.conf.d"
    for f in "$ROOT_DIR/packages/armdeck-system/qcom/wireplumber"/*.conf; do
      [[ -f "$f" ]] || continue
      install -Dm644 "$f" "$RDIR/etc/wireplumber/wireplumber.conf.d/$(basename "$f")"
    done
  fi
  if [[ -d "$ROOT_DIR/packages/armdeck-system/qcom/pipewire" ]]; then
    install -Dm644 "$ROOT_DIR/packages/armdeck-system/qcom/pipewire/99-armdeck-qcom-buffers.conf" \
      "$RDIR/etc/pipewire/pipewire.conf.d/99-armdeck-qcom-buffers.conf"
    install -Dm644 "$ROOT_DIR/packages/armdeck-system/qcom/pipewire/99-armdeck-qcom-buffers.conf" \
      "$RDIR/etc/pipewire/pipewire-pulse.conf.d/99-armdeck-qcom-buffers.conf"
  fi
  if [[ -d "$ROOT_DIR/packages/armdeck-system/qcom/udev" ]]; then
    install -d -m 0755 "$RDIR/etc/udev/rules.d"
    for f in "$ROOT_DIR/packages/armdeck-system/qcom/udev"/*.rules; do
      [[ -f "$f" ]] || continue
      install -Dm644 "$f" "$RDIR/etc/udev/rules.d/$(basename "$f")"
    done
    if [[ -f "$ROOT_DIR/packages/armdeck-system/qcom/udev/hwdb.d/10-armdeck-ayaneo.hwdb" ]]; then
      install -Dm644 "$ROOT_DIR/packages/armdeck-system/qcom/udev/hwdb.d/10-armdeck-ayaneo.hwdb" \
        "$RDIR/etc/udev/hwdb.d/10-armdeck-ayaneo.hwdb"
    fi
  fi
  install -Dm755 "$ROOT_DIR/packages/armdeck-system/armdeck-udev-env" \
    "$RDIR/usr/bin/armdeck-udev-env"
  install -Dm755 "$ROOT_DIR/packages/armdeck-system/armdeck-device-quirks" \
    "$RDIR/usr/bin/armdeck-device-quirks"
  # InputPlumber 的 deck-uhid 是标准 Steam Deck 身份，SDL 原生识别，
  # InputPlumber's deck-uhid is the standard Steam Deck identity, natively recognized by SDL,
  # 不再需要 gamepad-xboxd 的自定义映射文件。
  # so the custom mapping files from gamepad-xboxd are no longer needed.
  rm -f "$RDIR/etc/environment.d/90-armdeck-sdl.conf"
  rm -f "$RDIR/usr/share/gamepads/armdeck-virtual.txt"
  if [[ -f "$RDIR/etc/environment" ]]; then
    sed -i '/^SDL_GAMECONTROLLERCONFIG_FILE=/d' "$RDIR/etc/environment" 2>/dev/null || true
  fi
  # WirePlumber 需要可写 ~/.local/state 才能保存音量；skel 里的 .local
  # WirePlumber needs a writable ~/.local/state to save volume; .local in skel
  # 如果被 root 拥有会一直报权限错误并把音量重置回默认值。
  # if owned by root will keep reporting permission errors and reset volume to default.
  if [[ -d "$RDIR/home/armdeck" ]]; then
    install -d -m 0755 -o 1000 -g 1000 "$RDIR/home/armdeck/.local" 2>/dev/null || true
    chown -R 1000:1000 "$RDIR/home/armdeck/.local" 2>/dev/null || true
  fi
  # Taiji 官方 hotkeyd 在 Steam 会话里不能跑（会抢 Guide）；用 wrapper 等
  # Taiji's official hotkeyd cannot run in a Steam session (it steals Guide); use a wrapper to wait for
  # gamescope 退出后再 exec 官方二进制，保持官方内容不变。
  # gamescope to exit before exec'ing the official binary, keeping official contents unchanged.
  install -Dm755 "$ROOT_DIR/packages/armdeck-system/armdeck-taiji-hotkeyd" \
    "$RDIR/usr/local/bin/armdeck-taiji-hotkeyd"
  install -d -m 0755 "$RDIR/etc/systemd/user/taiji-hotkeyd.service.d"
  cat > "$RDIR/etc/systemd/user/taiji-hotkeyd.service.d/20-armdeck-steam.conf" <<'EOF'
[Service]
ExecStart=
ExecStart=/usr/local/bin/armdeck-taiji-hotkeyd
EOF
  chmod 0644 "$RDIR/etc/systemd/user/taiji-hotkeyd.service.d/20-armdeck-steam.conf"

  # USB 调试：adbd（FunctionFS gadget，acm 串口保留作兜底）
  # USB debugging: adbd (FunctionFS gadget, acm serial retained as fallback)
  if [[ -x "$ROOT_DIR/packages/armdeck-adbd/adbd" ]]; then
    install -Dm755 "$ROOT_DIR/packages/armdeck-adbd/adbd" "$RDIR/usr/bin/adbd"
    install -Dm755 "$ROOT_DIR/packages/armdeck-system/armdeck-adbd" "$RDIR/usr/libexec/armdeck-adbd"
    install -Dm644 "$ROOT_DIR/packages/armdeck-system/armdeck-adbd.service" \
      "$RDIR/etc/systemd/system/armdeck-adbd.service"
    systemctl --root "$RDIR" enable armdeck-adbd.service 2>/dev/null || \
      warn "could not enable armdeck-adbd"
    # watcher 只在 adbd/FFS 真的不健康时重启；USB 拔插由修好的 adbd
    # The watcher only restarts when adbd/FFS is truly unhealthy; USB plug/unplug is handled by the fixed adbd
    # 保持 ep0、重开 bulk 端点自行恢复，重建 gadget 反而会让主机丢枚举。
    # keeping ep0 and reopening bulk endpoints, whereas rebuilding the gadget would make the host lose enumeration.
    install -Dm755 "$ROOT_DIR/packages/armdeck-system/armdeck-adbd-watch" \
      "$RDIR/usr/libexec/armdeck-adbd-watch"
    install -Dm644 "$ROOT_DIR/packages/armdeck-system/armdeck-adbd-watch.service" \
      "$RDIR/etc/systemd/system/armdeck-adbd-watch.service"
    systemctl --root "$RDIR" enable armdeck-adbd-watch.service 2>/dev/null || \
      warn "could not enable armdeck-adbd-watch"
    # CONNSYS 电源域保险：如果 CONN 再被别的路径关掉，按 initramfs 的顺序
    # CONNSYS power-domain safeguard: if CONN is turned off by another path again, follow the initramfs sequence
    # 重载 WMT 栈做一次完整 power-cycle（不是只把时钟计数清零）。
    # to reload the WMT stack for a full power-cycle (not just zeroing the clock count).
    install -Dm755 "$ROOT_DIR/packages/armdeck-system/armdeck-conn-recover" \
      "$RDIR/usr/libexec/armdeck-conn-recover"
    install -Dm644 "$ROOT_DIR/packages/armdeck-system/armdeck-conn-recover.service" \
      "$RDIR/etc/systemd/system/armdeck-conn-recover.service"
    systemctl --root "$RDIR" enable armdeck-conn-recover.service 2>/dev/null || \
      warn "could not enable armdeck-conn-recover"
    # 这个 out-of-tree BT 模块默认只在 initramfs 里；rootfs 也放一份，方便
    # This out-of-tree BT module is normally only in initramfs; also place a copy in rootfs for
    # 现场 reload/调试（bt_drv_6785 被非模块对象持有，通常卸不掉，但保留）。
    # on-device reload/debugging (bt_drv_6785 is held by non-module objects and usually cannot be unloaded, but keep it).
    if [[ -f "$ROOT_DIR/packages/linux/out/bt_drv_6785.ko" ]]; then
      install -Dm644 "$ROOT_DIR/packages/linux/out/bt_drv_6785.ko" \
        "$RDIR/lib/modules/$KREL/bt_drv_6785.ko"
    fi
    # 冷启动到 LK（内核里写 bootloader=1 → 置 RTC 标志 + 断电 + 5s 唤醒）
    # Cold reboot to LK (write bootloader=1 in kernel → set RTC flag + power off + 5s wake)
    install -Dm755 "$ROOT_DIR/packages/armdeck-system/armdeck-reboot-lk" \
      "$RDIR/usr/local/bin/armdeck-reboot-lk"
    # adb reboot / adb reboot bootloader 的平台分流：
    # Platform dispatch for adb reboot / adb reboot bootloader:
    #   MTK  -> armdeck-reboot-lk
    #   QCOM -> raw reboot(2) RESTART2（ABL 认 FASTBOOT_MODE/RECOVERY_MODE）
    #   QCOM -> raw reboot(2) RESTART2 (ABL recognizes FASTBOOT_MODE/RECOVERY_MODE)
    install -Dm755 "$ROOT_DIR/packages/armdeck-system/armdeck-reboot-target" \
      "$RDIR/usr/local/bin/armdeck-reboot-target"
    if [[ -x "$ROOT_DIR/packages/armdeck-system/armdeck-reboot-android" ]]; then
      install -Dm755 "$ROOT_DIR/packages/armdeck-system/armdeck-reboot-android" \
        "$RDIR/usr/local/bin/armdeck-reboot-android"
    fi
    if [[ -x "$ROOT_DIR/packages/armdeck-system/armdeck-reboot-syscall" ]]; then
      install -Dm755 "$ROOT_DIR/packages/armdeck-system/armdeck-reboot-syscall" \
        "$RDIR/usr/local/bin/armdeck-reboot-syscall"
    else
      warn "missing armdeck-reboot-syscall (run make packages-extra)"
    fi
  else
    die "missing bin/adbd (run make packages-extra first); adb service not installed"
  fi
  # 内置 eMMC 安装器（内置 ESP + ARMDECK btrfs，逐项可传参）
  # Built-in eMMC installer (built-in ESP + ARMDECK btrfs, each item configurable)
  install -Dm755 "$ROOT_DIR/packages/armdeck-system/armdeck-install" \
    "$RDIR/usr/local/bin/armdeck-install"
  systemctl --root "$RDIR" enable armdeck-growroot.service 2>/dev/null || \
    warn "could not enable armdeck-growroot"
  # 正常 reboot / systemctl reboot 保持内核默认的暖重启。
  # Normal reboot / systemctl reboot keeps the kernel default warm reboot.
  # 曾经的 armdeck-cold-reboot（RTC 断电唤醒）已移除：MT6359 的通用
  # The former armdeck-cold-reboot (RTC power-off wake) has been removed: MT6359's generic
  # /sys/class/rtc/rtc0/wakealarm 在断电后不可靠，插着 USB 时会停在
  # /sys/class/rtc/rtc0/wakealarm is unreliable after power-off and with USB connected it stops at
  # 充电动画；暖重启实测 WiFi/BT/音频/GPU/SD/USB 全部正常。
  # the charging animation; measured warm reboot has WiFi/BT/audio/GPU/SD/USB all working.
  systemctl --root "$RDIR" enable armdeck-data-init.service 2>/dev/null || \
    warn "could not enable armdeck-data-init"

  systemctl --root "$RDIR" disable systemd-networkd.service \
    systemd-networkd.socket systemd-networkd-wait-online.service 2>/dev/null || true
  systemctl --root "$RDIR" set-default graphical.target 2>/dev/null || true
fi
