# SMP Management Protocol, CLI Tools & Status LED

All runtime configuration, telemetry, RTC sync, `U9` media uploads, MCUboot firmware updates, and raw flash stock restoration run over standard **MCUmgr SMP (Simple Management Protocol)** CBOR frames exposed on two transports simultaneously:

1. **USB CDC-ACM 0** (`conf/mcumgr.overlay`, first `/dev/cu.usbmodem*` on macOS or first COM port on Windows/Linux).
2. **Bluetooth LE GATT SMP Service** (`CONFIG_MCUMGR_TRANSPORT_BT=y`, 244 B notifications over 247 B ATT MTU).

---

## MCUmgr SMP Groups Overview

| Group ID | Handler File | Purpose |
|:---:|---|---|
| **0** (`OS`) | Zephyr `CONFIG_MCUMGR_GRP_OS` | `reset`, bootloader info, MCUmgr buffer parameters |
| **1** (`IMG`) | Zephyr `CONFIG_MCUMGR_GRP_IMG` | MCUboot Slot 0/1 image list, upload, test/confirm state |
| **64** (`PERUSER`) | `zmk/src/flash_mgmt.c` | Safe raw internal flash read/erase/write/commit (`< 0xFE000`) + USB diagnostics/stress |
| **66** (`PERUSER+2`) | `zmk/src/openll_mgmt.c` | Open BLE Link Layer (`openll`) radio power & arbitration counters |
| **68** (`PERUSER+4`) | `zmk/src/cidoo_mgmt.c` | CIDOO V75 Plus hardware status, RTC, LCD, U9 8 MB media, 2.4 GHz pairing, deep sleep |

---

## Group 64 — Raw Flash & USB Diagnostics (`flash_mgmt.c`)

Used by `tools/restore_original.py` to flash raw stock binaries (e.g., full 1 MB backup) over USB CDC-ACM without an SWS programmer, while protecting the factory calibration sector (`0xFE000..0xFFFFF`).

| Cmd ID | Op | Name | Request CBOR Keys | Response / Behavior |
|:---:|:---:|---|---|---|
| `0` | WRITE | `erase` | `off` (4 KB aligned), `len` | Erases internal flash sectors in staging region; hard-refuses any address `>= 0xFE000`. |
| `1` | WRITE | `write` | `off`, `data` (bstr) | Programs internal flash chunk; hard-refuses `>= 0xFE000`. |
| `2` | READ | `read` | `off`, `len` | Reads raw internal flash bytes (`rc`, `data`). |
| `3` | WRITE | `commit` | `src`, `len`, `crc32` | Verifies staged image CRC32, then jumps into an **ILM `.ram_code` trampoline** (disables interrupts + Andes D25F BTB) that copies staged flash to `0x00000` (`< 0xFE000`) and triggers a hardware reset. |
| `4` | READ | `usb_diag` | *(none)* | Returns B91 USB controller counters, transfer-slot snapshot, and persistent `b91usb/ring` fault log. |
| `5` | WRITE | `usb_stress` | `n` (count), `gap` (ms, default `3000`) | Triggers `b91_usb_stress_start(n, gap)` automated disconnect/reconnect stress cycles. |

---

## Group 66 — OpenLL BLE Radio Counters (`openll_mgmt.c`)

Enabled via `CONFIG_OPENLL_MGMT=y` (`conf/openll.conf`).

| Cmd ID | Op | Name | Description |
|:---:|:---:|---|---|
| `0` | READ | `stats` | Returns `openll` TX/RX PDU counts, CRC errors, connection events, sleep/idle runtime stats (`CONFIG_THREAD_RUNTIME_STATS=y`), and radio active time. |
| `1` | READ | `arb` | Returns `openll` radio scheduler/arbiter counters (advertising vs. connection slot timing, suspend/resume counts for 2.4 GHz handoff). |

---

## Group 68 — CIDOO V75 Plus Control (`cidoo_mgmt.c`)

