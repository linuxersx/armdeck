#!/usr/bin/env bash
# ArmDeck Switch Pro Controller (uhid) 守护进程。
# 读取物理手柄 evdev，发布 057E:2009 的 Switch Pro（hidraw），
# 带陀螺仪/加速度计、按键、震动；作为默认控制器后端。
# InputPlumber 仍保留，用于 xbox360/ps5 profile 与失败回退。
set -euo pipefail
: "${RDIR:?RDIR not set}"
: "${ROOT_DIR:?ROOT_DIR not set}"
. "$ROOT_DIR/scripts/common.sh" 2>/dev/null || {
  log(){ echo "$*"; }; ok(){ :; }; warn(){ echo "WARN: $*" >&2; }; die(){ echo "$*" >&2; exit 1; }
}

SRC="$ROOT_DIR/packages/switchp"

install -Dm755 "$SRC/prebuilt/armdeck-switchp" \
  "$RDIR/usr/libexec/armdeck-switchp"
install -Dm755 "$SRC/armdeck-switchp-cleanup" \
  "$RDIR/usr/libexec/armdeck-switchp-cleanup"
install -Dm644 "$SRC/armdeck-switchp.service" \
  "$RDIR/etc/systemd/system/armdeck-switchp.service"
install -Dm644 "$SRC/72-armdeck-switchp.rules" \
  "$RDIR/etc/udev/rules.d/72-armdeck-switchp.rules"

install -d -m 0755 "$RDIR/etc/modules-load.d"
printf 'uhid\nuinput\n' > "$RDIR/etc/modules-load.d/armdeck-switchp.conf"

# InputPlumber 与 switchp 都会 grab 物理手柄，只能留一个。
systemctl --root "$RDIR" disable inputplumber.service 2>/dev/null || true
systemctl --root "$RDIR" disable inputplumber-suspend.service 2>/dev/null || true

systemctl --root "$RDIR" enable armdeck-switchp.service 2>/dev/null || \
  warn "could not enable armdeck-switchp.service"

ok "armdeck-switchp installed (057e:2009)"
