#!/usr/bin/env bash
# 生成预置 Steam ARM64 客户端 bundle。
#
# 在 aarch64 构建容器里运行。bundle 是 zstd tar，包含：
#   .local/share/Steam   客户端 + 运行时（不含用户数据/更新缓存）
#   .steam               兼容符号链接
#
# 生成流程：
#   1. 下载 runtime tar 与 manifest 中的全部包（含 file 与 zipvz）到缓存；
#   2. 只用种子包 bins_linuxarm64_linuxarm64 引导出 steamrtarm64/steam；
#   3. 在容器内用 Xvfb + 本地 HTTP manifest feed 跑一次 Steam 首次启动，
#      让 Steam 自己按 manifest 安装所有组件（SDL3/codecs/webkit/steamrt 等）；
#   4. 清理日志/缓存后打包完整 Steam 目录。
#
# 产物：/work/packages/steam/core/steam-arm64-client.tar.zst
set -euo pipefail

ROOT="${ROOT:-/work}"
OUT="${OUT:-$ROOT/packages/steam/core/steam-arm64-client.tar.zst}"
STAGE="${STAGE:-/tmp/steam-bundle-home}"
CACHE="${PACKAGE_CACHE_DIR:-$ROOT/packages/steam/out/bundle-cache}"
RUNTIME_BASE="https://repo.steampowered.com/steamrt3c/images"
RUNTIME_VERSION_URL="${RUNTIME_BASE}/latest-public-stable.txt"

# 默认使用稳定的 ARM64 通道；可用环境变量覆盖。
MANIFEST_NAME="${STEAM_MANIFEST_NAME:-steam_client_linux_arm64_stable_linuxarm64}"
CLIENT_CHANNEL="${STEAM_CLIENT_CHANNEL:-linux_arm64_stable}"
BETA_FILE="${STEAM_BETA_FILE:-linux_arm64_stable}"
MANIFEST_URLS=(
    "https://client-update.queniuqe.com/${MANIFEST_NAME}"
    "https://client-update.fastly.steamstatic.com/${MANIFEST_NAME}"
    "https://client-update.steamstatic.com/${MANIFEST_NAME}"
)
# 优先使用 Steam 在国内的 CDN（CN country weight 100000），失败再回退官方源。
CDN_HOSTS=(
    "https://client-update.queniuqe.com"
    "https://media.st.dl.eccdnx.com/client"
    "https://client-update.steamstatic.com"
    "https://client-update.fastly.steamstatic.com"
)

# 目标 rootfs 已提供的库不能再被 Steam 运行时旧版本 symlink 覆盖，
# 否则系统工具/steamwebhelper 会加载旧 ABI（如 libpipewire、NSS）。
SYSTEM_SKIP_LIBS="
libasound.so.2 libpipewire-0.3.so.0
libnss3.so libnssutil3.so libnspr4.so libplc4.so libplds4.so libsmime3.so libssl3.so
libasyncns.so.0 libatk-1.0.so.0 libatk-bridge-2.0.so.0 libatspi.so.0
libavahi-client.so.3 libavahi-common.so.3 libbsd.so.0 libcairo-gobject.so.2 libcairo.so.2
libcups.so.2 libdatrie.so.1 libdconf.so.1 libdecor-0.so.0 libdouble-conversion.so.3
libepoxy.so.0 libevdev.so.2 libfontconfig.so.1 libfribidi.so.0 libgdk-3.so.0
libgdk_pixbuf-2.0.so.0 libgraphite2.so.3 libgtk-3.so.0 libgudev-1.0.so.0
libharfbuzz-gobject.so.0 libharfbuzz.so.0 libinput.so.10 libjson-glib-1.0.so.0
libmd4c.so.0 libmtdev.so.1 libnm.so.0 libogg.so.0 libopenal.so.1 libopus.so.0
libpango-1.0.so.0 libpangocairo-1.0.so.0 libpangoft2-1.0.so.0
libpulse-mainloop-glib.so.0 libpulse-simple.so.0 libpulse.so.0 libsamplerate.so.0
libSDL2-2.0.so.0 libSDL3.so.0 libsndfile.so.1 libthai.so.0 libtic.so.6 libtinfo.so.6
libutempter.so.0 libva-drm.so.2 libva-glx.so.2 libva.so.2 libva-wayland.so.2
libva-x11.so.2 libvdpau.so.1 libvorbisenc.so.2 libvorbis.so.0 libvulkan.so.1
libxcb-icccm.so.4 libxcb-image.so.0 libxcb-keysyms.so.1 libxcb-render-util.so.0
libxcb-util.so.1 libXcomposite.so.1 libXcursor.so.1 libXdamage.so.1 libXfixes.so.3
libXft.so.2 libXinerama.so.1 libXi.so.6 libxkbcommon.so.0 libxkbcommon-x11.so.0
libXss.so.1 libXtst.so.6 libXv.so.1
"

