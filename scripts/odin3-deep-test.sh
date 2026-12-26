#!/usr/bin/env bash
# Odin3 deep 休眠测试（Steam 大屏会话）
#
# 用法:
#   scripts/odin3-deep-test.sh check
#   scripts/odin3-deep-test.sh rtc [--rtc 20] [--delay 0] [--trigger script|manual] [--keep-enabled]
#   scripts/odin3-deep-test.sh powerkey [--rtc 120] [--delay 0] [--trigger script|manual] [--keep-enabled]
#
# 说明:
# - 默认不修改亮度；如需固定亮度可用 BRIGHTNESS=300 环境变量。
# - 会临时移走 /var/lib/armdeck/native-bad 以允许 native deep；
#   成功/失败后会按原状态恢复（--keep-enabled 成功时保留 native-bad 清除）。
# - 兜底 RTC 直接通过 rtcwake 预先写入 /sys/class/rtc/rtc0/wakealarm，
#   不修改 /etc/armdeck/powerd.conf。
# - 支持在主机上通过 adb 运行；ADB_DEV 可改设备序列号。

set -u

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DEVICE="${ADB_DEV:-ayn-odin-3}"
LOG_DIR="${LOG_DIR:-$ROOT/out/deep-test}"

MODE=""
RTC_SEC=""
TRIGGER="script"
DELAY=0
KEEP_ENABLED=0
SETTLE="${SETTLE:-8}"
WAIT_STEAM="${WAIT_STEAM:-180}"
WAIT_TIMEOUT_OVERRIDE=""
START_TIMEOUT_OVERRIDE=""

usage() {
    sed -n '2,/^$/p' "$0" | sed 's/^# \{0,1\}//'
}

log() { printf '[%s] %s\n' "$(date '+%H:%M:%S')" "$*"; }
warn() { log "WARN: $*"; }
fail() { log "FAIL: $*"; exit 1; }

# 给每条 adb 命令加超时，避免休眠切换期间卡死脚本（macOS 没有 timeout(1)）
with_timeout() {
    local sec="$1"
    shift
    if command -v perl >/dev/null 2>&1; then
        perl -e 'alarm shift; exec @ARGV' "$sec" "$@"
    else
        "$@"
    fi
}

# 设备 shell（stderr 不污染输出，去掉 CR）
dev_sh() {
    with_timeout "${DEV_TIMEOUT:-10}" adb -s "$DEVICE" shell "$1" 2>/dev/null | tr -d '\r' || true
}

dev_q() {
    dev_sh "$1" >/dev/null 2>&1
}

device_state() {
    with_timeout 4 adb -s "$DEVICE" get-state 2>/dev/null | tr -d '\r' || true
}

device_online() {
    [ "$(device_state)" = "device" ]
}

status_text() {
    dev_sh 'armdeck-powerd status 2>/dev/null || true'
}

status_get() {
    status_text | awk -F= -v k="$1" '$1 == k { print $2; exit }'
}

irq_count() {
    local name="$1"
    dev_sh "awk '/${name}/ { for (i=2; i<=NF; i++) if (\$i ~ /^[0-9]+\$/) s += \$i; print s + 0 }' /proc/interrupts"
}

success_count() {
    dev_sh "awk '/^success:/ { print \$2 }' /sys/kernel/debug/suspend_stats 2>/dev/null"
}

brightness_path() {
    dev_sh 'for d in /sys/class/backlight/*; do [ -e "$d/brightness" ] && { echo "$d/brightness"; exit; }; done'
}

set_brightness_optional() {
    [ -n "${BRIGHTNESS:-}" ] || return 0
    local bl
    bl="$(brightness_path)"
    [ -n "$bl" ] || { warn "未找到 backlight"; return 1; }
    dev_q "echo '$BRIGHTNESS' > '$bl'"
    log "brightness -> $BRIGHTNESS ($bl)"
}

clear_rtc_alarm() {
    dev_q 'rtcwake -m disable >/dev/null 2>&1; printf 0 > /sys/class/rtc/rtc0/wakealarm 2>/dev/null || true'
}

