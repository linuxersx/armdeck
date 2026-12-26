#!/bin/bash
# 正常 rootfs 下的 WiFi 诊断脚本。
#
# 用途：复现“连上 WiFi 后 sshd/串口卡死”一类问题，并抓取现场：
#   - 分阶段执行（wpa → 静态 ping → DHCP）
#   - 看门狗每 10 秒打印 D 状态任务
#   - 卡住时自动触发 SysRq w/t（需要内核支持）
#
# 用法（SSID/密码通过参数传入，不写入脚本）：
#   sudo ./wifi-diag.sh <SSID> <密码>
#
# 输出同时写到 /dev/ttyGS0 和标准输出，串口可完整保存。
set -u

SSID="${1:-}"
PSK="${2:-}"
if [ -z "$SSID" ] || [ -z "$PSK" ]; then
    echo "用法: $0 <SSID> <密码>" >&2
    exit 2
fi

exec 3>/dev/ttyGS0 2>/dev/null || true
log() { echo "$*"; [ -w /dev/ttyGS0 ] && echo "$*" >&3; }
mark() { log ""; log "===== $* ====="; }

echo 1 > /proc/sys/kernel/sysrq
echo 8 > /proc/sys/kernel/printk
rm -f /run/diag_done

# ---------- 看门狗 ----------
(
  while :; do
    sleep 10
    { echo "[WATCH $(date +%H:%M:%S)] load=$(cat /proc/loadavg)"
      timeout 5 ps -eo stat,pid,wchan:28,comm 2>/dev/null | awk '$1 ~ /^D/' | head -15
    } >&3
  done
) &
WD=$!

(
  sleep 75
  if [ -e /run/diag_done ]; then echo "[WATCH] 已完成，跳过 SysRq" >&3; exit 0; fi
  echo "===== 75 秒仍未完成，触发 SysRq w/t =====" >&3
  echo w > /proc/sysrq-trigger
  sleep 2
  echo t > /proc/sysrq-trigger
) &

mark "PHASE0 预检"
log "date=$(date)"
log "uptime=$(uptime)"
log "kernel=$(uname -r)"
log "--- 挂载 ---"
log "$(mount | grep -E ' / | /var | /tmp ')"
log "--- 磁盘 ---"
log "$(df -h / /var /tmp 2>&1)"
log "--- 启动以来的 mmc/IO 错误 ---"
log "$(dmesg | grep -iE 'mmc1|mmc0|I/O error|EXT4-fs error|timeout' | tail -20)"
log "--- 失败单元 ---"
log "$(systemctl --failed --no-legend 2>&1 | head -10)"
log "--- 关键服务 ---"
log "journald=$(systemctl is-active systemd-journald) logind=$(systemctl is-active systemd-logind) sshd=$(systemctl is-active sshd)"
log "wpa=$(systemctl is-active wpa_supplicant) nm=$(systemctl is-active NetworkManager)"
log "--- wlan0 ---"
log "$(ip -br addr show wlan0 2>&1)"

mark "PHASE1 磁盘写入测试（不开 WiFi，256MB fsync + 读回）"
log "start=$(date +%H:%M:%S)"
dd if=/dev/zero of=/var/tmp/iotest.bin bs=1M count=256 conv=fsync 2>&1 | tail -2
log "dd_write_rc=${PIPESTATUS[0]}"
dd if=/var/tmp/iotest.bin of=/dev/null bs=1M 2>&1 | tail -2
log "dd_read_rc=${PIPESTATUS[0]}"
rm -f /var/tmp/iotest.bin; sync
log "end=$(date +%H:%M:%S)"
mark "PHASE1 完成"

mark "PHASE2 手动启动 wpa（配置只放 /run）"
mkdir -p /run/wpa_supplicant
umask 077
cat > /run/wpa.conf <<EOF
ctrl_interface=/run/wpa_supplicant
update_config=0
network={
 ssid="$SSID"
 psk="$PSK"
}
EOF
chmod 600 /run/wpa.conf
ip link set wlan0 up
wpa_supplicant -B -D nl80211 -i wlan0 -c /run/wpa.conf -f /run/wpa.log -d
sleep 8
log "--- iw link（带超时，防止卡死） ---"
timeout 10 iw dev wlan0 link 2>&1
log "--- 关联状态 ---"
log "$(cat /proc/net/wireless)"
mark "PHASE2 完成"

mark "PHASE3 静态 IP + ping 网关"
ip addr flush dev wlan0 scope global 2>/dev/null
ip addr add 192.168.0.200/24 dev wlan0
timeout 10 ping -c 2 -W 2 192.168.0.1
log "static_ping_rc=$?"
mark "PHASE3 完成"

mark "PHASE4 DHCP"
ip addr flush dev wlan0 scope global 2>/dev/null
timeout -k 5 40 dhcpcd -4 -w -t 30 wlan0 2>&1 | tail -20
log "dhcpcd_rc=${PIPESTATUS[0]}"
log "addr=$(ip -br addr show wlan0 2>&1 | tr '\n' ' ')"
log "route=$(ip route show default 2>&1 | tr '\n' ' ')"
mark "PHASE4 完成"

mark "PHASE5 外网"
timeout 12 ping -c 2 -W 2 223.5.5.5
log "NET_RC=$?"

touch /run/diag_done
kill $WD 2>/dev/null
mark "全部完成"
