#!/usr/bin/env bash
# 生成预置 Steam ARM64 客户端 bundle。
#
# 在 aarch64 构建容器里运行。bundle 是 zstd tar，包含：
#   .local/share/Steam   客户端 + 运行时（不含用户数据/更新缓存）
#   .steam               兼容符号链接
#
# 产物：/work/packages/steam/core/steam-arm64-client.tar.zst
set -euo pipefail

ROOT="${ROOT:-/work}"
OUT="${OUT:-$ROOT/packages/steam/core/steam-arm64-client.tar.zst}"
STAGE="${STAGE:-/tmp/steam-bundle-home}"
RUNTIME_BASE="https://repo.steampowered.com/steamrt3c/images"
RUNTIME_VERSION_URL="${RUNTIME_BASE}/latest-public-stable.txt"
MANIFEST_URL="https://client-update.fastly.steamstatic.com/steam_client_publicbeta_linuxarm64"
CDN="https://client-update.steamstatic.com"

log() { echo ">> steam-bundle: $*"; }

rm -rf "$STAGE"
mkdir -p "$STAGE/.local/share" "$STAGE/.steam"
STEAM="$STAGE/.local/share/Steam"
mkdir -p "$STEAM"

log "下载运行时"
ver=$(curl -fsSL "$RUNTIME_VERSION_URL" | tr -d '[:space:]')
[ -n "$ver" ] || { echo "运行时版本为空" >&2; exit 1; }
curl -fL --retry 5 -o "$STAGE/runtime.tar.xz" \
    "${RUNTIME_BASE}/${ver}/steam-runtime-steamrt-arm64.tar.xz"
tar xf "$STAGE/runtime.tar.xz" -C "$STEAM"
rm -f "$STAGE/runtime.tar.xz"

log "下载客户端 manifest"
curl -fsSL "$MANIFEST_URL" -o "$STAGE/manifest.bin"
strings "$STAGE/manifest.bin" > "$STAGE/manifest.txt"
target=$(python3 - "$STAGE/manifest.txt" <<'PY'
import re, sys
data = open(sys.argv[1], "r", errors="ignore").read()
m = re.search(r'bins_linuxarm64_linuxarm64\.zip\.(?!vz\.)[^"\s]+', data)
print(m.group(0) if m else "")
PY
)
[ -n "$target" ] || { echo "无法从 manifest 解析客户端 zip" >&2; exit 1; }
log "客户端：$target"
curl -fL --retry 5 -o "$STAGE/client.zip" "${CDN}/${target}"
bsdtar -xf "$STAGE/client.zip" -C "$STEAM"
rm -f "$STAGE/client.zip"
chmod 0755 "$STEAM/steamrtarm64/steam"

# 运行时只带版本号 so，没有 soname 链接。只补目标系统缺失的库，
# 并排除 glibc/libGL/libdrm 等系统库。
log "建立运行时 soname 链接"
DEST="$STEAM/lib/aarch64-linux-gnu"
mkdir -p "$DEST"
ldconfig -p > "$STAGE/ldconfig.txt"
for d in "$STEAM"/steam-runtime-steamrt-arm64/steamrt3c_platform_*/files/lib/aarch64-linux-gnu \
         "$STEAM"/steam-runtime-steamrt-arm64/steamrt3c_platform_*/files/usr/lib/aarch64-linux-gnu; do
    [ -d "$d" ] || continue
    for f in "$d"/*.so*; do
        [ -f "$f" ] || continue
        soname=$(readelf -d "$f" 2>/dev/null | sed -n 's/.*SONAME.*\[\(.*\)\].*/\1/p' | head -1)
        [ -n "$soname" ] || continue
        [ -e "$DEST/$soname" ] && continue
        grep -qF "$soname " "$STAGE/ldconfig.txt" && continue
        ln -s "$f" "$DEST/$soname"
    done
done
for n in ld-linux-aarch64.so.1 libc.so.6 libm.so.6 libmvec.so.1 libpthread.so.0 \
         libdl.so.2 librt.so.1 libresolv.so.2 libnsl.so.1 libutil.so.1 \
         libanl.so.1 libcrypt.so.1 libcrypt.so.2 libgcc_s.so.1 libstdc++.so.6; do
    rm -f "$DEST/$n"
done
pulse=$(find "$STEAM"/steam-runtime-steamrt-arm64 -path '*/pulseaudio/libpulsecommon-16.1.so' | head -1)
[ -n "$pulse" ] && ln -sf "$pulse" "$DEST/libpulsecommon-16.1.so"

mkdir -p "$STEAM/package" "$STEAM/compatibilitytools.d"
printf 'publicbeta\n' > "$STEAM/package/beta"

# 客户端固定安装在 /home/armdeck，使用绝对链接，首启解包后即可解析。
ln -sfn /home/armdeck/.local/share/Steam "$STAGE/.steam/steam"
ln -sfn /home/armdeck/.local/share/Steam "$STAGE/.steam/root"
ln -sfn /home/armdeck/.local/share/Steam/linuxarm64 "$STAGE/.steam/sdkarm64"

# 绝不打包账号数据和更新缓存。
rm -rf "$STEAM/config" "$STEAM/userdata" "$STEAM/logs" "$STEAM/appcache" \
       "$STEAM/steamapps" "$STEAM/dumps"
rm -f "$STEAM/package/steam_client_metrics.bin"
rm -f "$STEAM"/package/*.zip* 2>/dev/null || true

log "打包 $OUT"
mkdir -p "$(dirname "$OUT")"
tar -C "$STAGE" -cf - .local/share/Steam .steam | zstd -3 -T0 -o "$OUT" -f
ls -lh "$OUT"
rm -rf "$STAGE"
