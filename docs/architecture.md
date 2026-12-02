# CIDOO V75 Plus — Hardware Architecture & Pinout

This document describes the complete hardware platform of the **CIDOO V75 Plus** as verified from full 1 MB internal (`U2`) and 8 MB external (`U9`) flash dumps, live register probing over Telink Swire (SWS), and our working ZMK firmware port.

---

## 1. Platform Overview

The CIDOO V75 Plus is a single-chip wireless mechanical keyboard built around the **Telink `TLSR9511B`** (B91 family) 32-bit RISC-V SoC with an IPS TFT LCD, an external 8 MB SPI flash for media, and a dedicated hardware Real-Time Clock.

| Subsystem | Component / Specification | Interface / Notes |
| :--- | :--- | :--- |
| **Main MCU (`U2`)** | **Telink `TLSR9511B`** (B91, 48-pin QFN, AndesCore D25F `rv32imafc` + Andes V5 extensions, 48 MHz) | 128 KB ILM + 128 KB DLM SRAM, native USB 2.0 FS, integrated 2.4 GHz BLE + Telink Private 2M radio |
| **Internal Flash (in-package)** | **Puya `P25Q80U`** (1 MB, JEDEC `85 60 14`) | Internal `MSPI` (`0x80140100`), XIP mapped at `0x20000000` |
| **External SPI Flash (`U9`)** | **Zbit `ZB25VQ64ASIG`** (8 MB / 64 Mbit, JEDEC `5E 40 17`, Dual-ID `0x165E`) | Shared `PSPI` (`PB5/PB6/PB7`), `CS# = PC4`, 3.3 V rail gated by `PC2` |
| **TFT LCD** | **1.14" IPS `240×135` RGB565 (`ST7789V`)** | Shared `PSPI` (`PB5/PB7`), `CS# = PD0`, `DC = PE2`, `RST = PE3`, `BL = PE1` (`PWM1`), 3.3 V rail gated by `PC2` |
| **Real-Time Clock** | **`H8563T`** (NXP PCF8563-compatible, 7-bit I2C addr `0x51`) | Bit-banged I2C: `SCL = PC5`, `SDA = PC6` (hardware I2C unused) |
| **Key Matrix** | **6 Rows × 16 Columns** (`col2row`, 79 ANSI keys; top-right houses LCD) | Rows: `PE0, PD2–PD6` / Cols: `PE5–PE7, PA0–PA4, PB0–PB7` |
| **Mode Slide Switch** | **3-Position Hardware Switch** (2.4 GHz / USB / BLE) | `PD7` + `PC1` (active-LOW inputs with internal pull-ups) |
| **Status RGB LED** | **Single 3-Color Indicator LED** (under Caps Lock) | `PC0` (Red), `PC7` (Green), `PA7` (Blue — shared with `SWS`!) |
| **Power & Battery** | 3.7 V Li-Po + Charger IC + Peripheral 3.3 V MOSFET | `PD1` (SARADC `0x0A`, 1:1 divider), `PE4` (USB 5 V VBUS), `PC3` (`CHRG#`), `PC2` (3.3 V rail enable) |
| **USB Interface** | USB 2.0 Full-Speed (`PA5 = D-`, `PA6 = D+`) | Stock `VID 0x320F / PID 0x5055`; ZMK `VID 0x1D50 / PID 0x615E` |
| **Stock 2.4 GHz Dongle** | Unmodified Evision/Telink USB receiver (`VID 0x320F / PID 0x5088`) | Telink Private 2M RF (`2405–2476 MHz`), 5-byte access code, CRC-16/MODBUS |
| **Per-Key RGB Backlight** | **Not physically present on `TLSR9511B`** | All 40 MCU pins are fully occupied (see Section 2) |

---

## 2. Complete 40-Pin GPIO Map (`TLSR9511B`)

Every single one of the 40 GPIOs across Ports A–E (`0x80140300–0x80140327`) is accounted for:

