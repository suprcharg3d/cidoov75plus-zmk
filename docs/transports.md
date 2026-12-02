# Tri-Mode Transports (USB, Bluetooth LE, and 2.4 GHz)

The CIDOO V75 Plus supports three hardware-selected connection modes (**USB**, **Bluetooth LE** with 3 profiles, and **2.4 GHz** proprietary stock dongle) controlled by the physical 3-position slide switch on the top edge of the PCB.

---

## Mode Switch & Radio Arbitration

### 3-Position Slide Switch (`cidoo_hw.c`)

`cidoo_hw.c` polls and debounces `PD7` and `PC1` (active-LOW inputs with internal pull-ups; `2 × 100 ms` settle) and maps the physical switch position directly to the active transport:

| Switch Position | Battery Circuit | `PD7` | `PC1` | Active Mode | Radio / USB State |
|---|---|:---:|:---:|---|---|
| **Left** | Battery ON | `0` (`LOW`) | `1` (`HIGH`) | **2.4 GHz Dongle** | `openll` suspended (`b91_bt_radio_suspend_for_24g()`); `cidoo_rf24g` owns the RF transceiver |
| **Middle** | Battery OFF | `1` (`HIGH`) | `1` (`HIGH`) | **USB Wired** | USB HID preferred; BLE advertising paused/disconnected; 2.4 GHz off |
| **Right** | Battery ON | `1` (`HIGH`) | `0` (`LOW`) | **Bluetooth LE** | `openll` BLE active (3 multi-host profiles); 2.4 GHz radio off |

> **USB Cable Behavior:** Even when the switch is in **BLE** or **2.4 GHz** mode, plugging in a USB cable still charges the battery (`PE4` VBUS detected) and exposes the MCUmgr + ZMK Studio CDC-ACM ports so `cidoo_ctl.py`, `cidoo_dfu.py`, and `rtc_autosync.py` continue to work while wireless HID remains active. HID output transport is exclusively controlled by the 3-position slide switch (`&out` is disabled).

### Clean Radio Handoff (`BLE` ↔ `2.4 GHz`)

Both Bluetooth LE (`openll`) and 2.4 GHz (`cidoo_rf24g.c`) share the Telink B91's single 2.4 GHz radio transceiver:

1. **Entering 2.4 GHz (`enter_24g_radio()`):**
   - Calls `zmk_endpoint_clear_reports()` in `cidoo_hw.c` to release any held keys on USB/BLE before switching away.
   - Calls `zmk_ble_pause_advertising()` and disconnects active BLE links cleanly.
   - Calls `b91_bt_radio_suspend_for_24g()` to quiesce `openll`'s timer/RF IRQ state and release ownership of the `0x140800` baseband registers.
   - Re-initializes the B91 baseband in `RF_MODE_PRIVATE_2M` (`cidoo_rf24g.c`) with the stored `dongle_id` from NVS (`cidoo/rf24g`).
2. **Exiting 2.4 GHz (`exit_24g_radio()`):**
   - Sends best-effort zeroed 6KRO + NKRO release packets to the dongle so no keys remain stuck on the remote host if the user flips the switch while holding a key.
   - Disables RF DMA/IRQs and calls `b91_bt_radio_resume_from_24g()` so `openll` restores BLE baseband state and resumes advertising/reconnecting cleanly.

### Per-Slot OS Layer Memory (`cidoo/os`)

Each transport slot maintains its own independent macOS (`Layer 0`) / Windows (`Layer 1`) preference persisted in NVS:

| Slot Index | Transport | Default |
|:---:|---|---|
| `0` | USB Wired | MAC (0) |
| `1` | 2.4 GHz Dongle | MAC (0) |
| `2` | BLE Profile 1 (`Fn+1`) | MAC (0) |
| `3` | BLE Profile 2 (`Fn+2`) | MAC (0) |
| `4` | BLE Profile 3 (`Fn+3`) | MAC (0) |

Switching between a Mac on BLE 1, a Windows desktop on 2.4 GHz, and a laptop on USB automatically activates the remembered OS layer for each target. Toggle the current slot's OS with `Fn + RAlt/RCmd` (`&cidoo_os_tog`).

---

## 1. USB Wired Transport (`usb_dc_b91.c`)

### Composite Device Topology

| Field | Value |
|---|---|
| **VID / PID** | `0x1D50` / `0x615E` (ZMK) |
| **Manufacturer / Product** | `"ZMK Firmware"` / `"CIDOO V75Plus"` |
| **Serial Number** | `"0123456789ABCDEF"` (unique/fixed string descriptor) |
| **USB Speed** | Full-Speed (12 Mbps), Remote Wakeup enabled |