restore_native_bad() {
    HAD_BAD="${HAD_BAD:-0}"
    if [ "$KEEP_ENABLED" = 1 ] && [ "${TEST_OK:-0}" = 1 ]; then
        dev_q 'rm -f /var/lib/armdeck/native-bad'
        log "keep-enabled: /var/lib/armdeck/native-bad 保持清除"
        return 0
    fi
    if [ "$HAD_BAD" = 1 ]; then
        dev_q 'echo 1 > /var/lib/armdeck/native-bad'
        log "恢复 /var/lib/armdeck/native-bad=1"
    else
        dev_q 'rm -f /var/lib/armdeck/native-bad'
        log "恢复：测试前无 native-bad，已删除"
    fi
}

need_adb() {
    if ! device_online; then
        fail "adb 设备不可用: ${DEVICE}（adb devices 检查连接）"
    fi
}

wait_steam() {
    local deadline=$((SECONDS + WAIT_STEAM))
    local st
    while (( SECONDS < deadline )); do
        st="$(status_get session)"
        if [ "$st" = "steam" ] &&
           dev_q 'pgrep -x steam >/dev/null 2>&1 && pgrep -x steamwebhelper >/dev/null 2>&1'; then
            log "Steam 大屏会话已就绪（session=steam），稳定等待 ${SETTLE}s"
            sleep "$SETTLE"
            st="$(status_get session)"
            if [ "$st" = "steam" ]; then
                return 0
            fi
        fi
        sleep 2
    done
    fail "等待 Steam 大屏会话超时（当前 session=${st:-unknown}）"
}

do_check() {
    need_adb
    local boot_id uname_ver uptime_text status bl brightness mem_sleep markers alarm pwr irq rtc_irq success steam_pids
    boot_id="$(dev_sh 'cat /proc/sys/kernel/random/boot_id')"
    uname_ver="$(dev_sh 'uname -srv')"
    uptime_text="$(dev_sh 'cut -d" " -f1 /proc/uptime')"
    status="$(status_text)"
    bl="$(brightness_path)"
    brightness="$(dev_sh "cat '$bl' 2>/dev/null")"
    mem_sleep="$(dev_sh 'cat /sys/power/mem_sleep')"
    markers="$(dev_sh 'ls -l /var/lib/armdeck/native-* 2>/dev/null || true')"
    alarm="$(dev_sh 'cat /sys/class/rtc/rtc0/wakealarm 2>/dev/null')"
    pwr="$(irq_count pmic_pwrkey)"
    rtc_irq="$(irq_count pm8xxx_rtc_alarm)"
    success="$(success_count)"
    steam_pids="$(dev_sh 'pgrep -x steam 2>/dev/null | tr "\n" " "')"

    echo "device:     $DEVICE ($(device_state))"
    echo "kernel:     $uname_ver"
    echo "boot_id:    $boot_id"
    echo "uptime:     ${uptime_text}s"
    echo "session:    ${steam_pids:+steam pids=$steam_pids}"
    echo "backlight:  ${bl:-?} (${brightness:-?})"
    echo "mem_sleep:  $mem_sleep"
    echo "suspend:    success=${success:-?} pwrkey_irq=${pwr:-?} rtc_alarm_irq=${rtc_irq:-?}"
    echo "wakealarm:  ${alarm:-<empty>}"
    echo "--- armdeck-powerd status ---"
    printf '%s\n' "$status"
    echo "--- /var/lib/armdeck/native-* ---"
    printf '%s\n' "$markers"
    echo "--- deep.log tail ---"
    dev_sh 'tail -20 /var/lib/armdeck/deep.log 2>/dev/null || true'
}