| Cmd ID | Op | Name | Request CBOR Keys | Response CBOR Keys / Behavior |
|:---:|:---:|---|---|---|
| `0` | READ | `status` | *(none)* | Full telemetry snapshot: `mode` (switch), `vbus`, `chg`, `bat_pct`, `bat_mv`, `os`, `sleep_to`, `u9_id` (JEDEC `5e4017`), `lcd_on`, `lcd_mode`, `lcd_bri`, `lcd_to`, `lcd_12h`, `lcd_ms`, `boot`/`slot1`/`slot2` CMED metadata, `rf_*` (2.4 GHz state, channel, `dongle_id`, `tx_ok`, `tx_fail`, `rx_ack`, `rx_raw`, `rx_to`, `rec`, `rssi`), `rtc_*` (`year`, `mon`, `day`, `wday`, `hour`, `min`, `sec`, `vl`), `wpm`. |
| `1` | WRITE | `rtc_set` | `year`, `mon`, `day`, `wday`, `hour`, `min`, `sec` | Programs `H8563T` RTC over `PC5/PC6` I²C and clears the `VL` voltage-low flag. |
| `2` | READ | `u9_read` | `off` (`0..0x7FFFFF`), `len` (`1..256`) | Reads bytes from external 8 MB `U9` flash via `b91_pspi_mux`. Returns `rc`, `data`. |
| `3` | WRITE | `lcd` | `op` (`0..8`), optional `mode`, `bri`, `to`, `c12` | Controls LCD:<br>`0`=off, `1`=on, `2`=toggle, `3`=cycle mode, `4`=set `mode` (`0..2`), `5`=replay boot animation, `6`=set `bri` (`1..5`), `7`=set `to` (`0..5`), `8`=set `c12` (`0`/`1`). Returns `rc`, `lcd_mode`, `lcd_bri`, `lcd_to`, `lcd_12h`. |
| `4` | WRITE | `u9_erase` | `off` (64 KB aligned) | Pauses LCD playback (`cidoo_lcd_notify_u9_activity`), erases one 64 KB block in `U9`. |
| `5` | WRITE | `u9_write` | `off`, `data` (bstr, `<= 256 B`) | Programs up to 256 bytes into `U9` (page-aligned writes for maximum throughput). |
| `6` | WRITE | `media_cfg` | optional `mode`, `replay` | Clears U9 upload pause, rescans all three `CMED` partition headers on `U9`, optionally switches active mode or replays boot animation. |
| `7` | WRITE | `rf_pair` | *(none)* | Calls `cidoo_rf24g_start_pairing()` (starts 20-second pairing window; safely no-ops if keyboard is not in 2.4 GHz mode). |
| `8` | WRITE | `sleep` | `op` (`0`=set timeout, `1`=sleep now), `to` (`0..5`) | Sets persisted battery deep-sleep timeout (`5m/15m/30m/60m/120m/Never`) or triggers immediate deep sleep. |

---

## Host CLI Tools Reference (`tools/`)

Activate the project's Python virtual environment before running Python tools (`source .venv/bin/activate`).

### 1. `tools/cidoo_ctl.py` — Hardware Control, Telemetry & Media Uploader

Works over either `--port <cdc_device>` (USB CDC-ACM 0) or `--ble` (Bluetooth LE GATT SMP).

```bash
python3 tools/cidoo_ctl.py [--port /dev/cu.usbmodem* | --ble] <command> [args]
```

