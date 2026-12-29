#!/usr/bin/env bash
# 内核增量构建助手。
#
#   ./build.sh image      # 只编 Image.gz（默认，纯增量，不跑 olddefconfig）
#   ./build.sh dtbs       # 只编 dtbs
#   ./build.sh all        # Image.gz + dtbs
#   ./build.sh modules    # 编模块
#   ./build.sh modules-install  # 安装到 out/mtkqcom-modules/usr
#   ./build.sh config     # 显式跑 olddefconfig（改 .config 后才需要）
#
# 统一基线是 linux-mtk-qcom（MTK 配置 + QCOM 支持），可用环境变量覆盖：
#   KERNEL_TREE=linux-mtk-qcom  KERNEL_BUILDER=armdeck-unified-builder
# 回滚旧 MTK-only 树：KERNEL_TREE=linux KERNEL_BUILDER=kernel-builder-7.3
#   ./build.sh boot       # 用当前产物打包 boot.img（可选参数见下）
#   ./build.sh sh         # 进构建容器
#   ./build.sh reset      # 删除并重建持久构建容器
#
# boot 模式：
#   ./build.sh boot [输出] [kernel] [initramfs] [dtb]
#   默认：out/boot.img  out/kernel-kpa/Image.gz  out/initramfs-nodump.gz
#          out/kernel-kpa/board.dtb
#   CMDLINE="..." 可覆盖 cmdline。
#
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
MODE="${1:-image}"
# Unified baseline is the MTK tree with QCOM patches.  Keep the old MTK-only
# tree buildable for rollback with KERNEL_TREE=linux.
KERNEL_TREE="${KERNEL_TREE:-linux-mtk-qcom}"
if [ -n "${KERNEL_BUILDER:-}" ]; then
    CTR="$KERNEL_BUILDER"
elif [ "$KERNEL_TREE" = "linux-mtk-qcom" ]; then
    CTR="armdeck-unified-builder"
else
    CTR="kernel-builder-7.3"
fi
IMAGE="abl-builder:aarch64"
JOBS="${JOBS:-$(sysctl -n hw.ncpu 2>/dev/null || echo 8)}"
PATCHES="$ROOT/../../projects/mediatek/device/apply-patches.sh"

apply_patches() {
	if [ -x "$PATCHES" ]; then
		"$PATCHES" "$ROOT/$KERNEL_TREE"
	fi
}

# 已构建过的树默认跳过补丁栈：内核树里的补丁状态可能早已应用，
# 而上游补丁文件会随源码版本变化，重复检查会误报“does not apply”。
# 需要强制重新校验/应用时用 FORCE_PATCHES=1。
maybe_apply_patches() {
	if [ "${FORCE_PATCHES:-0}" = 1 ] || \
	   [ ! -f "$ROOT/$KERNEL_TREE/arch/arm64/boot/Image.gz" ]; then
		apply_patches
	else
		echo ">> kernel tree already built; skipping patch stack (FORCE_PATCHES=1 to reapply)"
	fi
}

ensure_ctr() {
	if [ "${KERNEL_BUILDER_RESET:-0}" = 1 ]; then
		docker rm -f "$CTR" >/dev/null 2>&1 || true
	fi
	if ! docker inspect "$CTR" >/dev/null 2>&1; then
		echo ">> 创建持久构建容器 $CTR"
		docker run -d --name "$CTR" --platform linux/arm64 \
			-v "$ROOT/$KERNEL_TREE:/kernel" -v "$ROOT/out:/out" \
			-w /kernel "$IMAGE" sleep infinity >/dev/null
	elif [ "$(docker inspect -f '{{.State.Running}}' "$CTR")" != "true" ]; then
		echo ">> 启动已存在的构建容器 $CTR"
		docker start "$CTR" >/dev/null
	fi

	# A container with the same name but a different /kernel mount would
	# silently build the wrong tree.  Fail loudly instead.
	src="$(docker inspect -f '{{range .Mounts}}{{if eq .Destination "/kernel"}}{{.Source}}{{end}}{{end}}' "$CTR" 2>/dev/null || true)"
	if [ -n "$src" ] && [ "$src" != "$ROOT/$KERNEL_TREE" ]; then
		echo "!! 容器 $CTR 的 /kernel 挂载是 ${src}，不是 $ROOT/$KERNEL_TREE" >&2
		echo "   用 KERNEL_BUILDER_RESET=1 重建，或指定另一个 KERNEL_BUILDER。" >&2
		exit 1
	fi
}

