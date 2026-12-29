#!/bin/sh
# ArmDeck 统一音频路由初始化。
#
# 不再为每个机型装一个 service：这里按 DTB model/compatible + 声卡名识别机器，
# 只应用本机存在的 ALSA 路由控件。新机器只需要在下面的 case 里加一条。
#
# 放在 alsa-restore 之后、显示管理器之前运行；声卡可能 probe 很晚，最多等 30 秒。

set -u

TAG="armdeck-audio"
log() { echo "$TAG: $*"; }

DT=/sys/firmware/devicetree/base
MODEL=""
COMPAT=""
[ -r "$DT/model" ] && MODEL=$(tr -d '\0' < "$DT/model" 2>/dev/null)
[ -r "$DT/compatible" ] && COMPAT=$(tr '\0' '\n' < "$DT/compatible" 2>/dev/null | tr '\n' ' ')

# ---------------------------------------------------------------------------
# QCOM：ADSP 必须在 rootfs 挂载、固件可见后再加载（原来独立的
# armdeck-qcom-audio.service 合并到这里）。MTK 分支不加载任何 QCOM 模块。
# ---------------------------------------------------------------------------
case "$COMPAT" in
*qcom,*)
	log "qcom: bringing up ADSP/audio"
	modprobe qcom_q6v5_pas || log "qcom: modprobe qcom_q6v5_pas failed"
	i=0
	while [ "$i" -lt 75 ]; do
		grep -q running /sys/class/remoteproc/remoteproc0/state 2>/dev/null && break
		sleep 0.2
		i=$((i + 1))
	done
	rstate=$(cat /sys/class/remoteproc/remoteproc0/state 2>/dev/null || echo unknown)
	log "qcom: remoteproc0=$rstate after $i wait(s)"
	# 等 ADSP 服务/固件注册完成后再加载声卡机驱动，沿用原 unit 的 3s 等待。
	sleep 3
	modprobe snd_soc_sc8280xp || log "qcom: modprobe snd_soc_sc8280xp failed"
	modprobe snd_soc_sm8250 || log "qcom: modprobe snd_soc_sm8250 failed"
	;;
esac

# ---------------------------------------------------------------------------
# 声卡
# ---------------------------------------------------------------------------
card_index_for() {
	awk -v pat="$1" '
		/^[[:space:]]*[0-9]+[[:space:]]*\[/ {
			if (index($0, pat) > 0) { print $1; exit }
		}' /proc/asound/cards 2>/dev/null
}

first_card() {
	awk '/^[[:space:]]*[0-9]+[[:space:]]*\[/ { print $1; exit }' /proc/asound/cards 2>/dev/null
}

card_line() {
	awk -v idx="$1" '
		/^[[:space:]]*[0-9]+[[:space:]]*\[/ {
			if ($1 == idx) { print; exit }
		}' /proc/asound/cards 2>/dev/null
}

CARD=""
i=0
while [ "$i" -lt 30 ]; do
	for pat in "AYN-Odin2" "SM8750-AYN" "Pocket Advance" "Air Mini" \
		"Thor Lite" "AirYPro" "PocketMax" "RetroidPocket" \
		"SM8650-APS2" "AYANEO Pocket" "SM8550-APS" "SM8750-KONKR"; do
		CARD=$(card_index_for "$pat")
		[ -n "$CARD" ] && break
	done
	[ -n "$CARD" ] && break
	CARD=$(first_card)
	[ -n "$CARD" ] && break
	sleep 1
	i=$((i + 1))
done

if [ -z "$CARD" ]; then
	log "no sound card after 30s, giving up"
	exit 0
fi

CARDNAME=$(card_line "$CARD")
log "card $CARD: $CARDNAME"

# ---------------------------------------------------------------------------
# 路由控件
# ---------------------------------------------------------------------------
cset() {
	amixer -c "$CARD" cset "name=$1" "$2" >/dev/null 2>&1
}

ctl_exists() {
	amixer -c "$CARD" scontrols 2>/dev/null | grep -qF "'$1'"
}

# 一组 "控件|值"
apply_group() {
	ok=0
	for spec in "$@"; do
		name=${spec%%|*}
		value=${spec#*|}
		if cset "$name" "$value"; then
			ok=$((ok + 1))
		else
			log "missing or denied: $name = $value"
		fi
	done
	[ "$ok" -gt 0 ]
}

apply_generic() {
	for name in \
		"PRIMARY_MI2S_RX Audio Mixer MultiMedia1" \
		"SECONDARY_MI2S_RX Audio Mixer MultiMedia1" \
		"Ext_Speaker_Amp Switch"
	do
		if cset "$name" on; then
			log "applied $name"
			return 0
		fi
	done
	if cset "I2S3_CH1 DL1_CH1" on && cset "I2S3_CH2 DL1_CH2" on; then
		log "applied I2S3 route group"
		return 0
	fi
	return 1
}

# ---------------------------------------------------------------------------
# 机器识别 + 路由表
# ---------------------------------------------------------------------------
MACHINE=generic
case "$CARDNAME $MODEL $COMPAT" in
	*"Thor Lite"*|*AirYPro*|*PocketMax*|*RetroidPocket*|*SM8650-APS2*|*"AYANEO Pocket"*|*SM8550-APS*|*SM8750-KONKR*)
		MACHINE=ucm ;;
	*"AYN-Odin2"*|*odin2portal*|*qcs8550*)
		MACHINE=odin2portal ;;
	*"SM8750-AYN"*|*odin3*|*sm8750*)
		MACHINE=odin3 ;;
	*"Pocket Advance"*)
		MACHINE=kpa ;;
	*"Air Mini"*)
		MACHINE=airmini ;;
