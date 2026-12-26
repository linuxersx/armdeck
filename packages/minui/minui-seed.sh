#!/bin/sh
# Populate /home/<user>/minui from the read-only seed at /usr/share/minui.
#
# Runs on every boot (oneshot, before SDDM). It always ensures the writable
# directory tree exists, and (re)copies the program + resources only on first
# boot or when the seed version changes. User data (Roms/Saves/Bios/.userdata)
# is never overwritten.
set -eu

U="${MINUI_USER:-armdeck}"
UI="/home/$U/minui"
SEED="/usr/share/minui"

[ -d "$SEED" ] || exit 0

mkdir -p \
  "$UI/.system/generic/bin" "$UI/.system/generic/lib" \
  "$UI/.system/generic/paks" "$UI/.system/res" \
  "$UI/.userdata/generic/logs" "$UI/.userdata/shared/.minui" \
  "$UI/Tools/generic" "$UI/Roms" "$UI/Saves" "$UI/Bios"

sv="$(cat "$SEED/version" 2>/dev/null || echo unknown)"
uv="$(cat "$UI/.system/version" 2>/dev/null || echo none)"

if [ ! -x "$UI/.system/generic/bin/minui.elf" ] || [ "$sv" != "$uv" ]; then
    cp -a "$SEED/bin/."   "$UI/.system/generic/bin/"
    cp -a "$SEED/lib/."   "$UI/.system/generic/lib/"
    cp -a "$SEED/res/."   "$UI/.system/res/"
    cp -a "$SEED/paks/."  "$UI/.system/generic/paks/"
    cp -a "$SEED/tools/." "$UI/Tools/generic/"
    # Skeleton only fills missing entries; never clobber user Roms/Saves.
    cp -an "$SEED/base/." "$UI/" 2>/dev/null || true
    printf '%s\n' "$sv" > "$UI/.system/version"
    # Only chown when we (re)seeded; a recursive chown over a large ROM
    # collection on every boot would be slow.
    chown -R "$U:$U" "$UI" 2>/dev/null || true
fi

# RetroArch cores are system-wide; MinUI reads them from .system/<plat>/cores.
ln -sfn /usr/lib/libretro "$UI/.system/generic/cores"
exit 0