| Pin | Direction / Mode (Active) | Deep Sleep State | Function |
| :--- | :--- | :--- | :--- |
| **`PA0`–`PA4`** | Push-pull Output (active-LOW) | 100 kΩ pull-down | **Matrix Columns 3–7** |
| **`PA5`** | Alt Func (`USB_DM`) | Unchanged | **USB `D-`** |
| **`PA6`** | Alt Func (`USB_DP`) | Unchanged | **USB `D+`** |
| **`PA7`** | Hardware `SWS` (first `>= 6 s` + boot anim) → Push-pull Output | Restored to **`SWS`** | **Swire Debug (`J1` Top)** / **Status LED Blue** |
| **`PB0`–`PB4`** | Push-pull Output (active-LOW) | 100 kΩ pull-down | **Matrix Columns 8–12** |
| **`PB5`** | Output / Alt Func 1 (`PSPI_CLK`) | 100 kΩ pull-down | **Matrix Col 13** ↔ **`PSPI_CLK`** (muxed) |
| **`PB6`** | Output / Alt Func 1 (`PSPI_MISO`) | 100 kΩ pull-down | **Matrix Col 14** ↔ **`PSPI_MISO`** (muxed) |
| **`PB7`** | Output / Alt Func 1 (`PSPI_MOSI`) | 100 kΩ pull-down | **Matrix Col 15** ↔ **`PSPI_MOSI`** (muxed) |
| **`PC0`** | Push-pull Output (active-HIGH) | LOW + 100 kΩ PD | **Status LED Red** |
| **`PC1`** | Input + pull-up | 1 MΩ PU + edge wakeup | **Mode Switch Bit A** (active-LOW = BLE) |
| **`PC2`** | Push-pull Output (active-HIGH) | LOW + 100 kΩ PD | **Peripheral 3.3 V MOSFET Gate** (LCD + `U9`) |
| **`PC3`** | Input + pull-up | Unchanged | **Charger `CHRG#`** (`0` = charging, `1` = full) |
| **`PC4`** | Push-pull Output (idle HIGH) | LOW (rail off) | **External 8 MB Flash `U9` `CS#`** (active-LOW) |
| **`PC5`** | Open-drain / Output + pull-up | Unchanged | **`H8563T` RTC `SCL`** (bit-banged I2C) |
| **`PC6`** | Bidirectional + pull-up | Unchanged | **`H8563T` RTC `SDA`** (bit-banged I2C) |
| **`PC7`** | Push-pull Output (active-HIGH) | LOW + 100 kΩ PD | **Status LED Green** |
| **`PD0`** | Push-pull Output (idle HIGH) | LOW (rail off) | **`ST7789V` LCD `CS#`** (active-LOW) |
| **`PD1`** | Analog Input (`AIN_PD1 = 0x0A`) | Analog | **Battery Voltage Sense** (1:1 resistor divider) |
| **`PD2`–`PD6`** | Input + pull-up (active-LOW) | 1 MΩ PU + LOW wakeup | **Matrix Rows 1–5** |
| **`PD7`** | Input + pull-up | 1 MΩ PU + edge wakeup | **Mode Switch Bit B** (active-LOW = 2.4 GHz) |
| **`PE0`** | Input + pull-up (active-LOW) | 1 MΩ PU + LOW wakeup | **Matrix Row 0** |
| **`PE1`** | `PWM1` (500 Hz) / Push-pull Output | LOW + 100 kΩ PD | **`ST7789V` LCD Backlight (`LCD_BL`)** |
| **`PE2`** | Push-pull Output (`0`=Cmd, `1`=Data) | LOW + 100 kΩ PD | **`ST7789V` LCD `DC`** |
| **`PE3`** | Push-pull Output (inverted via Q) | LOW + 100 kΩ PD | **`ST7789V` LCD `RST`** |
| **`PE4`** | Input (external divider) | HIGH wakeup (if on bat) | **USB 5 V `VBUS` Detect** (`1` = USB 5 V present, `0` = battery) |
| **`PE5`–`PE7`** | Push-pull Output (active-LOW) | 100 kΩ pull-down | **Matrix Columns 0–2** |

---

## 3. Physical 3-Position Slide Switch

Verified live on hardware (`zmk/src/cidoo_hw.c`):

| Physical Position | Battery Circuit | `PD7` | `PC1` | Active Mode | Radio State |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **Left** | Battery ON | `0` (LOW) | `1` (HIGH) | **2.4 GHz RF** | BLE paused/disconnected; `openll` suspended; Telink Pri 2M active |
| **Middle** | Battery OFF (USB-powered) | `1` (HIGH) | `1` (HIGH) | **USB Wired** | BLE paused/disconnected; 2.4 GHz OFF |
| **Right** | Battery ON | `1` (HIGH) | `0` (LOW) | **Bluetooth LE** | 2.4 GHz OFF; `openll` BLE active (3 multi-host profiles) |

---

