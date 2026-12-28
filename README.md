# ArmDeck — 掌机 Linux 发行版 / Handheld Linux Distribution

[English README](README-en.md) | 中文

面向掌机设备的 Linux 发行版，基于 Arch Linux ARM 与 mainline Linux 7.4 统一内核。

## 支持的功能

- **系统与会话**
  - 默认 Steam 大屏会话（gamescope），可通过 `armdeck-picker` 在 Steam 与太极桌面之间切换
  - 太极桌面 1.0.0-218，内置中文/英文界面、虚拟键盘、屏幕键盘与安装向导
  - 首次开机自动解包预置 Steam 客户端
- **游戏与模拟器**
  - 预置 Decky Loader 及插件：Decky Clash、CSS Loader、Decky LSFG-VK、Fantastic、SteamGridDB、Wine Cellar、ProtonDB Badges
  - 预置 RetroArch、PPSSPP、ARMSX2、RPCS3、Xemu、Cemu、MinUI
  - 内置 Heroic Games Launcher（ARM64 原生）与官方 Epic Games Launcher（x86_64 由 FEX 运行）；集成 FEX / Box64，可用 `armdeck-x86-backend` 在 FEX / Box64 / 关闭之间切换
- **手柄与输入**
  - 内置手柄驱动 `rsinput`：按键、摇杆、扳机、十字键、背键、震动与休眠恢复
  - InputPlumber 统一管理虚拟手柄目标（`deck-uhid` / `switch-pro` 等）与按键布局
  - 支持外接 USB / 蓝牙手柄，支持触摸屏与屏幕键盘
- **显示与 GPU**
  - 各机型面板驱动、触摸屏、自动旋转、亮度调节与 DPMS
  - Mesa PanVK / freedreno Vulkan 与 OpenGL 支持，Gamescope 游戏显示
- **音频**
  - 支持各机型扬声器、耳机与内置麦克风（AW88166 / AW88395 / WCD939x 等）
  - PipeWire / WirePlumber 音频路由与音量保存，休眠唤醒后功放恢复
- **网络与连接**
  - WiFi 与 Bluetooth（BLE/HID/音频 profile），支持蓝牙手柄与耳机
  - USB ADB 调试通道、USB MTP 文件传输，USB 键鼠/手柄外设
- **电源与散热**
  - `armdeck-powerd` 统一电源管理，支持 s2idle / deep 休眠与唤醒恢复
  - 屏幕自动熄屏、背光控制、电源/音量键处理、待机与唤醒
  - 电池/充电状态、风扇 PWM 与目标 RPM 闭环温控、zram swap
- **系统布局与更新**
  - 两分区布局：p1 ESP（FAT32）+ p2 ARMDECK（btrfs），支持 A/B 系统槽与共享 `home` / `var` / `etc` overlay
  - 默认只读根文件系统，运行时可通过 `armdeck-readonly` 切换读写
  - 离线/在线系统更新（`armdeck-update`、GitHub Release feed）与 SteamOS 系统更新 hook
  - 更新写入 A/B 槽后由 Recovery 应用，启动失败自动回滚，成功启动自动 commit
  - 支持一键重启到 Android / LK / ABL / Recovery；支持从 `misc` BCB 一次性重启到 Android

## 支持的机型与驱动进度

图例：✅ 已验证通过；⚠️ 代码层面已完成但未实机验证；❌ 未完成适配 / 未支持 / 存在问题，括号内为简短说明。

