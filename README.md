# CIDOO V75 Plus — ZMK Firmware Port

Complete open-source ZMK firmware port for the **CIDOO V75 Plus** (`Telink TLSR9511B` / B91 RISC-V SoC), supporting tri-mode connectivity (**USB**, **multi-host BLE**, and the **unmodified stock 2.4 GHz USB dongle**), **NKRO with USB 6KRO boot fallback**, **NVS-persisted Win/Mac OS modes**, **ZMK Studio** (all custom behaviors configurable), **H8563T RTC with macOS auto-sync**, **15 FPS IPS TFT LCD + hardware `PWM1` brightness + live WPM gauge**, and **MCUboot dual-slot OTA DFU** over USB and BLE.

## Hardware & Feature Summary

| Feature | Status | Details |
| :--- | :--- | :--- |
| **Matrix & Keys** | Working | 79-key ANSI, shared `PB5–PB7` PSPI ↔ Matrix Cols 13–15 arbiter, **NKRO + USB 6KRO boot fallback** across USB, BLE, and 2.4 GHz |
| **3-Position Slide Switch** | Working | **Left** = `2.4GHz`, **Middle** = `USB` (BLE paused/disconnected), **Right** = `BLE` (multi-host instant switching) |
| **Win / Mac OS Mode** | Working | 4 ZMK Studio-editable layers (`MAC`, `WIN`, `M-FN`, `W-FN` via conditional layer), toggled via `Fn + RAlt/RCmd` and persisted in NVS (`cidoo/os`) |
| **USB Mode** | Working | Native USB NKRO + 6KRO boot protocol (94 B HID report desc for Windows Code 10 compatibility) + ZMK Studio + MCUmgr DFU |
| **Bluetooth LE (`openll`)** | Working | Active on **Right (`BLE`)** switch only; multi-host (Mac / Windows / iOS, 3 slots), monotonic chord coalescing + 3 ms micro-batch, DLE 251 / MTU 247, ZMK Studio over GATT, BLE OTA DFU |
| **2.4 GHz Stock Dongle** | Working | Speaks Telink Private 2M protocol directly to the **unmodified** stock dongle (`VID 0x320F, PID 0x5088`), 15-byte NKRO + modifier sync, `10 ms` heartbeat & stride-4 `{0,4,8,12}` hopping, Caps Lock LED sync, `Fn + 4` pairing, zero-reboot hot-switching |
| **240×135 IPS TFT LCD** | Working | `24 MHz` `.ram_code` PSPI (`~42–45 ms/frame`, `~23 FPS max`), 15 FPS animations, **5-step hardware `PWM1` brightness** (`PE1` @ **500 Hz** gamma-2.2), **live WPM gauge & animated Bongo Cat** (reverts after 5 s idle), settings persisted in NVS (`cidoo/lcd`) |
| **U9 8 MB External Flash** | Working | 3 fixed `CMED` v1 partitions: **Boot** (`0x000000`, 5 s @ 15 FPS), **Slot 1** (`0x2A0000`), **Slot 2** (`0x550000`) |
| **H8563T RTC** | Working | Bit-banged I2C (`PC5`/`PC6`, addr `0x51`), synced via `cidoo_ctl.py sync-time` and automatically on USB plug-in via `launchd` (`com.cidoo.v75plus.rtcsync`) |
| **Battery & Power** | Working | Factory-cal SARADC (`PD1`), VBUS (`PE4`), CHRG# (`PC3`) with 100% hysteresis, full 3-channel RGB Caps/Status LED (`PC0` R, `PC7` G, `PA7` B unlocked after 6 s + boot animation), deep sleep on battery |
| **SWS Debug Safety** | Preserved | `PA7` stays in hardware SWS mode for >=6 s on every boot (entire MCUboot + 5 s boot animation) and returns to SWS before deep sleep; internal flash `>= 0xFE000` write-protected |

---

## Default 4-Layer Keymap (All Custom Behaviors Configurable in ZMK Studio)

- **Layer 0 (`MAC`):** Base macOS layout — top F-row defaults to macOS media/system keys:
  - `F1 / F2`: Brightness Down / Up
  - `F3 / F4`: Mission Control / Spotlight Search
  - `F5 / F6`: Apps (Launchpad) / Screenshot (`Cmd+Shift+4`)
  - `F7 / F8 / F9`: Previous / Play-Pause / Next Track
  - `F10 / F11 / F12`: Mute / Volume Down / Volume Up
