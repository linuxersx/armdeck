#!/usr/bin/env bash
# Copyright (c) 2026 ArmDeck
# Build the tiny initramfs that mounts the SD-card squashfs and overlay.
# Also packages the initramfs Recovery framebuffer UI.
# Run in the same aarch64 Arch container after build-rootfs.sh.
set -euo pipefail

ROOT_DIR="${ROOT_DIR:-/work}"
ROOTFS_DIR="${ROOTFS_DIR:-/tmp/armdeck-rootfs}"
KERNEL_SRC="${KERNEL_SRC:-/kernel}"
OUT="${OUT:-/out/INITRAMFS}"
STAGE="${STAGE:-/tmp/armdeck-initramfs}"
BUSYBOX="${BUSYBOX:-/out/armdeck-initramfs-root/bin/busybox}"
INCLUDE_QCOM="${INCLUDE_QCOM:-1}"

log()  { printf '\033[1;34m==>\033[0m %s\n' "$*"; }
ok()   { printf '\033[1;32m[+]\033[0m %s\n' "$*"; }
warn() { printf '\033[1;33m[!]\033[0m %s\n' "$*" >&2; }
die()  { printf '\033[1;31m[x]\033[0m %s\n' "$*" >&2; exit 1; }

[[ -x "$BUSYBOX" ]] || die "missing static busybox: $BUSYBOX"
[[ -d "$ROOTFS_DIR/usr/lib/modules" ]] || die "missing rootfs modules: $ROOTFS_DIR"
[[ -f "$ROOT_DIR/packages/initramfs/init" ]] || die "missing initramfs init"

KREL="${KREL:-$(make -s -C "$KERNEL_SRC" ARCH=arm64 LLVM=1 kernelrelease 2>/dev/null || true)}"
# 容器里 git safe.directory 可能让 kernelrelease 多出 '+'，与实际模块树
# 目录名不一致；以已经安装的模块树目录名为准回退，避免误判缺少模块树。
# In the container git safe.directory can make kernelrelease return a trailing
# '+'; fall back to the installed module tree name so it matches the build.
if [ -z "${KREL:-}" ] || [ ! -d "$ROOTFS_DIR/usr/lib/modules/${KREL:-}" ]; then
    KREL="$(ls -d "$ROOTFS_DIR"/usr/lib/modules/* 2>/dev/null | head -1 | xargs -r basename || true)"
fi
[ -n "${KREL:-}" ] || die "cannot determine kernel release"
MODSRC="$ROOTFS_DIR/usr/lib/modules/$KREL"
[[ -d "$MODSRC" ]] || die "missing module tree for $KREL"

rm -rf "$STAGE"
mkdir -p "$STAGE/bin" "$STAGE/sbin" "$STAGE/proc" "$STAGE/sys" "$STAGE/dev" \
         "$STAGE/run" "$STAGE/tmp" "$STAGE/lib/modules/$KREL"
cp -a "$BUSYBOX" "$STAGE/bin/busybox"
cp -a "$ROOT_DIR/packages/initramfs/init" "$STAGE/init"
# chroot_exec 必须用 MS_MOVE+chroot 的 switch_root；仓库里带一份预编译的
# aarch64 静态二进制，容器里有 gcc 时优先从源码重建，避免源码和二进制漂移。
if command -v gcc >/dev/null 2>&1; then
    gcc -O2 -static -s -o "$STAGE/bin/chroot_exec" \
        "$ROOT_DIR/packages/initramfs/chroot_exec.c" || \
        die "build chroot_exec failed"
else
    cp -a "$ROOT_DIR/packages/initramfs/chroot_exec" "$STAGE/bin/chroot_exec"
fi
chmod 0755 "$STAGE/init" "$STAGE/bin/chroot_exec"

# adb 调试守护（静态）：initramfs 阶段就提供 `adb shell` 通道
[[ -x "$ROOT_DIR/packages/armdeck-adbd/adbd" ]] || die "missing bin/adbd（先跑 make packages（armdeck-adbd））"
cp -a "$ROOT_DIR/packages/armdeck-adbd/adbd" "$STAGE/bin/adbd"
chmod 0755 "$STAGE/bin/adbd"

