# Hardware Dumping & Low-Level Recovery (`U2` 1 MB & `U9` 8 MB via ESP32 SWS)

This document records the exact hardware method, wiring, protocol timing, and verification process used to obtain 100% bit-exact, zero-soldering factory backups of **both** flash chips on the CIDOO V75 Plus:
- **`U2` Internal 1 MB Flash (`Puya P25Q80U`)** — full stock firmware, VIA storage, BLE bonds, and factory calibration/MACs (`0xFE000–0xFFFFF`)
- **`U9` External 8 MB SPI Flash (`Zbit ZB25VQ64ASIG`)** — stock LCD boot animation and custom image slots

It also documents how to use the same ESP32 SWS bridge for bare-metal unbricking/recovery flashing if MCUboot is ever damaged.

---

## 1. Verified Factory Backup Inventory

All backups are stored read-only (`chmod 0444`) in `../dumps/`:

| File | Size | SHA-256 | Verification Method |
| :--- | :--- | :--- | :--- |
| `v75plus_internal_1mb.bin` | 1,048,576 B (1 MB) | `e3b48cdae49f01b547462df2cbe7b0b5ee4fd3299fb709540ee84def3fc50a70` | 6× verified (double-read + 9/9 SWS pulses per 256 B page + CRC32 + 2 full passes across 2 independent power cycles; matches `v75plus_internal_1mb_verify2.bin` bit-for-bit) |
| `v75plus_calibration_0xFE000.bin` | 8,192 B (8 KB) | `5c7a6872d254ede40c7ae0548e650b3160ccf31a9b7c9965ffa065f416ae2aa4` | Extracted slice `0xFE000–0xFFFFF` (RF/ADC calibration + BLE/2.4G MACs) |
| `v75plus_u9_external_8mb.bin` | 8,388,608 B (8 MB) | `296d68a38d5a831b3ac0e927e4c1371cefb307ee32471d05e7ac70209d93c92c` | Resumable 64 KB block dump via B91 `PSPI` over SWS + CRC32 per 256 B chunk + 2nd-pass byte-for-byte cross-check of all populated blocks |
| `via_dump.json` / `via_keymap_1024B.bin` / `via_macros_512B.bin` | 9.9 KB / 1 KB / 512 B | `4620a06a...` / `bd8abd98...` / `0697c608...` | Live USB VIA HID (`0xFF60`) dump before any flashing |

---

## 2. Physical Wiring (Zero Soldering Required)

### 2.1 Debug Header `J1` on CIDOO V75 Plus PCB
Locate the 3-pad `J1` header near `U2` (`TLSR9511B`) on the PCB:
- **`J1` Top pad:** `PA7` (`SWS` — Telink Single-Wire Slave debug pin; also drives Status LED Blue after stock boot)
- **`J1` Middle pad:** `GND`
- *(Optional)* `RESETB`: `U2` Pin 42 / `C23` (not required when using USB power-plug boot-window catch)

### 2.2 ESP32 Bridge Hardware (`Wemos LOLIN32` / `ESP32-WROOM-32`, 240 MHz)
Firmware source: `../tools/esp32_b91_sws/esp32_b91_sws.ino` (flashed via Arduino IDE / `arduino-cli`, host UART at **`921600` baud**).

| ESP32 Pin (3.3 V Native) | CIDOO V75 Plus Connection | Notes |
| :--- | :--- | :--- |
| **`GPIO 4`** | **`J1` Top (`PA7 / SWS`)** | Single-wire bidirectional data (ESP32 `INPUT_PULLUP` when idle) |
| **`GND`** | **`J1` Middle (`GND`)** | Common ground (keep leads short, `<= 10 cm`) |
| `GPIO 5` *(optional)* | `RESETB` (`U2` Pin 42 / `C23`) | Only needed for `a` command; not needed for USB-plug `k` catch |

> **Important:** Set the keyboard slide switch to **USB (Middle)** so the battery is disconnected and plugging in the USB-C cable produces a clean cold Power-On Reset (POR).

---

## 3. Why Standard SWS Tools Fail & How We Defeated the 750 µs Boot Window

### 3.1 The `PA7` Lockout Problem
On stock CIDOO V75 Plus firmware:
1. At Power-On Reset (POR), `PA7` starts in hardware **SWS** alternate function (`SWIRE_CTL2 = 0x05`).
2. Approximately **~750 µs** after POR finishes, stock `main()` (`0x000030FC–0x0000315C`) reconfigures `PA7` into a push-pull GPIO output (`PA_GPIO |= 0x80`, `PA_OEN &= ~0x80`, `PA_OUT &= ~0x80`) to drive the Blue channel of the Caps Lock status LED.
3. Once `0x000030FC` executes, **SWS is completely deaf** until the next power cycle — so plugging in a normal debugger after boot always reads nothing.

