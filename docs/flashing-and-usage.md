# Flashing, Keymap & Daily Usage

This guide covers the default 4-layer keymap, all `Fn` shortcuts, initial zero-disassembly installation from stock firmware, safe daily ZMK updates over USB or BLE, macOS automatic RTC sync, and restoring 100% stock firmware.

---

## Default Keymap (`cidoo_v75plus.keymap`)

The CIDOO V75 Plus ships with a **79-key ANSI** layout configured across **4 ZMK Studio-editable layers**:

| Layer | Name | Purpose |
|:---:|---|---|
| **0** | `MAC` | macOS Base: `F1–F12` = Brightness, Mission Control, Spotlight, Launchpad, Screenshot (`Cmd+Shift+4`), Media (`Prev/Play/Next`), Volume (`Mute/Dn/Up`); bottom row `LCtrl / LAlt / LCmd / Space / RCmd / Fn(2)`. |
| **1** | `WIN` | Windows Base: standard `F1–F12`; bottom row `LCtrl / LWin / LAlt / Space / RAlt / Fn(&trans -> 2)`. |
| **2** | `M-FN` | Shared/Mac Fn layer: restores raw `F1–F12` on the top row (for Mac) + all hardware/LCD/wireless shortcuts below (single source of truth in ZMK Studio). |
| **3** | `W-FN` | Windows Fn overlay (auto-activated via `conditional_layers` when `WIN` + `M-FN` are both active): top row = Brightness (`F1–F2`), Task View (`Win+Tab`, `F3`), Search (`Win+S`, `F4`), File Explorer (`Win+E`, `F5`), Print Screen (`F6`), Media (`F7–F9`), Volume (`F10–F12`); Rows 1–5 are `&trans` inheriting Layer 2 (`M-FN`). |

> Every custom behavior below is registered as a ZMK devicetree behavior (`cidoo_lcd.dtsi`, `rainy75_ble.dtsi`) and can be remapped live in **ZMK Studio** without recompiling. ZMK's `&out` behavior is disabled because the physical 3-position slide switch exclusively controls output transport.

### Complete `Fn` Shortcut Reference

