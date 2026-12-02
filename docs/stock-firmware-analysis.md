# CIDOO V75 Plus — Complete Stock Firmware & Hardware Analysis

> **Source Image:** [`dumps/v75plus_internal_1mb.bin`](../../dumps/v75plus_internal_1mb.bin) (1,048,576 bytes, 6× hardware-verified via ESP32 Telink SWS across two independent power cycles)
> **SHA-256 (Full 1 MB):** `e3b48cdae49f01b547462df2cbe7b0b5ee4fd3299fb709540ee84def3fc50a70`
> **Calibration Backup (`0xFE000–0xFFFFF`):** [`dumps/v75plus_calibration_0xFE000.bin`](../../dumps/v75plus_calibration_0xFE000.bin) (`5c7a6872d254ede40c7ae0548e650b3160ccf31a9b7c9965ffa065f416ae2aa4`)
> **Analysis Toolchain:** `llvm-objdump` (`rv32imafc`) + custom Python Andes V5 (`XAndesPerf` / `XAndesCodense`) decoder — zero external tools required.

---

## 1. Platform Overview & Memory Architecture

### 1.1 Hardware Summary
| Component | Chip / Specification | Connection to MCU |
|---|---|---|
| **Main MCU** | **Telink `TLSR9511B`** (B91 family, 48-pin QFN, 32-bit RISC-V AndesCore D25F `rv32imafc` + Andes V5 extensions) | — |
| **Internal Flash** | **Puya `P25Q80U`** (1 MB, JEDEC `85 60 14`) | Internal `MSPI` (`0x80140100`), XIP mapped at `0x20000000` |
| **External SPI Flash (`U9`)** | **Zbit `ZB25VQ64ASIG`** (8 MB / 64 Mbit, Dual-ID `0x165E`) | Shared `PSPI` (`PB5/PB6/PB7`), `CS = PC4` |
| **TFT LCD** | **1.14" IPS `240×135` RGB565 (`ST7789V`)** | Shared `PSPI` (`PB5/PB7`), `CS = PD0`, `DC = PE2`, `RST = PE3`, `BL = PE1` |
| **Real-Time Clock (`RTC`)** | **`H8563T`** (PCF8563-compatible, I2C addr `0x51`) | Bit-banged I2C: `SCL = PC5`, `SDA = PC6` (no HW I2C used) |
| **Key Matrix** | **6 Rows × 16 Columns** (81 ANSI keys + ISO/JIS pads) | Rows: `PE0, PD2–PD6` / Cols: `PE5–PE7, PA0–PA4, PB0–PB7` |
| **Mode Switch** | **3-Position Slide Switch** (BLE / 2.4 GHz / USB) | `PD7` + `PC1` (inputs with pull-ups) |
| **Status Indicator LED** | **Single 3-Color (RGB) LED** | `PC0`, `PC7`, `PA7` (active-HIGH outputs) |
| **Power & Battery** | 3.7 V Li-Po + Charger IC + Peripheral Rail MOSFET | `PD1` (SARADC), `PE4` (VBUS det), `PC3` (CHRG#), `PC2` (3.3 V rail enable) |
| **USB Interface** | USB 2.0 Full-Speed (`VID 0x320F`, `PID 0x5055`) | `PA5` (`D-`), `PA6` (`D+`) |
| **Wireless** | BLE 5.x (3 profiles) + 2.4 GHz proprietary dongle | Internal 2.4 GHz RF transceiver (`0x80140800–0x80141000`) |

### 1.2 Internal 1 MB Flash Partition Map (`P25Q80U`)
| Flash Range | Size | Purpose |
|---|---|---|
| `0x00000 – 0x20523` | 132,388 B | **Primary Firmware** (`KNLT` magic @ `0x20`, size `0x20524` @ `0x18`, inverted CRC-32 `0x05E6C0D4` @ `0x20520`) |
| `0x20524 – 0x3FFFF` | ~127 KB | Unused (erased `0xFF`) |
| `0x40000 – 0x7FFFF` | 256 KB | **Secondary OTA Bank** (Telink dual-bank BLE/USB OTA target; erased `0xFF` in stock dump) |
| `0x82000 – 0x82FFF` | 4 KB | VIA Header (`AA 55 ...`, VID/PID, version) + Metadata |
| `0x83000 – 0x83FFF` | 4 KB | Persistent Keyboard / RGB / LCD Settings Struct (64-byte log-structured records mirrored to `0x000809C8`) |
| `0x84000 – 0x87FFF` | 16 KB | VIA Dynamic Keymap Layers 0–3 (4 KB per layer, 256-byte wear-leveled slots) |
| `0x89000 – 0x8AFFF` | 8 KB | VIA Dynamic Macros (`0x8A000`, 512-byte buffer, 16 macros) & auxiliary VIA storage |
| `0x8B000 – 0x8BFFF` | 4 KB | Pairing / Sleep State & 2.4 GHz Dongle Sync Record (`0x00080BA8`, 16-byte log records) |
| `0xFA000 – 0xFCFFF` | 12 KB | Telink BLE Pairing / Bond Database (SMP keys for 3 host profiles) |
| `0xFE000 – 0xFEFFF` | 4 KB | **Factory Calibration** (`0xFE0C0`: `E8 00` VREF/gain, `0xFE0C4`: `20 95 00` SARADC offset/gain; **DO NOT ERASE**) |
| `0xFF000 – 0xFFFFF` | 4 KB | **Factory MAC Addresses** (`0xFF000`: BLE MAC, `0xFF100`: 2.4 GHz MAC; **DO NOT ERASE**) |

### 1.3 Runtime Memory Map (Decoded from `cstartup` at `0x20000028..0x20000180`)
On reset, `cstartup` initializes `gp = 0x00080800`, `sp = 0x000A0000`, sets `mtvec = 0x0000A500` (64-entry PLIC vectored table), copies code/data sections from internal flash into ILM/DLM SRAM, zeroes BSS, and jumps to `main()` at **`0x00002BB4`**:

| Section | Runtime VMA | Size | Flash LMA | Contents |
|---|---|---|---|---|
| `.ilm_ret` | `0x00000000 – 0x00000157` | 344 B | `0x00190` | Retention RAM boot/sleep stub |
| `.ilm_ret_bss` | `0x00000158 – 0x00000177` | 32 B | — (zeroed) | Retention BSS |
| `.ilm_ret2` | `0x00000178 – 0x00001137` | 4,032 B | `0x002E8` | BLE/RF/SDK retention state (`0x00000640` struct base) |
| `.ilm_ramcode` | `0x00001200 – 0x0000A601` | 37,890 B | `0x012A8` | **RAM-resident code:** `main()`, matrix scan, ST7789V init, LCD DMA flush, U9 flash erase/read, MSPI flash driver, ISRs, PLIC vector table (`0x0000A500`) |
| `.flash_boot` | `0x20000000 – 0x2000018F` | 400 B | `0x00000` | Reset entry (`_start`), Telink header (`KNLT`), `cstartup` |
| `.flash_xip` | `0x2000A6AC – 0x2001F8DF` | 86,580 B | `0x0A6AC` | **XIP code + `.rodata`:** USB/VIA/OTA/BLE stack, H8563T I2C, clock screen renderer, 1-bpp fonts/icons (`0x2001A3D4–0x2001E4D0`), USB descriptors |
| `.dlm_data` | `0x00080000 – 0x00080C39` | 3,130 B | `0x1F8E0` | Initialized globals, default 4-layer keymaps (`0x00080000`, `0x000805C8`), default settings (`0x000809C8`), USB descriptors, PSPI clock configs (`0x00080BEC`, `0x00080BF4`) |
| `.dlm_bss` | `0x00080C40 – 0x00093537` | 76,024 B | — (zeroed) | Runtime flags, USB/VIA buffers, RGB animation buffers, and the **64,800-byte RGB565 LCD framebuffer (`0x00080EE9 – 0x00090C08`)** |

---

## 2. Complete 40-Pin GPIO Pinout (`TLSR9511B`)

Every single one of the 40 GPIOs across Ports A–E (`0x80140300–0x80140327`) is explicitly configured and verified in firmware. Telink's `gpio_pin_e` encoding is `(port << 8) | (1 << bit)` where `PA=0x000`, `PB=0x100`, `PC=0x200`, `PD=0x300`, `PE=0x400`.

### 2.1 Master Pinout Table

| Pin | `gpio_pin_e` | Direction / Pull (Active) | Sleep State | Function | Verified At |
|---|---|---|---|---|---|
| **`PA0`** | `0x001` | Output (push-pull) | LOW + PD | **Matrix Col 3** | `0x2F54`, `0x2314` |
| **`PA1`** | `0x002` | Output (push-pull) | LOW + PD | **Matrix Col 4** | `0x2F54`, `0x2304` |
| **`PA2`** | `0x004` | Output (push-pull) | LOW + PD | **Matrix Col 5** | `0x2F54`, `0x22F4` |
| **`PA3`** | `0x008` | Output (push-pull) | LOW + PD | **Matrix Col 6** | `0x2F54`, `0x2384` |
| **`PA4`** | `0x010` | Output (push-pull) | LOW + PD | **Matrix Col 7** | `0x2F54`, `0x2374` |
| **`PA5`** | `0x020` | Alt Func (`USB_DM`) | USB suspend | **USB `D-`** | `0x35C8–0x35DC` |
| **`PA6`** | `0x040` | Alt Func (`USB_DP`) | USB suspend | **USB `D+`** | `0x35E0–0x35F4` |
| **`PA7`** | `0x080` | Output (repurposed from `SWS`!) | LOW + PD | **Status RGB LED Ch 3** (shared w/ `J1` Top `SWS`) | `0x30FC`, `0x2438`, `0x200102D8` |
| **`PB0`** | `0x101` | Output (push-pull) | LOW + PD | **Matrix Col 8** | `0x2F60`, `0x2128` |
| **`PB1`** | `0x102` | Output (push-pull) | LOW + PD | **Matrix Col 9** | `0x2F60`, `0x2000EDB4` |
| **`PB2`** | `0x104` | Output (push-pull) | LOW + PD | **Matrix Col 10** | `0x2F60` |
| **`PB3`** | `0x108` | Output (push-pull) | LOW + PD | **Matrix Col 11** | `0x2F60` |
| **`PB4`** | `0x110` | Output (push-pull) | LOW + PD | **Matrix Col 12** | `0x2F60` |
| **`PB5`** | `0x120` | Output / Alt (`PSPI_CLK`) | LOW + PD | **Matrix Col 13** / **`PSPI_CLK`** (muxed) | `0x20013F32`, `0x20013EB0` |
| **`PB6`** | `0x140` | Output / Alt (`PSPI_MISO`) | LOW + PD | **Matrix Col 14** / **`PSPI_MISO`** (muxed) | `0x20013F46`, `0x20013EB0` |
| **`PB7`** | `0x180` | Output / Alt (`PSPI_MOSI`) | LOW + PD | **Matrix Col 15** / **`PSPI_MOSI`** (muxed) | `0x20013F3C`, `0x20013EB0` |
| **`PC0`** | `0x201` | Output (push-pull) | LOW + PD | **Status RGB LED Ch 1** | `0x30EC`, `0x241C`, `0x20010280` |
| **`PC1`** | `0x202` | Input + 10 kΩ PU (`a1=3`) | Input + PU | **3-Pos Mode Switch (Position A)** (active-LOW) | `0x3038`, `0x31FC`, `0x37A0` |
| **`PC2`** | `0x204` | Output (HIGH = ON) | LOW + PD | **Peripheral 3.3 V Power Gate MOSFET** (LCD + U9) | `0x30B8`, `0x3F36`, `0x40F2`, `0x2000F208` |
| **`PC3`** | `0x208` | Input + 10 kΩ PU (`a1=3`) | Input + PU | **Battery Charger Status (`CHRG#`)** (`0`=charging, `1`=full) | `0x2F7C`, `0x374C`, `0x2001011C` |
| **`PC4`** | `0x210` | Output HIGH / Alt (`PSPI_CN`) | HIGH + PU | **External 8 MB Flash `U9` `CS#`** (active-LOW) | `0x30A0`, `0x200127DC`, `0x20014080` |
| **`PC5`** | `0x220` | Open-drain/Out + 10 kΩ PU | HIGH + PU | **`H8563T` RTC `SCL`** (bit-banged I2C) | `0x3194`, `0x2000E268–0x2000E7E8` |
| **`PC6`** | `0x240` | Bidir + 10 kΩ PU | HIGH + PU | **`H8563T` RTC `SDA`** (bit-banged I2C) | `0x3180`, `0x2000E268–0x2000E7E8` |
| **`PC7`** | `0x280` | Output (push-pull) | LOW + PD | **Status RGB LED Ch 2** | `0x30EC`, `0x2428`, `0x2001028E` |
| **`PD0`** | `0x301` | Output HIGH / Alt (`PSPI_CN`) | HIGH + PU | **`ST7789V` LCD `CS#`** (also 10 ms `PWM0` 32k XTAL kick @ boot) | `0x42AC`, `0x83F0`, `0x2001322C` |
| **`PD1`** | `0x302` | Analog Input (`GPIO_IN_DIS`) | Analog | **Battery Voltage Sense (`SARADC` `AIN_PD1 = 0x0A`)** | `0x3420–0x347C` |
| **`PD2`** | `0x304` | Input + 10 kΩ PU (`a1=3`) | Input + 1M PU | **Matrix Row 1** (active-LOW) | `0x2E84`, `0x2170`, `0x2000BA58` |
| **`PD3`** | `0x308` | Input + 10 kΩ PU (`a1=3`) | Input + 1M PU | **Matrix Row 2** (active-LOW) | `0x2E94`, `0x2184`, `0x2000BA70` |
| **`PD4`** | `0x310` | Input + 10 kΩ PU (`a1=3`) | Input + 1M PU | **Matrix Row 3** (active-LOW) | `0x2EA4`, `0x2190`, `0x2000BA88` |
| **`PD5`** | `0x320` | Input + 10 kΩ PU (`a1=3`) | Input + 1M PU | **Matrix Row 4** (active-LOW) | `0x2EB4`, `0x219C`, `0x2000BAA0` |
| **`PD6`** | `0x340` | Input + 10 kΩ PU (`a1=3`) | Input + 1M PU | **Matrix Row 5** (active-LOW) | `0x2EC4`, `0x21A8`, `0x2000BAB8` |
| **`PD7`** | `0x380` | Input + 10 kΩ PU (`a1=3`) | Input + PU | **3-Pos Mode Switch (Position B)** (active-LOW) | `0x3048`, `0x31F0`, `0x3794` |
| **`PE0`** | `0x401` | Input + 10 kΩ PU (`a1=3`) | Input + 1M PU | **Matrix Row 0** (active-LOW) | `0x2E74`, `0x216C`, `0x2000BA3E` |
| **`PE1`** | `0x402` | Output (HIGH = ON) | LOW + PD | **`ST7789V` LCD Backlight (`LCD_BL`)** | `0x2E0C`, `0x4A54`, `0x2000F084`, `0x20019240` |
| **`PE2`** | `0x404` | Output (`0`=Cmd, `1`=Data) | HIGH + PU | **`ST7789V` LCD Data/Command (`LCD_DC`)** | `0x2000C09C`, `0x2000B920`, `0x8414` |
| **`PE3`** | `0x408` | Output (active pulse in init) | LOW + PD | **`ST7789V` LCD Reset (`LCD_RST`)** | `0x2DF0`, `0x422C–0x4268` |
| **`PE4`** | `0x410` | Input (floating / ext divider) | Input | **USB 5 V `VBUS` Detect** (`0` = USB plugged in, `1` = battery) | `0x2FB4`, `0x3744`, `0x20010114` |
| **`PE5`** | `0x420` | Output (push-pull) | LOW + PD | **Matrix Col 0** | `0x2F48`, `0x2344` |
| **`PE6`** | `0x440` | Output (push-pull) | LOW + PD | **Matrix Col 1** | `0x2F48`, `0x2334` |
| **`PE7`** | `0x480` | Output (push-pull) | LOW + PD | **Matrix Col 2** | `0x2F48`, `0x2324` |

*(Note: Pull resistor enum values passed to `gpio_set_up_down_res (0x20018E3C)`: `0` = floating, `1` = 1 MΩ pull-up, `2` = 100 kΩ pull-down, `3` = 10 kΩ pull-up.)*

### 2.2 Critical Hardware & Pin-Sharing Quirks
1. **Why `PA7` (`SWS` / `J1` Top) stops responding to SWS after boot:** At `0x000030FC–0x0000315C`, `main()` switches `PA7` from `SWS` to a push-pull GPIO output (`PA_GPIO |= 0x80`, `PA_OEN &= ~0x80`, `PA_OUT &= ~0x80`) to drive one channel of the 3-color status LED alongside `PC0` and `PC7`. In deep sleep (`0x2000F1B4`), it additionally enables the 100 kΩ pull-down on `PA7`. SWS debugging therefore requires catching the chip during the brief power-on window before `0x00003100`.
2. **Dynamic `PB5/PB6/PB7` Matrix ↔ PSPI Multiplexing:** Because all 40 pins are utilized, Columns 13–15 (`PB5`, `PB6`, `PB7`) double as the hardware `PSPI` bus (`CLK`, `MISO`, `MOSI`). Every LCD or `U9` flash transaction wraps itself in:
   - Lock flag `0x000815EE |= 0x04` (prevents matrix scan re-entry)
   - Deassert both chip selects (`PC4=HIGH`, `PD0=HIGH`) via `0x2000E3D0`
   - Mux `PB5/PB6/PB7` to `PSPI` (`0x20013F30` → `0x2000EED8`)
   - Mux target chip select (`PC4` or `PD0`) to hardware `PSPI_CN` (`0x2000EED8`)
   - Perform polled or DMA transfer
   - Restore `PC4=HIGH`, `PD0=HIGH`, return `PB5/PB6/PB7` to GPIO outputs (`0x20013EB0`), clear `0x000815EE &= ~0x04`.
3. **No Per-Key RGB Driver on `TLSR9511B`:** All 40 GPIOs are fully assigned above, and no PWM (other than the 10 ms `PD0` 32 kHz XTAL kick), UART, HW I2C, or GPIO bit-bang RGB driver exists in the binary. Although Evision's shared VIA RGB handlers (`0x07`/`0x08` at `0x20019800`/`0x2001992C`), 19-effect state machine (`0x2000AE30`, `0x2000BDE8`), 46-entry color table (`0x2001E44C`), and SRAM buffers (`0x0008A9BF`, `0x0008AA79`, `0x0008AB39`, `0x0008B147`) remain compiled in, no hardware output routine consumes them and the default Layer 1 keymap omits all RGB `Fn` shortcuts. Only the single 3-pin RGB status indicator (`PC0`, `PC7`, `PA7`) is physically driven.

---

## 3. Key Matrix & Default 4-Layer Keymap

### 3.1 Matrix Scan Mechanics (`0x0000204C–0x000023B0`)
- **Topology:** 6 Rows × 16 Columns (`col-to-row`, diode cathode toward columns — active-LOW drive on one column at a time, active-LOW read on the 6 row inputs with 10 kΩ pull-ups).
- **Column Order (`col 0..15`, jump table at `0x2001A218`):**
  `PE5, PE6, PE7, PA0, PA1, PA2, PA3, PA4, PB0, PB1, PB2, PB3, PB4, PB5, PB6, PB7`
- **Row Order (`bit 0..5` in scan byte):**
  `bit 0 = PE0`, `bit 1 = PD2`, `bit 2 = PD3`, `bit 3 = PD4`, `bit 4 = PD5`, `bit 5 = PD6`
- **Mode Switch Piggyback (`0x0000244C–0x0000246C`):** On Column 15, the scanner also appends `PD7` (`bit 6`) and `PC1` (`bit 7`) into the column scan state byte stored at `0x00080D71..0x00080D80` (16 bytes).
- **Zero-Stall LCD Interleaving:** During full-screen LCD DMA refreshes (`0x000025B0`), the firmware calls `0x0000204C` between every 45-row band so keypresses are never dropped during GIF playback.

### 3.2 Stock Default Keymap (`.dlm_data` at Flash `0x1FEA8`, 4 × 256-Byte Big-Endian QMK/VIA Layers)
Each layer is stored as `8 rows × 16 cols × uint16_t` (big-endian, 256 bytes/layer; rows 6–7 unused):

#### Layer 0 (Windows Base — Layers 2 & 3 default to identical base in ROM; Mac swap applied dynamically)
| Row | C0 (`PE5`) | C1 (`PE6`) | C2 (`PE7`) | C3 (`PA0`) | C4 (`PA1`) | C5 (`PA2`) | C6 (`PA3`) | C7 (`PA4`) | C8 (`PB0`) | C9 (`PB1`) | C10 (`PB2`) | C11 (`PB3`) | C12 (`PB4`) | C13 (`PB5`) | C14 (`PB6`) | C15 (`PB7`) |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| **R0 (`PE0`)** | `ESC` | `F1` | `F2` | `F3` | `F4` | `F5` | `F6` | `F7` | `F8` | `F9` | `F10` | `F11` | `F12` | — | — | — |
| **R1 (`PD2`)** | `` `~ `` | `1` | `2` | `3` | `4` | `5` | `6` | `7` | `8` | `9` | `0` | `-` | `=` | `BSPC` | — | — |
| **R2 (`PD3`)** | `TAB` | `Q` | `W` | `E` | `R` | `T` | `Y` | `U` | `I` | `O` | `P` | `[` | `]` | `\` | `DEL` | — |
| **R3 (`PD4`)** | `CAPS` | `A` | `S` | `D` | `F` | `G` | `H` | `J` | `K` | `L` | `;` | `'` | *ISO#* (`0x32`) | `ENT` | `PGUP` | `PGDN` |
| **R4 (`PD5`)** | `LSFT` | *ISO\\* (`0x64`) | `Z` | `X` | `C` | `V` | `B` | `N` | `M` | `,` | `.` | `/` | *INT1* (`0x87`) | `RSFT` | `UP` | — |
| **R5 (`PD6`)** | `LCTL` | `LGUI` | `LALT` | *LANG2* | *INT5* | `SPC` | *INT4* | *INT2* | *LANG1* | `RALT` | **`FN`** (`0x5F10`) | `APP` (`0x65`) | `RCTL` | `LEFT` | `DOWN` | `RGHT` |

#### Layer 1 (`Fn` Layer — Notable Overrides & Custom `0x5Fxx` Keycodes)
| Key Combo | Raw Code | Function |
|---|---|---|
| `Fn + F1..F12` | `0x00AF, VOLD, VOLU, MUTE, MSTP, MPRV, MPLY, MNXT, 0x00B1, 0x00B5, 0x00B2, 0x00B4` | Media / Consumer controls (Screen brightness, Volume, Playback, Mail, Calc, Search, Browser) |
| `Fn + Q / W / E` | `0x5F81 / 0x5F82 / 0x5F83` | Switch / Pair **BLE Host 1 / 2 / 3** |
| `Fn + R` | `0x5F80` | Switch / Pair **2.4 GHz Dongle** |
| `Fn + A / S` | `0x5F85 / 0x5F86` | Switch **Windows / macOS** layout mode |
| `Fn + LGUI` | `0x5F84` | Toggle **Win Lock** |
| `Fn + Enter` | `0x5F89` | Cycle **TFT LCD Mode** (Default Clock → Custom Slot 1 → Custom Slot 2) |
| `Fn + X` | `0x5F92` | Toggle **TFT LCD Display On / Off** |
| `Fn + Space` | `0x5C00` | Hold 3 s: **Factory Reset** (clears VIA EEPROM sectors `0x82000–0x8A000`, blinks status LED) |
| `Fn + RAlt` | `0x5F8A` | Toggle inherited backlight/brightness state (`0x000809C8+0x02`) |
| `Fn + Del / PgUp / PgDn` | `INS / HOME / END` | Navigation cluster |

---

## 4. Mode Switch, Power, Battery SARADC & Status LED

### 4.1 3-Position Mode Switch (`0x000031E4–0x00003218`, `0x00003794–0x000037BA`)
Stored in `g_work_mode` (`0x00081422`):

| `PD7` (`0x318` b7) | `PC1` (`0x310` b1) | `g_work_mode` | Active Transport |
|---|---|---|---|
| `1` (HIGH) | `0` (LOW) | **`0`** | **BLE** (3 profiles, `0x2000F590` BLE stack) |
| `1` (HIGH) | `1` (HIGH) | **`1`** | **2.4 GHz RF** (`0x00004CE8`, proprietary ESB-like Telink RF) |
| `0` (LOW) | `x` | **`2`** | **USB Wired** (`0x0000351A`, USB PHY enabled on `PA5/PA6`) |

### 4.2 USB VBUS & Charger Detection (`0x00003730–0x00003856`)
- **`PE4` (`0x320` bit 4):** Active-LOW USB 5 V detect.
  - `PE4 == 1`: Running on **battery** (`g_charge_state = 0` at `0x00081466`, `0x00081644 = 0`).
  - `PE4 == 0`: **USB power connected** → checks `PC3` (`0x310` bit 3) with 50-tick debounce:
    - `PC3 == 0` → `g_charge_state = 1` (**Charging** — LCD displays lightning-bolt battery icon `0x2001B3A8`).
    - `PC3 == 1` → `g_charge_state = 2` (**Fully Charged** — LCD displays 100% battery icon `0x2001B828`).

### 4.3 Battery Voltage SARADC (`0x00003314–0x000034A4`, `0x2000FF50–0x20010220`)
- **Input Pin:** `PD1` (`ADC_GPIO_PD1P = 0x0A`, `GND = 0x0F`, written as `analog[0xEB] = 0xAF`).
- **SARADC Configuration (`0x00003320–0x00003490`):**
  - Clock & enable: `analog[0x82] |= 0x40`, `analog[0xF4] = 0x05`, `analog[0xEA] = 0x02`, `analog[0xFA] = (old & 0xC0) | 0x3D` then `| 0x80` (1.2 V VREF), `analog[0xEF] = 0xF0`, `analog[0xF1] = 0x0A`, `analog[0xEE] = 0x01`, `analog[0xEC] |= 0x43`, `analog[0xF2] = 0x24`, `analog[0xF9] &= 0xF3`.
  - Factory calibration loaded at boot from internal flash `0xFE0C0–0xFE0C6` into `0x00000636` (`gain`) & `0x00000638` (`offset`).
- **Sampling & Percentage Formula (`0x20010030–0x2001021C`):**
  - Takes 8 SARADC readings, insertion-sorts them, drops the 2 lowest and 2 highest, and averages the middle 4 samples (`raw`).
  - Converts to millivolts at the pin: `v_pin_mV = ((raw * 4 * cal_gain) >> 13) + cal_offset`.
  - Linearly scales between `V_min = 0x05E6` (**1,510 mV** at pin ≈ **3.02 V** battery through 1:1 divider) and `V_max = 0x07F3` (**2,035 mV** at pin ≈ **4.07 V** battery):
    $$\text{pct} = \text{clamp}\left(\frac{(v_{\text{pin}} - 1510) \times 100}{2035 - 1510},\; 0,\; 100\right)$$
  - Below `0x04B0` (`1,200 mV` at pin) or repeated low readings (`0x00081458 > 4`) triggers low-battery warning blink (`0x00002254–0x000022A4`) and auto-shutdown (`0x2001025A`).

### 4.4 3-Color Status Indicator LED (`PC0`, `PC7`, `PA7`)
Driven directly in RAM (`0x00002264–0x000025AC`) and reset blink (`0x20010280–0x200102E8`):
- All three pins (`PC0` = bit 0 of `0x313`, `PC7` = bit 7 of `0x313`, `PA7` = bit 7 of `0x303`) are active-HIGH outputs toggled in 7 RGB combinations representing **BLE 1/2/3 pairing & reconnect**, **2.4 GHz pairing**, **Charging / Full**, **Low-battery blink**, and **Factory reset blink**.

---

## 5. Shared `PSPI` Bus (`0x80140040`) & DMA Engine

The Telink B91 **Peripheral SPI (`PSPI`, `0x80140040–0x80140053`)** serves both the `ST7789V` LCD and the `ZB25VQ64ASIG` 8 MB external flash.

- **Init Function:** `pspi_init (0x2000E450)`
  - Sets `0x80140047 |= 0x10` (PSPI master mode) and calls `0x20013AB8` (sets PSPI clock divider).
  - Configures **DMA Channel 2** (`0x8010046C`, channel index `2` stored at `0x00080E34`) for **PSPI TX** (config word `0x000A4804` from `0x2001F884`).
  - Configures **DMA Channel 3** (`0x80100480`, channel index `3` stored at `0x00080D74`) for **PSPI RX** (config word `0x000AA0A0` from `0x2001F880`).
  - Enables **`IRQ23_SPI_APB`** (`0xE4002000 |= 1 << 23`). On completion, ISR `0x00001200` checks `0x8014004E` bit 6 (`SPI_END_INT`), clears it, and sets completion flag `0x00080DE6 = 1`.
- **Clock/Mode Presets (`0x2000B03C`):**
  - **LCD Config (`0x00080BEC`):** `00 00 00 00 08 00` → Standard 1-wire SPI Mode 0, 8-bit, single-lane TX.
  - **U9 Flash Config (`0x00080BF4`):** `01 00 00 00 08 01` → Dual I/O capable mode (used for `0xBB` Dual Fast Read and `0x92` Dual ID).
- **Transfer Primitives:**
  - `pspi_write_poll (0x20013AE4)`: Polled TX FIFO (`0x80140048`) — used for LCD commands & small parameter writes.
  - `pspi_transact_poll (0x20013B74)`: Polled command + TX + RX — used for `U9` flash `0x92` (ID), `0x06` (WREN), `0x05` (RDSR), `0xD8` (64 KB Erase).
  - `pspi_write_dma (0x20013C8C)`: DMA Ch 2 TX up to 24-bit byte count (`0x43/0x52/0x53`) — used for 21,600-byte LCD framebuffer bands.

---

## 6. TFT LCD Subsystem (`ST7789V`, 240×135 IPS RGB565)

### 6.1 LCD Hardware Connections
| Signal | MCU Pin | Active Level / Notes |
|---|---|---|
| `SCL` (SCK) | `PB5` | `PSPI_CLK` (time-shared with Matrix Col 13) |
| `SDA` (MOSI) | `PB7` | `PSPI_MOSI` (time-shared with Matrix Col 15) |
| `CS#` | `PD0` | Active-LOW (`PSPI_CN` hardware CS during transfer, GPIO HIGH idle) |
| `DC` | `PE2` | `0` = Command (`0x2000C090`), `1` = Data (`0x2000B90C`, `0x00002638`, `0x00008414`) |
| `RST` | `PE3` | Hardware reset pulsed in `0x0000422C–0x00004270` |
| `BL` (Backlight) | `PE1` | Active-HIGH (`1` = ON at `0x00004A54` & `0x20019240`; `0` = OFF in `lcd_sleep 0x2000F084`) |
| `VDD` Gate | `PC2` | Active-HIGH 3.3 V power rail MOSFET |

### 6.2 Complete `ST7789V` Initialization Sequence (`0x0000422C–0x00004A60`)
Decoded 100% verbatim from machine code (`delay_ms = 0x20019500`, `lcd_cmd = 0x2000C090`, `pspi_write = 0x20013AE4`):

1. **Hardware Reset (`PE3`):** `PE3 = LOW` → `delay_ms(20)` → `PE3 = HIGH` → `delay_ms(20)` → `PE3 = LOW` → `delay_ms(120)` *(note: panel reset input is inverted through a board transistor or active-HIGH level shifter, as `PE3` remains LOW after reset while active)*.
2. **SPI Command Stream:**

| Step | Command | Name | Parameters (Hex) | Meaning / Effect |
|---|---|---|---|---|
| 1 | `0x11` | `SLPOUT` | *(none)* + `delay_ms(120)` | Exit sleep mode |
| 2 | `0x36` | `MADCTL` | `A0` | `MY=1, MX=0, MV=1, RGB=0` (Landscape 240×135) |
| 3 | `0x3A` | `COLMOD` | `05` | 16-bit/pixel **RGB565** |
| 4 | `0x21` | `INVON` | *(none)* | IPS display inversion ON |
| 5 | `0xB2` | `PORCTRL` | `05 05 00 33 33` | Porch setting |
| 6 | `0xB7` | `GCTRL` | `23` | Gate control (`VGH = 12.54 V, VGL = -8.87 V`) |
| 7 | `0xBB` | `VCOMS` | `22` | VCOM setting (`0.95 V`) |
| 8 | `0xC0` | `LCMCTRL` | `2C` | LCM control |
| 9 | `0xC2` | `VDVVRHEN` | `01` | VDV & VRH command enable (`s11 = 0x01`) |
| 10 | `0xC3` | `VRHS` | `13` | VRH set (`4.5 V`, `s0 = 0x13`) |
| 11 | `0xC4` | `VDVS` | `20` | VDV set (`0 V`) |
| 12 | `0xC6` | `FRCTRL2` | `0F` | Frame rate control (`60 Hz`) |
| 13 | `0xD0` | `PWCTRL1` | `A4 A1` | Power control 1 (`AVDD = 6.8 V, AVCL = -4.8 V, VDS = 2.3 V`) |
| 14 | `0xD6` | `D6h` | `A1` | Gate output GND in sleep |
| 15 | `0xE0` | `PVGAMCTRL` | `70 06 0C 08 09 27 2E 34 46 37 13 13 25 2A` | Positive voltage gamma control (14 bytes) |
| 16 | `0xE1` | `NVGAMCTRL` | `70 04 08 09 07 03 2C 42 42 38 14 14 27 2C` | Negative voltage gamma control (14 bytes) |
| 17 | `0x29` | `DISPON` | *(none)* + `delay_ms(20)` | Display ON |
| 18 | Clear | `lcd_set_window` | `(0, 0, 240, 135)` + `RAMWR` | Full window clear, `delay_ms(100)`, then `PE1 = HIGH` (`LCD_BL` ON) |

- **GRAM Window Offsets (`lcd_set_window` at `0x2000C0C8`):**
  - `0x2A` (`CASET`): `x_start = x0 + 40` (`0x28`), `x_end = x1 + 39` (`0x27`)
  - `0x2B` (`RASET`): `y_start = y0 + 52` (`0x34`), `y_end = y1 + 51` (`0x33`)
  - `0x2C` (`RAMWR`)
  *(Exact standard `ST7789V` 1.14" 240×135 crop inside its 320×240 GRAM.)*
- **Sleep / Wake:** `lcd_sleep (0x2000F040)` sends `0x10` (`SLPIN`) and drives `PE1` (`LCD_BL`) LOW; `lcd_wake (0x2000EFD0)` sends `0x11` (`SLPOUT`) and sets a 13-tick backlight-on timer (`0x20019228`) to prevent white flash.

### 6.3 Framebuffer, DMA Striping & Default Clock Screen Layout
- **SRAM Framebuffer:** `0x00080EE9 – 0x00090C08` (**64,800 bytes** = `240 × 135 × 2`, big-endian RGB565).
- **3-Band DMA Flush (`0x000025B0–0x000026B0`):** Triggered whenever `0x00080CC2 > 0` (set to `3` on frame dirty). Each pass flushes **45 rows (`21,600 bytes = 0x5460`)** via `pspi_write_dma (0x20013C8C)` and immediately calls `matrix_scan (0x0000204C)`.
- **Partial Top-Bar Flush (`0x000083C0`):** Fast partial update for top status strip (`y = 0..32`) using secondary buffer `0x000868A0`.
- **1-bpp Bitmap Renderer (`fb_draw_1bpp` at `0x2000A79C`):** Draws row-major MSB-first 1-bpp monochrome assets from `.rodata` with configurable RGB565 foreground (`a5`) and background (`a6`) colors.
- **Built-in Clock / Status Screen Assets (`.rodata` `0x2001A3D4–0x2001E44B`, rendered by `0x2000E804` & `0x2000A83C–0x2000B90C`):**

| Screen Region `(x0..x1, y0..y1)` | Size | `.rodata` VMA | FG / BG Color (RGB565) | Content |
|---|---|---|---|---|
| `(0..88, 0..32)` | `88×32` | `0x2001BB24` / `0x2001BC84` + BT icons | White / `0x630C` | Mode icon (`WIRED`, `2.4G`, `BT1/2/3`) |
| `(96..120, 0..32)` & `(128..152, 0..32)` | `24×32` | `0x2001CA58`, etc. | White / `0x630C` | Lock / OS indicators (Caps Lock, Win Lock, Win/Mac) |
| `(176..224, 0..32)` | `48×32` | `0x2001B3A8` – `0x2001B828` (7 icons) | White / `0x630C` | Battery level (0/20/40/60/80/100%) & Charging bolt (`0x2001B3A8`) |
| `(16..224, 32..40)` | `208×8` | `0x2001A3D4` | `0x0FF7` (Cyan) / `0x630C` | Top horizontal divider bar |
| `(16..160, 48..104)` | 4 × `32×56` + `16×56` | `0x2001DA8C` (0–9, 224 B ea.), `0x2001E3DC` (`:`) | `0x0FF7` / `0x630C` | Large **`HH:MM`** clock digits |
| `(160..184, 48..72)` | `24×24` | `0x2001E34C` / `0x2001E394` | `0xB78B` / `0x630C` | **`AM` / `PM`** badge |
| `(160..184, 72..104)` | `24×32` | `0x2001BAB0` | `0xFD80` (Orange) / `0x630C` | Calendar / date icon |
| `(192..224, 48..72)` | 2 × `16×24` | `0x2001C204` (0–9, 48 B ea.) | `0x0FF7` / `0x630C` | Day of month **`DD`** |
| `(192..224, 72..104)` | `32×32` | `0x2001C3E4` (`JAN`–`DEC`, 128 B ea.) | `0x0FF7` / `0x630C` | 3-letter Month name |
| `(16..224, 111..127)` | `208×16` | `0x2001B8E8` | `0x0FF7` / `0x630C` | Bottom decorative 8-bar slanted stripe graphic |

*(Background fill color across all margins/spacers is dark slate gray `0x630C`.)*

---

## 7. External 8 MB SPI Flash `U9` (`ZB25VQ64ASIG`)

### 7.1 SPI Protocol & Commands
- **Chip Select:** `PC4` (`0x210`), active-LOW.
- **Boot Verification (`0x00003224–0x0000330C`):** Issues `0x92` (Dual I/O Manufacturer/Device ID) up to 5 times and verifies `ID == 0x165E` (`0x5E` = Zbit Semiconductor, `0x16` = 64 Mbit / 8 MB).
- **Commands Used:**
  - `0x92`: Read Dual Manufacturer/Device ID (`0x00003284`)
  - `0xBB`: **Dual I/O Fast Read** via DMA Ch 3 (`u9_read_dma` at `0x2001279C`)
  - `0x06`: Write Enable (`u9_wren` at `0x20012918`)
  - `0x05`: Read Status Register 1 / WIP poll (`u9_rdsr` at `0x20012990`)
  - `0xD8`: **64 KB Block Erase** (`0x00003A10`, `li t6, -0x28`)
  - `0x02`: **256-Byte Page Program** (`u9_page_program` at `0x20013FD8`, chunks arbitrary lengths into ≤256-byte pages and polls `0x05` WIP after each page)

### 7.2 8 MB External Flash Address Map (`0x000000 – 0x7FFFFF`, 128 × 64 KB Blocks)
Every LCD frame is stored raw (uncompressed big-endian RGB565, **`64,800` bytes = `0xFD20`**) aligned to a **64 KB (`0x10000`) block boundary**:

| Address Range | Blocks (`64 KB`) | Purpose |
|---|---|---|
| `0x000000 – 0x1BFFFF` | **28 blocks** (`0x00 – 0x1B`) | **Boot Animation / Built-in Static Frames** (`0x00002AA4`: plays countdown index `0x1C - n` down to `0`, reading full `64,800 B` per frame into `0x00080EE9`) |
| `0x1C0000 – 0x7FFFFF` | **100 blocks** (`0x1C – 0x7F`) | **Custom User Images / Animated GIFs (Slots 1 & 2, max 100 frames combined)** |

- **Slot 1 frames (`0 .. N1-1`):** `addr = (0x1C + frame) << 16`, where `N1 = settings[0x22]` (`0x000809EA`).
- **Slot 2 frames (`0 .. N2-1`):** `addr = (0x1C + N1 + frame) << 16`, where `N2 = settings[0x2E]` (`0x000809F6`) and frame delay is `settings[0x2A..0x2B]` (ms).
- **Half-Frame Streaming (`0x00002B50`, `0x00002B80`):** During custom GIF playback, each `64,800 B` frame is read in two **`32,400 B` (`0x7E90`)** DMA chunks (`half 0` at `+0`, `half 1` at `+32400`) to keep main-loop latency low.

---

## 8. `H8563T` Real-Time Clock (Bit-Banged I2C)

Hardware I2C (`0x80140280`) is **unused**; the firmware implements software I2C in `.flash_xip`:
- **Pins:** `PC5 = SCL`, `PC6 = SDA` (10 kΩ pull-ups enabled at `0x000031C4–0x000031E0`, `1 µs` bit half-period delays via `delay_us(1)`).
- **7-Bit I2C Address:** **`0x51`** (`0xA2` write, `0xA3` read — standard NXP PCF8563 / H8563T).
- **Registers Accessed (`0x2000E66C`, `0x2000E804`):**

| Reg | Field | BCD Mask | SRAM Cache (`0x00080DA8+`) | Settings Mirror (`0x000809C8+`) |
|---|---|---|---|---|
| `0x02` | Seconds | `0x7F` | `+0x00` | `+0x23` |
| `0x03` | Minutes | `0x7F` | `+0x01` | `+0x24` |
| `0x04` | Hours | `0x3F` | `+0x02` | `+0x25` |
| `0x05` | Days | `0x3F` | `+0x03` | `+0x26` |
| `0x06` | Weekdays (`0–6`) | `0x07` | `+0x04` | `+0x27` |
| `0x07` | Months (`1–12`) | `0x1F` | `+0x05` | `+0x28` |
| `0x08` | Years (`00–99`) | `0xFF` | `+0x06` | `+0x29` |

- **Driver Functions:** `i2c_write_byte (0x2000E244)`, `i2c_stop (0x2000E2E8)`, `i2c_start (0x2000E35C)`, `i2c_wait_ack (0x2000E580)`, `rtc_write_reg (0x2000E618)`, `rtc_set_datetime (0x2000E66C)`, `rtc_read_reg (0x2000E6BC)`, `rtc_read_and_draw_clock (0x2000E804)`.

---

## 9. USB HID, VIA, Image Custom Tool, OTA & Wireless

### 9.1 USB Descriptors (`flash 0x1FAE0`, `0x1FB84`, `0x1FC02`)
- **Device:** `VID = 0x320F` (Evision), `PID = 0x5055`, `bcdDevice = 0x0102`, USB 2.0, `bMaxPower = 500 mA`.
- **Strings:** Manufacturer `"Telink"` / `"TLSR9511"`, Product `"CIDOO V75PLUS"`.
- **4 HID Interfaces:**

| Interface | Endpoints | Max Pkt | Usage Page / Report ID | Protocol Role |
|---|---|---|---|---|
| **IF 0** | `EP1 IN (0x81)` | 8 B (1 ms) | Boot Keyboard (`0x01 / 0x06`) | Standard 6KRO boot keyboard |
| **IF 1** | `EP4 IN (0x84)`, `EP6 OUT (0x06)` | 32 B (1 ms) | **`0xFF60`** (Usage `0x61`) | **VIA** dynamic keymap / macros / lighting |
| **IF 2** | `EP2 IN (0x82)` | 64 B (1 ms) | NKRO + Consumer + System + Mouse + **`0xFFEF` (ID `0x05`)** | NKRO/Media/Mouse reports + **Evision OTA** (Feature/SetReport `0x05`, 63 B) |
| **IF 3** | `EP3 IN (0x83)`, `EP5 OUT (0x05)` | 8 B IN / 64 B OUT | **`0xFF1C`** (Usage `0x92`, **Report ID `0x04`**) | **Image Custom Tool** (RTC time sync, LCD settings, 8 MB `U9` image/GIF upload) |

### 9.2 VIA Protocol Handler (`0x20019738`, Jump Table `0x2001F64C`)
- Receives 32-byte packets on `EP6 OUT` into `0x00082E61`, responds on `EP4 IN` (`0x20019530`).
- Supported VIA commands (`protocol_version = 0x0009`, `layer_count = 4`, `macro_count = 16`, `macro_buffer_size = 512 B`):
  - `0x01` `get_protocol_version` (`0x20019958`) → returns `0x0009`
  - `0x02` `get_keyboard_value` (`0x20019874`) → returns keyboard state/switch matrix
  - `0x05` `dynamic_keymap_set_keycode` (`0x200198C0`) → writes 256 B wear-leveled layer slot to flash `0x84000–0x87FFF`
  - `0x07` / `0x08` `lighting_set_value` / `lighting_get_value` (`0x20019800` / `0x2001992C`) → sub-IDs `0x80` (brightness), `0x81` (effect `0..18`), `0x82` (speed), `0x83` (color `0xFFAA`)
  - `0x0C`–`0x10` Macros (`0x200199C0`, `0x20019A64`, `0x200199C8`, `0x20019A00`, `0x20019838`) → flash `0x8A000`
  - `0x11` `dynamic_keymap_get_layer_count` (`0x2001996C`) → returns `4`
  - `0x12` `dynamic_keymap_get_buffer` (`0x20019974`) → reads keymap chunks from `0x84000–0x87FFF`

### 9.3 Image Custom Tool (`0xFF1C` Report ID `0x04`, `0x0000387C`, Jump Table `0x2001A258`)
Packet layout at `0x0008AA39`: `[0]=0x04`, `[1..2]=hdr`, **`[3]=cmd` (`0x00..0x23`)**, `[4]=len`, `[5..7]=24-bit addr`, `[8..63]=payload` (`0x0008AA41`). Replies via `EP3 IN` (8 bytes).

| `cmd` (`byte[3]`) | Handler | Action |
|---|---|---|
| `0x01` | `0x00003BD0` | Enter host-sync / upload mode (`0x000815EC |= 0x10`) |
| `0x02` | `0x00003BE0` | Exit upload mode & resume LCD refresh (`0x000815EC &= ~0x10`, `0x000815F2 &= ~0x02`) |
| `0x03` | `0x00003BA8` | Read/write VIA header metadata at internal flash `0x82000 + offset` (max `0x1F`) |
| `0x05` | `0x00003B7C` | Read 64-byte settings struct (including RTC time & LCD slot metadata) from `0x83000` |
| `0x06` | `0x00003B24` | Write 64-byte settings struct to `0x83000` (triggers RTC update via `0x2000E66C` if time bytes changed & LCD reload via `0x2000BCEC`) |
| `0x21` | `0x00003B04` | **Program `U9` external flash** at `0x1C0000 + addr` (bounds-checked `< 0x800000`) via `u9_page_program (0x20013FD8)` |
| `0x22` | `0x00003994` | **Erase `U9` external flash 64 KB blocks** (`0xD8`) for `0x1C + N1 + N2` blocks (validates `N1 + N2 <= 100`) and program |
| `0x23` | `0x000038BC` | Start new image/GIF upload session (`0x000815F4 |= 0x20`, pauses LCD refresh) |

### 9.4 Evision OTA (`0xFFEF` Report ID `0x05`, `0x2000D3F8–0x2000D6B0`)
- Receives 63-byte HID Feature/OUT packets on EP0 (`0x000808F1`), containing up to three **20-byte Telink BLE-style OTA chunks** (`[0..1]=pkt_idx`, `[2..17]=16 B payload`, `[18..19]=CRC-16` verified by `0x2001433C`).
- Writes incoming firmware into the inactive internal flash bank (`0x40000` when running from `0x00000`), validates the `KNLT` (`0x544C4E4B`) marker, erases/invalidates the old bank's boot flag, and reboots.

### 9.5 BLE & 2.4 GHz RF
- **BLE Profiles:** Advertises `"CIDOO V75PLUS-1"`, `"CIDOO V75PLUS-2"`, `"CIDOO V75PLUS-3"` (`flash 0x1F437`). Uses Telink BLE stack (`0x20014A84–0x20018E3C`); HID reports pushed via `bls_att_pushNotifyData (0x200155B0)` on connection handle `0x0040`, GATT attribute handles `0x29` (keyboard), `0x33` (consumer), `0x37` (NKRO).
- **2.4 GHz Proprietary Protocol (`0x000012C4`, `0x00001BEC`, `0x00004CE8`, `0x00008208`, `0x2000AF54–0x2000B03A`, `0x20010384–0x20010DF0`):**
  - **PHY:** Telink Private 2M (`rf_set_pri_2M_mode` at `0x00001378–0x000014CE`), 5-byte access code, 2-byte HW CRC, TX settle `112 µs`, RX settle `84 µs`, hardware `STX2RX` with **`400 µs`** RX ACK timeout (`0x20008304`).
  - **Access Codes:** Paired `[0..3] = (dongle_id & ~0xFF) | 0x77`, `[4] = dongle_id & 0xFF` (`0x2000AF54`); Pairing `[0..3] = 0x4A5B6C71`, `[4] = 0x55` (`0x200109B0`), match key `0x0C0C0C0C`, keyboard `dev_id = *(u32 *)0x200FF000 | 0x02000000` (`0x00004D16`).
  - **Channel Table (`0x2001F7EC`, 16 entries):** `{5, 9, 13, 17, 22, 26, 30, 35, 40, 45, 50, 55, 60, 65, 70, 76}` (MHz offset from 2400 MHz).
  - **Channel Hopping (`0x2000AF80–0x2000B008`):** Retransmits every **`1.2 ms`** (`0x4B00` stimer ticks @ 16 MHz); after 3 misses (`retry_cnt > 2`), hops **`ch_idx = (ch_idx + 4) & 15`** (4-channel active hop group `{0, 4, 8, 12}` → `2405, 2422, 2440, 2460 MHz`). Declares link lost after `miss_cnt > 350` (`~420 ms`). `tx_seq` (`gp+0x524`) increments only on ACK (`0x2000B018`).
  - **Packet Framing & FEC (`CRC-16/MODBUS`, init `0xFFFF`, poly `0xA001` at `0x00001224`):**
    - **Short Packet (48 B = `3 × 16 B` redundant copies, `0x200109FC–0x20010A9C`):** `[cmd, seq, dev_id_lo, dev_id_hi, hid_type, len, data[0..7], crc16_lo, crc16_hi]`. Used for `cmd=0x01` HID reports (`0x23` Mouse 7B, `0x24` 6KRO 8B, `0x25` Consumer 2B, `0x26` System 2B), `cmd=0x01` connected heartbeat (`hid_type=0x00, len=1, data={0x00}`), and `cmd=0x0C` reconnect probe (`s[4]=0xB7, s[5]=0x00` at `0x20010938`).
    - **Long Packet (48 B = `2 × 24 B` redundant copies, `0x20010D64–0x20010DDA`):** `cmd=0x0D`, `hid_type=0x27`, `len=15`, `data[0..14]` = 120-bit NKRO bitmap starting at HID Usage `0x04` (`'A'`), `CRC-16` over 22 bytes.
  - **Connected Heartbeat (`0x20010658–0x20010678`):** When connected and the TX queue is empty, sends `cmd=0x01, hid_type=0x00, len=1, data={0x00}` every **`10 ms`** (`idle_ticks > 9` @ 1 ms Timer 1 tick). Stock never re-transmits held HID reports periodically; the `10 ms` heartbeat keeps the dongle locked on-channel so its link-loss watchdog never releases held keys.
  - **Dongle ACK (`0x00001CE0–0x00001E1C`):** `3 × 5 B` redundant blocks `[hdr, 0x82, host_leds, crc16_lo, crc16_hi]` (or 41-byte extended ACK with `rx[8]==0x8C`).
  - Note: the 16-byte string `"yangkeqiyangkeqi"` at `0x2001BB13` sits in `.rodata` immediately before the wired icon bitmap `0x2001BB24`.

---

## 10. Interrupts (PLIC), Peripherals & Complete Function Catalog

### 10.1 Active PLIC Interrupts (`mtvec = 0x0000A500`)
Only **4** of the 64 PLIC interrupt sources have active handlers (all others branch to the default stub `0x000066AC`):

| PLIC IRQ | Vector Stub | C Handler | Purpose |
|---|---|---|---|
| **IRQ 1** (`SYSTIMER`) | `0x000065D8` | `0x0000125C → 0x00008B94` | BLE / RF link-layer timing & sleep wakeup |
| **IRQ 3** (`TIMER1`) | `0x000064C0` | `0x00001534` | Main periodic tick (`0x80140140`): increments debounce, animation, LCD backlight delay, idle/sleep, and battery timers |
| **IRQ 15** (`ZB_RT`) | `0x00006100` | `0x00001FF4 → 0x00008B94` | 2.4 GHz / BLE radio TX/RX interrupt |
| **IRQ 23** (`SPI_APB`) | `0x00005E50` | `0x00001200` | `PSPI` DMA transfer-complete (`0x8014004E` b6 → sets `0x00080DE6 = 1`) |

### 10.2 Hardware Peripherals Used (`MMIO` Map)
| Base Address | Peripheral | Usage |
|---|---|---|
| `0x80100400` | `DMA` | Ch 0/1 (RF TX/RX), Ch 2 (`0x46C`, PSPI TX), Ch 3 (`0x480`, PSPI RX) |
| `0x80100800` / `0x80101000` | `USB` | Full-speed USB device controller + EP0–EP6 FIFOs |
| `0x80101800` | `TRNG` | Hardware random number generator (BLE SMP) |
| `0x80140040` | `PSPI` | Shared SPI master for `ST7789V` LCD & `ZB25VQ64ASIG` flash |
| `0x80140100` | `MSPI` | Internal `P25Q80U` 1 MB flash controller (`0x000018E0–0x00001B80`) |
| `0x80140140` | `TIMER` | Timer1 periodic tick (`IRQ3`) |
| `0x80140180` | `ALOG` | Analog register bus (`analog_write_reg8` / `analog_read_reg8` for PMIC, 32k XTAL, SARADC, GPIO pulls) |
| `0x80140200` | `STIMER` | 16 MHz system timer (`delay_us`, BLE scheduling, timeouts) |
| `0x80140300` | `GPIO` | Ports A–E (40 pins) |
| `0x80140400` | `PWM` | Used **only** during 10 ms `PD0` 32 kHz XTAL kick (`0x2001322C`) |
| `0x80140800–0x80141000` | `RF / ZB / BLE` | 2.4 GHz radio baseband, modem, and packet engine |
| `0xE4000000–0xE4200000` | `PLIC` | Interrupt priority, enable, claim/complete |

*Unused peripherals:* Hardware `I2C (0x80140280)`, `UART0 (0x80140080)`, `UART1 (0x801400C0)`, `HSPI (0x81FFFFC0)` (only generic SDK helper present at `0x2000B09C`), `Audio/CODEC`.

### 10.3 Complete Function Catalog

#### RAM-Resident Functions (`.ilm_ramcode`, `0x00001200–0x0000A5FF`)
| Address | Name / Role | Details |
|---|---|---|
| `0x00001200` | `pspi_irq_handler` | Clears `0x8014004E` b6, sets DMA done flag `0x00080DE6 = 1` |
| `0x00001224` | `crc16_ram` | Table-driven CRC-16 (`0x2001F834` LUT) |
| `0x0000125C` | `systimer_irq_handler` | Jumps to BLE/RF scheduler `0x00008B94` |
| `0x00001534` | `timer1_irq_handler` | Periodic system tick (debounce, animation, backlight delay, timeouts) |
| `0x000018A0` | `delay_ms` | Millisecond busy-wait via `STIMER` |
| `0x000018C4` | `delay_us` | Microsecond busy-wait via `STIMER` (`0x80140200`) |
| `0x000018E0` | `mspi_write_addr24` | Sends 24-bit internal flash address over `MSPI` |
| `0x00001924` | `mspi_send_cmd` | Toggles `MSPI_CS` and sends internal flash opcode |
| `0x00001970` | `flash_mspi_transact` | Core internal `P25Q80U` flash read/write/erase engine (interrupt-safe) |
| `0x00001BB0` | `analog_write_reg8` | Interrupt-safe write to Telink analog register (`0x80140180`) |
| `0x00001FF4` | `rf_irq_handler` | Dispatches BLE (`0x00008B94`) or 2.4 GHz RF ISR (`0x00001F5C`) |
| `0x00002008` | `analog_read_reg8` | Interrupt-safe read from Telink analog register |
| `0x0000204C` | `matrix_scan_and_status_led` | Scans 6×16 matrix + `PD7/PC1` mode switch; updates 3-color RGB status LED (`PC0/PC7/PA7`) |
| `0x000025B0` | `lcd_flush_framebuffer_band` | Flushes 1 of 3 × 45-row (`21,600 B`) DMA bands from `0x00080EE9` to `ST7789V`, then calls `matrix_scan` |
| `0x000026E4` | `lcd_display_task` | Top-level screen manager: boot animation (`0x00002AA4`), clock (`0x2000E804`), Slot 1/2 GIF streaming (`0x00002B50`/`0x00002B80`) |
| `0x00002BB4` | **`main()`** | Full boot: clocks, GPIOs, cal/MAC load, mode switch, `U9` ID check (`0x165E`), SARADC init, `ST7789V` init (`0x00004224`), USB/BLE/2.4G init, and superloop (`0x00003718`) |
| `0x0000322C` | `u9_flash_probe_id` | Sends `0x92` Dual ID on `PC4`, verifies `0x165E` (5 retries) |
| `0x00003314` | `saradc_battery_init` | Configures `PD1` (`0x0A`) SARADC, 1.2 V VREF, sets `V_max=0x07F3`, `V_min=0x05E6` |
| `0x0000351A` | `usb_hw_init` | Configures USB endpoints EP1–EP6, muxes `PA5/PA6` to USB D-/D+ |
| `0x00003718` | `main_loop` | Polls VBUS (`PE4`), CHRG# (`PC3`), mode switch (`PD7/PC1`), USB/BLE/2.4G, key processor, LCD, VIA, Image Tool |
| `0x0000387C` | `imagetool_cmd_dispatch` | Parses `0xFF1C` Report ID `0x04` commands via jump table `0x2001A258` (`0x01–0x23`), including `U9` 64 KB block erase (`0x00003994`) & page write (`0x00003B04`) |
| `0x00003E50` | `sleep_gpio_prepare` | Prepares all 40 GPIOs for low-power suspend & wakeup (`PC2=0`, rows=PU, cols=LOW) |
| `0x00004224` | **`lcd_st7789v_init`** | Pulses `PE3` (`LCD_RST`), runs complete 18-step `ST7789V` init sequence, clears GRAM, enables `PE1` (`LCD_BL`) |
| `0x00004CE8` | `rf_24g_init` | Initializes 2.4 GHz proprietary mode & sync state |
| `0x00007FF0` | `clock_init` | Telink B91 PLL / system clock initialization |
| `0x000083C0` | `lcd_flush_top_bar_dma` | Fast partial DMA flush for top status bar (`y = 0..32`) from `0x000868A0` |
| `0x000084A8` | `sys_init` | Telink B91 early SoC & PMIC initialization |
| `0x0000A500` | `plic_vector_table` | 64 × 32-bit PLIC interrupt vector addresses |

#### Flash XIP Functions (`.flash_xip`, `0x2000A6AC–0x2001A000`)
| Address | Name / Role | Details |
|---|---|---|
| `0x2000A73C` | `flash_erase_sector` | Internal `P25Q80U` 4 KB sector erase (`0x20`) |
| `0x2000A774` | `gpio_set_high` | Sets pin bit in `Px_OUT` (`0x80140303 + port*8`) |
| `0x2000A79C` | `fb_draw_1bpp` | Renders 1-bpp `.rodata` bitmap with FG/BG RGB565 colors into framebuffer `0x00080EE9` |
| `0x2000A83C` | `lcd_draw_battery_icon` | Draws battery level / charging icons (`0x2001B3A8–0x2001B828`) |
| `0x2000ACD4` | `wireless_led_state_task` | Updates connection/pairing blink state machine for status LED |
| `0x2000AE30` | `rgb_color_step` | Inherited RGB hue/mode cycling from `0x2001E44C` 46-entry LUT |
| `0x2000B03C` | `pspi_set_config` | Applies PSPI mode/clock preset (`0x00080BEC` LCD / `0x00080BF4` U9) |
| `0x2000B124` | `usb_hid_tx_task` | USB HID report transmitter (EP1/EP2/EP3/EP4) |
| `0x2000B644` | `lcd_draw_mode_and_lock_icons` | Draws top-left mode (`WIRED`/`2.4G`/`BT1–3`) & lock icons |
| `0x2000B90C` | `lcd_write_data16` | Sets `PE2` (`LCD_DC`) HIGH and sends 16-bit big-endian parameter over `PSPI` |
| `0x2000BA34` | `matrix_check_any_key` | Fast all-columns-LOW check for deep-sleep wake / activity |
| `0x2000BDE8` | `rgb_state_reset` | Zeroes inherited RGB animation buffers (`0x0008A9BF`, `0x0008AA79`, `0x0008AB39`, `0x0008B147`) |
| `0x2000C090` | `lcd_write_cmd` | Sets `PE2` (`LCD_DC`) LOW, delays `10 µs`, sends 1-byte command via `0x20013AE4` |
| `0x2000C0C8` | `lcd_set_window` | Sends `0x2A` (`+40`), `0x2B` (`+52`), and `0x2C` (`RAMWR`) to `ST7789V` |
| `0x2000C130` | `ble_release_all_keys` | Sends empty HID key reports on BLE handles `0x29`/`0x37` during mode switch/sleep |
| `0x2000C61C` | `flash_read_page` | Internal `P25Q80U` flash read wrapper |
| `0x2000C698` | `flash_write_page` | Internal `P25Q80U` flash page program wrapper |
| `0x2000C754` | `usb_ctrl_and_ep5_task` | Services USB EP0 setup/data, EP5 OUT (`0xFF1C` Image Tool), and OTA Feature reports |
| `0x2000CA28` | `dma_channel_start` | Starts DMA transfer on specified channel (`src`, `dst`, `len`) |
| `0x2000CD04` | `via_eeprom_factory_reset` | Verifies `0xAA55` magic at `0x82000`; erases & re-initializes `0x82000–0x8A000` |
| `0x2000D3F8` | `evision_ota_handler` | Processes `0xFFEF` Report ID `0x05` 20-byte CRC-16 OTA chunks to inactive flash bank |
| `0x2000D8B4` | `ble_host_switch_and_bond` | Manages BLE host profiles 1–3 and bond records in `0xFA000` |
| `0x2000E194` | `gpio_input_dis` | Disables GPIO input buffer (`ie`) for pin |
| `0x2000E244` | `i2c_bb_write_byte` | Bit-banged I2C byte TX on `PC5` (`SCL`) / `PC6` (`SDA`) |
| `0x2000E2E8` | `i2c_bb_stop` | Bit-banged I2C STOP condition |
| `0x2000E35C` | `i2c_bb_start` | Bit-banged I2C START condition |
| `0x2000E3D0` | `gpio_output_en_high` | Enables GPIO output, disables input, drives HIGH, sets GPIO mux |
| `0x2000E450` | `pspi_init` | Initializes `PSPI`, DMA Ch 2/3, and `IRQ23_SPI_APB` |
| `0x2000E4D8` | `gpio_input_en` | Enables GPIO input buffer (`ie`) for pin |
| `0x2000E580` | `i2c_bb_wait_ack` | Bit-banged I2C ACK check on `PC6` |
| `0x2000E618` | `rtc_write_reg` | Writes 1 register to `H8563T` (`0xA2`) |
| `0x2000E66C` | `rtc_set_datetime` | Programs `H8563T` regs `0x02–0x08` from settings struct `0x000809C8+0x23..0x29` |
| `0x2000E6BC` | `rtc_read_reg` | Reads 1 register from `H8563T` (`0xA2`/`0xA3`) |
| `0x2000E804` | `rtc_read_and_draw_clock` | Reads `H8563T` `0x02–0x08`, converts BCD→dec, renders full clock/date/AM-PM/banner screen into `0x00080EE9` |
| `0x2000EED8` | `gpio_mux_pspi_pin` | Switches `PB5/PB6/PB7/PC4/PD0` to hardware `PSPI` alternate function |
| `0x2000EFD0` | `lcd_wake` | Sends `ST7789V` `0x11` (`SLPOUT`) |
| `0x2000F040` | `lcd_sleep` | Sends `ST7789V` `0x10` (`SLPIN`) and turns off `PE1` (`LCD_BL`) |
| `0x2000F0B8` | `deep_sleep_enter` | Saves state to `0x8B000`, sleeps LCD, sets all 40 GPIOs to low-power sleep state, enters PM sleep |
| `0x2000F590` | `ble_main_task` | BLE HID report dispatch & connection state machine |
| `0x2000FF50` | `battery_adc_task` | Reads 8 `PD1` SARADC samples, trimmed average, voltage-to-percent conversion, low-battery shutdown |
| `0x20010384` | `rf_24g_main_task` | 2.4 GHz link management, reconnect, sleep timeout, and HID packet TX |
| `0x20010DF4` | `key_matrix_process` | Debouncing, layer resolution, `Fn` (`0x5Fxx` / `0x5C00`) combos, NKRO/6KRO report building |
| `0x20012470` | `macro_playback_task` | Plays back VIA dynamic macros from flash `0x8A000` |
| `0x2001279C` | `u9_read_dma` | Reads `len` bytes from external `U9` flash (`0xBB` Dual Fast Read + DMA Ch 3) |
| `0x20012918` | `u9_wren` | Sends `0x06` Write Enable to `U9` flash |
| `0x20012990` | `u9_rdsr` | Sends `0x05` Read Status Register to `U9` flash |
| `0x2001322C` | `pm_32k_xtal_kick` | Telink SDK 10 ms `PWM0` (`PD0`) kick-start for 32.768 kHz crystal |
| `0x20013294` | `clock_32k_xtal_init` | Initializes external 32.768 kHz oscillator |
| `0x20013AE4` | `pspi_write_poll` | Polled `PSPI` TX |
| `0x20013B74` | `pspi_transact_poll` | Polled `PSPI` TX+RX transaction |
| `0x20013C8C` | `pspi_write_dma` | DMA Ch 2 `PSPI` TX (used by LCD framebuffer flush) |
| `0x20013D00` | `timer1_init` | Starts Timer1 (`0x80140140`) & enables `IRQ3_TIMER1` |
| `0x20013EB0` | `pspi_pins_to_gpio` | Restores `PB5/PB6/PB7` from `PSPI` back to matrix column GPIO outputs |
| `0x20013F30` | `pspi_pins_to_spi` | Muxes `PB5/PB6/PB7` to `PSPI` (`CLK/MISO/MOSI`) |
| `0x20013FD8` | `u9_page_program` | Programs arbitrary buffer to `U9` flash in ≤256-byte `0x02` Page Program chunks |
| `0x2001433C` | `crc16_xip` | CRC-16 used by OTA verifier |
| `0x200155B0` | `bls_att_pushNotifyData` | Sends BLE ATT Handle Value Notification (`0x1B`) |
| `0x20017220` | `ble_att_gatt_dispatch` | BLE GATT / ATT server dispatcher (5,124 B) |
| `0x20018E3C` | `gpio_set_up_down_res` | Configures analog pull-up/pull-down resistor for any GPIO pin |
| `0x20018ED4` | `settings_sync_task` | Synchronizes `0x000809C8` persistent settings with flash `0x83000`, triggers RTC/LCD updates |
| `0x20019228` | `lcd_bl_and_longpress_task` | Enables `PE1` (`LCD_BL`) after 13-tick post-init delay; handles 3 s hold timers (factory reset / pairing) |
| `0x20019500` | `delay_ms_xip` | Loops `delay_us(1000)` `a0` times |
| `0x20019530` | `usbhw_write_ep_data` | Writes HID packet to USB endpoint FIFO (`EP1–EP4`) |
| `0x20019738` | `via_hid_handler` | Receives `EP6 OUT` (`0xFF60`) and dispatches VIA commands via `0x2001F64C` |

### 10.4 Key Global Variables (`gp = 0x00080800`)
| Address | Size | Meaning |
|---|---|---|
| `0x000809C8` | 64 B | **Persistent Settings Struct** (`+0x01`: RGB mode, `+0x02`: brightness, `+0x06..0x08`: R/G/B, `+0x1B`: Win/Mac, `+0x21`: LCD mode `0=Clock/1=Slot1/2=Slot2`, `+0x22`: Slot 1 frames, `+0x23..0x29`: RTC sec..yr, `+0x2A..0x2B`: Slot 2 delay ms, `+0x2E`: Slot 2 frames, `+0x2F`: LCD off flag) |
| `0x00080BD8` | 1 B | Battery percentage (`0–100`) |
| `0x00080BEC` | 6 B | `PSPI` config for `ST7789V` LCD (`00 00 00 00 08 00`) |
| `0x00080BF4` | 6 B | `PSPI` config for `U9` SPI flash (`01 00 00 00 08 01`) |
| `0x00080CC2` | 1 B | LCD pending DMA band counter (`3 → 2 → 1 → 0`, 45 rows/band) |
| `0x00080D71` | 16 B | Raw key matrix scan state (`16 cols × 6 row bits`, plus `PD7`/`PC1` in col 15 bits 6–7) |
| `0x00080D74` | 1 B | `PSPI` RX DMA channel (`3`) |
| `0x00080DA8` | 7 B | Decoded `H8563T` RTC datetime (`sec, min, hr, day, wday, mon, yr`) |
| `0x00080DD8` | 2 B | `PSPI` polled RX buffer (`U9` status/ID bytes) |
| `0x00080DE0` | 6 B | `PSPI` command/address TX staging buffer |
| `0x00080DE6` | 1 B | `PSPI` DMA transfer-complete flag (set to `1` by `IRQ23`) |
| `0x00080DEC` | 4 B | System state bitflags (key dirty, settings save pending, USB/BLE report flags) |
| `0x00080E34` | 1 B | `PSPI` TX DMA channel (`2`) |
| `0x00080EE9` | 64,800 B | **Full-screen RGB565 LCD Framebuffer** (`240 × 135 × 2`) |
| `0x00081422` | 1 B | `g_work_mode` (`0 = BLE`, `1 = 2.4 GHz`, `2 = USB`) |
| `0x00081466` | 1 B | `g_charge_state` (`0 = Battery`, `1 = Charging`, `2 = Full`) |
| `0x000815EE` | 1 B | Bus lock flags (bit 2 = `PSPI` bus busy — blocks `PB5/6/7` matrix scan) |
| `0x00082E61` | 32 B | VIA `EP6 OUT` / `EP4 IN` packet buffer |
| `0x0008AA39` | 64 B | Image Custom Tool `EP5 OUT` (`0xFF1C` Report ID `0x04`) packet buffer |
