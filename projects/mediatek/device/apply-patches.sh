#!/usr/bin/env bash
# Apply the MediaTek kernel patch stack to a mainline 7.3 tree.
#
# Layout (all patches are -p1):
#
#   projects/mediatek/device/common/linux/*.patch        platform/SoC common
#   projects/mediatek/device/common/linux/dts/*.patch    common SoC DTS/DTSI
#   projects/mediatek/device/<model>/linux/*.patch       model-specific, non-DTS
#   projects/mediatek/device/<model>/linux/dts/*.patch   model-specific DTS
#
# Usage:
#   ./apply-patches.sh [kernel-dir]
#   MODELS="airmini kpa" ./apply-patches.sh [kernel-dir]
#   CHECK_ONLY=1 ./apply-patches.sh [kernel-dir]
#
# The script is idempotent: patches already applied are skipped, so it is
# safe to call before every incremental build.
set -euo pipefail

SELF="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$SELF/../../.." && pwd)"
KERNEL="${1:-$REPO/packages/linux/linux}"
CHECK_ONLY="${CHECK_ONLY:-0}"

[ -d "$KERNEL" ] || { echo "kernel dir not found: $KERNEL" >&2; exit 1; }

if command -v git >/dev/null 2>&1; then
	APPLIER=git
elif command -v patch >/dev/null 2>&1; then
	APPLIER=patch
else
	echo "need git or patch(1)" >&2
	exit 1
fi

# Models are directories next to common/.  MODELS can restrict the set.
if [ -n "${MODELS:-}" ]; then
	read -r -a MODEL_LIST <<<"$MODELS"
else
	MODEL_LIST=()
	for d in "$SELF"/*/; do
		[ -d "$d/linux" ] || continue
		name="$(basename "$d")"
		[ "$name" = common ] && continue
		MODEL_LIST+=("$name")
	done
fi

try_reverse() {
	if [ "$APPLIER" = git ]; then
		git -C "$KERNEL" apply --reverse --check "$1" >/dev/null 2>&1
	else
		patch -p1 -d "$KERNEL" --dry-run --reverse --silent --force \
			<"$1" >/dev/null 2>&1
	fi
}

try_forward() {
	if [ "$APPLIER" = git ]; then
		git -C "$KERNEL" apply --check "$1" >/dev/null 2>&1
	else
		patch -p1 -d "$KERNEL" --dry-run --silent --force \
			<"$1" >/dev/null 2>&1
	fi
}

do_apply() {
	if [ "$APPLIER" = git ]; then
		git -C "$KERNEL" apply "$1"
	else
		patch -p1 -d "$KERNEL" --silent --force <"$1"
	fi
}

apply_one() {
	local p="$1" rel
	rel="${p#"$SELF"/}"

	if try_reverse "$p"; then
		echo "skip (already applied): $rel"
		return 0
	fi

	if ! try_forward "$p"; then
		echo "ERROR: patch does not apply: $rel" >&2
		if [ "$APPLIER" = git ]; then
			git -C "$KERNEL" apply --check "$p" || true
		else
			patch -p1 -d "$KERNEL" --dry-run --force <"$p" || true
		fi
		return 1
	fi

	if [ "$CHECK_ONLY" = 1 ]; then
		echo "would apply: $rel"
		return 0
	fi

	echo "apply: $rel"
	do_apply "$p"
}

apply_dir() {
	local dir="$1" p
	[ -d "$dir" ] || return 0
	while IFS= read -r p; do
		apply_one "$p"
	done < <(find "$dir" -maxdepth 1 -type f -name '*.patch' | LC_ALL=C sort)
}

# DTS/DTSI are kept as complete files, not patches.  Copy them into the
# kernel tree before the build so make dtbs picks them up via the Makefile.
copy_dts() {
	local dir="$1" f
	[ -d "$dir" ] || return 0
	while IFS= read -r f; do
		cp -a "$f" "$KERNEL/arch/arm64/boot/dts/mediatek/"
	done < <(find "$dir" -maxdepth 1 -type f \( -name '*.dts' -o -name '*.dtsi' \) | LC_ALL=C sort)
}

echo "kernel patches: $KERNEL"
apply_dir "$SELF/common/linux"
apply_dir "$SELF/common/linux/dts"
copy_dts "$SELF/common/linux/dts"
for m in "${MODEL_LIST[@]}"; do
	apply_dir "$SELF/$m/linux"
	apply_dir "$SELF/$m/linux/dts"
	copy_dts "$SELF/$m/linux/dts"
done
echo "kernel patches: done"
