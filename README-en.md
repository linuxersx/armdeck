# ArmDeck — Handheld Linux Distribution / 掌机 Linux 发行版

[中文版 README](README.md) | English

A Linux distribution for handheld gaming devices, based on Arch Linux ARM and the mainline Linux 7.4 unified kernel.

## Supported Features

- **System & Sessions**
  - Default Steam Big Picture session (gamescope), with `armdeck-picker` switching between Steam and the Taiji desktop
  - Taiji Desktop 1.0.0-218 with Chinese/English UI, virtual keyboard, on-screen keyboard and setup wizard
  - First-boot auto-extraction of the bundled Steam client
- **Games & Emulators**
  - Preinstalled Decky Loader and plugins: Decky Clash, CSS Loader, Decky LSFG-VK, Fantastic, SteamGridDB, Wine Cellar, ProtonDB Badges
  - Preinstalled RetroArch, PPSSPP, ARMSX2, RPCS3, Xemu, Cemu and MinUI
  - Built-in Heroic Games Launcher (native ARM64) and the official Epic Games Launcher (x86_64 via FEX); FEX / Box64 are integrated and can be switched with `armdeck-x86-backend`
- **Gamepad & Input**
  - Built-in gamepad driver `rsinput`: buttons, sticks, triggers, D-pad, back buttons, rumble and resume restore
  - InputPlumber manages virtual gamepad targets (`deck-uhid` / `switch-pro`, etc.) and button layouts
  - External USB / Bluetooth gamepad support, touchscreen and on-screen keyboard
  - Chinese on-screen keyboard input in Steam Big Picture (IBus + pinyin engine)
- **Display & GPU**
  - Per-device panel drivers, touchscreen, auto-rotation, brightness control and DPMS
  - Mesa PanVK / freedreno Vulkan and OpenGL support for Gamescope
- **Audio**
  - Per-device speakers, headphones and internal microphone support (AW88166 / AW88395 / WCD939x, etc.)
  - PipeWire / WirePlumber audio routing and persistent volume, with amplifier restore after sleep/wake
- **Network & Connectivity**
  - WiFi and Bluetooth (BLE/HID/audio profiles), including Bluetooth gamepads and headphones
  - USB ADB debugging channel, USB MTP file transfer, USB keyboard/mouse/gamepad peripherals
- **Power & Thermal**
  - Unified power management via `armdeck-powerd`, supporting s2idle / deep sleep and wake restore
  - Auto screen-off, backlight control, power/volume key handling, suspend and wake
  - Battery/charging status, fan PWM with closed-loop target RPM thermal control, zram swap
- **System Layout & Updates**
  - Two-partition layout: p1 ESP (FAT32) + p2 ARMDECK (btrfs), with A/B system slots and shared `home` / `var` / `etc` overlays
  - Read-only root filesystem by default; `armdeck-readonly` can switch to read-write at runtime
  - Offline/online system updates (`armdeck-update`, GitHub Release feed) and SteamOS update hooks
  - Updates are applied to the A/B slot by Recovery, with automatic rollback on boot failure and automatic commit on successful boot
  - One-shot reboot to Android / LK / ABL / Recovery, plus one-shot reboot to Android via the `misc` BCB command

## Supported Devices & Driver Status

Legend: ✅ Verified on device; ⚠️ Code complete, not yet verified on device; ❌ Not implemented / unsupported / known issue. Notes are shown in parentheses.