# adb reboot 的平台分流 helper（adbd 会先找 /usr/local/bin，再找 /bin）。
# initramfs 里没有 systemd，plain reboot 由 raw syscall 兜底。
HELPER="$ROOT_DIR/packages/armdeck-system/armdeck-reboot-target"
[[ -f "$HELPER" ]] && { cp -a "$HELPER" "$STAGE/bin/armdeck-reboot-target"; chmod 0755 "$STAGE/bin/armdeck-reboot-target"; }
SYSCALL_SRC="$ROOT_DIR/packages/armdeck-system/armdeck-reboot-syscall.c"
if command -v gcc >/dev/null 2>&1 && [ -f "$SYSCALL_SRC" ]; then
    gcc -O2 -static -s -o "$STAGE/bin/armdeck-reboot-syscall" "$SYSCALL_SRC" || \
        die "build armdeck-reboot-syscall failed"
elif [[ -x "$ROOT_DIR/packages/armdeck-system/armdeck-reboot-syscall" ]]; then
    cp -a "$ROOT_DIR/packages/armdeck-system/armdeck-reboot-syscall" "$STAGE/bin/armdeck-reboot-syscall"
    chmod 0755 "$STAGE/bin/armdeck-reboot-syscall"
fi

# 开机画面、Start 键切日志、Recovery UI。静态编译，不依赖 rootfs 的库。
# Splash, Start-key log toggle, and Recovery UI; statically linked without rootfs libs.
if command -v gcc >/dev/null 2>&1; then
    for tool in splashdraw splashkey armdeck-recovery; do
        src="$ROOT_DIR/tools/$tool.c"
        if [ ! -f "$src" ]; then
            if [ "$tool" = armdeck-recovery ]; then
                die "missing recovery source: $src"
            fi
            continue
        fi
        log "building tool: $tool"
        if [ "$tool" = armdeck-recovery ]; then
            # 抗锯齿圆角使用 sqrt()，静态链接需要 libm。
            # Antialiased rounded corners call sqrt(); static link needs libm.
            gcc -O2 -static -s -o "$STAGE/bin/$tool" "$src" -lm || die "build $tool failed"
        else
            gcc -O2 -static -o "$STAGE/bin/$tool" "$src" || die "build $tool failed"
        fi
    done
else
    die "no gcc in builder; splashdraw/splashkey/armdeck-recovery are required"
fi

# 在线更新后端：与 rootfs 共用同一份静态二进制，Recovery 只调用它执行更新脚本。
# Online update backend: same static binary as rootfs; Recovery only calls it to run update scripts.
if command -v gcc >/dev/null 2>&1; then
    log "building tool: armdeck-update"
    gcc -O2 -static -s -o "$STAGE/bin/armdeck-update" \
        "$ROOT_DIR/tools/armdeck-update.c" || die "build armdeck-update failed"
else
    [[ -x "$ROOT_DIR/packages/armdeck-system/armdeck-update" ]] || \
        die "missing prebuilt armdeck-update"
    cp -a "$ROOT_DIR/packages/armdeck-system/armdeck-update" \
        "$STAGE/bin/armdeck-update"
fi
chmod 0755 "$STAGE/bin/armdeck-update"

# 整卡更新需要的 zstd：容器里是动态链接二进制，连同运行库一起放进 initramfs。
# zstd for whole-card updates: dynamic binary from the builder plus its runtime libs.
if [ -x /usr/sbin/zstd ]; then
    mkdir -p "$STAGE/bin" "$STAGE/usr/lib" "$STAGE/lib"
    cp -L /usr/sbin/zstd "$STAGE/bin/zstd"
    chmod 0755 "$STAGE/bin/zstd"
    ldd /usr/sbin/zstd 2>/dev/null | awk '{for (i=1; i<=NF; i++) if ($i ~ /^\//) print $i}' |
    while read -r lib; do
        [ -f "$lib" ] || continue
        mkdir -p "$STAGE$(dirname "$lib")"
        cp -L "$lib" "$STAGE$lib"
    done