prepare_state() {
    need_adb
    wait_steam

    local pending
    pending="$(dev_sh 'test -e /var/lib/armdeck/native-pending && echo yes || echo no')"
    if [ "$pending" = "yes" ]; then
        fail "发现残留 /var/lib/armdeck/native-pending；请先重启让 powerd 处理"
    fi
    if ! dev_sh 'grep -q "deep" /sys/power/mem_sleep'; then
        fail "/sys/power/mem_sleep 不支持 deep"
    fi

    set_brightness_optional || true

    if dev_sh 'test -e /var/lib/armdeck/native-bad && echo yes || echo no' | grep -qx yes; then
        HAD_BAD=1
        log "检测到 native-bad=1，临时移除以允许 native deep（测试后恢复）"
    else
        HAD_BAD=0
        log "测试前 native-bad 不存在"
    fi
    dev_q 'rm -f /var/lib/armdeck/native-bad'

    MEASURE_BOOT_ID="$(dev_sh 'cat /proc/sys/kernel/random/boot_id')"
    MEASURE_UPTIME="$(dev_sh 'cut -d" " -f1 /proc/uptime')"
    MEASURE_SUCCESS="$(success_count)"
    MEASURE_PWRKEY="$(irq_count pmic_pwrkey)"
    MEASURE_RTCIRQ="$(irq_count pm8xxx_rtc_alarm)"
    MEASURE_STEAM_PIDS="$(dev_sh 'pgrep -x steam 2>/dev/null | tr "\n" " "')"
    log "pre: boot_id=$MEASURE_BOOT_ID success=${MEASURE_SUCCESS:-?} pwrkey_irq=$MEASURE_PWRKEY rtc_irq=$MEASURE_RTCIRQ"
}

trigger_suspend() {
    if [ "$TRIGGER" = "manual" ]; then
        log "请现在在 Steam 电源菜单里选择休眠（脚本只监控，不主动触发）"
        return 0
    fi
    local delay="$DELAY"
    if [ "$delay" -le 0 ]; then
        delay=1
    fi
    local unit="armdeck-deep-test-trigger-$$"
    if [ "$DELAY" -gt 0 ]; then
        log "${DELAY}s 后由本机 systemd timer 触发 suspend（可趁此拔掉 USB 做纯电池测试）"
    else
        log "1s 后由本机 systemd timer 触发 systemctl --no-block suspend（logind/systemd-suspend 路径）"
    fi
    local out
    out="$(dev_sh "systemd-run --unit=${unit} --collect --on-active=${delay} /usr/bin/systemctl --no-block suspend 2>&1 || echo RUN_FAILED")"
    if [ -n "$out" ]; then
        printf '%s\n' "$out" | sed 's/^/  /'
    fi
    if printf '%s\n' "$out" | grep -q 'RUN_FAILED'; then
        fail "systemd-run 触发 suspend 失败"
    fi
}

wait_suspend_detected() {
    local limit="${START_TIMEOUT_OVERRIDE:-25}"
    if [ "$TRIGGER" = "manual" ]; then
        limit="${START_TIMEOUT_OVERRIDE:-180}"
    else
        limit="${START_TIMEOUT_OVERRIDE:-$((25 + DELAY))}"
    fi
    local start=$SECONDS st
    while (( SECONDS - start < limit )); do
        st="$(device_state)"
        if [ "$st" != "device" ]; then
            log "检测到设备离线/进入休眠（adb state=${st:-offline}）"
            return 0
        fi
        # 极端情况下已快速唤醒，检查本次测试开始后的 suspend 日志
        local j
        j="$(dev_sh "journalctl -b --no-pager --since '$T_ISO' 2>/dev/null | grep -E 'native suspend: deep|PM: suspend entry|native: resumed' || true")"
        if [ -n "$j" ]; then
            log "日志已出现 deep suspend 记录"
            return 0
        fi
        sleep 1
    done
    if [ "$TRIGGER" = "script" ]; then
        local trg
        trg="$(dev_sh 'cat /tmp/armdeck-deep-test-trigger.log 2>/dev/null || true')"
        [ -n "$trg" ] && warn "trigger log: $trg"
    fi
    fail "未检测到设备进入 deep（${limit}s 内 adb 仍在线）"
}

