#!/usr/bin/env bash
# 安装官方 Epic Games Launcher（x86_64 Preview AppDir）及桌面入口。
# 需要 packages/fex 提供 /usr/bin/FEX 与 Arch Linux RootFS。
# Install the official Epic Games Launcher (x86_64 Preview AppDir) and its
# desktop entry. Requires /usr/bin/FEX and Arch Linux RootFS from packages/fex.
set -euo pipefail
: "${RDIR:?RDIR not set}"
: "${ROOT_DIR:?ROOT_DIR not set}"
. "$ROOT_DIR/scripts/common.sh" 2>/dev/null || {
  log(){ echo "$*"; }; ok(){ :; }; warn(){ echo "WARN: $*" >&2; }; die(){ echo "$*" >&2; exit 1; }
}

DIR="$ROOT_DIR/packages/epic"
APP_SRC="$DIR/out/squashfs-root"
USER_HOME="$RDIR/home/$TARGET_USER"

[[ -x "$APP_SRC/AppRun" ]] || die "missing $APP_SRC/AppRun; run packages/epic/build.sh first"
[[ -x "$RDIR/usr/bin/FEX" ]] || warn "FEX not found in rootfs; install packages/fex before using Epic Launcher"
log "installing Epic Games Launcher (x86_64 via FEX)"
install -d -m 0755 "$USER_HOME/tools/epic"
rm -rf "$USER_HOME/tools/epic/squashfs-root"
cp -a "$APP_SRC" "$USER_HOME/tools/epic/squashfs-root"
chown -R "$KUID:$KGID" "$USER_HOME/tools/epic"

install -Dm755 "$DIR/armdeck-epic" "$RDIR/usr/local/bin/armdeck-epic"
install -d -m 0755 "$USER_HOME/.local/share/applications"
install -m 0644 "$DIR/epic-games-launcher.desktop" "$USER_HOME/.local/share/applications/epic-games-launcher.desktop"
chown "$KUID:$KGID" "$USER_HOME/.local/share/applications/epic-games-launcher.desktop"
install -Dm644 "$DIR/EpicGamesLauncher.png" "$RDIR/usr/share/icons/hicolor/256x256/apps/EpicGamesLauncher.png"
install -Dm644 "$DIR/EpicGamesLauncher.png" "$RDIR/usr/share/pixmaps/EpicGamesLauncher.png"
ok "Epic Games Launcher installed"
