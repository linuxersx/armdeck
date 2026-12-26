#!/usr/bin/env bash
# Refresh packages/minui/{payload,deploy,version} from the prebuilt MinUI tree
# in armdeck-experiments/minui. Only needed when you rebuild MinUI there.
#
#   MINUI_SRC=/path/to/armdeck-experiments/minui ./build.sh
set -euo pipefail
DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SRC="${MINUI_SRC:-$HOME/armdeck-experiments/minui}"

[[ -x "$SRC/out/minui.elf" ]] || { echo "missing $SRC/out/minui.elf (build MinUI first)" >&2; exit 1; }
[[ -d "$SRC/skeleton/SYSTEM/res" ]] || { echo "missing $SRC/skeleton/SYSTEM/res" >&2; exit 1; }

rm -rf "$DIR/payload"
mkdir -p "$DIR/payload/bin" "$DIR/payload/lib" "$DIR/payload/tools" "$DIR/payload/base" "$DIR/deploy"

cp "$SRC/out/minui.elf" "$SRC/out/minarch.elf" "$DIR/payload/bin/"
cp "$SRC/out/libmsettings.so" "$DIR/payload/lib/"
cp -a "$SRC/skeleton/SYSTEM/res" "$DIR/payload/res"
cp -a "$SRC/skeleton/SYSTEM/generic/paks" "$DIR/payload/paks"
cp -a "$SRC/out/tools/Clock.pak" "$SRC/out/tools/Input.pak" "$DIR/payload/tools/"
cp -a "$SRC/skeleton/BASE/." "$DIR/payload/base/"

cp "$SRC/deploy/generic/minui.desktop" \
   "$SRC/deploy/generic/99-minui-vtconsole.rules" \
   "$SRC/deploy/generic/minui-vtconsole.conf" \
   "$SRC/deploy/generic/minui-cpufreq.conf" "$DIR/deploy/"
sed 's/^export PLATFORM=.*/export PLATFORM=generic/' "$SRC/deploy/generic/minui-session" > "$DIR/deploy/minui-session"
chmod 755 "$DIR/deploy/minui-session"

V="$(sed -n '1p' "$SRC/out/version.txt" 2>/dev/null || true)"
[ -n "$V" ] || V="minui-$(date +%Y%m%d)-generic"
printf '%s\n' "$V" > "$DIR/version"

echo ">> refreshed packages/minui payload (version=$V)"
du -sh "$DIR/payload"