| Interface(s) | Class | Endpoints | Purpose |
|---|---|---|---|
| **IF 0** | HID (`0x03`, Boot Keyboard + NKRO + Consumer + LEDs) | `EP 0x83` (IN, 16 B, 1 ms polling) | Primary keyboard HID (NKRO + Boot 6KRO fallback via `CONFIG_ZMK_USB_BOOT=y`) |
| **IF 1–2** | CDC-ACM 0 (IAD) | `EP 0x81` (INT, 16 B), `EP 0x82` (IN, 32 B), `EP 0x05` (OUT, 64 B) | Zephyr console & MCUmgr SMP (`cidoo_ctl.py`, `cidoo_dfu.py`, `restore_original.py`) |
| **IF 3–4** | CDC-ACM 1 (IAD) | `EP 0x84` (INT, 16 B), `EP 0x87` (IN, 32 B), `EP 0x06` (OUT, 64 B) | ZMK Studio live keymap RPC (`conf/studio-usb.overlay`) |

### USB Hardware SRAM Allocation (240 / 256 Bytes)

The Telink B91 USB peripheral has a fixed **256-byte** hardware endpoint SRAM buffer (`0x00..0xFF`), allocated statically at configuration time:

| Endpoint | Direction | Size | Offset Range | Purpose |
|---|---|---:|---|---|
| `EP 0x81` | IN (INT) | 16 B | `0x00..0x0F` | CDC-ACM 0 Notification |
| `EP 0x82` | IN (BULK) | 32 B | `0x10..0x2F` | CDC-ACM 0 TX |
| `EP 0x05` | OUT (BULK) | 64 B | `0x30..0x6F` | CDC-ACM 0 RX |
| `EP 0x83` | IN (INT) | 16 B | `0x70..0x7F` | HID Keyboard / Consumer IN |
| `EP 0x84` | IN (INT) | 16 B | `0x80..0x8F` | CDC-ACM 1 Notification |
| `EP 0x87` | IN (BULK) | 32 B | `0x90..0xAF` | CDC-ACM 1 TX |
| `EP 0x06` | OUT (BULK) | 64 B | `0xB0..0xEF` | CDC-ACM 1 RX |
| **Total** | | **240 B** | `0x00..0xEF` | **16 B spare** (`alloc_end` uses `uint16_t` to prevent 8-bit wrap) |

### Descriptor Lengths & The B91 EP0 ZLP Rule

The Telink B91 USB EP0 state machine uses a fixed **8-byte** Max Packet Size and **cannot transmit a 0-byte DATA-IN Zero-Length Packet (ZLP)** when a host requests `wLength > actual_len` and `actual_len % 8 == 0` (the hardware stalls instead of completing the transfer).

Every control descriptor served over EP0 is verified to have a length **not divisible by 8**:

| Descriptor | Length | `len % 8` | Notes |
|---|---:|:---:|---|
| Device Descriptor | 18 B | `2` | Standard USB 2.0 |
| Configuration Descriptor (Composite) | 166 B | `6` | HID + 2× CDC-ACM IADs |
| String 0 (Language ID) | 4 B | `4` | `0x0409` |
| String 1 (`"ZMK Firmware"`) | 26 B | `2` | 12 UTF-16LE chars + 2 B header |
| String 2 (`"CIDOO V75Plus"`) | 28 B | `4` | 13 UTF-16LE chars + 2 B header |
| String 3 (`"0123456789ABCDEF"`) | 34 B | `2` | 16 UTF-16LE chars + 2 B header |
| HID Report Descriptor | **94 B** | `6` | Redundant `HID_USAGE_KEY` removed; guarded by `BUILD_ASSERT` |

