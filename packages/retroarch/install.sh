#!/usr/bin/env bash
set -euo pipefail
: "${RDIR:?RDIR not set}"
: "${ROOT_DIR:?ROOT_DIR not set}"
. "$ROOT_DIR/scripts/common.sh" 2>/dev/null || {
  log(){ echo "$*"; }; ok(){ :; }; warn(){ echo "WARN: $*" >&2; }; die(){ echo "$*" >&2; exit 1; }
}

# RetroArch config + controller database
# ---------------------------------------------------------------------------
RA_SRC="$ROOT_DIR/packages/retroarch"
RA_HOME="$RDIR/home/$TARGET_USER/.config/retroarch"
[[ -d "$RA_SRC" ]] || die "missing RetroArch config dir: $RA_SRC"
install -d -m 0755 "$RA_HOME/autoconfig/udev"
cp -f "$RA_SRC/retroarch.cfg" "$RA_HOME/retroarch.cfg"
cp -f "$RA_SRC/autoconfig/udev/"*.cfg "$RA_HOME/autoconfig/udev/"

RA_AUTOCFG_URL="https://codeload.github.com/libretro/retroarch-joypad-autoconfig/tar.gz/refs/heads/master"
RA_AUTOCFG_TAR="$CACHE/retroarch-joypad-autoconfig.tar.gz"
if [[ ! -f "$RA_AUTOCFG_TAR" ]]; then
  if curl -4 -fL --retry 3 -o "$RA_AUTOCFG_TAR.part" "$RA_AUTOCFG_URL"; then
    mv "$RA_AUTOCFG_TAR.part" "$RA_AUTOCFG_TAR"
  else
    rm -f "$RA_AUTOCFG_TAR.part"
    warn "RetroArch joypad autoconfig download failed; custom profiles only"
  fi
fi
if [[ -f "$RA_AUTOCFG_TAR" ]]; then
  RA_TMP="$(mktemp -d)"
  tar -xzf "$RA_AUTOCFG_TAR" -C "$RA_TMP" --wildcards '*/udev/*.cfg' 2>/dev/null || true
  find "$RA_TMP" -path '*/udev/*.cfg' -exec cp -n {} "$RA_HOME/autoconfig/udev/" \;
  rm -rf "$RA_TMP"
fi
chown -R "$KUID:$KGID" "$RDIR/home/$TARGET_USER" 2>/dev/null || true

# ---------------------------------------------------------------------------
# 预装核心 -> 用户可写目录
# RetroArch 在线下载核心要求 libretro_directory 可写，而系统核心在只读
# squashfs。首次启动由 oneshot 把核心复制到 ~/.config/retroarch/{cores,info}。
install -Dm755 "$RA_SRC/armdeck-retroarch-cores" \
  "$RDIR/usr/libexec/armdeck-retroarch-cores"
install -Dm644 "$RA_SRC/armdeck-retroarch-cores.service" \
  "$RDIR/etc/systemd/system/armdeck-retroarch-cores.service"

# 核心清单版本：镜像新增核心时，升级后会补拷缺失项（cp -n 不覆盖用户更新）。
install -d -m 0755 "$RDIR/usr/share/armdeck"
corever="$( { ls "$RDIR/usr/lib/libretro"/*.so 2>/dev/null || true; } | \
  sed 's|.*/||' | sort | sha256sum | cut -d' ' -f1 )"
[ -n "$corever" ] || corever=unknown
printf '%s\n' "$corever" > "$RDIR/usr/share/armdeck/retroarch-cores.version"

systemctl --root "$RDIR" enable armdeck-retroarch-cores.service 2>/dev/null || \
  warn "could not enable armdeck-retroarch-cores.service"
ok "retroarch cores will be seeded into the user dir on first boot"

# ---------------------------------------------------------------------------