wait_resume() {
    local limit="${WAIT_TIMEOUT_OVERRIDE:-$((RTC_SEC > 0 ? RTC_SEC + 60 + DELAY : 180 + DELAY))}"
    local start=$SECONDS
    local saw_offline=0
    if [ "$SUSPEND_STARTED" = 1 ]; then
        saw_offline=1
    fi

    while (( SECONDS - start < limit )); do
        local st
        st="$(device_state)"
        if [ "$st" = "device" ]; then
            local bid
            bid="$(dev_sh 'cat /proc/sys/kernel/random/boot_id 2>/dev/null')"
            if [ -n "$bid" ]; then
                if [ "$bid" != "$MEASURE_BOOT_ID" ]; then
                    COLD_BOOT=1
                    log "设备已上线但 boot_id 已变化（冷重启，不是 deep resume）"
                    return 0
                fi
                # 同一次启动且可 shell：检查是否已完成 native resume
                local j
                j="$(dev_sh "journalctl -b --no-pager --since '$T_ISO' 2>/dev/null | grep -E 'native: resumed \\(deep\\)|native: systemd-sleep failed|PM: suspend exit' | tail -5 || true")"
                if printf '%s\n' "$j" | grep -q 'native: resumed (deep)'; then
                    log "检测到 native: resumed (deep)"
                    return 0
                fi
                if printf '%s\n' "$j" | grep -q 'native: systemd-sleep failed'; then
                    log "检测到 native: systemd-sleep failed"
                    return 0
                fi
            fi
        fi
        sleep 1
    done
    RETURN_TIMEOUT=1
    return 1
}

collect_and_verify() {
    local elapsed=$((SECONDS - TRIGGER_START))
    log "唤醒后状态检查（约 ${elapsed}s）"

    local bid
    bid="$(dev_sh 'cat /proc/sys/kernel/random/boot_id')"
    if [ "$bid" != "$MEASURE_BOOT_ID" ]; then
        fail "boot_id 变化：${MEASURE_BOOT_ID} -> ${bid}（冷启动，不是 deep resume）"
    fi

    sleep 2
    set_brightness_optional || true

    local j
    j="$(dev_sh "journalctl -b --no-pager --since '$T_ISO' 2>/dev/null")"
    printf '%s\n' "$j" > "${LOG_FILE:-/dev/null}.journal" 2>/dev/null || true

    local success_after pwr_after rtc_after
    success_after="$(success_count)"
    pwr_after="$(irq_count pmic_pwrkey)"
    rtc_after="$(irq_count pm8xxx_rtc_alarm)"
    local pwr_delta=$(( ${pwr_after:-0} - ${MEASURE_PWRKEY:-0} ))
    local rtc_delta=$(( ${rtc_after:-0} - ${MEASURE_RTCIRQ:-0} ))
    local success_delta=$(( ${success_after:-0} - ${MEASURE_SUCCESS:-0} ))

    echo "--- 休眠/唤醒日志（since ${T_ISO}）---"
    printf '%s\n' "$j" | grep -E 'armdeck-powerd:|PM: suspend|System returned from sleep|Unit now frozen|Reached target Sleep|Starting System Suspend|armdeck-powerd.*resumed|armdeck-powerd.*suspend|native' | tail -80 || true
    echo "--- 验证 ---"
    echo "boot_id same:       yes ($bid)"
    echo "suspend_stats:      ${MEASURE_SUCCESS:-?} -> ${success_after:-?} (delta=$success_delta)"
    echo "pmic_pwrkey irq:    ${MEASURE_PWRKEY:-?} -> ${pwr_after:-?} (delta=$pwr_delta)"
    echo "rtc alarm irq:      ${MEASURE_RTCIRQ:-?} -> ${rtc_after:-?} (delta=$rtc_delta)"
    echo "native suspend log: $(printf '%s\n' "$j" | grep -c 'native suspend: deep')"
    echo "native resumed log: $(printf '%s\n' "$j" | grep -c 'native: resumed (deep)')"
    echo "PM suspend exit:    $(printf '%s\n' "$j" | grep -c 'PM: suspend exit')"
    echo "session:            $(status_get session)"
    echo "native_bad:         $(status_get native_bad)"
    echo "sleeping/frozen:    $(status_get sleeping)/$(status_get frozen)"
    echo "brightness:         $(dev_sh "cat '$(brightness_path)' 2>/dev/null")"
    echo "steam pids:         $(dev_sh 'pgrep -x steam 2>/dev/null | tr "\n" " "')"

    local errs
    errs="$(printf '%s\n' "$j" | grep -E 'frame_done_timeout|failed wait_for_idle|ctl 1 reset failure|I2C timeout|context fault|Call trace|Kernel panic|Oops|BUG:' || true)"
    if [ -n "$errs" ]; then
        echo "--- 内核/显示错误 ---"
        printf '%s\n' "$errs" | head -40
    else
        echo "errs:               0"
    fi

    local ok=1
    if ! printf '%s\n' "$j" | grep -q 'native suspend: deep'; then
        log "FAIL: 日志没有 native suspend: deep"; ok=0
    fi
    if ! printf '%s\n' "$j" | grep -q 'native: resumed (deep)'; then
        log "FAIL: 日志没有 native: resumed (deep)"; ok=0
    fi
    if [ -n "$errs" ]; then
        log "FAIL: 检测到显示/内核错误"; ok=0
    fi
    if [ "${success_delta:-0}" -le 0 ]; then
        log "FAIL: suspend_stats success 未增长"; ok=0
    fi
    if [ "$(status_get native_bad)" != "0" ]; then
        log "FAIL: 唤醒后 native_bad 仍不为 0"; ok=0
    fi
    if [ "$MODE" = "powerkey" ] && [ "${pwr_delta:-0}" -le 0 ]; then
        log "FAIL: powerkey 模式但 pmic_pwrkey 中断未增长（可能由 RTC 兜底唤醒或电源键未唤醒）"; ok=0
    fi

    if [ "$ok" = 1 ]; then
        TEST_OK=1
        log "RESULT: PASS"
        if [ "${pwr_delta:-0}" -gt 0 ]; then
            log "wake source: pmic_pwrkey (+$pwr_delta)"
        elif [ "${rtc_delta:-0}" -gt 0 ]; then
            log "wake source: RTC alarm (+$rtc_delta)"
        else
            log "wake source: 未通过 IRQ 增量识别（见日志）"
        fi
        log "session=$(status_get session) steam_pids=$(dev_sh 'pgrep -x steam 2>/dev/null | tr "\n" " "')"
        return 0
    else
        TEST_OK=0
        log "RESULT: FAIL"
        return 1
    fi
}

