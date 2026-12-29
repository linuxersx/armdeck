#!/usr/bin/env bash
# Snapdragon Sensor Core（ADSP 上的 IMU）用户态：
#   hexagonrpcd（预编译，FastRPC 服务）+ 每机型 SSC 配置 + armdeck-ssc.service
set -euo pipefail
: "${RDIR:?RDIR not set}"
: "${ROOT_DIR:?ROOT_DIR not set}"
. "$ROOT_DIR/scripts/common.sh" 2>/dev/null || {
  log(){ echo "$*"; }; ok(){ :; }; warn(){ echo "WARN: $*" >&2; }; die(){ echo "$*" >&2; exit 1; }
}

SRC="$ROOT_DIR/packages/armdeck-ssc"

[[ -x "$SRC/prebuilt/bin/hexagonrpcd" ]] || die "missing prebuilt hexagonrpcd"
[[ -f "$SRC/prebuilt/lib/libhexagonrpc.so.0.5" ]] || die "missing prebuilt libhexagonrpc"

install -Dm755 "$SRC/prebuilt/bin/hexagonrpcd" "$RDIR/usr/bin/hexagonrpcd"
install -Dm755 "$SRC/prebuilt/lib/libhexagonrpc.so.0.5" \
  "$RDIR/usr/lib/libhexagonrpc.so.0.5"
ln -sfn libhexagonrpc.so.0.5 "$RDIR/usr/lib/libhexagonrpc.so.0"

# 每机型 SSC 配置（来自 stock Android 的 sensors config + persist registry）。
# 没有数据包的机型跳过；服务端按 DTB 选择目录。
install -d -m 0755 "$RDIR/usr/share/armdeck/ssc"
for id in ayn-odin-2 ayn-odin-2-portal ayn-odin-3 ayn-odin-3-portal ayn-thor \
          ayaneo-pocket-ds ayaneo-pocket-s2 retroid-pocket-6 retroid-pocket-nova \
          konkr-pocket-fit; do
  f="$SRC/data/$id.tar.gz"
  [[ -f "$f" ]] || { warn "armdeck-ssc: no data for $id"; continue; }
  d="$RDIR/usr/share/armdeck/ssc/$id"
  rm -rf "$d"
  install -d -m 0755 "$d"
  tar -xzf "$f" -C "$d"
  # ADSP registry 对 mtime 敏感（Thor 上非 0 会 hang），统一归零。
  find "$d" -exec touch -h -d @0 {} + 2>/dev/null || true
done

install -Dm755 "$SRC/armdeck-ssc" "$RDIR/usr/libexec/armdeck-ssc"
install -Dm644 "$SRC/armdeck-ssc.service" \
  "$RDIR/etc/systemd/system/armdeck-ssc.service"
systemctl --root "$RDIR" enable armdeck-ssc.service 2>/dev/null || \
  warn "could not enable armdeck-ssc.service"

# 默认开启；用户可在 /etc/armdeck/gyro.conf 里写 ARMDECK_GYRO=0 关掉。
install -d -m 0755 "$RDIR/etc/armdeck"
GYRO_CONF="$RDIR/etc/armdeck/gyro.conf"
if [[ ! -f "$GYRO_CONF" ]]; then
  cat > "$GYRO_CONF" <<'EOF'
# Snapdragon Sensor Core (gyro/accelerometer) bring-up.
# Set to 0 to keep hexagonrpcd from attaching the sensors PD.
ARMDECK_GYRO=1
EOF
else
  # Migrate the old ARMADA_GYRO key while preserving the user's choice.
  if grep -q '^ARMADA_GYRO=' "$GYRO_CONF"; then
    old_val="$(sed -n 's/^ARMADA_GYRO=//p' "$GYRO_CONF" | tail -n 1)"
    sed -i '/^ARMADA_GYRO=/d' "$GYRO_CONF"
    if ! grep -q '^ARMDECK_GYRO=' "$GYRO_CONF"; then
      printf '\n# Snapdragon Sensor Core bring-up (0=off)\nARMDECK_GYRO=%s\n' \
        "${old_val:-1}" >> "$GYRO_CONF"
    fi
  fi
  if ! grep -q '^ARMDECK_GYRO=' "$GYRO_CONF"; then
    printf '\n# Snapdragon Sensor Core bring-up (0=off)\nARMDECK_GYRO=1\n' \
      >> "$GYRO_CONF"
  fi
fi

ok "armdeck-ssc installed (hexagonrpcd + SSC data)"
