#!/usr/bin/env bash
set -euo pipefail
: "${RDIR:?RDIR not set}"
: "${ROOT_DIR:?ROOT_DIR not set}"
. "$ROOT_DIR/scripts/common.sh" 2>/dev/null || {
  log(){ echo "$*"; }; ok(){ :; }; warn(){ echo "WARN: $*" >&2; }; die(){ echo "$*" >&2; exit 1; }
}

SRC="$ROOT_DIR/packages/ibus-libpinyin"

# Steam 大屏中文键盘固定请求 IBus 引擎名 pinyin；覆盖发行版自带的 libpinyin 引擎，
# 增加 pinyin 别名与对应引擎描述。官方包其余文件由 packages-taiji.txt 安装。
# Steam Big Picture's Chinese keyboard requests the IBus engine name "pinyin";
# overlay the distro libpinyin engine with a pinyin alias and engine descriptor.
install -Dm755 "$SRC/files/ibus-engine-libpinyin" \
  "$RDIR/usr/lib/ibus-libpinyin/ibus-engine-libpinyin"
install -Dm644 "$SRC/files/default.xml" \
  "$RDIR/usr/share/ibus-libpinyin/default.xml"
ok "ibus-libpinyin pinyin alias installed"
