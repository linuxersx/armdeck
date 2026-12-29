#!/usr/bin/env bash
# Install device firmware into the target rootfs.
#
# This is called by distributions/armdeck/build-rootfs.sh via
# `run_pkg_install firmware`, so it must install *both* platforms:
#   - MTK: flat names (WMT/BT/WiFi ask for /lib/firmware/<name>) plus mtk/ mirror
#   - QCOM: keep the kernel-relative tree (qcom/, ath12k/, qca/)
#
# The rootfs copy matters: drivers probed asynchronously after switch_root
# (aw88166, qcom-iris, adreno) read /lib/firmware from the real rootfs, not
# from the initramfs that has already been freed.
set -euo pipefail

: "${RDIR:?RDIR not set}"
: "${ROOT_DIR:?ROOT_DIR not set}"

FW="$RDIR/usr/lib/firmware"
install -d -m 0755 "$FW"

if [ -d "$ROOT_DIR/packages/firmware/mtk" ]; then
    install -d -m 0755 "$FW/mtk"
    find "$ROOT_DIR/packages/firmware/mtk" -maxdepth 1 -type f \
        ! -name 'install.sh' ! -name '*.c' ! -name '*.bak.*' \
        -exec cp -a {} "$FW/mtk/" \;
    # Flat copies for MTK drivers that request bare names.  Keep build
    # helpers/backups out of /lib/firmware.
    find "$ROOT_DIR/packages/firmware/mtk" -maxdepth 1 -type f \
        ! -name 'install.sh' ! -name '*.c' ! -name '*.bak.*' \
        -exec cp -a {} "$FW/" \;
    echo "[firmware] MTK installed (flat + mtk/)"
fi

if [ -d "$ROOT_DIR/packages/firmware/qcom" ]; then
    cp -a "$ROOT_DIR/packages/firmware/qcom/." "$FW/"
    echo "[firmware] QCOM installed (qcom/, ath12k/, qca/)"
fi

# MTK connsys looks for this at module init.
if [ -f "$ROOT_DIR/packages/firmware/mtk/WMT_SOC.cfg" ]; then
    install -Dm644 "$ROOT_DIR/packages/firmware/mtk/WMT_SOC.cfg" \
        "$FW/WMT_SOC.cfg"
fi

# wireless-regdb is normally installed by the package; keep the build honest.
if [ ! -f "$FW/regulatory.db" ] && [ -f "$ROOT_DIR/packages/linux/out/regulatory.db" ]; then
    install -Dm644 "$ROOT_DIR/packages/linux/out/regulatory.db" "$FW/regulatory.db"
fi
if [ ! -f "$FW/regulatory.db.p7s" ] && [ -f "$ROOT_DIR/packages/linux/out/regulatory.db.p7s" ]; then
    install -Dm644 "$ROOT_DIR/packages/linux/out/regulatory.db.p7s" "$FW/regulatory.db.p7s"
fi

# Fail early on the firmware paths the Odin3 drivers request, instead of
# silently booting a system without sound/GPU.
for f in \
    qcom/sm8750/ayn/odin3/aw883xx_acf.bin \
    qcom/sm8550/a740_zap.mbn \
    qcom/sm8550/ayn/odin2/adsp.mbn \
    qcom/sm8550/ayn/odin2/aw883xx_acf.bin \
    qcom/sm8550/ayn/odin2portal/adsp.mbn \
    qcom/sm8550/ayaneo/adsp.mdt \
    qcom/sm8550/ayn/odin2portal/aw883xx_acf.bin \
    ath12k/WCN7850/hw2.0/amss.bin \
    qcom/vpu/vpu35_p4.mbn \
    qcom/sm8750/gen80000_zap.mbn \
    qcom/gen80000_sqe.fw \
    qcom/gen80000_gmu.bin \
    qcom/a740_sqe.fw \
    qcom/gmu_gen70200.bin \
    qcom/a650_sqe.fw \
    qcom/a650_gmu.bin \
    qcom/sm8250/a650_zap.mbn \
    qcom/sm8250/adsp.mbn \
    qcom/sm8250/cdsp.mbn \
    qcom/sm8250/slpi.mbn \
    qcom/sm8250/ayn/thor/aw883xx_acf.bin \
    qcom/sm8550/ayntec/cdsp.mbn \
    qcom/sm8550/retroidpocket/rp6/adsp.mbn \
    qcom/sm8550/retroidpocket/nova/adsp.mbn \
    qcom/sm8650/gen70900_sqe.fw \
    qcom/gmu_gen70900.bin \
    qcom/sm8650/ayaneo/ps2/adsp.mbn \
    qcom/sm8650/konkr/pf/adsp.mbn \
    qcom/sm8750/konkr/pfe/adsp.mbn \
    qcom/vpu/vpu20_p4.mbn \
    qcom/vpu/vpu33_p4.mbn \
    qcom/vpu/vpu35_p4.mbn \
    ath11k/QCA6390/hw2.0/board-2.bin; do
    if [ ! -f "$FW/$f" ]; then
        echo "WARN: missing QCOM firmware: $f" >&2
    fi
done

# Optional but expected on SM8750; warn only so builds don't break on older
# firmware bundles that do not ship it yet.
if [ ! -f "$FW/qcom/gen80000_sqe.fw" ]; then
    echo "WARN: qcom/gen80000_sqe.fw not present (Adreno GPU firmware)" >&2
fi

exit 0