is_system_lib() {
    local p
    for p in $SYSTEM_SKIP_LIBS; do
        [ "$p" = "$1" ] && return 0
    done
    return 1
}

log() { echo ">> steam-bundle: $*"; }

# Steam CDN 偶发 TLS EOF；所有下载统一重试。
fetch_file() {
    local url=$1 out=$2 attempt
    for attempt in 1 2 3 4; do
        rm -f "$out"
        if curl --retry 2 --connect-timeout 15 -fLsS -o "$out" "$url"; then
            return 0
        fi
        log "下载失败，重试 ${attempt}/4：$(basename "$url")"
        sleep "$((attempt * 2))"
    done
    echo "download failed: $url" >&2
    return 1
}

fetch_any() {
    local out=$1 url
    shift
    for url in "$@"; do
        if fetch_file "$url" "$out"; then
            return 0
        fi
    done
    return 1
}

rm -rf "$STAGE"
mkdir -p "$STAGE/.local/share" "$STAGE/.steam" "$CACHE"
STEAM="$STAGE/.local/share/Steam"
mkdir -p "$STEAM"

log "下载运行时"
ver="${STEAM_RUNTIME_VERSION:-}"
if [ -z "$ver" ] && [ -s "$CACHE/runtime-version.txt" ]; then
    ver=$(tr -d '[:space:]' < "$CACHE/runtime-version.txt")
