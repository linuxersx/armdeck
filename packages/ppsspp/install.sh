#!/usr/bin/env bash
set -euo pipefail
: "${RDIR:?RDIR not set}"
: "${ROOT_DIR:?ROOT_DIR not set}"
. "$ROOT_DIR/scripts/common.sh" 2>/dev/null || {
  log(){ echo "$*"; }; ok(){ :; }; warn(){ echo "WARN: $*" >&2; }; die(){ echo "$*" >&2; exit 1; }
}

# 官方 ppsspp 包的 PPSSPPSDL 在编译时没有找到 fontconfig，
# Linux 非 fontconfig 构建下 CJK 字符会直接画成方块。
# 这里用 packages/ppsspp/out/PPSSPPSDL 覆盖成启用了
# USE_SDL2_TTF_FONTCONFIG 的构建（同一版本 1.20.4）。
SRC="$ROOT_DIR/packages/ppsspp/out/PPSSPPSDL"
[[ -f "$SRC" ]] || die "missing fontconfig-enabled PPSSPPSDL: $SRC"

install -Dm755 "$SRC" "$RDIR/usr/bin/PPSSPPSDL"
ok "PPSSPP (fontconfig-enabled) installed"
