# TFT LCD, CMED v1 Media Format & H8563T RTC

The CIDOO V75 Plus includes a 1.14" **240×135 RGB565 `ST7789V` TFT LCD**, an **8 MB `ZB25VQ64ASIG` (`U9`) external SPI flash** dedicated to custom graphics/animations, and a battery-backed **`H8563T` I²C Real-Time Clock** (`PC5/PC6`). This document describes the ZMK driver stack, dashboard UI, `CMED` v1 binary media format, and macOS automatic RTC synchronization.

---

## ST7789V TFT LCD Architecture (`cidoo_lcd.c`)

### Hardware Configuration

| Parameter | Value |
|---|---|
| Controller / Panel | Sitronix `ST7789V`, `240 × 135` landscape (`MADCTL = 0x70`, `COLMOD = 0x55` RGB565) |
| Panel Offset | `X: 40..279` (`LCD_X_OFF = 40`), `Y: 52..186` (`LCD_Y_OFF = 52`) |
| SPI Bus | Hardware `PSPI` @ **24 MHz** (shared with `U9` & Matrix Cols 13–15 via `b91_pspi_mux.c`) |
| Control Pins | `CS# = PD0`, `DC = PE2`, `RST = PE3` (**inverted** via NPN transistor — drive `LOW` to run, `HIGH` to hold in reset), `BL = PE1` (`U9 CS# = PC4`) |
| Power Rail | `PC2` (`HIGH` = 3.3 V ON via MOSFET); tristate all SPI/LCD pins before turning `PC2` OFF |

### Strip-Buffered `.ram_code` Renderer

Stock firmware allocated a full-frame `64,800 B` (`240 × 135 × 2 B`) framebuffer in SRAM. Because Zephyr + ZMK + `openll` + USB + ZMK Studio must coexist inside the B91's 128 KB DLM, `cidoo_lcd.c` renders in **9 horizontal strips of 15 rows**:

- **Strip size:** `240 × 15 × 2 B = 7,200 B` (saves **57.6 KB** of RAM!).
- **Hot-path placement:** The `24 MHz` `PSPI` burst transfer loop and the `PAL8 → RGB565` palette expansion loop live in Instruction SRAM (`.ram_code` / `RAM_ILM`) so XIP flash latency never stalls the SPI FIFO.
- **Bus arbitration:** Between each 15-row strip (and during U9 reads), `b91_pspi_mux.c` briefly releases `PB5–PB7` so the 1 ms matrix scanner (`kscan_gpio_matrix.c`) never misses keystrokes on Columns 13–15 (`Del`, `PgUp`, `PgDn`, `Right`, etc.).
- **Measured throughput:** ~`42–45 ms` per full 240×135 frame (**~22–23 FPS ceiling**), comfortably sustaining locked **15 FPS** animations with zero keystroke drop.

### Gamma-Corrected Hardware Backlight (`PWM1` @ `500 Hz`)

`PE1` is driven by Telink hardware `PWM1` (`1 MHz` tick clock, period `2000` ticks = **`500 Hz`**, eliminating audible coil whine and visible flicker):

| Level | `PWM1` Duty (of `2000`) | Electrical Duty | Visual Brightness (Gamma ~2.2) |
|:---:|---:|---:|---|
| `1` | `40` | `2.0%` | Very dim (night use) |
| `2` | `160` | `8.0%` | Low |
| `3` | `440` | `22.0%` | Medium |
| `4` | `1040` | `52.0%` | High |
| `5` *(default)* | `100% DC HIGH` | `100.0%` | Full brightness (direct GPIO HIGH, zero PWM overhead) |

Controls: `Fn + Up` / `Fn + Down` (or `cidoo_ctl.py lcd brightness 1..5`). Persisted to NVS `cidoo/lcd` after a 5-second debounce.

### LCD Idle Timeout & Power Toggle

| Index | Timeout | Shortcut / CLI |
|:---:|---|---|
| `0` | `30s` | `Fn + Left` / `Fn + Right` cycles index `0..5` |
| `1` | `1m` | `cidoo_ctl.py lcd timeout 30s\|1m\|2m\|5m\|10m\|never` |
| `2` | `2m` | |
| `3` *(default)* | `5m` | |
| `4` | `10m` | |
| `5` | `Never` | |

- `Fn + RShift` (`&cidoo_lcd_tog`) manually toggles the LCD ON/OFF (turning the display OFF sleeps the ST7789V and gates `PE1` backlight).
- Any keypress automatically wakes the LCD from idle sleep without consuming the keystroke.

---

## Display Modes & Live Dashboard

Cycle display modes with `Fn + Enter` (`&cidoo_lcd_mode`) or `cidoo_ctl.py lcd <dashboard|slot1|slot2|cycle>`:

1. **Mode 0 — Live Dashboard (`CIDOO_LCD_MODE_DASHBOARD`):**
   - **Top Status Bar:**
     - Active connection pill: `USB` (cyan), `BLE 1/2/3` (blue, with live link/pairing state + RSSI dBm when connected), or `2.4G` (green, with live RSSI dBm or `SRCH`/`PAIR`).
     - Per-slot OS badge: `MAC` / `WIN`.
     - Active layer indicator (`MAC`, `WIN`, `M-FN`, `W-FN`), `C`/`N`/`S` lock badges (where the `C` badge switches to a purple **`W`** pill while **Caps Word** is active), and ZMK Studio unlock badge.
     - Battery percentage + graphical cell meter + charging lightning bolt (`PC3` / `PE4`).
   - **Center Clock & Date:**
     - Large anti-aliased wall clock sourced from the `H8563T` RTC (`24h` default or `12h AM/PM` toggled via `Fn + \` / `&cidoo_lcd_clk_fmt`), plus day-of-week and date.
   - **Bottom Interactive Strip:**
     - Live typing **WPM gauge** (from `CONFIG_ZMK_WPM=y`) paired with an **animated Bongo Cat** (`cidoo_bongo_art.h`) whose paws alternate in real time with every keypress and revert to the idle resting pose after 5 seconds without input.
   - **Overlay Toasts:**
     - Brief non-blocking banner notifications for brightness, LCD timeout, sleep timeout, OS toggle, 2.4 GHz pairing, BLE profile switch, and the 2-second abortable `"Sleeping..."` countdown (`Fn + /`).
2. **Mode 1 — Custom Media Slot 1 (`CIDOO_LCD_MODE_SLOT1`):** Plays the `CMED` v1 image or looping animation stored in `U9` Slot 1 (`0x2A0000`).
3. **Mode 2 — Custom Media Slot 2 (`CIDOO_LCD_MODE_SLOT2`):** Plays the `CMED` v1 image or looping animation stored in `U9` Slot 2 (`0x550000`).
4. **Boot Splash (`Boot` partition, `0x000000`):** Automatically plays for up to 5 seconds at power-on (or on demand via `cidoo_ctl.py lcd replay-boot`), then transitions seamlessly to the saved active mode.

---

## External 8 MB Flash (`U9`) & `CMED` v1 Media Format

### Fixed 8 MB Partition Table (`ZB25VQ64ASIG`, 128 × 64 KB Blocks)

Unlike the stock firmware (which hardcoded raw RGB565 block offsets), ZMK divides `U9` into three fixed, non-overlapping self-describing `CMED` v1 partitions:

| Partition | Start Address | End Address | Size | Capacity (`PAL8`, 32,912 B/frame) | Capacity (`RAW565`, 64,800 B/frame) |
|---|---|---|---|---|---|
| **Boot** | `0x000000` | `0x29FFFF` | 42 × 64 KB (`2,688 KB`) | Up to **83 frames** (`5.5 s` @ 15 FPS) | Up to **42 frames** (`2.8 s` @ 15 FPS) |
| **Slot 1** | `0x2A0000` | `0x54FFFF` | 43 × 64 KB (`2,752 KB`) | Up to **85 frames** (`5.6 s` @ 15 FPS) | Up to **43 frames** (`2.8 s` @ 15 FPS) |
| **Slot 2** | `0x550000` | `0x7FFFFF` | 43 × 64 KB (`2,752 KB`) | Up to **85 frames** (`5.6 s` @ 15 FPS) | Up to **43 frames** (`2.8 s` @ 15 FPS) |

### `CMED` v1 Binary Header (`64 B`, packed little-endian)

Stored at offset `+0x0000` of each partition (`struct cidoo_cmed_hdr` in `zmk/include/cidoo_lcd.h`):

| Offset | Size | Type | Field | Value / Description |
|---:|---:|---|---|---|
| `0x00` | 4 B | `uint32_t` | `magic` | `0x44454D43` (`"CMED"` little-endian) |
| `0x04` | 1 B | `uint8_t` | `version` | `1` |
| `0x05` | 1 B | `uint8_t` | `format` | `1 = RAW565`, `2 = PAL8` |
| `0x06` | 2 B | `uint16_t` | `fps` | Target playback rate (`1..30`, default `15`) |
| `0x08` | 2 B | `uint16_t` | `frame_count` | Number of contiguous frames starting at `+0x0040` |
| `0x0A` | 2 B | `uint16_t` | `width` | `240` |
| `0x0C` | 2 B | `uint16_t` | `height` | `135` |
| `0x0E` | 2 B | `uint16_t` | `reserved0` | `0` |
| `0x10` | 4 B | `uint32_t` | `frame_bytes` | `64800` (`RAW565`) or `32912` (`PAL8`) |
| `0x14` | 44 B | `uint8_t[44]` | `reserved` | Zero-filled |

### Pixel Formats

| Format | ID | Bytes / Frame | Frame Layout | Best For |
|---|:---:|---:|---|---|
| **`RAW565`** | `1` | `64,800 B` | `240 × 135` big-endian RGB565 pixels (matches ST7789V wire order directly) | Static images (`frame_count == 1`) requiring full 16-bit gradients |
| **`PAL8`** | `2` | `32,912 B` | `512 B` per-frame palette (`256 × uint16_t` big-endian RGB565) followed by `32,400 B` (`240 × 135`) 8-bit palette indices | Animations (halves U9 storage & doubles upload speed; expanded in-place inside `.ram_code` per 15-row strip with negligible visual loss) |

### Uploading Custom Media & Importing Stock Animations

`tools/cidoo_ctl.py` automatically decodes videos (`.mp4`, `.mov` via `ffmpeg`), GIFs/WebPs, and static images (`.png`, `.jpg` via `Pillow`), quantizes animations to per-frame adaptive 256-color `PAL8` (or keeps static images as `RAW565` in `--format auto`), erases only the needed 64 KB blocks, streams chunks over MCUmgr Group `68`, and triggers `cidoo_lcd_rescan_media()`:

```bash
# Upload an MP4/GIF animation to Slot 1 at 15 FPS (cover crop)
python3 tools/cidoo_ctl.py --port /dev/cu.usbmodem* upload-media slot1 animation.gif --fps 15 --fit cover

# Upload a static wallpaper to Slot 2 (auto -> RAW565)
python3 tools/cidoo_ctl.py --port /dev/cu.usbmodem* upload-media slot2 wallpaper.png --fit contain --bg 0,0,0

# Re-import frames from the backed-up stock 8 MB U9 dump (e.g., block 29 = Nyan Cat)
python3 tools/cidoo_ctl.py --port /dev/cu.usbmodem* import-stock ../dumps/v75plus_u9_external_8mb.bin slot1 29 12 --fps 15
```

> During `u9_erase` / `u9_write`, `cidoo_mgmt.c` calls `cidoo_lcd_notify_u9_activity()` to pause LCD playback briefly so U9 programming runs at full speed without PSPI bus contention, then resumes cleanly when `media_cfg` commits.

---

## H8563T External RTC (`cidoo_rtc.c`)

### Hardware & Bit-Banged I²C

| Parameter | Value |
|---|---|
| Chip | `H8563T` (PCF8563-compatible CMOS RTC, 32.768 kHz crystal, powered by main battery rail) |
| 7-bit I²C Address | `0x51` (`0xA2` write / `0xA3` read) |
| Pins | `SCL = PC5`, `SDA = PC6` (open-drain bit-banged I²C in `cidoo_rtc.c` — zero conflict with `PSPI` or matrix) |
| Registers | `0x02..0x08` BCD seconds (bit 7 = `VL` voltage-low flag), minutes, hours, days, weekdays (`0..6`), century/months (`bit 7 = C`), years (`00..99` → `2000..2099`) |

`cidoo_rtc.c` reads the chip once per second for the dashboard clock and checks the `VL` (Voltage Low) bit so an uninitialized or battery-drained RTC is visibly reported via `cidoo_ctl.py status`.

### Automatic macOS Plug-In Time Sync (`launchd`)

Because the RTC only needs wall-clock synchronization occasionally (e.g., after daylight saving changes or battery drain), `tools/rtc_autosync.py` pairs with a macOS `LaunchAgent` (`com.cidoo.v75plus.rtcsync`) using an `IOKit` USB device matching stream (`idVendor = 7504` / `0x1D50`, `idProduct = 24926` / `0x615E`):

1. Whenever the CIDOO V75 Plus is plugged into macOS over USB (and once every 24 hours via `StartInterval = 86400`), `launchd` invokes `tools/rtc_autosync.py`.
2. `rtc_autosync.py` queries `ioreg -r -c IOUSBHostDevice` to find the keyboard's first `IOCalloutDevice` (the MCUmgr CDC-ACM port), waits 1 second for USB setup to settle, and runs:
   ```bash
   python tools/cidoo_ctl.py --port <detected_port> sync-time
   ```
3. Logs are written to `/tmp/cidoo-rtcsync.log`.

See [Flashing, Keymap & Daily Usage](./flashing-and-usage.md#macos-automatic-rtc-sync-setup) for installation instructions for the `LaunchAgent` plist.

---

## Related Documentation

- [Hardware Architecture & Pinout](./architecture.md)
- [SMP Management Protocol & CLI Tools](./config-protocol.md)
- [Flashing, Keymap & Daily Usage](./flashing-and-usage.md)