# ---------------------------------------------------------------------------
# main
# ---------------------------------------------------------------------------
if [ $# -eq 0 ]; then
    CMD="check"
else
    CMD="$1"
    shift
fi

case "$CMD" in
    check) ;;
    rtc) MODE="rtc"; RTC_SEC=20 ;;
    powerkey) MODE="powerkey"; RTC_SEC=120 ;;
    -h|--help|help) usage; exit 0 ;;
    *) usage >&2; exit 2 ;;
esac

while [ $# -gt 0 ]; do
    case "$1" in
        --device) DEVICE="$2"; shift 2 ;;
        --device=*) DEVICE="${1#*=}"; shift ;;
        --rtc) RTC_SEC="$2"; shift 2 ;;
        --rtc=*) RTC_SEC="${1#*=}"; shift ;;
        --trigger) TRIGGER="$2"; shift 2 ;;
        --trigger=*) TRIGGER="${1#*=}"; shift ;;
        --delay) DELAY="$2"; shift 2 ;;
        --delay=*) DELAY="${1#*=}"; shift ;;
        --keep-enabled) KEEP_ENABLED=1; shift ;;
        --settle) SETTLE="$2"; shift 2 ;;
        --settle=*) SETTLE="${1#*=}"; shift ;;
        --wait-steam) WAIT_STEAM="$2"; shift 2 ;;
        --wait-steam=*) WAIT_STEAM="${1#*=}"; shift ;;
        --timeout) WAIT_TIMEOUT_OVERRIDE="$2"; shift 2 ;;
        --timeout=*) WAIT_TIMEOUT_OVERRIDE="${1#*=}"; shift ;;
        --start-timeout) START_TIMEOUT_OVERRIDE="$2"; shift 2 ;;
        --start-timeout=*) START_TIMEOUT_OVERRIDE="${1#*=}"; shift ;;
        -h|--help|help) usage; exit 0 ;;
        *) fail "未知参数: $1" ;;
    esac
done

if [ "$CMD" = "check" ]; then
    do_check
    exit 0
fi

case "$TRIGGER" in
    script|manual) ;;
    *) fail "--trigger 必须是 script 或 manual" ;;