esac

log "machine: $MACHINE (model: ${MODEL:-unknown})"

case "$MACHINE" in
	ucm)
		# 新机型使用 UCM2 + WirePlumber 路由，不再手工改 amixer。
		# New models use UCM2 + WirePlumber routing; skip manual amixer routes.
		log "machine: ucm (UCM2 managed), skip manual route"
		;;
	odin2portal)
		apply_group "PRIMARY_MI2S_RX Audio Mixer MultiMedia1|on" ||
			apply_generic
		;;
	odin3)
		# Odin3：AW88166 走 SECONDARY_MI2S 播放；内置麦走 WCD939x DMIC3
		# -> SWR2 TX SWR_INPUT6 -> lpass tx-macro DEC0/DEC1（两路都启用，
		# 让单声道麦同时填满 PipeWire/ALSA 的立体声 capture PCM）。
		# 不依赖 UCM：WirePlumber 对 SM8750-AYN 使用 pro-audio profile，
		# 必须在 alsa-restore 之后把整套 capture 路由重新打开。
		apply_group \
			"SECONDARY_MI2S_RX Audio Mixer MultiMedia1|on" \
			"MultiMedia3 Mixer TX_CODEC_DMA_TX_3|1" \
			"DMIC2 Switch|1" \
			"DMIC3_MIXER Switch|1" \
			"TX DEC0 MUX|SWR_MIC" \
			"TX SMIC MUX0|SWR_MIC6" \
			"TX_AIF1_CAP Mixer DEC0|1" \
			"TX_DEC0 Volume|100" \
			"TX DEC1 MUX|SWR_MIC" \
			"TX SMIC MUX1|SWR_MIC6" \
			"TX_AIF1_CAP Mixer DEC1|1" \
			"TX_DEC1 Volume|100" ||
			apply_generic
		;;
	kpa)
		# KPA：alsa-restore 会把 machine 驱动 probe 时打开的 I2S3 DL1 路由关掉；
		# 内置麦走 MT6359 AMIC AIN0 + MICBIAS0（mic-type = DCC），
		# FE Capture_1 (UL1/VUL12) -> ADDA Capture -> MT6359 AIF1TX。
		# 同时启用两路 UL1 到 ADDA_UL，让单声道麦填满立体声 capture PCM。
		apply_group \
			"I2S3_CH1 DL1_CH1|on" \
			"I2S3_CH2 DL1_CH2|on" \
			"I2S3_HD_Mux|Low_Jitter" \
			"UL1_CH1 ADDA_UL_CH1|on" \
			"UL1_CH2 ADDA_UL_CH2|on" \
			"MTKAIF_DMIC|0" \
			"UL_SRC_MUX|0" \
			"ADC_L_Mux|2" \
			"ADC_R_Mux|2" \
			"PGA_L_Mux|1" \
			"PGA_R_Mux|3" \
			"AIF Out Mux|0" \
			"MISO0_MUX|0" \
			"MISO1_MUX|1" \
			"PGA1 Volume|4" \
			"PGA2 Volume|4" ||
			apply_generic
		;;
	airmini)
		# Air Mini 走 MT6359 的 ADDA DL1 -> HP/Ext_Speaker_Amp，不走 I2S3。
		# alsa-restore 会在内核 apply_mixer 之后恢复旧状态，必须在这里
		# 重新打开播放和录音 FE/BE 连接，避免重启或录音后无声。
		apply_group \
			"ADDA_DL_CH1 DL1_CH1|on" \
			"ADDA_DL_CH2 DL1_CH1|on" \
			"ADDA_DL_CH2 DL1_CH2|on" \
			"DAC In Mux|0" \
			"HP Mux|2" \
			"LOL Mux|0" \
			"Ext_Speaker_Amp Switch|on" \
			"UL1_CH1 ADDA_UL_CH1|on" \
			"UL1_CH2 ADDA_UL_CH2|on" \
			"UL_SRC_MUX|0" \
			"MTKAIF_DMIC|0" \
			"ADC_L_Mux|2" \
			"ADC_R_Mux|2" \
			"PGA_L_Mux|1" \
			"PGA_R_Mux|3" \
			"AIF Out Mux|0" \
			"MISO0_MUX|0" \
			"MISO1_MUX|1" \
			"PGA1 Volume|4" \
			"PGA2 Volume|4" ||
			apply_generic
		;;
	*)
		apply_generic || log "no known audio route applied"
		;;
esac