## 4. Critical Hardware Quirks & Board-Level Discoveries

### 4.1 `PA7` (`SWS` Debug Pin) Shared with Status LED Blue
- On the PCB, the 3-pin debug header **`J1`** exposes `PA7` (`SWS`) on the top pad and `GND` on the middle pad.
- Stock firmware immediately switches `PA7` from `SWS` to push-pull GPIO output ~750 µs after power-on reset (`0x000030FC`) to drive the Blue channel of the Caps Lock indicator LED — locking out Telink SWS debuggers after boot.
- **ZMK Safety Rule:** In our ZMK firmware:
  1. `boot_diag.c` explicitly restores `PA7` to hardware `SWS` (`PA_GPIO &= ~BIT(7)`) at `POST_KERNEL`.
  2. `cidoo_hw.c` keeps `PA7` in `SWS` mode for **at least 6 seconds (`PA7_SWS_HOLD_MS = 6000`) AND until the 5-second LCD boot animation finishes**, only then unlocking `PA7` for the Blue LED channel.
  3. `poweroff.c` restores `PA7` back to `SWS` mode before entering `DEEPSLEEP_MODE`.
  4. During the boot window (before LCD frame 0 lights), only `PC0` (Red) and `PC7` (Green) pulse (5× 200 ms Red↔Green) — `PA7` is never touched.

### 4.2 Dynamic `PB5/PB6/PB7` Matrix ↔ `PSPI` Bus Sharing
- Because all 40 GPIOs are utilized, Matrix Columns 13–15 (`PB5`, `PB6`, `PB7`) double as the hardware `PSPI` bus (`CLK`, `MISO`, `MOSI`) driving both the `ST7789V` LCD and the `U9` 8 MB flash.
- **ZMK Solution (`zmk/src/b91_pspi_mux.c` + `kscan_gpio_matrix.c`):**
  - `kscan_matrix_read()` wraps every matrix scan in `kscan_pspi_mux_lock()` / `kscan_pspi_mux_unlock()` (a Zephyr `k_mutex` — **zero `irq_lock()`** held during SPI transfers so USB EP0 and `openll` BLE IRQs are never blocked).
  - Before a `PSPI` burst, `b91_pspi_acquire()` ensures both `CS#` pins (`PC4`, `PD0`) are HIGH and switches `PB5–PB7` to Alt Function 1 (`PB_FUC_H = 0x54`, `PB_GPIO &= ~0xE0`).
  - On release, `b91_pspi_release()` waits for `SPI_BUSY == 0`, deasserts both `CS#` pins HIGH, and restores `PB5–PB7` to GPIO push-pull outputs **without modifying `PB_OUT`** so matrix column state stays 100% consistent.
  - Transfers are split into `<= 3,600 B` chunks (~1.2 ms at 24 MHz SPI), ensuring responsive key scanning even during 15 FPS animations.

### 4.3 `PC2` Peripheral 3.3 V Power Rail & ESD Backfeed Prevention
- `PC2` drives a MOSFET that powers **both** the `ST7789V` LCD and the `U9` 8 MB external flash.
- `b91_pspi_rail_acquire()` / `b91_pspi_rail_release()` reference-counts this rail so `U9` SMP reads/writes and LCD rendering never pull power out from under each other.
- When `rail_refcnt` drops to `0` (LCD off and no `U9` access), `PC2`, `PC4` (`U9 CS#`), `PD0` (`LCD CS#`), `PE1` (`BL`), `PE2` (`DC`), and `PE3` (`RST`) are all driven **LOW** to prevent ESD diode backfeed through signal lines into unpowered chips.

### 4.4 Inverted `PE3` LCD Reset & `PE1` Backlight `PWM1` Frequency
- **Reset polarity:** `PE3` drives the `ST7789V` reset line through an inverting transistor stage on the PCB. Stock reset sequence (replicated verbatim in `cidoo_lcd.c`): `LOW 20 ms → HIGH 20 ms → LOW 120 ms` (stays LOW while panel is active).
- **Backlight dimming:** The backlight drive circuit on `PE1` cannot track high-frequency (20 kHz) PWM cleanly. Using Telink hardware `PWM1` at **500 Hz** (`1 MHz` tick / `2000` period) with a gamma-2.2 logarithmic table (`2%, 8%, 22%, 52%`, and `100%` DC GPIO) produces smooth, flicker-free 5-step dimming.