fi

# Recovery MTP 响应器：静态编译 vendored uMTP-Responder（GPLv3，见包目录 LICENSE）。
# Recovery MTP responder: static build of vendored uMTP-Responder (GPLv3, see LICENSE).
UMTP_SRC="$ROOT_DIR/packages/umtp-responder"
if [ -d "$UMTP_SRC/src" ]; then
    log "building tool: armdeck-mtpd (uMTP-Responder)"
    gcc -O2 -static -s -w -I"$UMTP_SRC/inc" \
        "$UMTP_SRC"/src/*.c "$UMTP_SRC"/src/mtp_operations/*.c \
        -o "$STAGE/bin/armdeck-mtpd" -lpthread -lrt || \
        die "build armdeck-mtpd failed"
    chmod 0755 "$STAGE/bin/armdeck-mtpd"
else
    die "missing vendored uMTP-Responder: $UMTP_SRC"
fi

# 开机画面素材（splash.raw 母图 + font8x16.raw 点阵字体）
if [ -d "$ROOT_DIR/packages/initramfs/assets" ]; then
    cp -a "$ROOT_DIR/packages/initramfs/assets/." "$STAGE/"
fi

# MT6631/connsys firmware must be visible while the built-in WLAN driver probes
# from initramfs.  The SD rootfs is never used as the firmware source here.
mkdir -p "$STAGE/lib/firmware"
# 固件在源码树里按平台分目录，MTK 驱动只通过 request_firmware 请求
# /lib/firmware 下的扁平文件名；只拷这些运行时需要的文件，
# 不再复制 mtk/ 重复目录、wmt_init 副本/备份/源码和安装脚本。
# Firmware is organized per platform in the source tree. MTK drivers only
# request flat names under /lib/firmware via request_firmware, so copy only
# the runtime files; skip the duplicate mtk/ tree, wmt_init copies/backups/
# source and install script.
if [ -d "$ROOT_DIR/packages/firmware/mtk" ]; then
    mkdir -p "$STAGE/lib/firmware"
    for f in \
        WIFI_RAM_CODE_soc1_0_2a_1.bin \
        soc1_0_ram_bt_2a_1_hdr.bin \
        soc1_0_ram_wifi_2a_1_hdr.bin \
        soc1_0_ram_mcu_2a_1_hdr.bin \
        soc1_0_patch_mcu_2a_1_hdr.bin \
        aw88166_acf.bin \
        WMT.cfg \
        WMT_SOC.cfg; do
        src="$ROOT_DIR/packages/firmware/mtk/$f"
        [ -f "$src" ] && cp -a "$src" "$STAGE/lib/firmware/$f"
    done
fi
if [ "${INCLUDE_QCOM:-1}" = 1 ] && [ -d "$ROOT_DIR/packages/firmware/qcom" ]; then
    # 只带 initramfs 阶段真正会加载的固件：早期 WiFi/BT（ath12k/qca）
    # 和 GPU 微码/zap shader。DSP（adsp/cdsp）固件留给 rootfs，
    # systemd 起来后 remoteproc 再加载。
    #
    # 整目录拷贝会多出 ~170MB，initramfs.gz 超过 LK MT6785 的
    # 64MB ramdisk 窗口（LK_RAMDISK_MAX_SIZE），KPA / Air Mini 会在
    # “正在启动 Linux…”处拷贝越界挂死。
    qsrc="$ROOT_DIR/packages/firmware/qcom"
    fdst="$STAGE/lib/firmware"
    mkdir -p "$fdst"
    for d in ath12k qca; do
        [ -d "$qsrc/$d" ] && cp -a "$qsrc/$d" "$fdst/"
    done
    if [ -d "$qsrc/qcom" ]; then
        mkdir -p "$fdst/qcom"
        find "$qsrc/qcom" -maxdepth 1 -type f -exec cp -a {} "$fdst/qcom/" \;
        for soc in sm8250 sm8550 sm8650 sm8750; do
            [ -d "$qsrc/qcom/$soc" ] || continue
            mkdir -p "$fdst/qcom/$soc"
            find "$qsrc/qcom/$soc" -maxdepth 1 -type f -name '*zap*' \
                -exec cp -a {} "$fdst/qcom/$soc/" \;
        done
    fi
fi
# 清掉 macOS 元数据文件，避免被打进 initramfs。
# Drop macOS metadata files so they are not packed into the initramfs.
find "$STAGE/lib/firmware" -type f -name '.DS_Store' -delete 2>/dev/null || true

# wireless-regdb installs these into the target rootfs. cfg80211 needs them
# early enough that the world-regdom fallback does not log a firmware error.
mkdir -p "$STAGE/lib/firmware"
for f in regulatory.db regulatory.db.p7s; do
    if [ -f "$ROOTFS_DIR/usr/lib/firmware/$f" ]; then
        cp -a "$ROOTFS_DIR/usr/lib/firmware/$f" "$STAGE/lib/firmware/$f"
    fi
done

if [ -x "$ROOT_DIR/packages/firmware/mtk/wmt_init" ]; then
    cp -a "$ROOT_DIR/packages/firmware/mtk/wmt_init" "$STAGE/bin/wmt_init"
    chmod 0755 "$STAGE/bin/wmt_init"
fi

# MediaTek BT: char driver + STP<->VHCI bridge.  bt_drv is out-of-tree and is
# not part of the rootfs module tree, so copy it from the kernel build output.
BT_DRV="$KERNEL_SRC/drivers/misc/mediatek/connectivity/bt/mt66xx/wmt/bt_drv_6785.ko"
if [ ! -f "$BT_DRV" ]; then
    # 内核树不再生成它时，优先用仓库产物目录里保留的那份已知可用模块
    # （packages/linux/out 与容器 /work 共享）。
    ALT="$ROOT_DIR/packages/linux/out/bt_drv_6785.ko"
    [ -f "$ALT" ] && BT_DRV="$ALT"
fi
if [ ! -f "$BT_DRV" ]; then
    # The MTK tree may not be built in the rootfs container.  Reuse the
    # known-good out-of-tree BT module from the previous initramfs.
    LEGACY="${LEGACY_INITRAMFS:-/out/INITRAMFS.mtk-prev}"
    if [ -f "$LEGACY" ]; then
        rm -rf /tmp/legacy-initramfs
        mkdir -p /tmp/legacy-initramfs
        (cd /tmp/legacy-initramfs && gzip -dc "$LEGACY" | cpio -idmu 2>/dev/null || true)
        BT_DRV="/tmp/legacy-initramfs/lib/modules/$KREL/bt_drv_6785.ko"
    fi
fi
[[ -f "$BT_DRV" ]] || die "missing bt_drv_6785.ko: $BT_DRV"
cp -a "$BT_DRV" "$STAGE/lib/modules/$KREL/bt_drv_6785.ko"

# BT core + vhci must come from the same build as bt_drv: bluetooth.ko carries
# the HCI_QUIRK_BROKEN_SYNC_TRAIN mask for the MTK firmware, and hci_vhci.ko
# exposes the broken_sync_train parameter used by the init.
# 这两个模块来自内核树未 strip 的构建产物（bluetooth.ko 约 20MB / hci_vhci.ko
# 约 800KB），放进 initramfs 前只保留代码与 modinfo，去掉 debug 段。
# These two modules come from the unstripped kernel build (bluetooth.ko ~20MB /
# hci_vhci.ko ~800KB); strip debug sections before packing the initramfs.
for f in net/bluetooth/bluetooth.ko drivers/bluetooth/hci_vhci.ko; do
    src=""
    [ -f "$KERNEL_SRC/$f" ] && src="$KERNEL_SRC/$f"
    [ -z "$src" ] && [ -f "$MODSRC/kernel/$f" ] && src="$MODSRC/kernel/$f"
    [ -n "$src" ] || die "missing $f"
    dst="$STAGE/lib/modules/$KREL/$(basename "$f")"
    cp -a "$src" "$dst"
    if command -v strip >/dev/null 2>&1; then
        strip --strip-debug "$dst" 2>/dev/null || true
    fi
done
if [[ -x "$ROOT_DIR/tools/btstp-bridge" ]]; then
    cp -a "$ROOT_DIR/tools/btstp-bridge" "$STAGE/bin/btstp-bridge"
    chmod 0755 "$STAGE/bin/btstp-bridge"
elif [[ -x /out/btstp-bridge ]]; then
    cp -a /out/btstp-bridge "$STAGE/bin/btstp-bridge"
    chmod 0755 "$STAGE/bin/btstp-bridge"
else
    die "missing btstp-bridge binary"
fi

# Module metadata is needed by busymod's modprobe.
for f in modules.dep modules.alias modules.alias.bin modules.builtin \
         modules.builtin.bin modules.order modules.symbols modules.symbols.bin; do
    [ -e "$MODSRC/$f" ] && cp -a "$MODSRC/$f" "$STAGE/lib/modules/$KREL/$f"
done

copy_module_tree() {
    local mod="$1"
    modprobe --show-depends -d "$ROOTFS_DIR" -S "$KREL" "$mod" 2>/dev/null |
    awk '/^insmod / {print $2}' |
    while read -r p; do
        case "$p" in
            *"/lib/modules/$KREL/"*) ;;
            *) continue ;;
        esac
        rel="${p#*lib/modules/$KREL/}"
        mkdir -p "$STAGE/lib/modules/$KREL/$(dirname "$rel")"
        cp -a "$ROOTFS_DIR/usr/lib/modules/$KREL/$rel" "$STAGE/lib/modules/$KREL/$rel"
        echo "  + $rel"
    done || true
}

for m in overlay exfat vfat usb-storage uas btrfs nls_ucs2_utils nls_cp437 nls_iso8859-1 nls_utf8 \
         mt6360-regulator \
         bluetooth hci_vhci ecc ecdh_generic sspm \
         wmt_drv wmt_chrdev_wifi wlan_drv_gen4m \
         cec drm_display_helper drm_dma_helper mediatek-drm mt6577_auxadc \
         snd-soc-aw88166 mt6785-mt6359; do
    log "including module: $m"
    copy_module_tree "$m"
done

# QCOM (SM8750 / WCN7860 / sc8280xp) modules come from the unified kernel
# build, not from the MTK rootfs module tree.  Resolve the dependency closure
# with the unified module tree and copy it into the same /lib/modules/$KREL.
QCOM_MODBASE="${QCOM_MODBASE:-/out/mtkqcom-modules/usr}"
QCOM_MODSRC="$QCOM_MODBASE/lib/modules/$KREL"
if [ "${INCLUDE_QCOM:-1}" = 1 ] && [ -d "$QCOM_MODSRC" ]; then
    copy_qcom_module_tree() {
        local mod="$1"
        modprobe --show-depends -d "$QCOM_MODBASE" -S "$KREL" "$mod" 2>/dev/null |
        awk '/^insmod / {print $2}' |
        while read -r p; do
            case "$p" in
                *"/lib/modules/$KREL/"*) ;;
                *) continue ;;
            esac
            rel="${p#*lib/modules/$KREL/}"
            mkdir -p "$STAGE/lib/modules/$KREL/$(dirname "$rel")"
            cp -a "$QCOM_MODSRC/$rel" "$STAGE/lib/modules/$KREL/$rel"
            echo "  + $rel"
        done || true
    }
    for m in qcom_battmgr pwm-fan qcom-hv-haptics rsinput \
             pinctrl-sm8650-lpass-lpi soundwire-bus soundwire-qcom regmap-sdw \
             snd-soc-qcom-common snd-soc-qcom-sdw \
             snd-soc-wcd-mbhc snd-soc-wcd-common snd-soc-wcd-classh \
             snd-soc-wcd939x-sdw snd-soc-wcd939x snd-soc-wsa884x \
             snd-soc-lpass-macro-common snd-soc-lpass-rx-macro snd-soc-lpass-tx-macro \
             snd-soc-lpass-wsa-macro snd-soc-lpass-va-macro \
             q6core q6afe q6afe-clocks q6afe-dai q6asm q6asm-dai q6adm \
             q6prm q6prm-clocks snd-q6apm snd-q6dsp-common q6apm-dai q6apm-lpass-dais q6routing \
             snd-soc-sc8280xp qcom-q6v5-pas pwrseq-qcom-wcn pci-pwrctrl-pwrseq \
             bluetooth btqca hci-uart ath12k ath12k_wifi7 \
             snd-soc-aw883xx snd-soc-aw88166 ; do
        log "including QCOM module: $m"
        copy_qcom_module_tree "$m"
    done

    # SMMU 是 SD/UFS/显示的前置 provider。若内核把它编成模块（=m），必须
    # 同时打进 initramfs，并在找 root 之前加载；否则 sdhci/ufs/msm 全部
    # defer，表现为黑屏 + 找不到 root。编成 =y 时这里什么都不做。
    if grep -q '^CONFIG_ARM_SMMU=m' "$KERNEL_SRC/.config" 2>/dev/null; then
        log "including QCOM module: arm_smmu (CONFIG_ARM_SMMU=m)"
        copy_qcom_module_tree arm_smmu
    fi
    # Unified kernel builtins/order are authoritative for the merged image.
    for f in modules.builtin modules.builtin.bin modules.builtin.modinfo modules.order; do
        [ -e "$QCOM_MODSRC/$f" ] && cp -a "$QCOM_MODSRC/$f" "$STAGE/lib/modules/$KREL/$f"
    done
fi

# 顶层已放置 strip 后的 bluetooth.ko / hci_vhci.ko；依赖闭包会把 kernel/ 下的
# 同名副本也拷进来，删掉重复项，让 depmod 只解析顶层的一份。
# Flat stripped bluetooth.ko / hci_vhci.ko are already installed at top level;
# the dependency closure copies kernel/ duplicates too, so drop them and let
# depmod resolve the single top-level copy.
rm -f "$STAGE/lib/modules/$KREL/kernel/net/bluetooth/bluetooth.ko" \
      "$STAGE/lib/modules/$KREL/kernel/drivers/bluetooth/hci_vhci.ko"

# Regenerate modules.dep with both MTK and QCOM modules present.
depmod -b "$STAGE" "$KREL" 2>/dev/null || true

# If modprobe metadata did not resolve a module (e.g. it is built in), make
# sure a common path exists; otherwise the initramfs will report a clear error.
if grep -q '^CONFIG_OVERLAY_FS=y' "$KERNEL_SRC/.config" 2>/dev/null; then
    log "overlayfs is built-in (CONFIG_OVERLAY_FS=y); no overlay.ko needed"
elif [ ! -e "$STAGE/lib/modules/$KREL/kernel/fs/overlayfs/overlay.ko" ]; then
    die "overlay.ko was not included; check CONFIG_OVERLAY_FS=m"
fi
if grep -q '^CONFIG_ARM_SMMU=m' "$KERNEL_SRC/.config" 2>/dev/null &&
   [ ! -e "$STAGE/lib/modules/$KREL/kernel/drivers/iommu/arm/arm-smmu/arm_smmu.ko" ]; then
    die "CONFIG_ARM_SMMU=m but arm_smmu.ko was not included"
fi

log "creating initramfs: $OUT"
mkdir -p "$(dirname "$OUT")"
(cd "$STAGE" && find . -print | cpio -o -H newc 2>/dev/null | gzip -9 > "$OUT")
ok "initramfs complete"
ls -lh "$OUT"