| Shortcut | Behavior | Function |
|---|---|---|
| `Fn + Esc` | `&studio_unlock` | Unlock **ZMK Studio** for live keymap editing (over USB or BLE) |
| `Fn + 1` / `2` / `3` | `&bt_sel_ble 0..2` | Select Bluetooth LE Profile 1 / 2 / 3 (opens pairing automatically if slot is empty; BLE switch position only) |
| `Fn + 4` | `&cidoo_rf24g_pair` | Start **2.4 GHz dongle pairing** (20-second window, fast Green LED; 2.4G switch position only) |
| `Fn + 5` (hold 2 s) | `&cidoo_bt_clr` | Clear/unpair the currently selected BLE profile after holding 2 s (BLE switch position only; ignores accidental taps) |
| `Fn + Caps` | `&caps_word` | Activate ZMK Caps Word (Solid Cyan LED + purple `W` LCD badge) |
| `Fn + RAlt` / `RCmd` | `&cidoo_os_tog` | Toggle **MAC ↔ WIN** base layer for the **current transport slot** (persisted per-slot in NVS `cidoo/os`) |
| `Fn + Enter` | `&cidoo_lcd_mode` | Cycle TFT LCD display mode: **Dashboard → Slot 1 → Slot 2** |
| `Fn + RShift` | `&cidoo_lcd_tog` | Toggle TFT LCD display **ON / OFF** |
| `Fn + Up` / `Down` | `&cidoo_lcd_bri_up` / `_dn` | Adjust LCD brightness **1–5** (`500 Hz` gamma-corrected `PWM1`) |
| `Fn + Left` / `Right` | `&cidoo_lcd_to_dn` / `_up` | Adjust LCD idle screen-off timeout: `30s → 1m → 2m → 5m → 10m → Never` |
| `Fn + \` | `&cidoo_lcd_clk_fmt` | Toggle Dashboard wall clock **24h ↔ 12h AM/PM** |
| `Fn + ,` / `.` | `&cidoo_sleep_to_dn` / `_up` | Adjust battery deep-sleep timeout: `5m → 15m → 30m → 60m → 120m → Never` |
| `Fn + /` | `&cidoo_sleep_now` | Trigger manual deep sleep (**2-second abortable countdown**; wakes **only** on `Fn + /` or slide switch off/on, unlike timeout sleep which wakes on any key) |
| `Fn + Del` / `PgUp` / `PgDn` | `&kp INS` / `HOME` / `END` | Navigation keys (`Insert`, `Home`, `End`) |

---

## Installing ZMK Firmware

> **Before your first flash:** Back up your stock 1 MB internal flash (`U2`, especially the `0xFE000..0xFFFFF` factory RF/ADC calibration sector!) and optionally your 8 MB external flash (`U9`) following the [Hardware Dumping & Backup Guide](./hardware-dumping.md).

### Method A: Stock → ZMK Over USB HID (Zero Disassembly, macOS)

The stock CIDOO V75 Plus bootloader includes an **Evision/Telink USB-HID OTA** endpoint (`VID 0x320F / PID 0x5055`, Usage Page `0xFFEF`). Using `./build.sh -a` and `tools/cidoo_ota_flash`, you can install MCUboot + ZMK over USB without opening the case:

1. **Build all artifacts** (MCUboot, signed ZMK app, combined image, and monolithic OTA bridge):
   ```bash
   cd cidoov75plus-zmk
   ./build.sh -a
   ```
2. **Plug the keyboard into USB** with the top slide switch in the **Center (USB)** position.
3. **Verify stock OTA interface connectivity:**
   ```bash
   ./tools/cidoo_ota_flash --version
   ```
4. **Flash the monolithic OTA bridge:**
   ```bash
   ./tools/cidoo_ota_flash --flash build/bridge_ota.bin
   ```
   The stock firmware receives the bridge image, validates its `KNLT` header + CRC32, reboots into the bridge, which installs MCUboot at `0x00000` and opens MCUmgr over USB CDC-ACM.
5. **Upload and confirm the full signed ZMK application** via `cidoo_dfu.py`:
   ```bash
   source .venv/bin/activate
   python3 tools/cidoo_dfu.py --port /dev/cu.usbmodem* upload build/zephyr/zmk.signed.bin --test --reset
   ```
6. **Verify typing & wireless**, then confirm Slot 0 permanently:
   ```bash
   python3 tools/cidoo_dfu.py --port /dev/cu.usbmodem* confirm
   ```

### Method B: Direct SWS Flashing (Hardware Programmer / Unbrick)

If you have an ESP32/SWS programmer wired to `J1` (see [Hardware Dumping & SWS Recovery](./hardware-dumping.md#6-bare-metal-sws-recovery-flashing-flash_b91_flashpy)), flash the combined MCUboot + signed app image directly:

```bash
./build.sh -m -c
python3 ../flash_b91_flash.py build/combined.bin --port /dev/cu.usbserial-*
```

`flash_b91_flash.py` enforces `SAFE_LIMIT = 0xFE000` so factory calibration at `0xFE000..0xFFFFF` is never overwritten.

---

## Daily Firmware Updates (MCUboot Safe Test-and-Confirm)

Once ZMK is installed, **never skip `--test --reset`**. MCUboot's swap-with-revert mechanism guarantees that a broken build automatically rolls back to your last known-good firmware on the next reset/power cycle.

### Over USB CDC-ACM

```bash
cd cidoov75plus-zmk
./build.sh

# 1. Identify the first CDC-ACM port (mcumgr is always the lower-numbered interface)
ls /dev/cu.usbmodem*

# 2. Upload to Slot 1 and mark for a single test boot
source .venv/bin/activate
python3 tools/cidoo_dfu.py --port /dev/cu.usbmodem<N> upload build/zephyr/zmk.signed.bin --test --reset