| Subcommand | Arguments | Description |
|---|---|---|
| `status` | *(none)* | Prints mode switch, VBUS/charging, battery % & mV, active OS, sleep timeout, `U9` JEDEC ID, `CMED` Boot/Slot1/Slot2 headers, LCD settings, 2.4 GHz RF counters & RSSI, and `H8563T` RTC date/time. |
| `sync-time` | *(none)* | Syncs host local wall-clock time to the `H8563T` RTC. |
| `rf-pair` | *(none)* | Starts the 20-second 2.4 GHz dongle pairing window (when switch is in 2.4G mode). |
| `u9-read` | `<offset> [length]` | Hex-dumps `1..256` bytes from `U9` external flash (accepts hex `0x...` or decimal). |
| `lcd` | `on \| off \| toggle \| cycle \| dashboard \| slot1 \| slot2 \| replay-boot` | Controls LCD power and active mode. |
| `lcd brightness` | `1..5` | Sets 500 Hz gamma-corrected `PWM1` backlight level. |
| `lcd timeout` | `30s \| 1m \| 2m \| 5m \| 10m \| never` | Sets LCD idle screen-off timeout. |
| `lcd clock` | `12h \| 24h` | Switches Dashboard wall-clock format. |
| `sleep` | `5m \| 15m \| 30m \| 60m \| 120m \| never \| now` | Sets battery deep-sleep timeout or enters deep sleep immediately. |
| `upload-media` | `<boot\|slot1\|slot2> <file> [--fit cover\|contain\|stretch] [--fps 15] [--format auto\|pal8\|raw565] [--max-frames N] [--bg R,G,B]` | Converts any video (`.mp4`/`.mov`), GIF/WebP, or image (`.png`/`.jpg`) to `CMED` v1 and flashes it to `U9`. Defaults: `--fit cover`, `--fps 15`, `--format auto` (`RAW565` for single image, `PAL8` for animation), `--max-frames` 75 (boot) / 85 (slots), `--bg 0,0,0`. |
| `import-stock` | `<v75plus_u9_external_8mb.bin> <boot\|slot1\|slot2> <start_blk> <count> [--fps 15] [--format auto\|pal8\|raw565]` | Extracts raw 64 KB RGB565 animation blocks from a backed-up stock 8 MB `U9` dump (e.g., block `28` = Moza, block `29` = Nyan Cat) and re-encodes them as `CMED` v1. |

### 2. `tools/cidoo_dfu.py` — MCUboot Firmware Updates (USB & BLE)

```bash
python3 tools/cidoo_dfu.py [--port /dev/cu.usbmodem* | --ble] <list | upload | confirm | reset>
```

| Subcommand | Flags / Args | Description |
|---|---|---|
| `list` | *(none)* | Lists Slot 0 and Slot 1 image versions, hashes, `active`/`confirmed`/`pending` flags. |
| `upload` | `<zmk.signed.bin> [--test \| --confirm] [--reset]` | Uploads signed ZMK image to Slot 1. **Always use `--test --reset`** for new builds so MCUboot automatically reverts on reset if anything breaks! |
| `confirm` | `[hash]` | Permanently confirms the active (or specified hash) image in Slot 0 after testing. |
| `reset` | *(none)* | Reboots the keyboard via MCUmgr OS reset. |

### 3. `tools/restore_original.py` — Stock Firmware Restoration Over USB

Uses Group `64` (`flash_mgmt.c`) to safely stage, verify CRC32, and commit a full raw binary (such as `../dumps/v75plus_internal_1mb.bin`) back to internal flash `0x00000..0xFDFFF` without opening the keyboard.

```bash
python3 tools/restore_original.py --port /dev/cu.usbmodem* [options] <firmware.bin>
```

| Flag | Description |
|---|---|
| `--info` | Inspect and validate the firmware binary without flashing. |
| `--read <OFFSET> <LENGTH>` | Read raw bytes from internal flash via Group `64`. |
| `--no-verify` | Skip readback verification of staged area (not recommended). |
| `-y`, `--yes` | Skip interactive `Type 'YES'` confirmation prompt. |

### 4. `tools/cidoo_ota_flash` (`cidoo_ota_flash.c`) — Initial Stock → ZMK USB-HID Flasher (macOS)

Native macOS IOKit USB-HID utility implementing the stock Evision/Telink OTA protocol (`VID 0x320F / PID 0x5055`, Usage Page `0xFFEF`):

```bash
./tools/cidoo_ota_flash --version                    # Verify stock OTA HID interface & firmware version
./tools/cidoo_ota_flash --flash build/bridge_ota.bin # Flash monolithic ZMK OTA bridge over USB (no disassembly)
```