> **Warning for contributors:** Never change `CONFIG_USB_DEVICE_MANUFACTURER`, `CONFIG_USB_DEVICE_PRODUCT`, `CONFIG_USB_DEVICE_SN`, or the HID report descriptor to a byte length divisible by 8 (e.g., 14-char string = 30 B is safe, 15-char string = 32 B will break Windows enumeration with Code 10!). See [Bug 4 in Troubleshooting](./troubleshooting-and-bugs.md#bug-4-windows-usb-code-10--b91-ep0-zlp-silicon-erratum--set_idle00-stall).

### USB Reliability Mechanisms

- **Deferred Attach:** `zmk_usb_init()` runs in `main()` only after `settings_load()` finishes, eliminating NVS flash `irq_lock()` contention during enumeration.
- **CDC Call Management Fix:** Zephyr patch `0012` sets `bDataInterface` in each CDC-ACM Call Management functional descriptor so Windows `usbser.sys` binds both virtual COM ports cleanly without failing composite startup.
- **Suspend / Dead-Bus Recovery:** `ZMK_USB_NO_VBUS_DETECT` + `ZMK_USB_SUSPEND_REATTACH` + remote wakeup from the HID send path (`zmk-src` patches `0001–0004`) ensure reliable macOS/Windows sleep-wake transitions.
- **CDC-ACM Stalled-Port Guard:** `usb_cdc_recover.c` and the `uart_rpc_transport.c` `sent <= 0` guard prevent an unopened host serial port from blocking `USB_WORK_Q`.

---

## 2. Bluetooth LE Transport (`openll`)

By default (`conf/openll.conf`), the firmware runs the open-source Telink B91 BLE Link Layer (`openll`) written specifically for the B91 radio (`zmk/drivers/bluetooth/openll/*`).

### Link & Buffer Parameters

| Parameter | Setting | Purpose |
|---|---|---|
| Controller | `CONFIG_BT_HCI_B91_CTLR_OPEN=y` | Open-source BLE 5.0 LL (optional `--blob` fallback available) |
| Data Length Extension (DLE) | `251 B` TX / `251 B` RX (`CONFIG_BT_AUTO_DATA_LEN_UPDATE=y`) | Full 251-octet Link Layer PDUs |
| L2CAP / ATT MTU | `247 B` (`CONFIG_BT_L2CAP_TX_MTU=247`) | 244-byte GATT notifications/writes in 1 PDU (fast BLE DFU & ZMK Studio) |
| Hardware TX Chaining | 4-slot B91 RF TX FIFO with `MD` (More Data) bit chaining | Multiple ACL notifications sent within a single connection event |
| Connection Interval | `7.5–15 ms` (`MIN_INT=6`, `MAX_INT=12`), Latency `30`, Supervision `4 s` (`TIMEOUT=400`) | Low-latency typing + low idle power |
| TX Queue Depth | `BT_ATT_TX_COUNT=6`, `BT_L2CAP_TX_BUF_COUNT=6`, `BT_BUF_ACL_TX_COUNT=6`, `LL_ACL_NUM=6` | Absorbs rapid chords and rollover bursts without backpressure stalls |
| Profiles / Bonds | `BT_MAX_CONN=3`, `BT_MAX_PAIRED=4` (3 user profiles + 1 headroom) | Profiles 1–3 selected via `Fn+1/2/3`, clear active via `Fn+5` |
| CCC Loading | `CONFIG_BT_SETTINGS_CCC_LAZY_LOADING=n` | Preloads CCCs at boot to eliminate ~1 s NVS scan stall on reconnect |
| Security | `CONFIG_ZMK_BLE_PASSKEY_ENTRY=y` | Type 6-digit passkey + Enter directly on keyboard; keystrokes suppressed from HID |
| GATT Services | HOGP (NKRO + Consumer), BAS (Battery), ZMK Studio RPC, MCUmgr SMP | Full wireless control, live keymap editing, and BLE OTA DFU |

### Multi-Key Chord Coalescing (`hog.c`)

On fast simultaneous key presses/releases (chords like `Cmd+Shift+4` or typing 3–4 keys together), Zephyr's matrix scanner emits one HID report event per key row/column scan. Over BLE's 7.5–15 ms connection interval, transmitting each intermediate report individually caused noticeable one-by-one stagger on macOS and Windows.

`zmk-src/app/src/hog.c` solves this with **monotonic coalescing + a 3 ms non-extending micro-batch**:

1. When a keyboard HID report arrives in `zmk_hog_keyboard_msgq`, the TX work item arms a **3 ms non-extending delay** (if not already armed) to collect keys pressed in the same physical chord.
2. Before transmitting, `hog.c` peeks subsequent queued reports and merges `mid → next` relative to `last_sent_kb_report` **only if both transitions are strictly monotonic in the same direction**:
   - **Pure key additions** (`prev ⊆ mid ⊆ next` for both modifiers and NKRO bitmap): simultaneous presses collapse into a single instant chord report.
   - **Pure key removals** (`next ⊆ mid ⊆ prev`): simultaneous releases collapse into a single clean release report.
   - **Direction reversals or tap sequences** (press → release of the same key, or interleaved release + press): **never merged**, preserving exact keystroke ordering and fast single-key taps!
3. If `bt_gatt_notify_cb()` returns an error (e.g., transient link drop or disconnect), `last_sent_kb_conn` and `last_sent_kb_report` are reset so subsequent coalescing never diffs against stale state.

---

## 3. 2.4 GHz Proprietary Dongle Transport (`cidoo_rf24g.c`)

The 2.4 GHz driver is a clean-room implementation of the exact **Telink Private 2M** over-the-air protocol decoded verbatim from stock firmware (`0x12C4`, `0x1BEC`, `0x8208`, `0x2000AF54`, `0x20010938..0x20010DDC`) for the unmodified factory CIDOO V75 Plus USB dongle (`VID 0x320F / PID 0x5088`). No dongle reflashing is required.

### RF & Baseband Parameters

| Parameter | Value | Notes |
|---|---|---|
| PHY Mode | `rf_set_pri_2M_mode()` (Telink Private 2M, 2 Mbps GFSK) | 5-byte access code, 2-byte HW CRC |
| Shared RX DMA Ring | Reuses `openll`'s `4 × 272 B` RX DMA ring (configured once at boot) | Re-calling `rf_set_rx_dma()`/`rf_set_tx_dma()` at runtime freezes B91 SoC! |
| Paired Access Code (5 B) | `[0..3] = (dongle_id & ~0xFF) \| 0x77`, `[4] = dongle_id & 0xFF` | Derived from paired `dongle_id` persisted in NVS (`cidoo/rf24g`) |
| Pairing Access Code (5 B) | `[0..3] = 0x4A5B6C71`, `[4] = 0x55` (`PAIR_MATCH_KEY = 0x0C0C0C0C`) | Used during 20-second `Fn+4` pairing window |
| Packet Length | `50 B` DMA payload (`rf_len = 0x31`, `hdr = 0x06`, `48 B` FEC payload) | `3 × 16 B` (short) or `2 × 24 B` (long NKRO) redundant FEC copies |
| Integrity Check | `CRC-16/MODBUS` (`init = 0xFFFF`, reflected poly `0xA001`) | Computed per FEC copy (`14 B` short / `22 B` long) |
| Channel Table (16 ch) | `{5, 9, 13, 17, 22, 26, 30, 35, 40, 45, 50, 55, 60, 65, 70, 76}` (`2405..2476 MHz`) | Stride-4 active hopping subset: indices `{0, 4, 8, 12}` (`2405, 2422, 2440, 2460 MHz`) |
| Hardware Transaction | `STX2RX` (`rf_start_stx2rx`) on `IRQ15` (`ZB_RT`) | Automatic TX → RX turnaround with `450 µs` RX ACK window |
| Dongle ACK Format | `3 × 5 B` redundant blocks `[seq, 0x82, host_leds, crc16_lo, crc16_hi]` | Syncs Caps Lock / Num Lock / Scroll Lock LEDs back from host |

### Over-the-Air Packet Framing

Every packet transmitted by the keyboard uses a 4-byte-aligned DLM buffer (`rf_tx_buf[64]`):

- **Header (`rf_tx_buf[0..5]`):** `dlen = rf_tx_packet_dma_len(50)` (`0x0080000D`), `rf_len = 0x31` (`49`), `hdr = 0x06`.
- **Short Packet (`3 × 16 B` redundant FEC copies at offsets `6`, `22`, `38`):**
  - `s[0] = cmd`: `0x0C` (disconnected `SEARCHING` ping with `s[4]=0xB7, s[5]=0x00`) or `0x01` (short HID report / connected heartbeat)
  - `s[1] = seq`, `s[2..3] = dev_id` (16-bit LE derived from factory MAC at `0x200FF000`)
  - `s[4] = hid_type`, `s[5] = len`, `s[6..13] = data[0..7]`
  - `s[14..15] = CRC-16/MODBUS(s[0..13])`
- **Long Packet (`2 × 24 B` redundant FEC copies at offsets `6`, `30`):**
  - `s[0] = 0x0D` (long payload), `s[1] = seq`, `s[2..3] = dev_id`
  - `s[4] = 0x27` (`RF24G_HID_NKRO`), `s[5] = 15`, `s[6..20] = nkro[0..14]`
  - `s[22..23] = CRC-16/MODBUS(s[0..21])`

#### HID Report Types

| `cmd` | `hid_type` | `len` | Dongle USB Mapping | Notes |
|:---:|:---:|:---:|---|---|
| `0x01` | `0x00` | `1` (`{0x00}`) | Connected Heartbeat | Sent every **10 ms** while `CONNECTED` and idle — keeps the dongle's ~3 s held-key watchdog alive |
| `0x0C` | `0xB7` | `0` | `SEARCHING` Ping | Used when scanning channels to re-acquire the dongle |
| `0x01` | `0x23` (`35`) | `7` | Mouse HID | Supported in protocol (`RF24G_HID_MOUSE`) |
| `0x01` | `0x24` (`36`) | `8` | IF 0 Boot Keyboard 6KRO | `{modifiers, 0x00, k0..k5}` — carries modifier updates in NKRO mode |
| `0x01` | `0x25` (`37`) | `2` | IF 2 Consumer Control | 16-bit HID Consumer Usage (volume, media, brightness) |
| `0x01` | `0x26` (`38`) | `2` | System Control | Power/sleep keys (`RF24G_HID_SYSTEM`) |
| `0x0D` | `0x27` (`39`) | `15` | IF 2 Report ID 1 NKRO | 120-bit key bitmap starting at **HID Usage `0x04` (`A`)** through `0x7B`. ZMK's internal NKRO bitmap starts at Usage `0x00`, so `endpoints.c` shifts every byte right by 4 bits (`(keys[i] >> 4) \| (keys[i+1] << 4)`) |

### Link State Machine & Optimizations

```mermaid
stateDiagram-v2
    [*] --> IDLE
    IDLE --> SEARCHING: Switch -> Left (2.4G)
    IDLE --> PAIRING: Fn+4 (20s window)
    SEARCHING --> CONNECTED: Valid ACK (matching dongle_id)
    PAIRING --> CONNECTED: Pair ACK (saves new dongle_id to NVS)
    PAIRING --> SEARCHING: 20s timeout
    CONNECTED --> SEARCHING: >1 s without ACK
    CONNECTED --> PAIRING: Fn+4 (guarded: only when 2.4G active!)
    CONNECTED --> IDLE: Switch -> USB / BLE (sends zero release packets)
    SEARCHING --> IDLE: Switch -> USB / BLE
```

Key protocol behaviors verified against the stock firmware and live hardware:

1. **10 ms Connected Heartbeat (Fixes Held-Key Drops):**
   The stock dongle firmware drops all currently held keys if it receives no RF packet for ~3 seconds. Matching the stock keyboard's **10 ms** heartbeat (`cmd=0x01, hid_type=0x00, len=1, data={0x00}`, verbatim `0x20010660`) keeps held keys rock-solid indefinitely (verified live: `tx_ok=1821, tx_fail=0, rx_ack=1821, rec=0, rssi=-42 dBm`).
2. **Stride-4 Channel Hopping (`{0, 4, 8, 12}`):**
   The stock dongle hops across stride-4 indices `{0, 4, 8, 12}` (`2405, 2422, 2440, 2460 MHz`). Scanning/reacquiring on stride-4 first avoids wasting time on unused channels while retaining a full 12-channel fallback sweep every 8th probe in `SEARCHING`.
3. **Adaptive `SEARCHING` Backoff (25× Lower Idle Radio Power):**
   When the dongle is unplugged or powered off, `SEARCHING` probes every **40 ms** for the first 5 seconds (instant wake/reconnection), then backs off to **250 ms** on `{0, 4, 8, 12}` (with a 12-channel sweep only every 8th probe). This cuts disconnected 2.4 GHz radio duty cycle from ~35% down to **~1.4%**.
4. **Held-Key Relink Resync:**
   If a brief RF interference burst forces a channel re-acquisition (`SEARCHING → CONNECTED`), `cidoo_rf24g.c` automatically re-transmits the current held modifier + NKRO key state immediately upon relink so held keys recover seamlessly.
5. **Pairing Guard (`Fn+4`):**
   `cidoo_rf24g_start_pairing()` is guarded by `if (!active_req) return;` so pressing `Fn+4` (or sending SMP `rf-pair`) while in USB or BLE mode can never hijack the shared radio away from `openll`.

---

## Related Documentation

- [ZMK Firmware Architecture](./zmk-firmware.md)
- [Troubleshooting & Bug Post-Mortems](./troubleshooting-and-bugs.md)
- [Stock Firmware Reverse Engineering](./stock-firmware-analysis.md)
