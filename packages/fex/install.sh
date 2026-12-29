#!/usr/bin/env bash
# 安装 FEX 2612.1（armv8.2）、Arch Linux RootFS 压缩包、默认配置与 FEX binfmt。
# Install FEX 2612.1 (armv8.2), the compressed Arch Linux RootFS, default
# config and the default FEX binfmt rules for x86_64 / i386.
set -euo pipefail
: "${RDIR:?RDIR not set}"
: "${ROOT_DIR:?ROOT_DIR not set}"
. "$ROOT_DIR/scripts/common.sh" 2>/dev/null || {
  log(){ echo "$*"; }; ok(){ :; }; warn(){ echo "WARN: $*" >&2; }; die(){ echo "$*" >&2; exit 1; }
}

DIR="$ROOT_DIR/packages/fex"
ASSET="$DIR/fex-2612.1-armv8.2.tar.xz"
ROOTFS_SQSH="$DIR/out/ArchLinux.sqsh"

[[ -f "$ASSET" ]] || die "missing $ASSET"
[[ -s "$ROOTFS_SQSH" ]] || {
  die "FEX RootFS squashfs not staged (missing $ROOTFS_SQSH); run packages/fex/build.sh or make fex-rootfs first"
}

log "installing FEX 2612.1: $(basename "$ASSET")"
tar --no-same-owner -xJf "$ASSET" -C "$RDIR"
chown -R 0:0 "$RDIR/usr/bin"/FEX* "$RDIR/usr/lib/aarch64-linux-gnu/fex-emu" \
  "$RDIR/usr/share/fex-emu" 2>/dev/null || true

# 默认 x86/x86_64 自动执行后端：FEX。
# 可通过 /usr/local/bin/armdeck-x86-backend 在 FEX / Box64 / off 间切换。
install -d -m 0755 "$RDIR/etc/binfmt.d"
cat > "$RDIR/etc/binfmt.d/armdeck-x86_64.conf" <<'EOF'
:FEX-x86_64:M:0:\x7fELF\x02\x01\x01\x00\x00\x00\x00\x00\x00\x00\x00\x00\x02\x00\x3e\x00:\xff\xff\xff\xff\xff\xfe\xfe\x00\x00\x00\x00\xff\xff\xff\xff\xff\xfe\xff\xff\xff:/usr/bin/FEX:POCF
EOF
cat > "$RDIR/etc/binfmt.d/armdeck-x86.conf" <<'EOF'
:FEX-x86:M:0:\x7fELF\x01\x01\x01\x00\x00\x00\x00\x00\x00\x00\x00\x00\x02\x00\x03\x00:\xff\xff\xff\xff\xff\xfe\xfe\x00\x00\x00\x00\xff\xff\xff\xff\xff\xfe\xff\xff\xff:/usr/bin/FEX:POCF
EOF
chmod 0644 "$RDIR/etc/binfmt.d/armdeck-x86_64.conf" "$RDIR/etc/binfmt.d/armdeck-x86.conf"

USER_HOME="$RDIR/home/$TARGET_USER"
CONF_DIR="$USER_HOME/.config/fex-emu"
install -d -m 0755 "$CONF_DIR"
printf '%s\n' '{"Config":{"RootFS":"ArchLinux"},"ThunksDB":{"GL":1,"Vulkan":1}}' > "$CONF_DIR/Config.json"
chmod 0644 "$CONF_DIR/Config.json"
chown -R "$KUID:$KGID" "$CONF_DIR"

# RootFS 压缩包放到只读 rootfs，首启（Steam 解包之后）由 service 解压到 home。
# Stage the compressed RootFS in rootfs; first boot unpacks it after Steam.
install -d -m 0755 "$RDIR/usr/share/fex-emu"
install -m 0644 "$ROOTFS_SQSH" "$RDIR/usr/share/fex-emu/ArchLinux.sqsh"

# Steam 自己下载的 FEX-Emu 兼容工具固定从 /usr/share/guestos/fex-mesa 读取 RootFS。
# 软链接在构建时预置，目标由首启解压创建；避免在 rootfs 中解压/重复 4.4GB 数据。
install -d -m 0755 "$RDIR/usr/share/guestos"
ln -sfn "../../../home/$TARGET_USER/.local/share/fex-emu/RootFS/ArchLinux" \
  "$RDIR/usr/share/guestos/fex-mesa"

# 首启解压需要 unsquashfs；从构建容器复制（目标 rootfs 已包含其依赖库）。
UNSQ_SRC=""
for p in /usr/sbin/unsquashfs /usr/bin/unsquashfs; do
    if [ -x "$p" ]; then UNSQ_SRC="$p"; break; fi
done
[[ -n "$UNSQ_SRC" ]] || die "unsquashfs not found in builder (install squashfs-tools)"
install -Dm755 "$UNSQ_SRC" "$RDIR/usr/libexec/fex-unsquashfs"

install -Dm755 "$DIR/armdeck-fex-unpack" "$RDIR/usr/libexec/armdeck-fex-unpack"
install -Dm644 "$DIR/armdeck-fex-unpack.service" \
  "$RDIR/etc/systemd/system/armdeck-fex-unpack.service"
install -d -m 0755 "$RDIR/var/lib/armdeck"
systemctl --root "$RDIR" enable armdeck-fex-unpack.service 2>/dev/null || \
  warn "could not enable armdeck-fex-unpack.service"

# 开启 FEX GL/Vulkan 库转发（Thunks），让 x86 游戏使用宿主机 ARM64 Mesa/Adreno GPU，
# 而不是在 FEX 里跑 x86 Mesa llvmpipe 软件渲染。
# 注意：Steam 启动 fex-compat-tool 时会显式传空的 STEAM_COMPAT_FEX_CONFIG，
# 所以这里的环境变量不能单独作为修复依据；真正的配置由
# armdeck-steam-session 通过 FEX_APP_CONFIG / FEX_APP_CONFIG_LOCATION 注入。
install -d -m 0755 "$RDIR/etc/environment.d"
cat > "$RDIR/etc/environment.d/90-armdeck-fex.conf" <<'EOF'
STEAM_COMPAT_FEX_CONFIG=ThunksDB_GL:1,ThunksDB_Vulkan:1
EOF
chmod 0644 "$RDIR/etc/environment.d/90-armdeck-fex.conf"

# ArmDeck 侧的 FEX ThunksDB：在 FEX 自带 ThunksDB.json 之外补充 /usr/lib/...
# 覆盖路径。Steam 的 FEX-Emu 兼容工具会更新自身目录，不能直接改它里面的文件；
# Arch RootFS 是非 multiarch 布局，FEX 生成的 /usr/lib64/... 覆盖路径匹配不上
# 实际加载的 /usr/lib/libGL.so.1 与 /usr/lib/libvulkan.so.1，会静默回退到 x86
# Mesa llvmpipe。这里随 rootfs 提供一份静态副本，由 Steam 会话注入。
install -d -m 0755 "$RDIR/usr/share/armdeck/fex"
install -m 0644 "$DIR/ThunksDB.json" "$RDIR/usr/share/armdeck/fex/ThunksDB.json"

ok "FEX installed (default x86 backend, RootFS unpacks on first boot)"
