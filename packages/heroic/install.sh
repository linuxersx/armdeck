#!/usr/bin/env bash
# 安装 Heroic Games Launcher（ARM64 原生 Electron）及桌面入口。
# Install Heroic Games Launcher (native ARM64 Electron) and its desktop entry.
set -euo pipefail
: "${RDIR:?RDIR not set}"
: "${ROOT_DIR:?ROOT_DIR not set}"
. "$ROOT_DIR/scripts/common.sh" 2>/dev/null || {
  log(){ echo "$*"; }; ok(){ :; }; warn(){ echo "WARN: $*" >&2; }; die(){ echo "$*" >&2; exit 1; }
}

DIR="$ROOT_DIR/packages/heroic"
APP_SRC="$DIR/out/app"
USER_HOME="$RDIR/home/$TARGET_USER"

[[ -x "$APP_SRC/heroic" ]] || die "missing $APP_SRC/heroic; run packages/heroic/build.sh first"
log "installing Heroic Games Launcher"
install -d -m 0755 "$USER_HOME/tools/heroic"
rm -rf "$USER_HOME/tools/heroic/app"
cp -a "$APP_SRC" "$USER_HOME/tools/heroic/app"
chown -R "$KUID:$KGID" "$USER_HOME/tools/heroic"

install -Dm755 "$DIR/armdeck-heroic" "$RDIR/usr/local/bin/armdeck-heroic"
install -d -m 0755 "$USER_HOME/.local/share/applications"
install -m 0644 "$DIR/heroic.desktop" "$USER_HOME/.local/share/applications/heroic.desktop"
chown "$KUID:$KGID" "$USER_HOME/.local/share/applications/heroic.desktop"
install -Dm644 "$DIR/heroic.png" "$RDIR/usr/share/icons/hicolor/256x256/apps/heroic.png"
install -Dm644 "$DIR/heroic.png" "$RDIR/usr/share/pixmaps/heroic.png"
ok "Heroic installed"