kexec() {
	docker exec "$CTR" bash -lc "cd /kernel && $*"
}

case "$MODE" in
image)
	maybe_apply_patches
	ensure_ctr
	kexec "LOCALVERSION= make ARCH=arm64 -j$JOBS Image.gz"
	;;
dtbs)
	maybe_apply_patches
	ensure_ctr
	kexec "LOCALVERSION= make ARCH=arm64 -j$JOBS dtbs"
	;;
all)
	maybe_apply_patches
	ensure_ctr
	kexec "LOCALVERSION= make ARCH=arm64 -j$JOBS Image.gz dtbs"
	;;
modules)
	maybe_apply_patches
	ensure_ctr
	kexec "LOCALVERSION= make ARCH=arm64 -j$JOBS modules"
	# bt_drv_6785 is an out-of-tree MTK module (its Makefile is not wired
	# into Kbuild), so build it separately against the same tree/output to
	# keep its vermagic in sync with the kernel.
	kexec "LOCALVERSION= make ARCH=arm64 M=/kernel/drivers/misc/mediatek/connectivity/bt/mt66xx/wmt BT_PLATFORM=6785 modules"
	docker exec "$CTR" cp -f /kernel/drivers/misc/mediatek/connectivity/bt/mt66xx/wmt/bt_drv_6785.ko /out/bt_drv_6785.ko
	;;
config)
	maybe_apply_patches
	ensure_ctr
	kexec "LOCALVERSION= make ARCH=arm64 olddefconfig"
	;;
modules-install)
	ensure_ctr
	MP="${MODULES_PATH:-/out/mtkqcom-modules/usr}"
	kexec "rm -rf '$MP/lib/modules' && LOCALVERSION= make ARCH=arm64 INSTALL_MOD_STRIP=1 modules_install INSTALL_MOD_PATH='$MP' && depmod -b '$MP' \$(LOCALVERSION= make -s ARCH=arm64 kernelrelease)"
	;;
boot)
	OUT="${2:-$ROOT/out/boot.img}"
	KERNEL="${3:-$ROOT/out/kernel-kpa/Image.gz}"
	RAMDISK="${4:-$ROOT/out/initramfs-nodump.gz}"
	DTB="${5:-$ROOT/out/kernel-kpa/board.dtb}"
	CMDLINE="${CMDLINE:-bootopt=64S3,32N2,64N2 buildvariant=user console=tty0 loglevel=8 ignore_loglevel}"
	# 设备特化参数（fbcon=rotate、gpio_keys.layout 等）只写在 DTB 的
	# /chosen/bootargs 里；这里自动追加，保证 DTB 是唯一来源。
	DTB_BOOTARGS="$(fdtget "$DTB" /chosen bootargs 2>/dev/null || true)"
	[ -n "$DTB_BOOTARGS" ] && CMDLINE="$CMDLINE $DTB_BOOTARGS"
	python3 "$ROOT/tools/pack_bootimg.py" \
		--kernel "$KERNEL" --ramdisk "$RAMDISK" --dtb "$DTB" \
		--dtbo "$ROOT/out/empty_dtbo.img" \
		--cmdline "$CMDLINE" -o "$OUT"
	ensure_ctr
	docker exec "$CTR" avbtool add_hash_footer --partition_name boot \
		--partition_size 33554432 --image "/out/$(basename "$OUT")" \
		--algorithm NONE
	;;
sh)
	ensure_ctr
	docker exec -it "$CTR" bash -lc 'cd /kernel && exec bash'
	;;
reset)
	docker rm -f "$CTR" >/dev/null 2>&1 || true
	echo "removed $CTR"
	;;
*)
	echo "用法: $0 [image|dtbs|all|modules|modules-install|config|boot|sh|reset]" >&2
	exit 1
	;;
esac
