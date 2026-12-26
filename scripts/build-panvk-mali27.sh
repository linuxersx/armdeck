#!/usr/bin/env bash
# Build JimVulkan/mali-panvk as a Linux (panfrost-kmod) PanVK ICD.
#
# The upstream project targets Android + Arm kbase, but its tree is a full
# Mesa 27.0.0-devel and keeps the mainline panfrost/panthor kmod backends.
# Here we only build the Vulkan driver for Linux/Wayland, with the Android
# gralloc backend disabled, so it can be tested on MT6785 (Mali-G76).
#
# The fork trims a few directories that only Linux builds need. This script
# restores them from upstream Mesa main:
#   - src/loader                    (wayland WSI helper + libloader)
#   - include/vulkan/vulkan_*.h     (wayland/display WSI headers)
# and adapts one renamed wayland protocol key.
#
# Run inside panvk27-builder (aarch64 Arch Linux ARM), with network/proxy.
# Output: /out/panvk27/libvulkan_panfrost.so + panfrost_icd.aarch64.json
set -euo pipefail

REPO_URL="${REPO_URL:-https://github.com/JimVulkan/mali-panvk.git}"
MESA_URL="${MESA_URL:-https://gitlab.freedesktop.org/mesa/mesa/-/archive/main/mesa-main.tar.gz}"
SRC="${SRC:-/work/mali-panvk}"
BUILD="${BUILD:-$SRC/build-linux}"
OUT="${OUT:-/out/panvk27}"
CACHE="${CACHE:-/work/mesa-main.tar.gz}"

if [ ! -d "$SRC/.git" ]; then
    echo ">> cloning $REPO_URL"
    git clone --depth 1 "$REPO_URL" "$SRC"
fi
cd "$SRC"

# --- restore Linux-only parts trimmed from the fork --------------------------
if [ ! -f "$SRC/.armdeck-linux-patched" ]; then
    if [ ! -f "$CACHE" ]; then
        echo ">> downloading upstream Mesa main (loader + Vulkan headers)"
        curl -4 -fL --retry 3 --max-time 1800 -o "$CACHE.part" "$MESA_URL"
        mv "$CACHE.part" "$CACHE"
    fi
    TMP="$(mktemp -d)"
    tar -xzf "$CACHE" -C "$TMP" mesa-main/src/loader mesa-main/include/vulkan

    if [ ! -d src/loader ]; then
        cp -a "$TMP/mesa-main/src/loader" src/
    fi
    for f in "$TMP"/mesa-main/include/vulkan/*; do
        b="$(basename "$f")"
        [ -e "include/vulkan/$b" ] || cp -a "$f" "include/vulkan/$b"
    done

    # Mesa main renamed this protocol key; the fork's WSI uses the old name.
    python3 - <<'PY'
p = "src/loader/meson.build"
s = open(p).read()
if "linux-dmabuf-unstable-v1" not in s:
    anchor = """  foreach name, xml : wp_protos
    wp_files += {name : mod_wl.scan_xml(xml, include_core_only : false)}
  endforeach"""
    add = anchor + """
  # Mesa main renamed this key; the panvk WSI in this tree still uses the old name.
  wp_files += {'linux-dmabuf-unstable-v1' : wp_files['linux-dmabuf-v1']}"""
    assert anchor in s, "loader meson anchor not found"
    open(p, "w").write(s.replace(anchor, add))
PY
    sed -i 's/linux-dmabuf-unstable-v1-client-protocol\.h/linux-dmabuf-v1-client-protocol.h/g' \
        src/vulkan/wsi/wsi_common_wayland.c

    rm -rf "$TMP"
    touch "$SRC/.armdeck-linux-patched"
fi

# --- Bifrost / Wayland WSI fixes --------------------------------------------
# Idempotent: each patch checks for its marker first.
python3 - <<'PY'
def patch(path, old, new, marker):
    s = open(path).read()
    if marker in s:
        return
    assert old in s, f"anchor not found in {path}"
    open(path, "w").write(s.replace(old, new))
    print(f"patched {path}")

# 1. Compositors without linux-dmabuf must be able to use wl_shm.
patch(
    "src/panfrost/vulkan/panvk_wsi.c",
    "   physical_device->wsi_device.supports_modifiers = true;",
    "   /* Allow CPU-image presentation (wl_shm) when the compositor has no linux-dmabuf. */\n"
    "   physical_device->wsi_device.wl_sw_fallback = true;\n"
    "   /* Bifrost: some explicit modifiers exposed by the fork are rejected by\n"
    "    * panvk_image_can_use_mod() for WSI usage; advertise linear only for now. */\n"
    "   physical_device->wsi_device.supports_modifiers = false;",
    "wl_sw_fallback = true",
)

# 2. The fork substitutes null descriptors with dummy resources, but the
#    size/levels/samples lowering still asserted. gamescope calls textureSize.
p = "src/panfrost/vulkan/panvk_vX_nir_lower_descriptors.c"
s = open(p).read()
old = ("   /* TODO/Bifrost: Null descriptors */\n"
       "   assert(PAN_ARCH < 9 && !ctx->null_descriptor_support);\n")
new = ("   /* Bifrost null descriptors are substituted with internal dummy resources (see\n"
       "    * panvk_device.h null_descs), so sizes/levels/samples are well defined here. */\n")
if "dummy resources" not in s:
    assert s.count(old) == 3
    open(p, "w").write(s.replace(old, new))
    print(f"patched {p}")
PY

# --- build -------------------------------------------------------------------
if [ -d "$BUILD" ]; then
    echo ">> reusing $BUILD (delete it to reconfigure)"
else
    echo ">> meson setup"
    meson setup "$BUILD" \
        -Dbuildtype=release \
        -Dstrip=true \
        -Dmesa-clc=enabled \
        -Dprecomp-compiler=enabled \
        -Dvulkan-drivers=panfrost \
        -Dgallium-drivers= \
        -Dplatforms=wayland \
        -Dllvm=enabled \
        -Dshared-llvm=enabled \
        -Dgles1=disabled \
        -Dgles2=disabled \
        -Degl=disabled \
        -Dglx=disabled \
        -Dgbm=disabled \
        -Dtools= \
        -Dvideo-codecs=
fi

echo ">> ninja"
ninja -C "$BUILD"

mkdir -p "$OUT"
cp -f "$BUILD/src/panfrost/vulkan/libvulkan_panfrost.so" "$OUT/"
cat > "$OUT/panfrost_icd.aarch64.json" <<'EOF'
{
    "file_format_version": "1.0.0",
    "ICD": {
        "library_path": "/usr/lib/libvulkan_panfrost.so",
        "api_version": "1.4.0"
    }
}
EOF

echo ">> output:"
ls -lh "$OUT"