| 机型 | 显示/触摸 | GPU | 音频（扬声器/麦克风） | 手柄 | WiFi / 蓝牙 | 风扇 / 温控 | 休眠 / 唤醒 | USB（ADB/MTP） | 背光 / DPMS | 外接显示 |
|---|---|---|---|---|---|---|---|---|---|---|
| AYANEO Pocket Air Mini（MT6785 / LK） | ✅（ST7703 + CST66xx） | ✅（Panfrost） | ✅（MT6359 + 内置麦；耳机/外接麦未适配） | ✅（按键/摇杆/霍尔扳机；振动驱动未移植） | ✅（wlan0 + hci0/LE） | ✅（PWM/tach） | ✅（deep；实际电流未测，cpuidle 仅 WFI） | ✅（MTP/ADB/串口） | ✅（背光/DPMS；自动省电 DPMS 未接） | ❌（未支持/未验证） |
| Konkr Pocket Advance（MT6785 / LK） | ✅（ST7123P；LCD 残影待缓解） | ✅（Panfrost） | ✅（双 AW88166 + 内置麦） | ✅（三 profile；太极会话过滤待补） | ✅（BTIF 长稳；WoWLAN/活动连接保活未做） | ⚠️（目标 RPM 待复验） | ✅（deep/s2idle；实际电流未测，cpuidle 仅 WFI） | ✅（MTP/ADB） | ❌（PWM 待对齐；自动 DPMS 未接） | ❌（未支持/未验证） |
| AYN Odin 3（QCS8725 / SM8750 / ABL） | ✅（显示 + 触摸） | ✅（Adreno 830） | ✅（AW88166 + WCD939x/内置麦） | ✅（rsinput + InputPlumber + 振动） | ✅（WCN7860 WiFi/BT） | ✅（目标 RPM 闭环） | ✅（deep 全恢复；USB quarantine 期间 ADB 断开） | ✅（ADB/MTP） | ✅（背光/DPMS） | ⚠️（USB-C DP 未实机验证；NB7 已移除直连 QMP） |
| AYN Odin 3 Portal（QCS8725 / SM8750 / ABL） | ⚠️（待实机验证；Portal 背光校准） | ⚠️（待实机验证） | ⚠️（待实机验证） | ⚠️（待实机验证） | ⚠️（待实机验证） | ⚠️（待实机验证） | ⚠️（待实机验证） | ⚠️（待实机验证） | ⚠️（校准 helper 已接入，待验证） | ⚠️（未验证） |
| AYN Odin 2（QCS8550 / SM8550 / ABL） | ⚠️（TD4328/FT5426 已接入，待实机验证） | ⚠️（待实机验证） | ⚠️（音频路由已接入，待实机验证） | ⚠️（待实机验证） | ⚠️（WiFi PERST 已修，待实机验证） | ⚠️（目标 RPM 已配置，待实机验证） | ⚠️（仅 fake-dozed，deep 未验证） | ⚠️（待实机验证） | ⚠️（待实机验证） | ⚠️（HDMI 未验证） |
| AYN Odin 2 Portal（QCS8550 / SM8550 / ABL） | ⚠️（ICNA3512/FT5426 已接入，待实机验证） | ⚠️（待实机验证） | ⚠️（统一路由已接入，待实机验证） | ⚠️（待实机验证） | ⚠️（WiFi PERST 已修，待实机验证） | ⚠️（目标 RPM 已配置，待实机验证） | ⚠️（仅 fake-dozed，deep 未验证） | ⚠️（待实机验证） | ⚠️（待实机验证） | ⚠️（未验证） |
| AYANEO Pocket ACE（QCS8550 / SM8550 / ABL） | ⚠️（DTB 已接入，待实机验证） | ⚠️（待实机验证） | ⚠️（待实机验证） | ⚠️（待实机验证） | ⚠️（待实机验证） | ❌（未完成适配） | ⚠️（待实机验证） | ⚠️（待实机验证） | ⚠️（待实机验证） | ⚠️（待实机验证） |

- 高通机型使用 [ARMDECK-Bootloader](https://github.com/linuxersx/ARMDECK-Bootloader) 中的 ABL
- MediaTek 机型使用 ARMDECK-Bootloader 中的 LK
- 当前已完成整机实机回归：AYN Odin 3、AYANEO Pocket Air Mini、Konkr Pocket Advance；其余机型已进入统一内核/DTB 构建，待实机验证。
