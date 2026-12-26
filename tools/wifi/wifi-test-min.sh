#!/bin/sh
# 最小 initramfs WiFi 测试（不启动 rootfs/systemd/NetworkManager）。
#
# 用法：在 initramfs 的 shell 里执行：
#   sh /wifi-test-min.sh
# 然后按提示输入 SSID 和密码（只存在 /run，不写盘）。
#
# 流程：加载 wpa_supplicant → 静态 IP 探测常见网关 → udhcpc 获取地址 → 访问外网。
set -x
echo 8 > /proc/sys/kernel/printk 2>/dev/null

# 等待 wlan0 出现（驱动/firmware 加载需要时间）
i=0
while [ ! -e /sys/class/net/wlan0 ] && [ $i -lt 150 ]; do
    sleep 0.1
    i=$((i + 1))
done

ip link set wlan0 up 2>/dev/null || ifconfig wlan0 up 2>/dev/null
sleep 2

echo "=== WiFi minimal initramfs test ==="
printf "SSID: "
read SSID
printf "PSK: "
read PSK

mkdir -p /run
printf 'ctrl_interface=/run/wpa_supplicant\nnetwork={\n ssid="%s"\n psk="%s"\n}\n' \
    "$SSID" "$PSK" > /run/wpa.conf

# -dd 输出详细日志到 /run/wpa.log
wpa_supplicant -B -D nl80211 -i wlan0 -c /run/wpa.conf -f /run/wpa.log -dd
sleep 6

echo "--- wlan0 ---"
ifconfig wlan0 2>/dev/null
ip addr show wlan0 2>/dev/null
echo "--- wpa log tail ---"
tail -40 /run/wpa.log 2>/dev/null

# 逐个尝试常见网段，确认静态连通性
echo "--- static 192.168.1.0/24 ---"
ip addr flush dev wlan0 2>/dev/null
ip addr add 192.168.1.200/24 dev wlan0
ping -c 1 -W 2 192.168.1.1 && echo STATIC_1_OK

echo "--- static 192.168.0.0/24 ---"
ip addr flush dev wlan0 2>/dev/null
ip addr add 192.168.0.200/24 dev wlan0
ping -c 1 -W 2 192.168.0.1 && echo STATIC_0_OK

echo "--- static 192.168.31.0/24 ---"
ip addr flush dev wlan0 2>/dev/null
ip addr add 192.168.31.200/24 dev wlan0
ping -c 1 -W 2 192.168.31.1 && echo STATIC_31_OK

# 最后测 DHCP
echo "--- DHCP ---"
ip addr flush dev wlan0 2>/dev/null
timeout -s KILL 20 udhcpc -i wlan0 -n -q -t 10
ifconfig wlan0 2>/dev/null
ping -c 2 -W 2 223.5.5.5

echo "=== test done ==="
