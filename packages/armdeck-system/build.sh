#!/usr/bin/env bash
# Build the small static raw-reboot helper used by armdeck-reboot-target.
#
# The helper is needed on Qualcomm (ABL reads the RESTART2 argument) and in
# the initramfs (no systemctl).  It is aarch64-only (all ArmDeck devices).
set -euo pipefail

DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SRC="$DIR/armdeck-reboot-syscall.c"
OUT="$DIR/armdeck-reboot-syscall"

CTR="${CTR:-}"
if [ -z "$CTR" ]; then
	for c in armdeck-unified-builder taiji-rootfs-builder kernel-builder-mtkqcom; do
		if [ "$(docker inspect -f '{{.State.Running}}' "$c" 2>/dev/null || true)" = "true" ]; then
			CTR="$c"
			break
		fi
	done
fi
[ -n "$CTR" ] || {
	echo "no aarch64 builder container found; set CTR=<name>" >&2
	exit 1
}

docker cp "$SRC" "$CTR:/tmp/armdeck-reboot-syscall.c" >/dev/null
docker exec "$CTR" bash -lc \
	'gcc -O2 -static -s -o /tmp/armdeck-reboot-syscall /tmp/armdeck-reboot-syscall.c'
docker cp "$CTR:/tmp/armdeck-reboot-syscall" "$OUT" >/dev/null
chmod 0755 "$OUT"
echo ">> $OUT"
file "$OUT" 2>/dev/null || true

# 在线更新后端：同一个静态二进制同时供 rootfs 与 initramfs 使用。
# Online update backend: one static binary shared by rootfs and initramfs.
USRC="$DIR/../../tools/armdeck-update.c"
UOUT="$DIR/armdeck-update"
docker cp "$USRC" "$CTR:/tmp/armdeck-update.c" >/dev/null
docker exec "$CTR" bash -lc \
	'gcc -O2 -static -s -o /tmp/armdeck-update /tmp/armdeck-update.c'
docker cp "$CTR:/tmp/armdeck-update" "$UOUT" >/dev/null
chmod 0755 "$UOUT"
echo ">> $UOUT"
file "$UOUT" 2>/dev/null || true