### 3.2 ESP32 Bit-Bang SWS Timing & Edge-Captured RX
In `esp32_b91_sws.ino`, Telink's Single-Wire protocol is implemented directly in IRAM (`IRAM_ATTR`) using the ESP32 240 MHz cycle counter (`ccount`) inside critical sections (`portENTER_CRITICAL`):
- **TX (ESP32 → B91):** 10-bit word `[cmd_bit][b7..b0][stop=0]`, 5T per bit (`T = 50` cycles = `208 ns`, `5T = 1.04 µs/bit`, `~960 kbps`):
  - `bit = 1`: `4T LOW + 1T HIGH`
  - `bit = 0`: `1T LOW + 4T HIGH`
- **RX (B91 → ESP32):** Master sends only a single start bit (`0`: `1T LOW`, 8-cycle `~33 ns` active-HIGH snap to sharpen the rising edge, then release to `INPUT_PULLUP`). The B91 slave autonomously drives **9 pulses** (`[b7..b0][stop=0]`) at its own internal `swire_clock`. The ESP32 captures every falling and rising `ccount` timestamp in a tight single-deadline loop and decodes each bit by comparing `t_low * 2 > bit_period` — making RX **completely baud-rate-independent** and verifiable (`pulses == 9 && stop_bit == 0`).

### 3.3 The `k` (Catch-and-Halt) Sequence
Command `k 50` in `esp32_b91_sws.ino` (`cmd_catch_verify`):
1. Arms on `GPIO 4` (`INPUT_PULLUP`) waiting for the `0 → 1` rising edge when the user plugs in USB power (`wait_for_boot_window`).
2. Immediately polls `SWIRE_CTL2` (`0x00100C02`, 4-byte address header `5A 00 10 0C 02 80`) in a tight loop until the B91 exits POR and returns valid SWS pulses (`p >= 4`).
3. Runs a non-destructive write-readback sanity test on `SWIRE_CTL2` (`0x05 → 0x06 → 0x05`).
4. **Halts ONLY the RISC-V CPU core**, leaving the SWS slave, SRAM, `MSPI`, and `PSPI` clocks alive:
   - `CLKEN2 (0x001401E6) = 0x20` (`LM clk = 1`, `MCU clk = 0`)
   - `RST2   (0x001401E2) = 0x28` (`LM = 1`, `MCU = 0` held in reset, `bit 3 = 1`)
5. Waits `120 ms` (well past stock `gpio_init`) and re-reads `SWIRE_CTL2 (0x00100C02) == 0x05` with 9/9 pulses to prove the CPU is permanently halted before `PA7` could be repurposed.
6. Reads internal flash JEDEC ID (`0x9F`) via `MSPI` and verifies **`85 60 14`** (`Puya P25Q80U`, 1 MB).

---

## 4. Dumping `U2` (1 MB Internal Flash, `Puya P25Q80U`)

Once halted with `k 50`, `U2`'s internal flash is read directly through B91's **`MSPI` controller (`0x00140100–0x00140102`)** over SWS (strictly read-only):

1. Deselect `MSPI CSN` (`0x00140101 = 0x10`), wait 5 µs, then assert `CSN = 0` in single-line write mode (`0x00140101 = 0x00`).
2. Push SPI `0x03` (`Read Data`) + 24-bit flash address to `MSPI_DATA` (`0x00140100`).
3. Enable `RD_MODE | RD_TRIG_EN` (`0x00140101 = 0x03`) so every read of `0x00140100` auto-clocks the next byte from flash, and enable **SWIRE FIFO mode** (`0x00100C03 = 0x80`) so an SWS burst read from `0x00140100` does not auto-increment the address.
4. Burst-read `257` bytes (`byte 0` dummy clock trigger + `256` payload bytes), disable SWIRE FIFO (`0x00100C03 = 0x00`), and deassert `MSPI CSN` (`0x00140101 = 0x10`).
5. **Multi-layer Integrity Verification:**
   - Every 256-byte page is **read twice on the ESP32** and compared (`memcmp == 0`) with 9/9 SWS pulse checks (`bad_stops == 0`), retrying automatically on any glitch.
   - Framed over 921600-baud UART as `'B91D' | addr(4B LE) | len(2B LE) | data | crc32(4B LE)` ending in `'B91E'`.
   - `../tools/dump_b91_flash.py` verifies `KNLT` magic at `0x20`, checks CRC-32 on every chunk, and runs **2 full passes** comparing SHA-256 digests.

```bash
# Catch on USB plug-in and perform a 2-pass (4x page-verified) 1 MB dump:
python3 ../tools/dump_b91_flash.py --catch ../dumps/v75plus_internal_1mb.bin 0x100000 2
```

---

## 5. Dumping `U9` (8 MB External Flash, `Zbit ZB25VQ64ASIG`)