# 3. After ~16 s reboot (MCUboot swap + 5 s watchdog-guarded boot), mcuboot_confirm.c
#    auto-confirms Slot 0 once healthy post-init scheduling succeeds.
#    Verify Slot 0 shows confirmed=True:
python3 tools/cidoo_dfu.py --port /dev/cu.usbmodem<N> list
```

> **Manual-confirm mode (`--test-image`):** Build with `./build.sh --test-image` to disable auto-confirmation if you want to manually test USB/BLE/2.4G before running `python3 tools/cidoo_dfu.py --port /dev/cu.usbmodem<N> confirm`.

### Over Bluetooth LE (Wireless OTA)

```bash
source .venv/bin/activate
python3 tools/cidoo_dfu.py --ble upload build/zephyr/zmk.signed.bin --test --reset
# After ~16 s reboot, verify Slot 0 is active & confirmed:
python3 tools/cidoo_dfu.py --ble list
```

> **Throughput:** USB DFU transfers a ~359 KB signed image in **~21.3 s (`~16.5 KB/s`)** (stress-tested 3/3 consecutive runs, `1.08 MB` continuous, zero stalls); BLE OTA transfers over `openll` (`251 B` DLE / `247 B` ATT MTU) complete in **~51 s (`~6.9 KB/s`)**. Both options are rock-solid and interchangeable.

---

## macOS Automatic RTC Sync Setup

To keep the `H8563T` Dashboard clock automatically synced whenever you plug the keyboard into macOS via USB (and once every 24 hours if left plugged in):

1. Create `~/Library/LaunchAgents/com.cidoo.v75plus.rtcsync.plist` (adjusting paths to your local checkout):
   ```xml
   <?xml version="1.0" encoding="UTF-8"?>
   <!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
   <plist version="1.0">
   <dict>
       <key>Label</key>
       <string>com.cidoo.v75plus.rtcsync</string>
       <key>ProgramArguments</key>
       <array>
           <string>/path/to/cidoov75plus-zmk/.venv/bin/python</string>
           <string>/path/to/cidoov75plus-zmk/tools/rtc_autosync.py</string>
       </array>
       <key>LaunchEvents</key>
       <dict>
           <key>com.apple.iokit.matching</key>
           <dict>
               <key>com.cidoo.v75plus.usb</key>
               <dict>
                   <key>IOProviderClass</key>
                   <string>IOUSBHostDevice</string>
                   <key>IOMatchLaunchStream</key>
                   <true/>
                   <key>idVendor</key>
                   <integer>7504</integer>
                   <key>idProduct</key>
                   <integer>24926</integer>
               </dict>
           </dict>
       </dict>
       <key>RunAtLoad</key>
       <true/>
       <key>StartInterval</key>
       <integer>86400</integer>
       <key>StandardOutPath</key>
       <string>/tmp/cidoo-rtcsync.log</string>
       <key>StandardErrorPath</key>
       <string>/tmp/cidoo-rtcsync.log</string>
   </dict>
   </plist>
   ```
2. Load the LaunchAgent:
   ```bash
   launchctl bootstrap gui/$(id -u) ~/Library/LaunchAgents/com.cidoo.v75plus.rtcsync.plist
   ```
3. Verify sync output in `/tmp/cidoo-rtcsync.log` or run manually:
   ```bash
   python3 tools/cidoo_ctl.py --port /dev/cu.usbmodem* sync-time
   ```

---

## Restoring 100% Stock Firmware

Because ZMK includes `CONFIG_FLASH_MGMT=y` (Group `64`) with a RAM-resident flash trampoline, you can revert to your backed-up stock firmware over USB without opening the keyboard:

### Method 1: Over USB CDC-ACM (Recommended, Zero Disassembly)

```bash
source .venv/bin/activate
python3 tools/restore_original.py --port /dev/cu.usbmodem* ../dumps/v75plus_internal_1mb.bin
```

`restore_original.py`:
1. Validates the stock binary (`KNLT` / reset vectors) and truncates safely at `0xFE000` so factory calibration is never touched.
2. Stages the image in unused flash and verifies every byte (`CRC32`).
3. Only after verification passes, sends `commit` (`Group 64, Cmd 3`) to run the ILM `.ram_code` copy-and-reset trampoline.
4. Reboots directly into stock CIDOO V75 Plus firmware.

> If you replaced the stock animations in `U9` with ZMK `CMED` slots and want the factory GIFs back under stock firmware, re-upload stock `U9` graphics using the official CIDOO USB-HID screen tool (or restore `../dumps/v75plus_u9_external_8mb.bin` via SWS/PSPI).

### Method 2: Over SWS (Hardware Recovery)

If USB is unreachable, wire your ESP32 SWS programmer to `J1` during the 6-second boot window (or reset-halt on power-on) and run:

```bash
python3 ../flash_b91_flash.py ../dumps/v75plus_internal_1mb.bin --port /dev/cu.usbserial-*
```

---

## Related Documentation

- [Hardware Dumping & SWS Recovery](./hardware-dumping.md)
- [SMP Management Protocol & CLI Tools](./config-protocol.md)
- [LCD, CMED Media & H8563T RTC](./lcd-media-rtc.md)
- [Troubleshooting & Bug Post-Mortems](./troubleshooting-and-bugs.md)