Validates the `KNLT` magic at `0x20`, `5D 02` CRC marker at `0x06`, 16-byte body alignment, and trailing CRC32 before transmitting. (`tools/ota_flasher.py` and `tools/prepare_ota.py` provide cross-platform Python equivalents and OTA image packaging.)

### 5. `tools/rtc_autosync.py` — Automatic macOS Plug-In RTC Sync

Designed to be launched by macOS `launchd` (`com.cidoo.v75plus.rtcsync`) on USB hot-plug; scans `ioreg` for `VID 0x1D50 / PID 0x615E`, picks the first `IOCalloutDevice`, and invokes `cidoo_ctl.py sync-time`.

---

## Status RGB LED State Machine (`cidoo_hw.c`)

The single 3-channel RGB status LED under Caps Lock (`PC0` = Red, `PC7` = Green, `PA7` = Blue; **active-HIGH**) uses a strict priority hierarchy evaluated every `100 ms`:

| Priority | State | Color | Pattern | Notes |
|:---:|---|---|---|---|
| **1 (Highest)** | **Boot Indicator** | Red ↔ Green | **5× `200 ms` alternating pulses** (`1,000 ms` max) | Stops early once LCD draws its first frame. Uses only `PC0` (R) & `PC7` (G) — never touches `PA7` (Blue) so the 6-second SWS rescue window stays untouched. |
| **2** | **BLE Passkey Entry** | Blue ↔ Yellow | Fast alternating blink (`200 ms` Blue / `200 ms` Yellow) | Waiting for user to type 6-digit pairing PIN + Enter. |
| **3** | **Confirm / Feedback Flash** | Mode-specific | • Switch → USB: **Solid Purple (`1.0 s`)**<br>• Switch → BLE: **Solid Blue (`1.0 s`)**<br>• Switch → 2.4 GHz: **Solid Green (`1.0 s`)**<br>• BLE Connected: **Solid Blue (`2.0 s`)**<br>• 2.4 GHz Connected: **Solid Green (`2.0 s`)**<br>• OS Toggle (Mac / Win): **Purple double-blink once (`400 ms` total: `100 ms` ON / `100 ms` OFF × 2)** | Visual confirmation when switching transports, connecting wirelessly, or toggling Mac/Win OS mode. |
| **4** | **2.4 GHz Active Discovery** | Green / Yellow | • **Pairing (`Fn+4`, 20 s):** Fast **Green** blink (`200 ms` ON / `200 ms` OFF)<br>• **Searching (dongle absent):** Slow **Yellow** blink (`400 ms` ON / `1,200 ms` OFF) | Cleared immediately upon `CONNECTED` (triggers Priority 3 Green flash). |
| **5** | **BLE Active Discovery** | Blue | • **Open / Pairing:** Fast **Blue** blink (`200 ms` ON / `200 ms` OFF)<br>• **Reconnecting (bonded):** Slow **Blue** blink (`400 ms` ON / `1,200 ms` OFF) | Cleared immediately upon BLE link established. |
| **6** | **Caps Word / Caps Lock** | Cyan / White | • **Caps Word (`Fn+Caps`):** Solid **Cyan**<br>• **Caps Lock:** Solid **White** | Caps Word updates instantaneously via `zmk_caps_word_state_changed_cb()`; Caps Lock tracks HID LED indicator bit 1 across USB, BLE, and 2.4 GHz. |
| **7 (Lowest)** | **Low Battery (`<= 15%`)** | Red | **Constant blink (`1.0 s` ON / `1.0 s` OFF)** on battery only (`VBUS = 0`) | Charging LED is intentionally **Off** (the LCD Dashboard displays the charging lightning bolt). |

> **Hardware Note:** Because `PA7` (Blue) is locked in SWS mode during the first `6,000 ms` after boot, any color containing Blue (Blue, Purple, Cyan, White) silently masks off `PA7` until `t >= 6 s` to preserve unbrickable SWS recovery.

---

## Related Documentation

- [ZMK Firmware Architecture](./zmk-firmware.md)
- [LCD, CMED Media & H8563T RTC](./lcd-media-rtc.md)
- [Flashing, Keymap & Daily Usage](./flashing-and-usage.md)
