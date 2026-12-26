#!/bin/bash
# armdeck-osp — Steam 存储界面的格式化入口（安全占位实现）。
#
# 为什么是占位而不是真格式化：本机内置存储 /dev/mmcblk0 上同时放着
#   * ESP              （FAT32 引导分区，含 GRUB / 内核 / initramfs）
#   * ARMDECK          （exFAT，只读系统镜像 ARMDECKSYS）
#   * ARMDECK_OVERLAY  （ext4，overlay 持久层，挂载点 /armdeck_root）
# 一旦误格就是整机变砖，必须在最底层就堵死。
#
# 本脚本对一切请求直接拒绝，让 Steam UI 拿到一个明确失败而不是 127（"命令不存在"会
# 被当成环境异常）。需要格式化 SD 卡时请手动操作（fdisk/parted + mkfs）。
set -u

# ---- 系统盘保护名单 --------------------------------------------------------
# 命中即拒绝，无论传了什么参数。
PROTECTED_DISKS=(/dev/mmcblk0)
PROTECTED_LABELS=(ARMDECK ESP ARMDECKSYS ARMDECK_OVERLAY)

dev=""
args=("$@")
for ((i = 0; i < ${#args[@]}; i++)); do
  case "${args[i]}" in
    --device) dev="${args[i+1]:-}" ;;
    --device=*) dev="${args[i]#--device=}" ;;
  esac
done

if [ -n "$dev" ]; then
  real="$(readlink -f "$dev" 2>/dev/null || printf '%s' "$dev")"
  # 归一化分区名 -> 整盘名：/dev/mmcblk0p1 -> /dev/mmcblk0、/dev/sda1 -> /dev/sda
  disk="$(printf '%s' "$real" | sed -E 's|(p[0-9]+|[0-9]+)$||')"
  for p in "${PROTECTED_DISKS[@]}"; do
    if [ "$disk" = "$p" ]; then
      echo "format-device: 拒绝：$dev 属于受保护的系统盘（$p），不进行格式化。" >&2
      exit 1
    fi
  done
fi

for lbl in "${PROTECTED_LABELS[@]}"; do
  if [ -e "/dev/disk/by-label/${lbl}" ]; then
    echo "format-device: 检测到受保护分区 LABEL=${lbl}，拒绝任何格式化操作。" >&2
    exit 1
  fi
done

echo "format-device: armdeck-osp 未启用通过 Steam 界面格式化存储。" >&2
echo "  为保护内置系统盘（/dev/mmcblk0：ESP / ARMDECK / ARMDECK_OVERLAY），本操作一律拒绝。" >&2
echo "  如需格式化 SD 卡，请手动执行 fdisk/parted + mkfs。" >&2
exit 1