fi
if [ -z "$ver" ]; then
    cached_runtime=$(ls -t "$CACHE"/steam-runtime-steamrt-arm64-*.tar.xz 2>/dev/null | head -1 || true)
    if [ -n "$cached_runtime" ]; then
        ver=${cached_runtime##*steam-runtime-steamrt-arm64-}
        ver=${ver%.tar.xz}
    fi
fi
if [ -z "$ver" ]; then
    fetch_file "$RUNTIME_VERSION_URL" "$STAGE/runtime-version.txt"
    ver=$(tr -d '[:space:]' < "$STAGE/runtime-version.txt")
    [ -n "$ver" ] || { echo "运行时版本为空" >&2; exit 1; }
    printf '%s\n' "$ver" > "$CACHE/runtime-version.txt"
fi
runtime_tar="$CACHE/steam-runtime-steamrt-arm64-${ver}.tar.xz"
if [ ! -s "$runtime_tar" ]; then
    if ! fetch_file "${RUNTIME_BASE}/${ver}/steam-runtime-steamrt-arm64.tar.xz" \
        "$runtime_tar.tmp"; then
        echo "运行时下载失败（且无缓存）：$ver" >&2
        exit 1
    fi
    mv -f "$runtime_tar.tmp" "$runtime_tar"
    printf '%s\n' "$ver" > "$CACHE/runtime-version.txt"
fi
log "运行时版本：$ver（缓存：$runtime_tar）"

log "下载 manifest ($MANIFEST_NAME)"
fetch_any "$STAGE/manifest.txt" "${MANIFEST_URLS[@]}"

log "解析并下载 manifest 全部客户端包到缓存"
python3 - "$STAGE/manifest.txt" "$CACHE" "$STAGE/package-list.txt" "${CDN_HOSTS[@]}" <<'PY'
import hashlib
import pathlib
import re
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor

manifest_path = pathlib.Path(sys.argv[1])
cache = pathlib.Path(sys.argv[2])
list_path = pathlib.Path(sys.argv[3])
cdns = sys.argv[4:]
data = manifest_path.read_text(errors="ignore")

version = re.search(r'"version"\s+"(\d+)"', data)
print("manifest version:", version.group(1) if version else "unknown", flush=True)

entries = []
seen = set()
for match in re.finditer(
    r'"file"\s+"([^"]+)"\s+"size"\s+"\d+"\s+"sha2"\s+"([0-9a-f]{64})"', data
):
    entries.append((match.group(1), match.group(2)))
for match in re.finditer(
    r'"zipvz"\s+"([^"]+)"\s+"sha2vz"\s+"([0-9a-f]{64})"', data
):
    entries.append((match.group(1), match.group(2)))
clean = []
for name, digest in entries:
    if (name, digest) in seen:
        continue
    seen.add((name, digest))
    if not re.fullmatch(r'[a-zA-Z0-9_.-]+', name) or not re.fullmatch(r'[a-f0-9]{64}', digest):
        raise SystemExit(f"invalid manifest package: {name!r} sha256={digest!r}")
    clean.append((name, digest))
entries = clean

if not entries:
    raise SystemExit("manifest contains no packages")
if not any(e[0].startswith("bins_linuxarm64_linuxarm64.zip.") and ".zip.vz." not in e[0] for e in entries):
    raise SystemExit("manifest missing bins_linuxarm64_linuxarm64 seed package")

def sha256(path):
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()

def download(item):
    name, digest = item
    path = cache / name
    if path.is_file() and sha256(path) == digest:
        print("cached", name, flush=True)
        return name
    tmp = path.with_name(name + ".partial")
    for attempt in range(1, 9):
        tmp.unlink(missing_ok=True)
        base = cdns[(attempt - 1) % len(cdns)]
        result = subprocess.run(
            ["curl", "--retry", "2", "--connect-timeout", "15",
             "-fLsS", "-o", str(tmp), f"{base}/{name}"],
            check=False,
        )
        if result.returncode == 0 and tmp.is_file():
            break
        print(f"retry {attempt}/8 ({base}): {name}", flush=True)
        time.sleep(min(20, 2 * attempt))
    else:
        raise SystemExit(f"download failed: {name}")
    if sha256(tmp) != digest:
        tmp.unlink(missing_ok=True)
        raise SystemExit(f"sha256 mismatch: {name}")
    tmp.replace(path)
    print("verified", name, flush=True)
    return name

with ThreadPoolExecutor(max_workers=3) as pool:
    names = list(pool.map(download, entries))

list_path.write_text("\n".join(names) + "\n")
print(f"manifest packages ready: {len(names)}", flush=True)
PY

log "解压 runtime tar 与种子客户端"
tar -xJf "$runtime_tar" -C "$STEAM"

seed_zip=$(grep -E '^bins_linuxarm64_linuxarm64\.zip\.' "$STAGE/package-list.txt" | grep -v '\.zip\.vz\.' | head -1)
[ -n "$seed_zip" ] || { echo "找不到 seed 客户端 zip" >&2; exit 1; }
bsdtar -xf "$CACHE/$seed_zip" -C "$STEAM"
chmod 0755 "$STEAM/steamrtarm64/steam" 2>/dev/null || true

# 运行时 soname 链接：供 Steam 客户端在目标系统上找到随包携带的库。
DEST="$STEAM/lib/aarch64-linux-gnu"
mkdir -p "$DEST"
link_runtime_libs() {
    log "建立运行时 soname 链接"
    ldconfig -p > "$STAGE/ldconfig.txt"
    for d in "$STEAM"/steam-runtime-steamrt-arm64/steamrt3c_platform_*/files/lib/aarch64-linux-gnu \
             "$STEAM"/steam-runtime-steamrt-arm64/steamrt3c_platform_*/files/usr/lib/aarch64-linux-gnu; do
        [ -d "$d" ] || continue
        for f in "$d"/*.so*; do
            [ -f "$f" ] || continue
            soname=$(readelf -d "$f" 2>/dev/null | sed -n 's/.*SONAME.*\[\(.*\)\].*/\1/p' | head -1)
            [ -n "$soname" ] || continue
            [ -e "$DEST/$soname" ] && continue
            is_system_lib "$soname" && continue
            grep -qF "$soname " "$STAGE/ldconfig.txt" && continue
            ln -sfr "$f" "$DEST/$soname"
        done
    done
    for n in ld-linux-aarch64.so.1 libc.so.6 libm.so.6 libmvec.so.1 libpthread.so.0 \
             libdl.so.2 librt.so.1 libresolv.so.2 libnsl.so.1 libutil.so.1 \
             libanl.so.1 libcrypt.so.1 libcrypt.so.2 libgcc_s.so.1 libstdc++.so.6; do
        rm -f "$DEST/$n"
    done
    pulse=$(find "$STEAM"/steam-runtime-steamrt-arm64 -path '*/pulseaudio/libpulsecommon-16.1.so' | head -1)
    [ -n "$pulse" ] && ln -sfr "$pulse" "$DEST/libpulsecommon-16.1.so"
    # libibus 不在目标 rootfs 中，需要随 Steam 运行时提供。
    for pattern in libibus-1.0.so.5; do
        target=$(find "$STEAM"/steam-runtime-steamrt-arm64 -path "*/files/lib/aarch64-linux-gnu/${pattern}.*" -type f | sort | tail -n1)
        [ -n "$target" ] && ln -sfr "$target" "$DEST/$pattern"
    done
}
link_runtime_libs

# 准备本地 manifest feed：Steam 首次启动从 127.0.0.1 安装所有包。
FEED="$STAGE/feed"
mkdir -p "$FEED"
cp -f "$STAGE/manifest.txt" "$FEED/$MANIFEST_NAME"
while IFS= read -r pkg; do
    [ -n "$pkg" ] || continue
    ln -sfn "$CACHE/$pkg" "$FEED/$pkg"
done < "$STAGE/package-list.txt"

mkdir -p "$STEAM/package" "$STEAM/compatibilitytools.d"
printf '%s\n' "$BETA_FILE" > "$STEAM/package/beta"
cp -f "$STAGE/manifest.txt" "$STEAM/package/${MANIFEST_NAME}.manifest"

# 兼容符号链接（相对路径，解包到 /home/armdeck 后自动生效）。
ln -sfn ../.local/share/Steam "$STAGE/.steam/steam"
ln -sfn ../.local/share/Steam "$STAGE/.steam/root"
ln -sfn ../.local/share/Steam/linux32 "$STAGE/.steam/sdk32"
ln -sfn ../.local/share/Steam/linux64 "$STAGE/.steam/sdk64"
ln -sfn ../.local/share/Steam/linuxarm64 "$STAGE/.steam/sdkarm64"
ln -sfn ../.local/share/Steam/ubuntu12_32 "$STAGE/.steam/bin32"
ln -sfn ../.local/share/Steam/ubuntu12_64 "$STAGE/.steam/bin64"

# 首次启动 bootstrap：Xvfb + 本地 HTTP feed。
log "启动容器内 Steam 首次安装（Xvfb + 本地 feed）"
python3 -m http.server 8080 --bind 127.0.0.1 --directory "$FEED" \
    > "$STAGE/feed.log" 2>&1 &
FEED_PID=$!
Xvfb :99 -screen 0 1280x800x24 > "$STAGE/xvfb.log" 2>&1 &
XVFB_PID=$!
cleanup_bootstrap() {
    kill "$FEED_PID" "$XVFB_PID" 2>/dev/null || true
    wait "$FEED_PID" "$XVFB_PID" 2>/dev/null || true
}
trap cleanup_bootstrap EXIT
for _ in $(seq 1 50); do
    curl -fsS http://127.0.0.1:8080/ >/dev/null 2>&1 && break
    sleep 0.1
done
curl -fsS http://127.0.0.1:8080/ >/dev/null 2>&1 || { echo "本地 feed 未启动" >&2; exit 1; }
sleep 1

bootstrap_ok=0
for attempt in 1 2 3; do
    log "Steam bootstrap attempt ${attempt}/3"
    set +e
    timeout 240 env HOME="$STAGE" DISPLAY=:99 \
        LD_LIBRARY_PATH="$STEAM/steamrtarm64:$DEST" \
        "$STEAM/steamrtarm64/steam" \
        -overridepackageurl http://127.0.0.1:8080 \
        -steamdeck -clientbeta "$CLIENT_CHANNEL" -exitsteam \
        > "$STAGE/bootstrap-${attempt}.log" 2>&1
    rc=$?
    set -e
    if [ -f "$STEAM/package/${MANIFEST_NAME}.installed" ] \
        && [ -f "$STEAM/steamrtarm64/steamui.so" ] \
        && [ -f "$STEAM/steamrtarm64/libSDL3.so.0" ] \
        && [ -f "$STEAM/steamrtarm64/libavcodec.so.62" ]; then
        bootstrap_ok=1
        break
    fi
    log "bootstrap attempt ${attempt} incomplete (rc=${rc})"
    tail -20 "$STAGE/bootstrap-${attempt}.log" >&2 || true
done
cleanup_bootstrap
trap - EXIT
[ "$bootstrap_ok" = "1" ] || {
    echo "Steam bootstrap 未生成完整客户端" >&2
    exit 1
}

# 首次启动后补一遍 so 链接（避免 bootstrap 覆盖/新增运行时库）。
link_runtime_libs

# 清理首次启动产生的日志和用户缓存，保留 package manifest/installed。
log "清理临时日志/缓存"
rm -rf "$STEAM/logs" "$STEAM/userdata" "$STEAM/appcache" "$STEAM/dumps" \
       "$STEAM/steamapps" "$STEAM/config" "$STEAM/registry.vdf"
rm -f "$STEAM/package/steam_client_metrics.bin" \
      "$STEAM/package"/*.zip* \
      "$STEAM/ssfn"* \
      "$STAGE/.steam/registry.vdf" "$STAGE/.steam/steam.pid" "$STAGE/.steam/steam.token"
find "$STAGE" \( -name '*.log' -o -name '*.pid' -o -name '*.token' -o -name '*.crash' \) -delete 2>/dev/null || true
find "$STAGE" \( -type s -o -type p \) -delete 2>/dev/null || true
touch "$STEAM/.cef-enable-remote-debugging"

log "打包 $OUT"
mkdir -p "$(dirname "$OUT")"
tar --sort=name --owner=1000 --group=1000 --numeric-owner \
    -C "$STAGE" -cf - .local/share/Steam .steam | zstd -T0 -3 -o "$OUT" -f
ls -lh "$OUT"
rm -rf "$STAGE"
