#!/usr/bin/env bash
# Install the install-to-internal-storage GUI and its restricted root helper rule.
set -euo pipefail
: "${RDIR:?RDIR not set}"
: "${ROOT_DIR:?ROOT_DIR not set}"
. "$ROOT_DIR/scripts/common.sh" 2>/dev/null || {
  log(){ echo "$*"; }; ok(){ :; }; warn(){ echo "WARN: $*" >&2; }; die(){ echo "$*" >&2; exit 1; }
}

PKG="$(find "$ROOT_DIR/packages/armdeck-install-gui" -maxdepth 1 \
       -name 'armdeck-install-gui-*.pkg.tar.zst' | sort -V | tail -1)"
[[ -n "$PKG" ]] || die "missing armdeck-install-gui package"
log "installing ArmDeck install GUI: $(basename "$PKG")"
# armdeck-system 是用 install.sh 直接铺文件的，不进 pacman 数据库，
# 所以这里显式假定它已安装，否则 -U 会因为依赖无法解析而拒绝。
$PACMAN -U --needed --assume-installed armdeck-system "$PKG"

# The GUI runs as armdeck and calls /usr/local/bin/armdeck-install through
# sudo -n.  Keep the rule limited to the installer and reboot command.
install -d -m 0755 "$RDIR/etc/sudoers.d"
cat > "$RDIR/etc/sudoers.d/20-armdeck-install-gui" <<'SUDOERS'
%wheel ALL=(root) NOPASSWD: /usr/local/bin/armdeck-install
%wheel ALL=(root) NOPASSWD: /usr/bin/systemctl reboot
SUDOERS
chmod 0440 "$RDIR/etc/sudoers.d/20-armdeck-install-gui"

ok "armdeck-install-gui installed (sudo rule for wheel)"
