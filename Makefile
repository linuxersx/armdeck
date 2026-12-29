# ArmDeck 顶层构建入口
REPO := $(patsubst %/,%,$(dir $(abspath $(lastword $(MAKEFILE_LIST)))))
DIST := distributions/armdeck
KERNEL_TREE ?= linux-mtk-qcom
CTR_KERNEL ?= armdeck-unified-builder
CTR_UNIFIED ?= armdeck-unified-builder
ASSETS ?= $(REPO)/packages/linux/out/unified-assets
# 两分区整卡镜像：p1 ESP + p2 btrfs(ARMDECK，含 rootfs A/B + @home/@var/@overlayA/B)。
# 首启由 armdeck-data-init 把 p2 btrfs 扩到卡尾并播种 @home。
IMG_SIZE ?= 8589934592
DATA_SIZE ?= 6500000000

.PHONY: all packages packages-extra taiji-packages ensure-git-packages fex-rootfs lk abl kernel modules dtbs initramfs rootfs image unified sdcard clean

all: packages

# 构建阶段：按 package.mk 依赖顺序构建 packages/*（默认跳过 PKG_OPTIONAL=yes）
# Build phase: build packages/* in package.mk dependency order (skip optional)
packages:
	@scripts/pkg-run build --all

# 同 packages，但跳过 linux（内核由 kernel 目标单独构建，避免重复）
# Same as packages but skip linux (kernel is built by the kernel target)
packages-extra:
	@scripts/pkg-run build --all --skip linux

# 单独构建/安装一个包（安装需要 RDIR 环境变量，一般由 build-rootfs.sh 调用）
# Build/install a single package (install needs RDIR; normally invoked by build-rootfs.sh)
package-build:
	@test -n "$(PKG)" || { echo "用法: make package-build PKG=<name>" >&2; exit 2; }
	@scripts/pkg-run build $(PKG)

package-install:
	@test -n "$(PKG)" || { echo "用法: make package-install PKG=<name>" >&2; exit 2; }
	@scripts/pkg-run install $(PKG)

lk:
	cd $(REPO)/LK && ./build.sh out/lk_build.img

abl:
	for s in sm8750 sm8650 sm8550; do \
		( cd $(REPO)/abl && ./build_and_sign.sh $$s ) || exit 1; \
	done

kernel:
	cd $(REPO)/packages/linux && KERNEL_TREE=$(KERNEL_TREE) KERNEL_BUILDER=$(CTR_KERNEL) ./build.sh image
	cd $(REPO)/packages/linux && KERNEL_TREE=$(KERNEL_TREE) KERNEL_BUILDER=$(CTR_KERNEL) ./build.sh modules
	cd $(REPO)/packages/linux && KERNEL_TREE=$(KERNEL_TREE) KERNEL_BUILDER=$(CTR_KERNEL) ./build.sh modules-install

modules:
	cd $(REPO)/packages/linux && KERNEL_TREE=$(KERNEL_TREE) KERNEL_BUILDER=$(CTR_KERNEL) ./build.sh modules
	cd $(REPO)/packages/linux && KERNEL_TREE=$(KERNEL_TREE) KERNEL_BUILDER=$(CTR_KERNEL) ./build.sh modules-install

dtbs:
	cd $(REPO)/packages/linux && KERNEL_TREE=$(KERNEL_TREE) KERNEL_BUILDER=$(CTR_KERNEL) ./build.sh dtbs
	cd $(REPO) && KERNEL_TREE=$(KERNEL_TREE) ./scripts/build-dtbs-img.sh

ensure-unified:
	cd $(REPO) && CTR=$(CTR_UNIFIED) KERNEL_TREE=$(KERNEL_TREE) ./scripts/ensure-unified-builder.sh

initramfs: ensure-unified
	cd $(REPO) && CTR=$(CTR_UNIFIED) KERNEL_TREE=$(KERNEL_TREE) ./scripts/make-initramfs-unified.sh