- **Layer 1 (`WIN`):** Base Windows layout — top F-row defaults to standard `F1–F12`, bottom row `Ctrl / Win / Alt / Space / RAlt / Fn`.
- **Layer 2 (`M-FN`):** Shared/Mac Fn layer — standard `F1–F12` on F-row (for Mac) + all keyboard config shortcuts below (single source of truth in ZMK Studio).
- **Layer 3 (`W-FN`):** Windows Fn overlay (auto-activated via `conditional_layers` when `WIN` + `M-FN` are both active) — Windows F-row media/system shortcuts (`F1–F2` Brightness, `F3` Task View `Win+Tab`, `F4` Search `Win+S`, `F5` Explorer `Win+E`, `F6` Print Screen, `F7–F9` Media, `F10–F12` Volume); Rows 1–5 are `&trans` inheriting Layer 2 (`M-FN`).

### Keyboard Config Shortcuts (`M-FN` / `W-FN`, Remappable in ZMK Studio)

| Shortcut | Behavior | Action |
| :--- | :--- | :--- |
| `Fn + Esc` | `&studio_unlock` | Unlock ZMK Studio |
| `Fn + 1 / 2 / 3` | `&bt_sel_ble 0..2` | Select BLE Profile 1 / 2 / 3 (BLE switch position only) |
| `Fn + 4` | `&cidoo_rf24g_pair` | Enter **2.4 GHz Dongle Pairing Mode** (20 s window; 2.4G switch position only) |
| `Fn + 5` (hold 2 s) | `&cidoo_bt_clr` | Clear active BLE bond after holding 2 s (BLE switch position only) |
| `Fn + Caps` | `&caps_word` | Activate Caps Word (Solid Cyan LED + purple `W` on LCD) |
| `Fn + Enter` | `&cidoo_lcd_mode` | Cycle LCD mode (**Dashboard → Slot 1 → Slot 2**) |
| `Fn + RShift` | `&cidoo_lcd_tog` | Toggle LCD On/Off (persisted in NVS) |
| `Fn + RAlt / RCmd` | `&cidoo_os_tog` | Toggle **Mac ↔ Win** for the active mode/profile (remembered independently for USB, 2.4G, BLE 1–3) |
| `Fn + \` | `&cidoo_lcd_clk_fmt` | Toggle **12h (`AM/PM`) ↔ 24h** clock format (persisted in NVS) |
| `Fn + Up / Down` | `&cidoo_lcd_bri_up` / `_dn` | Adjust LCD Brightness 1–5 (500 Hz gamma `PWM1`, persisted in NVS) |
| `Fn + Left / Right` | `&cidoo_lcd_to_dn` / `_up` | Adjust LCD Screen Timeout (`30s / 1m / 2m / 5m / 10m / Never`, persisted in NVS) |
| `Fn + , / .` | `&cidoo_sleep_to_dn` / `_up` | Adjust Battery Deep-Sleep Timeout (`5m / 15m / 30m / 60m / 120m / Never`, persisted in NVS) |
| `Fn + /` | `&cidoo_sleep_now` | Enter **Manual Deep Sleep** (2-second abortable countdown; wakes **only** on `Fn + /` or slide switch off/on; timeout sleep wakes on any key) |
| `Fn + Del / PgUp / PgDn` | `&kp INS / HOME / END` | Insert / Home / End |

---

## Documentation

Detailed hardware, reverse-engineering, firmware, and troubleshooting guides live in [`docs/`](./docs/):

| Document | Contents |
| :--- | :--- |
| [Hardware Architecture & Pinout](./docs/architecture.md) | SoC, 40-pin GPIO map, 3-pos slide switch truth table, `PA7` SWS / `PB5–PB7` PSPI mux / `PC2` ESD / `PE3` LCD reset quirks, 79-key matrix, internal 1 MB & external 8 MB flash partition maps |
| [Hardware Dumping & SWS Recovery](./docs/hardware-dumping.md) | Zero-soldering `U2` (1 MB) & `U9` (8 MB) dumping via ESP32 bit-banged SWS (`GPIO4 → J1 PA7`), defeating the 750 µs `PA7` lockout, halted-CPU PSPI dump, SHA-256 backup inventory, SWS recovery flashing |
| [Stock Firmware Reverse Engineering](./docs/stock-firmware-analysis.md) | Full disassembly & analysis of stock CIDOO V75 Plus firmware (memory map, GPIOs, Evision USB-HID OTA, ST7789V LCD, U9 graphics layout, decoded 2.4 GHz Telink Private 2M protocol) |
| [ZMK Firmware Architecture](./docs/zmk-firmware.md) | Repository layout, `./build.sh` flags, upstream patchsets & CIDOO `zmk-src` hooks, boot sequence & `PA7` 6 s SWS window, memory budget, NVS keys, watchdog & deep sleep |
| [Tri-Mode Transports (USB, BLE, 2.4 GHz)](./docs/transports.md) | Mode switch & radio handoff, USB composite SRAM/EP0 ZLP rules, `openll` BLE (DLE 251 / MTU 247 / `hog.c` monotonic chord coalescing), verbatim 2.4 GHz protocol & adaptive `SEARCHING` backoff |
| [TFT LCD, CMED Media & H8563T RTC](./docs/lcd-media-rtc.md) | Strip-buffered `ST7789V` renderer (`7,200 B` RAM), 500 Hz gamma `PWM1`, live Dashboard + WPM/Bongo Cat, `CMED` v1 (`RAW565`/`PAL8`) binary format & U9 partitions, `H8563T` RTC & macOS auto-sync |
| [SMP Management Protocol & CLI Tools](./docs/config-protocol.md) | MCUmgr SMP Groups `0`, `1`, `64` (`flash_mgmt`), `66` (`openll_mgmt`), `68` (`cidoo_mgmt`), full CLI reference (`cidoo_ctl.py`, `cidoo_dfu.py`, `restore_original.py`, `cidoo_ota_flash`), Status RGB LED state machine |
| [Flashing, Keymap & Daily Usage](./docs/flashing-and-usage.md) | 4-layer keymap & ZMK Studio behaviors, zero-disassembly Stock → ZMK USB-HID install, safe MCUboot `--test --reset` updates (USB & BLE), macOS `launchd` RTC sync, restoring 100% stock |
| [Troubleshooting & Bug Post-Mortems](./docs/troubleshooting-and-bugs.md) | Engineering post-mortems (Windows USB Code 10 / B91 EP0 ZLP, 2.4 GHz held-key drop, BLE chord stagger, RF DMA freeze, D25F BTB XIP hang, audit fixes) & recovery playbook |

---

## Building & Flashing Firmware

### 1. Build
```bash
./build.sh
```
Produces signed MCUboot image at `build/zephyr/zmk.signed.bin`.

### 2. Flash via USB or BLE (Safe MCUboot `--test` Swap)
```bash
# Over USB CDC-ACM (replace with your current /dev/cu.usbmodem* port):
.venv/bin/python tools/cidoo_dfu.py --port /dev/cu.usbmodem2101 upload build/zephyr/zmk.signed.bin --test --reset