Rather than desoldering the SOIC-8 `U9` chip or fighting clip contention on the PCB, we dumped all 8 MB **in-circuit through the halted B91's `PSPI` hardware controller over SWS** (`b91_u9_init` + `b91_u9_read_chunk` in `esp32_b91_sws.ino` + `../tools/dump_u9_flash.py`):

### 5.1 How the Halted B91 Drives `U9` via SWS
While keeping the RISC-V CPU halted (`RST2 = 0x28`, `CLKEN2 = 0x20`):
1. **Enable peripheral clocks & resets:** `RST0/1/3 = 0xFF`, `CLKEN0/1/3 = 0xFF` (enables GPIO, PSPI, DMA while MCU stays frozen).
2. **Isolate LCD & power up 3.3 V rail:**
   - Drive `PD0` (`LCD CS#`) HIGH in GPIO mode (`0x0014031B/31A/31E`) so the `ST7789V` ignores SPI traffic.
   - Drive `PC4` (`U9 CS#`) HIGH and **`PC2` (`3.3 V MOSFET`) HIGH** (`0x00140313/312/316 |= 0x14`), then wait `25 ms` for the rail and `ZB25VQ64ASIG` to power up.
3. **Mux `PSPI` pins:**
   - Mux `PB5/PB6/PB7` to `PSPI` alt func 1 (`PB_IE |= 0xE0`, `PB_MUX_HI 0x00140333 = (old & 0x03) | 0x54`, `PB_GPIO &= ~0xE0`).
   - Mux `PC4` to hardware `PSPI_CN` (`PC_MUX_HI 0x00140335 &= 0xFC`, `PC_GPIO &= ~0x10`).
4. **Configure `PSPI` (`0x00140040–0x00140053`):**
   - `0x47 = 0x10` (master mode, polled — no DMA needed), `0x41 = 0x01` (~6 MHz SCK), `0x40 = 0x80` (single-line Mode 0), `0x42 = 0x04` (`cmd_en = 1`).
5. **Verify `U9` JEDEC ID (`0x9F`):**
   - Issue `transmode = 2` (`READ_ONLY`), `rx_cnt = 3` (4 bytes), `cmd = 0x9F`, poll `SPI_BUSY` (`0x0014004F` bit 7), read 4 bytes from `0x00140048` → confirmed **`5E 40 17`** (`Zbit ZB25VQ64ASIG`, 8 MB).
6. **Zero-Drop 4-Byte Polled FIFO Reads (`0x03` Read Data):**
   - Issue `transmode = 3` (`WRITE_READ`), `tx_cnt = 2` (3-byte address), `rx_cnt = len - 1` (up to 256 B), `cmd = 0x03`, push 3-byte address to `0x00140048..0x4A`.
   - Read 4 bytes at a time from `0x00140048..0x4B`. Because B91's `PSPI` hardware **automatically clock-stretches `SCK` whenever its 8-byte RX FIFO is full**, slow SWS polling can **never** overrun or drop a single byte!
   - Always drains all `len/4` words so `PSPI` finishes cleanly and deasserts `PC4 (CS#)` even on a transient SWS glitch.

### 5.2 Resumable Verified 8 MB Dump Command
```bash
# Probe U9 JEDEC ID first:
python3 ../tools/dump_u9_flash.py --catch --probe

# Dump all 8 MB (128 x 64 KB blocks, resumable .part + .meta.json) and 2nd-pass verify all populated blocks:
python3 ../tools/dump_u9_flash.py --single --verify-data ../dumps/v75plus_u9_external_8mb.bin 0x800000
```

---

## 6. Bare-Metal SWS Recovery Flashing (`flash_b91_flash.py`)

If MCUboot (`0x00000–0x0FFFF`) is ever corrupted or USB DFU is inaccessible, the same ESP32 SWS bridge can directly erase and re-flash `U2` internal flash (`0x00000–0xFDFFF`):
- Hard-coded **`SAFE_LIMIT = 0xFE000`** (auto-caps a full 1 MB backup to `0x00000–0xFDFFF` so factory calibration/MACs at `0xFE000–0xFFFFF` can never be touched).
- Skips all-`0xFF` pages, CRC-32 checks every 256-byte page packet (`W91P` → `W91O`), and readback-verifies every programmed page on the ESP32.

```bash
# 1. Non-destructive self-test on unused scratch sector 0x3F000:
python3 ../tools/flash_b91_flash.py --catch --selftest

# 2. Restore stock firmware (automatically preserves 0xFE000..0xFFFFF):
python3 ../tools/flash_b91_flash.py --catch ../dumps/v75plus_internal_1mb.bin

# 3. Or flash ZMK MCUboot + app combined image directly:
python3 ../tools/flash_b91_flash.py --catch build/combined.bin 0x0
```