### 4.5 Battery SARADC Calibration & `VBUS` / `CHRG#` Hysteresis
- Battery voltage is measured on `PD1` (`AIN_PD1 = 0x0A`) through a 1:1 divider (`full = 4120 mV`, `empty = 3020 mV`) using the factory-programmed gain/offset calibration stored in internal flash at **`0xFE0C0–0xFE0C6`**.
- `PE4` reads `1` when USB 5 V `VBUS` is present and `0` on battery (`zmk/src/cidoo_hw.c` + `poweroff.c` wake polarity `WAKEUP_LEVEL_HIGH` when sleeping on battery).
- `PC3` (`CHRG#`) is active-LOW (`0` = charging, `1` = full). `cidoo_hw.c` applies 5-tick debounce (500 ms) plus hysteresis (treats `>= 100%` as Full and ignores brief charger top-off blips while `>= 95%`).

### 4.6 Key Matrix Layout (79-Key ANSI, `6 × 16`)
- **Columns 0..15 (active-LOW outputs):** `PE5, PE6, PE7, PA0, PA1, PA2, PA3, PA4, PB0, PB1, PB2, PB3, PB4, PB5, PB6, PB7`
- **Rows 0..5 (active-LOW inputs with pull-ups):** `PE0, PD2, PD3, PD4, PD5, PD6`
- Diode direction: **`col2row`** (cathode toward columns).
- Note on the right navigation column: physically aligned with rows 1–3 (`DEL`, `PGUP`, `PGDN`), wired in the matrix at `RC(2,14)`, `RC(3,14)`, `RC(3,15)`.

---

## 5. Flash Memory Layouts

### 5.1 Internal 1 MB Flash (`Puya P25Q80U`, XIP `0x20000000`)

| Range | Size | Stock Firmware Role | ZMK / MCUboot Role |
| :--- | :--- | :--- | :--- |
| `0x00000 – 0x0FFFF` | 64 KB | Primary Firmware (part 1, `0x00000–0x20523`) | **MCUboot Bootloader** (`boot_partition`, swap-using-move + serial recovery) |
| `0x10000 – 0x7FFFF` | 448 KB | Primary FW tail + Secondary OTA bank (`0x40000`) | **MCUboot Slot 0 (`image-0`)** — Active ZMK firmware (~357 KB) |
| `0x80000 – 0xEFFFF` | 448 KB | VIA EEPROM (`0x82000–0x8BFFF`) | **MCUboot Slot 1 (`image-1`)** — OTA DFU staging slot |
| `0xF0000 – 0xFDFFF` | 56 KB | Telink BLE bond DB (`0xFA000–0xFCFFF`) | **Zephyr NVS (`storage_partition`)** — BLE bonds, ZMK Studio, `cidoo/*` prefs |
| **`0xFE000 – 0xFEFFF`** | **4 KB** | **Factory RF & SARADC Calibration** | **PROTECTED — NEVER ERASE** (`0xFE0C0`: VREF, `0xFE0C4`: SARADC cal) |
| **`0xFF000 – 0xFFFFF`** | **4 KB** | **Factory BLE & 2.4 GHz MAC Addresses** | **PROTECTED — NEVER ERASE** (`0xFF000`: BLE MAC, `0xFF100`: 2.4G MAC) |

> **Hardware Protection Rule:** Both `flash_mgmt.c` (USB restore) and `flash_b91_flash.py` (SWS recovery) hard-refuse any erase/write touching addresses `>= 0xFE000`.

### 5.2 External 8 MB Flash (`U9`, `Zbit ZB25VQ64ASIG`, 128 × 64 KB Blocks)

| Range | Blocks | Stock Firmware Role | ZMK `CMED` v1 Role |
| :--- | :--- | :--- | :--- |
| `0x000000 – 0x29FFFF` | 42 (`2,688 KB`) | Boot anim (`0x000000–0x1BFFFF`, 28 raw frames) + User slot start | **Boot Animation** (`CMED` v1, up to 83 `PAL8` frames = 5.5 s @ 15 FPS) |
| `0x2A0000 – 0x54FFFF` | 43 (`2,752 KB`) | User custom frames (64 KB/frame raw RGB565) | **Custom Slot 1** (`CMED` v1, static `RAW565` or up to 85 `PAL8` frames) |
| `0x550000 – 0x7FFFFF` | 43 (`2,752 KB`) | User custom frames (continued, max 100 combined) | **Custom Slot 2** (`CMED` v1, static `RAW565` or up to 85 `PAL8` frames) |