# Or wirelessly over BLE GATT:
.venv/bin/python tools/cidoo_dfu.py --ble upload build/zephyr/zmk.signed.bin --test --reset

# Verify Slot 0 confirmation after ~16s reboot:
.venv/bin/python tools/cidoo_dfu.py --port /dev/cu.usbmodem2101 list
```

---

## Hardware Control, RTC Auto-Sync & Custom 15 FPS LCD Media

All commands work over `--port /dev/cu.usbmodem*` or `--ble`:

```bash
# Live hardware, OS mode, battery, LCD (mode/brightness/WPM), 2.4 GHz RF, and RTC status
.venv/bin/python tools/cidoo_ctl.py --port /dev/cu.usbmodem2101 status

# Sync Mac local time to H8563T RTC (also runs automatically on USB plug-in via LaunchAgent)
.venv/bin/python tools/cidoo_ctl.py --port /dev/cu.usbmodem2101 sync-time

# Control TFT LCD (on | off | toggle | cycle | dashboard | slot1 | slot2 | replay-boot | brightness 1..5)
.venv/bin/python tools/cidoo_ctl.py --port /dev/cu.usbmodem2101 lcd brightness 3
.venv/bin/python tools/cidoo_ctl.py --port /dev/cu.usbmodem2101 lcd cycle

# Upload custom video (.mov/.mp4), animated GIF/WebP, or static image (.png/.jpg)
.venv/bin/python tools/cidoo_ctl.py --port /dev/cu.usbmodem2101 upload-media boot ../bootanimation.mov
.venv/bin/python tools/cidoo_ctl.py --port /dev/cu.usbmodem2101 upload-media slot1 image.png --fit cover
.venv/bin/python tools/cidoo_ctl.py --port /dev/cu.usbmodem2101 upload-media slot2 anim.gif --fps 15

# Trigger 2.4 GHz dongle pairing remotely
.venv/bin/python tools/cidoo_ctl.py --port /dev/cu.usbmodem2101 rf-pair
```

### macOS Automatic RTC Sync (`launchd`)
Installed at `~/Library/LaunchAgents/com.cidoo.v75plus.rtcsync.plist` running `tools/rtc_autosync.py`. Automatically syncs macOS local time to the H8563T RTC whenever the keyboard (`VID 0x1d50, PID 0x615e`) is plugged in over USB, plus once daily. Logs to `/tmp/cidoo-rtcsync.log`.

---

## Restoring Stock Firmware

Your read-only factory backups are stored in `../dumps/`:
- `v75plus_internal_1mb.bin` (full 1 MB internal flash)
- `v75plus_calibration_0xFE000.bin` (8 KB factory calibration/MAC)
- `v75plus_u9_external_8mb.bin` (full 8 MB U9 external flash)

To revert internal flash back to stock over USB (MCUmgr Group 64, never touches `>= 0xFE000`):
```bash
.venv/bin/python tools/restore_original.py --port /dev/cu.usbmodem2101 ../dumps/v75plus_internal_1mb.bin
```