# 把 novaretro-lvgl 最新编译的太极包同步进 packages/*（版本不倒退）
taiji-packages:
	cd $(REPO) && NOVARETRO_DIR="$${NOVARETRO_DIR:-}" bash ./scripts/sync-taiji-packages.sh

# 本地已有二进制包/二进制则直接用；缺失的从远端 Git 拉源码编译后再进 rootfs。
ensure-git-packages:
	cd $(REPO) && bash ./scripts/ensure-git-packages.sh

# FEX 的 Arch Linux RootFS 不提交进 git，但必须在下一次 rootfs 构建前准备好。
# The FEX Arch Linux RootFS is untracked; always ensure it is staged before rootfs.
fex-rootfs:
	cd $(REPO)/packages/fex && ./build.sh

rootfs: ensure-unified taiji-packages ensure-git-packages fex-rootfs
	docker exec $(CTR_UNIFIED) bash -lc 'ROOT_DIR=/work KERNEL_SRC=/kernel SKIP_ROOTFS_IMG=1 bash /work/distributions/armdeck/build-rootfs.sh'

# 整卡镜像（新两分区布局）：p1 ESP(FAT32, GPT 名 ESP) + p2 btrfs(ARMDECK,
# 含 @home/@var/@overlayA/B 与 system/ARMDECKSYS.A)。
image: ensure-unified
	@docker exec $(CTR_UNIFIED) bash -lc 'test -d /tmp/armdeck-rootfs' \
		|| { echo "missing /tmp/armdeck-rootfs: 先运行 make rootfs" >&2; exit 1; }
	docker exec $(CTR_UNIFIED) bash -lc 'ROOTFS_DIR=/tmp/armdeck-rootfs DATA_SIZE=$(DATA_SIZE) bash /work/scripts/make-sys-and-p3.sh'
	@if [ "$(CLEAN_ROOTFS)" = "1" ]; then \
		echo ">> CLEAN_ROOTFS=1: removing /tmp/armdeck-rootfs"; \
		docker exec $(CTR_UNIFIED) bash -lc 'rm -rf /tmp/armdeck-rootfs /tmp/armdeck-data-seed'; \
	fi
	rm -f $(REPO)/out/.tmp/ARMDECKSYS
	# 流式拼接：容器把整卡镜像字节流写到 stdout，直接管道给宿主机文件 + zstd，
	# 不在容器里生成 7.85G 的未压缩镜像（否则 Docker.raw 会把宿主盘吃满）。
	mkdir -p $(REPO)/out/armdeck
	docker exec $(CTR_UNIFIED) bash -lc 'ASSETS_DIR=/out/unified-assets IMG_SIZE=$(IMG_SIZE) STREAM=1 DATA_IMG=/work/out/.tmp/ARMDECK_DATA.img bash /work/scripts/make-sd-image-squashfs.sh' > $(REPO)/out/armdeck/armdeck-sd.img.zst \
		|| { rm -f $(REPO)/out/armdeck/armdeck-sd.img.zst; exit 1; }
	cd $(REPO)/out/armdeck && shasum -a 256 armdeck-sd.img.zst > armdeck-sd.img.zst.sha256
	# 中间件已经写入镜像，删掉释放空间（下次可重建）。
	rm -f $(REPO)/out/.tmp/ARMDECK_DATA.img
	rm -rf $(REPO)/out/.tmp/p2mnt

# 一站式：包产物 + 统一内核 + dtbs + initramfs + rootfs + 两分区 SD 镜像
unified: packages-extra kernel dtbs initramfs rootfs image

# 这些步骤有严格顺序（rootfs 必须在 image 之前完成），不要用 -j 并行。
.NOTPARALLEL: unified

sdcard:
	@test -n "$(DEV)" || { echo "用法: make sdcard DEV=/dev/disk4"; exit 1; }
	cd $(REPO) && bash scripts/write-sd-card.sh $(DEV)

clean:
	rm -f $(REPO)/out/*.zst
