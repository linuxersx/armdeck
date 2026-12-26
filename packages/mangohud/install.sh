#!/usr/bin/env bash
# MangoHud 0.8.4 + ArmDeck local patches, built with mangoapp/mangohudctl.
set -euo pipefail
: "${RDIR:?RDIR not set}"
: "${ROOT_DIR:?ROOT_DIR not set}"

SRC="$ROOT_DIR/packages/mangohud/prebuilt"

install -Dm755 "$SRC/stage/usr/bin/mangoapp" "$RDIR/usr/bin/mangoapp"
install -Dm755 "$SRC/stage/usr/bin/mangohud" "$RDIR/usr/bin/mangohud"
install -Dm755 "$SRC/stage/usr/bin/mangohudctl" "$RDIR/usr/bin/mangohudctl"
install -Dm755 "$SRC/stage/usr/lib/mangohud/libMangoHud.so" \
  "$RDIR/usr/lib/mangohud/libMangoHud.so"
install -Dm755 "$SRC/stage/usr/lib/mangohud/libMangoHud_opengl.so" \
  "$RDIR/usr/lib/mangohud/libMangoHud_opengl.so"
install -Dm755 "$SRC/stage/usr/lib/mangohud/libMangoHud_shim.so" \
  "$RDIR/usr/lib/mangohud/libMangoHud_shim.so"
install -Dm644 "$SRC/stage/usr/share/vulkan/implicit_layer.d/MangoHud.aarch64.json" \
  "$RDIR/usr/share/vulkan/implicit_layer.d/MangoHud.aarch64.json"

# glfw is in packages-taiji.txt for fresh builds; keep a copy as fallback when
# updating an older rootfs that predates that package entry.
if [[ ! -e "$RDIR/usr/lib/libglfw.so.3" ]]; then
  install -Dm755 "$SRC/libglfw.so.3" "$RDIR/usr/lib/libglfw.so.3"
fi

echo "armdeck-mangohud installed (mangoapp)"