esac
if ! [[ "${RTC_SEC}" =~ ^[0-9]+$ ]]; then
    fail "--rtc 必须是非负整数秒"
fi
if ! [[ "${DELAY}" =~ ^[0-9]+$ ]]; then
    fail "--delay 必须是非负整数秒"
fi
if [ "$MODE" = "rtc" ] && [ "$RTC_SEC" -le 0 ]; then
    warn "rtc 模式 RTC_SEC=0：没有自动唤醒兜底，只能靠电源键唤醒"
fi
if [ "$MODE" = "powerkey" ] && [ "$RTC_SEC" -le 0 ]; then
    warn "powerkey 模式 RTC_SEC=0：无兜底，唤醒失败需插 USB 冷启动"
fi

mkdir -p "$LOG_DIR"
LOG_FILE="$LOG_DIR/odin3-deep-${MODE}-$(date '+%Y%m%d-%H%M%S').log"
exec > >(tee -a "$LOG_FILE") 2>&1

HAD_BAD=0
MODIFIED=0
SUSPEND_STARTED=0
RESUMED=0
TEST_OK=0
COLD_BOOT=0
RETURN_TIMEOUT=0
T_ISO=""
TRIGGER_START=$SECONDS

cleanup() {
    local rc=$?
    if [ "$MODIFIED" = 1 ]; then
        if device_online 2>/dev/null; then
            if [ "$SUSPEND_STARTED" != 1 ] || [ "$RESUMED" = 1 ]; then
                clear_rtc_alarm
                restore_native_bad
            else
                # 超时/冷启动：保留 native-bad（冷启动时 powerd 也会写入），只清 RTC
                clear_rtc_alarm
            fi
            set_brightness_optional >/dev/null 2>&1 || true
        fi
    fi
    if [ -n "$LOG_FILE" ] && [ -f "$LOG_FILE" ]; then
        log "log: $LOG_FILE"
    fi
    exit $rc
}
trap cleanup EXIT

log "=== Odin3 deep 测试 mode=$MODE trigger=$TRIGGER rtc=${RTC_SEC}s device=$DEVICE ==="
prepare_state
MODIFIED=1

if [ "$RTC_SEC" -gt 0 ]; then
    clear_rtc_alarm
    dev_q "rtcwake -m no -s $RTC_SEC"
    ALARM="$(dev_sh 'cat /sys/class/rtc/rtc0/wakealarm 2>/dev/null')"
    if [ -z "$ALARM" ]; then
        fail "RTC 兜底设置失败（wakealarm 为空）"
    fi
    log "已设置 RTC 兜底唤醒 ${RTC_SEC}s（wakealarm=${ALARM}）"
else
    log "未设置 RTC 兜底唤醒（NATIVE_RTC_SEC=0）"
fi

if [ "$MODE" = "powerkey" ]; then
    log "powerkey 测试：屏幕熄灭后请按一下物理电源键（RTC ${RTC_SEC}s 兜底）"
fi

T_ISO="$(dev_sh 'date "+%Y-%m-%d %H:%M:%S"')"
log "测试起始时间: $T_ISO"
trigger_suspend
TRIGGER_START=$SECONDS

wait_suspend_detected
SUSPEND_STARTED=1
wait_resume

if [ "$COLD_BOOT" = 1 ]; then
    log "FAIL: 发生了冷启动，不是 deep 唤醒"
    if device_online; then
        set_brightness_optional || true
        log "当前 boot_id=$(dev_sh 'cat /proc/sys/kernel/random/boot_id')"
        log "native_bad=$(status_get native_bad)（失败后保留保护标记）"
    fi
    exit 3
fi

if [ "$RETURN_TIMEOUT" = 1 ]; then
    log "FAIL: 等待唤醒超时（${WAIT_TIMEOUT_OVERRIDE:-$((RTC_SEC > 0 ? RTC_SEC + 60 + DELAY : 180 + DELAY))}s）"
    log "如果设备仍黑屏无响应：请插 USB 线（通常会冷启动）；恢复后运行: $0 check"
    exit 2
fi

RESUMED=1
collect_and_verify