| Device | Display / Touch | GPU | Audio (Speaker / Mic) | Gamepad | WiFi / Bluetooth | Fan / Thermal | Sleep / Wake | USB (ADB / MTP) | Backlight / DPMS | External Display |
|---|---|---|---|---|---|---|---|---|---|---|
| AYANEO Pocket Air Mini (MT6785 / LK) | ✅ (ST7703 + CST66xx) | ✅ (Panfrost) | ✅ (MT6359 + internal mic; headphone/external mic not adapted) | ✅ (buttons/sticks/Hall triggers; vibration driver not ported) | ✅ (wlan0 + hci0/LE) | ✅ (PWM/tach) | ✅ (deep; actual current unmeasured, cpuidle WFI only) | ✅ (MTP/ADB/serial) | ✅ (backlight/DPMS; auto power-save DPMS not wired) | ❌ (unsupported / unverified) |
| Konkr Pocket Advance (MT6785 / LK) | ✅ (ST7123P; LCD image retention mitigation pending) | ✅ (Panfrost) | ✅ (dual AW88166 + internal mic) | ✅ (three profiles; Taiji session filter pending) | ✅ (BTIF stable; WoWLAN/active-connection keepalive pending) | ⚠️ (target RPM re-verification pending) | ✅ (deep/s2idle; actual current unmeasured, cpuidle WFI only) | ✅ (MTP/ADB) | ❌ (PWM alignment pending; auto DPMS not wired) | ❌ (unsupported / unverified) |
| AYN Odin 3 (QCS8725 / SM8750 / ABL) | ✅ (display + touch) | ✅ (Adreno 830) | ✅ (AW88166 + WCD939x/internal mic) | ✅ (rsinput + InputPlumber + rumble) | ✅ (WCN7860 WiFi/BT) | ✅ (closed-loop target RPM) | ✅ (full deep restore; ADB disconnects during USB quarantine) | ✅ (ADB/MTP) | ✅ (backlight/DPMS) | ⚠️ (USB-C DP unverified on device; NB7 removed, direct QMP) |
| AYN Odin 3 Portal (QCS8725 / SM8750 / ABL) | ⚠️ (on-device verification pending; Portal backlight calibration) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (calibration helper wired, verification pending) | ⚠️ (unverified) |
| AYN Odin 2 (QCS8550 / SM8550 / ABL) | ⚠️ (TD4328/FT5426 wired, on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (audio routing wired, on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (WiFi PERST fixed, on-device verification pending) | ⚠️ (target RPM configured, on-device verification pending) | ⚠️ (fake-dozed only, deep unverified) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (HDMI unverified) |
| AYN Odin 2 Portal (QCS8550 / SM8550 / ABL) | ⚠️ (ICNA3512/FT5426 wired, on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (unified routing wired, on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (WiFi PERST fixed, on-device verification pending) | ⚠️ (target RPM configured, on-device verification pending) | ⚠️ (fake-dozed only, deep unverified) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (unverified) |
| AYANEO Pocket ACE (QCS8550 / SM8550 / ABL) | ⚠️ (DTB wired, on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ❌ (adaptation incomplete) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) |
| AYANEO Pocket S2 (SM8650 / ABL) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) |
| Konkr Pocket Fit (SM8650 / ABL) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) |
| Konkr Pocket Fit Elite (SM8750 / ABL) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) |
| AYN Odin 2 Mini (QCS8550 / SM8550 / ABL) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) |
| AYN Thor (QCS8550 / SM8550 / ABL) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) |
| AYANEO Pocket DS (QCS8550 / SM8550 / ABL) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) |
| AYANEO Pocket DMG (QCS8550 / SM8550 / ABL) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) |
| AYANEO Pocket Evo (QCS8550 / SM8550 / ABL) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) |
| AYANEO Pocket S1K (QCS8550 / SM8550 / ABL) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) |
| AYANEO Pocket S2K (QCS8550 / SM8550 / ABL) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) |
| AYANEO Pocket S Mini (QCS8550 / SM8550 / ABL) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) |
| Retroid Pocket RP6 (QCS8550 / SM8550 / ABL) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) |
| Retroid Pocket RP6 Top Dpad (QCS8550 / SM8550 / ABL) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) |
| Retroid Pocket Nova (QCS8550 / SM8550 / ABL) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) |
| AYN Thor Lite (SM8250 / ABL) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) |
| Mangmi Air Y Pro (SM8250 / ABL) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) |
| Mangmi Pocket Max (SM8250 / ABL) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) |
| Retroid Pocket RP5 (SM8250 / ABL) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) |
| Retroid Pocket RP5 Visionox (SM8250 / ABL) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) |
| Retroid Pocket Flip2 (SM8250 / ABL) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) |
| Retroid Pocket Flip2 Visionox (SM8250 / ABL) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) |
| Retroid Pocket RP Mini (SM8250 / ABL) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) |
| Retroid Pocket RP Mini V2 (SM8250 / ABL) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) | ⚠️ (on-device verification pending) |

- Qualcomm devices use ABL from [ARMDECK-Bootloader](https://github.com/linuxersx/ARMDECK-Bootloader)
- MediaTek devices use LK from ARMDECK-Bootloader
- Full on-device regression is complete for AYN Odin 3, AYANEO Pocket Air Mini and Konkr Pocket Advance; the remaining models are included in the unified kernel/DTB build and await on-device verification.

Some code is derived from third-party open-source projects; copyright belongs to the original authors.
