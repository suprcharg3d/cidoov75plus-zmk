# Troubleshooting & Engineering Bug Post-Mortems

This document records the root causes and verified fixes for every major hardware, silicon, transport, display, power, and storage issue encountered across the entire CIDOO V75 Plus reverse-engineering and ZMK port bring-up, followed by a practical user recovery and troubleshooting playbook.

---

## Engineering Post-Mortems

### Bug 1: `PA7` SWS 750 µs Boot Lockout & Zero-Soldering Flash Dumping

**Symptom:**
Initial attempts to read the internal 1 MB flash (`U2`) over Telink's Single-Wire Debug (`SWS`) pin (`PA7`, exposed on `J1 Top`) read `0 V` on `J1 Top` with no SWS response, and a CP2102 USB-UART adapter froze the keyboard when wired through a `100 Ω` resistor.

**Root Cause:**
1. Stock CIDOO V75 Plus firmware remaps `PA7` from hardware `SWS` to the Blue Status LED output **`~750 µs` after reset**, locking out SWS permanently once booted.
2. On the CP2102 adapter, onboard LED pull-downs and a low (`100 Ω`) series resistor loaded the shared `PA7` trace, preventing clean single-wire signaling.
3. Dumping the external 8 MB `U9` flash (`ZB25VQ64ASIG`) normally requires desoldering or a SOIC-8 test clip.

**Fix:**
1. Built an **ESP32 bit-banged SWS programmer** (`GPIO4 → J1 Top`, `GND → J1 Mid`) that continuously blasts the B91 reset-catch / `CLKEN2 = 0x20` CPU-halt sequence during USB power-on, catching the CPU inside the `750 µs` boot window before stock firmware remaps `PA7`.
2. Added a halted-CPU **B91 PSPI bridge** to the ESP32 tool to dump the entire 8 MB `U9` flash (`ZB25VQ64ASIG`, `CS# = PC4`) through the halted MCU with zero soldering and verified via double-reads + SHA-256.
3. Permanently eliminated the lockout risk in ZMK by enforcing a **6-second `PA7` SWS boot window** (`PA7_SWS_HOLD_MS = 6000` in `cidoo_hw.c`, `boot_diag.c` restoring `PA7` SWS at `POST_KERNEL`, and Red↔Green-only boot LED pulses).

---

### Bug 2: ZMK Studio Blank Screen Deadlock & Early-Boot Coil Whine

**Symptom:**
On the first ZMK boot, all 79 keys worked over USB, but:
1. Unlocking **ZMK Studio** (`Fn + Esc`) hung on a blank screen (and macOS showed two `CIDOO V75Plus` USB serial ports).
2. The PCB emitted a faint high-pitched electrical whine.

**Root Cause:**
1. **ZMK Studio deadlock:** `CONFIG_USB_CDC_ACM_RINGBUF_SIZE=1024` was smaller than ZMK Studio's `~1.5–1.8 KB` `get_physical_layouts` / `get_keymap` RPC responses sent immediately after unlock. In `zmk-src/app/src/studio/uart_rpc_transport.c`, `serial_cb()` looped on `uart_fifo_fill()` inside `USB_WORK_Q` without breaking when `sent <= 0`, deadlocking the USB workqueue on overflow.
2. **Floating peripheral MOSFET gates:** Before the LCD/U9 drivers initialized (or when booting with LCD saved OFF), `PC2` (3.3 V peripheral rail MOSFET gate) and `PE1` (LCD backlight driver gate) floated high-Z, causing faint switching/charge-pump oscillation.
3. **Dual USB ports (expected):** The lower-numbered `/dev/cu.usbmodem*` is MCUmgr/console; the higher-numbered port is ZMK Studio RPC.

**Fix:**
1. Raised `CONFIG_USB_CDC_ACM_RINGBUF_SIZE=4096` in `conf/app.conf` (`>= CONFIG_ZMK_STUDIO_RPC_TX_BUF_SIZE=2048`).
2. Added `if (sent <= 0) { break; }` in `zmk-src/app/src/studio/uart_rpc_transport.c`.
3. Created `zmk/boards/cidoo_v75plus/board_init.c` (`SYS_INIT` at `POST_KERNEL, 60`) to drive all 8 peripheral control pins (`PC0`, `PC2`, `PC4`, `PC7`, `PD0`, `PE1`, `PE2`, `PE3`) solidly `LOW` at boot while leaving `PA7` untouched as SWS.

**Result:** ZMK Studio loads instantly over USB and BLE, and the boot coil whine disappeared completely.

---

### Bug 3: Garbled USB String Descriptors (`ZMK̘ZMK Pro`, `CID̜CIDOO V75`) & Shifted Device Descriptor (`0x0112:0x0200`)

**Symptom:**
After enabling NVS (`CONFIG_SETTINGS_NVS=y`) and `openll` BLE in Phase 2, USB enumeration intermittently reported `"Unnamed Device"` (`idVendor=0x0112, idProduct=0x0200`) or corrupted string descriptors like `ZMK̘ZMK Pro` (`U+0318` = `0x18 0x03`, the string descriptor's own 2-byte header!) and `CID̜CIDOO V75` (`U+031C` = `0x1C 0x03`), causing macOS `AppleUSBHostCompositeDevice` to fail binding the CDC-ACM ports.

**Root Cause (Two Distinct Races):**
1. **NVS `irq_lock()` during USB enumeration:** `zmk_usb_init()` ran at `APPLICATION/96` and immediately enabled the USB `D+` pull-up; `1 ms` later, `main()` ran `settings_load()`, scanning NVS via Telink MSPI flash reads under `irq_lock()`, stalling EP0 mid-descriptor and shifting the 18-byte device descriptor by 8 bytes (`12 01 00 02 ...` → `0x0112:0x0200`).
2. **EP0 double-`DAT_ACK` race in `usb_dc_b91.c`:** The EP0 `SETUP` handler unconditionally wrote `B91_EP_DAT_ACK` after `ep_cb()` returned, even when `usb_dc_ep_write(0x80)` had *already* written `B91_EP_DAT_ACK`. On fast Apple Silicon xHCI hosts, packet 0 had already been fetched before `ep_cb()` returned, so the second `DAT_ACK` re-armed the stale FIFO and transmitted packet 0 twice (duplicating the 2-byte header + first 3 UTF-16LE characters).

**Fix:**
1. Deferred `zmk_usb_init()` in `zmk-src/app/src/main.c` and `usb.c` until **after** `settings_load()` completes.
2. Added a `state.ep0_wrote_in` flag in `zmk/drivers/usb/usb_dc_b91.c` so the `SETUP` and `DATA OUT` handlers skip `B91_EP_DAT_ACK` whenever `usb_dc_ep_write(0x80)` already armed the stage. *(Notably, this fix was flashed wirelessly over `openll` BLE DFU while USB was garbled!)*

**Result:** 100% clean first-try USB enumeration across cold boots and soft resets.

---

### Bug 4: Windows USB Code 10 — B91 EP0 ZLP Silicon Erratum & `SET_IDLE(0,0)` STALL

**Symptom:**
USB wired mode worked flawlessly on macOS, but on Windows 10/11 (tested across multiple PCs) Device Manager displayed an exclamation mark (`!`) on the USB HID device with **Code 10 ("This device cannot start")** and no keystrokes were received.

**Root Causes (Four Compounding Issues):**
1. **Primary root cause (Telink B91 EP0 ZLP silicon erratum):**
   - Windows `hidusb.sys` always issues `GET_DESCRIPTOR(HID_REPORT)` with `wLength = report_desc_len + 64` (`160` bytes when the descriptor was `96` bytes).
   - Telink B91's USB EP0 hardware has a fixed **8-byte Max Packet Size (MPS)**. When a descriptor length is an exact multiple of 8 (`96 % 8 == 0`) **and** `wLength > len`, USB 2.0 requires a trailing **0-byte DATA-IN Zero-Length Packet (ZLP)**.
   - **B91 EP0 silicon cannot transmit a 0-byte DATA-IN ZLP** — writing `DAT_ACK` with `EDP0PTR == 0` stalls EP0 instead, causing `hidusb.sys` to abort with **Code 10**. (macOS requests the exact `wDescriptorLength` of `96` bytes, never expecting a ZLP, hiding the bug on macOS.) The default manufacturer string `"ZMK Project"` also encoded to `24 B` (`24 % 8 == 0`).
2. **Windows `SET_IDLE(0,0)` STALL:** During `IRP_MN_START_DEVICE`, Windows `hidusb.sys` sends class request `SET_IDLE(duration=0, report_id=0)`. Zephyr's `hid_on_set_idle()` (`zephyr/subsys/usb/device/class/hid/core.c`) returned `-ENOTSUP` (STALL) because SOF idle timers were not compiled in.
3. **CDC-ACM composite binding:** Zephyr's CDC-ACM Call Management descriptor omitted the proper `bDataInterface` index for composite devices, causing Windows `usbser.sys` issues (`patches/zephyr/0012`).
4. **Early NVS `irq_lock()`:** Resolved by Bug 3's deferred `zmk_usb_init()`.

**Fix:**
1. Removed a redundant `HID_USAGE_KEY` global item from `zmk_hid_report_desc` under `#if !IS_ENABLED(CONFIG_USB_DC_B91)` in `zmk-src/app/include/zmk/hid.h`, reducing the HID Report Descriptor from **96 B → 94 B** (`94 % 8 == 6`, terminating naturally with a 6-byte short packet and no ZLP).
2. Added a compile-time `BUILD_ASSERT((sizeof(zmk_hid_report_desc) % 8) != 0, ...)` in `zmk-src/app/src/usb_hid.c`.
3. Changed `CONFIG_USB_DEVICE_MANUFACTURER` to `"ZMK Firmware"` (`26 B`) and audited every EP0 descriptor (`Device 18 B`, `Config 166 B`, `Str0 4 B`, `Str1 26 B`, `Str2 28 B`, `Str3 34 B`) so none are multiples of 8.
4. Patched `hid_on_set_idle()` in `zephyr/subsys/usb/device/class/hid/core.c` to accept `duration == 0` (infinite idle) cleanly with `return 0`.

**Result:** Instant, clean Windows 10/11 enumeration across HID + both CDC-ACM ports with zero Code 10 errors.

---

### Bug 5: 2.4 GHz Bring-Up — B91 RF DMA Freeze, BLE TX FIFO Wedge (`state 0x03`), `STX2RX` Wrap & Held-Key Drops

**Symptoms (Hit Sequentially During 2.4 GHz Bring-Up & Stress Testing):**
1. Switching to 2.4 GHz froze the SoC within microseconds until the watchdog reset it.
2. Cold-booting directly in 2.4 GHz left the radio silent (`rx_to=0`) until toggling the slide switch away and back.
3. Switching from 2.4 GHz → BLE left BLE undiscoverable (`adv.ev=14`).
4. Switching from multi-host BLE (after pairing 3 devices) → 2.4 GHz caused permanent disconnect (`rec=5696`) until reboot; unplugging/replugging the dongle also failed to reconnect without a mode-switch toggle.
5. Holding any key down (e.g., `W` or `Backspace`) for ~3–4 seconds caused it to abruptly release (or blink/flicker released then re-pressed).

**Root Causes:**
1. **B91 runtime RF DMA freeze:** Re-calling `rf_set_rx_dma()` or `rf_set_tx_dma()` at runtime (after `openll` initializes DMA0/DMA1 at boot) freezes the Telink B91 SoC.
2. **Cold-boot init race:** `rf24g_thread` configured Private 2M mode *before* `openll`'s `ll_radio_init()` finished, so `openll` overwrote the radio back to BLE 1M.
3. **BLE → 2.4 GHz TX FIFO FSM wedge:** On B91 silicon, `rf_baseband_reset()` does **not** reset hardware TX FIFO pointers. Starting `STX2RX` while BLE's TX FIFO was non-empty (`tx_wptr != tx_rptr`) permanently wedged the RF FSM in state `0x03`.
4. **BLE advertising state desync:** Calling `bt_le_adv_stop()` directly behind ZMK's back left ZMK's internal `advertising_status` stuck at `ZMK_ADV_CONN`.
5. **`STX2RX` schedule lead wrap & ACK filtering:** A tight `+10 µs` (`+160` tick) `stimer` schedule lead missed its trigger on XIP cache misses (wrapping for 268 seconds), and an initial mistaken `sub[0] == tx_seq` ACK check rejected valid dongle ACKs (`rx_raw=258, rx_ack=1`).
6. **Held-key 3–4 s timeout (decoded from stock `0x20010660`):** Our initial driver only sent idle pings every `200 ms`. Stock firmware sends a **`10 ms` connected heartbeat (`cmd=0x01, hid_type=0x00, len=1, data={0x00}`)**, hops with **stride-4 `{0, 4, 8, 12}`**, and uses a `450 µs` ACK window. The stock dongle runs a strict ~3 s watchdog that clears held keys if idle silence or linear 16-channel scans create a gap.

**Fix (`zmk/src/cidoo_rf24g.c`, `ll_radio.c`, `zmk-src/app/src/ble.c`):**
1. Reused `openll`'s boot-time `4 × 272 B` RX DMA ring without ever touching DMA geometry at runtime, and gated `rf24g_thread` startup on `b91_bt_controller_is_ready()`.
2. Added `rf_set_tx_wptr(0, rf_get_tx_rptr(0))`, cleared BLE's `FLD_RF_RX_FIRST_TIMEOUT_EN`, resynced `rx_rptr` before TX, and increased `STX2RX` lead to **`+50 µs`** (`+800` ticks) with automatic DMA-safe baseband recovery (`rf24g_recover_baseband()`).
3. Added `zmk_ble_pause_advertising()` / `zmk_ble_resume_advertising()` in `zmk-src/app/src/ble.c` so ZMK's advertising state stays consistent across hot-switches.
4. Matched stock's **`10 ms` connected heartbeat**, **stride-4 `{0, 4, 8, 12}`** hopping, `+9.11 dBm` TX power, `450 µs` ACK window, and automatic **held-key relink resync** on `SEARCHING → CONNECTED`.

**Result:** Live verified (`tx_ok=1821, tx_fail=0, rx_ack=1821, rec=0, rssi=-42 dBm`); zero-reboot hot-switching across USB/BLE/2.4 GHz, automatic dongle-replug reconnect, and indefinite held-key stability.

---

### Bug 6: Bluetooth LE Multi-Key Chord Stagger & Reconnect ~1 s Stall

**Symptom:**
1. Pressing or releasing multiple keys simultaneously over BLE (macOS and Windows) felt noticeably staggered — the host received keys one-by-one while USB and 2.4 GHz were instant.
2. Reconnecting to a bonded BLE host froze typing for ~1 second.

**Root Cause:**
1. Zephyr's GPIO matrix scanner queues one ZMK HID report per individual key event into `zmk_hog_keyboard_msgq`; over BLE's `7.5–15 ms` connection interval, sending 3–4 separate intermediate notifications without batching or sufficient TX buffer headroom serialized chord edges across multiple intervals.
2. `CONFIG_BT_SETTINGS_CCC_LAZY_LOADING=y` scanned NVS flash inside the cooperative BT RX workqueue on every reconnect, locking interrupts for ~1 second.

**Fix (`zmk-src/app/src/hog.c`, `conf/app.conf`, `conf/openll.conf`):**
1. Implemented **monotonic report coalescing + 3 ms non-extending micro-batching** in `hog.c`: holds the first queued report for `3 ms` to capture simultaneous chord edges and merges consecutive reports only when strictly monotonic in the same direction (pure additions or pure removals; fast taps with direction reversals are never merged).
2. Raised BLE TX buffers (`CONFIG_BT_ATT_TX_COUNT=6`, `CONFIG_BT_L2CAP_TX_BUF_COUNT=6`, `CONFIG_BT_BUF_ACL_TX_COUNT=6`, `LL_ACL_NUM=6`) alongside `openll`'s 4-slot hardware TX FIFO `MD` chaining, and reset `last_sent_kb_conn`/`last_sent_kb_report` on GATT notify errors.
3. Set `CONFIG_BT_SETTINGS_CCC_LAZY_LOADING=n` in `conf/openll.conf` to preload CCCs at boot.

**Result:** Simultaneous chords press/release crisply on macOS and Windows (indistinguishable from USB/2.4 GHz) and BLE reconnects in `~19 ms` with zero stall.

---

### Bug 7: Slow LCD Animations (`< 10 FPS`) & Unresponsive 5-Step Brightness

**Symptom:**
1. Animated GIFs on `U9` (e.g., 16-frame Nyan Cat) played noticeably slowly.
2. Stepping LCD brightness across all 5 levels (`Fn + Up / Down`) produced barely perceptible or invisible changes.

**Root Cause:**
1. **PSPI throughput bottleneck:** Running SPI transfers from XIP flash (and even initial 24 MHz byte-wise transfers at `75 ms/frame` = `13.3 FPS`) fell short of a locked `15.0 FPS` (`66.7 ms/frame`) budget while sharing `PB5–PB7` with the key matrix.
2. **Backlight PWM frequency & linearity:** `PE1` (`PWM1`) was initially driven at **`20 kHz`** (`50 µs` period) with linear `15%–100%` duty steps. The 1.14" ST7789V backlight driver circuit has a `20–40 µs` turn-off tail that kept the LED nearly full-on at 20 kHz, and `15%` linear duty already appears ~45% bright to human logarithmic vision.

**Fix (`zmk/src/b91_pspi_mux.c`, `zmk/src/cidoo_lcd.c`):**
1. Moved hot `24 MHz` (`clk_div = 0xFF`) PSPI TX/RX and `PAL8` palette expansion into zero-wait-state **`RAM_ILM` (`.ram_code`)** with **32-bit word FIFO bursts** (`4×` fewer APB stalls) and `U9` `0x0B` Fast Read → cut frame time to **`43 ms/frame` (`23.3 FPS` max)**, locking cleanly at `15.000 FPS` with 35% typing headroom.
2. Lowered `PWM1` on `PE1` to **`500 Hz`** (`1.0 MHz` tick / `2000` period = `2.0 ms`, 40× slower than driver switching lag) with a **gamma-2.2 curve (`2% / 8% / 22% / 52% / 100% DC`)** and explicit `PWM` reset pulse.

---

### Bug 8: NVS Settings Silently Lost Across Reboots (Zephyr Subtree Hijacking)

**Symptom:**
Screen brightness, LCD timeout, clock 12h/24h format, OS mode, and sleep timeout appeared to save cleanly (`settings_save_one` returned `0`), yet all reverted to compile-time defaults on every reboot.

**Root Cause:**
In Zephyr's `zephyr/subsys/settings/src/settings.c`, `settings_parse_and_lookup()` dispatches each loaded NVS key to only **one** handler with the best matching subtree prefix. All three CIDOO modules (`cidoo_lcd.c`, `cidoo_hw.c`, `cidoo_rf24g.c`) had registered the same top-level `"cidoo"` prefix, so the last handler in link order (`cidoo_rf24g`) hijacked the entire `"cidoo"` subtree at boot and silently dropped `cidoo/lcd`, `cidoo/os`, and `cidoo/sleep`.

**Fix:**
Registered a unique exact subtree handler for each key (`"cidoo/lcd"` in `cidoo_lcd.c`, `"cidoo/os"` and `"cidoo/sleep"` in `cidoo_hw.c`, `"cidoo/rf24g"` in `cidoo_rf24g.c`) — matching Zephyr's own `bt/ccc`, `bt/keys`, `bt/cf` pattern — paired with a uniform **5-second change-tracked write debounce** (`NVS_SAVE_DEBOUNCE_MS = 5000`) to minimize flash wear.

**Result:** Verified live across full reboots; all 4 CIDOO NVS settings persist reliably without format changes.

---

### Bug 9: Manual Deep Sleep (`Fn + /`) — MCUboot 350 ms Blind Spot & `Win + Z` False Wake

**Symptom:**
We needed two distinct sleep wakeup behaviors: timeout sleep waking on **any** key/switch/USB, and manual `Fn + /` sleep waking **only** on `Fn + /` or slide switch off/on.
1. **Attempt 1 (`DEEPSLEEP_MODE 0x30` + `PRE_KERNEL_1` wake-gate):** Fast `Fn + /` presses only worked intermittently, and flicking the slide switch off→on while plugged into USB often failed to wake the keyboard.
2. **Attempt 2 (`SUSPEND_MODE 0x00` loop in `poweroff.c`):** `Fn + /` and slide switch woke reliably, **but** pressing *any* two keys on Row 5 and Row 4 (e.g., `Win + Z`) also woke the keyboard!

**Root Cause:**
1. **MCUboot blind spot (Attempt 1):** Cold waking from `DEEPSLEEP_MODE (0x30)` runs MCUboot SHA-256 verification across ~359 KB (~300–350 ms) before `PRE_KERNEL_1` executes; quick key/switch edges released before app code ran were completely invisible.
2. **Undetached matrix columns in `SUSPEND_MODE` (Attempt 2):** Unlike `DEEPSLEEP_MODE` (which resets digital GPIO outputs), `SUSPEND_MODE (0x00)` **retains digital GPIO registers**. `kscan_gpio_matrix` leaves all 16 columns digitally driven `OUTPUT LOW` (`OEN=0, OUT=0`). Because we had only tristated `PB2` and `PB3`, the other 14 columns remained hard-driven LOW — so *any* Row 5 key (`Win`) pulled `PD6` LOW to wake `SUSPEND_MODE`, and *any* Row 4 key (`Z`) pulled `PD5` LOW to satisfy the `/` check!
3. **Analog `0x0B` trap:** Writing `0x00` to analog `0x0B` to detach USB `D+` would also corrupt B91's LDO/MSCN power control bits (`0..5`); only `BIT(7)` is the USB `D+` pull-up.

**Fix (`zmk/src/poweroff.c`, `zmk/src/behaviors/behavior_cidoo_os.c`):**
1. Kept `DEEPSLEEP_MODE (0x30)` (`~2 µA`) for idle timeout sleep, and implemented `b91_manual_suspend_loop()` (`SUSPEND_MODE 0x00`, `~20 µA`, `< 1 ms` resume — zero MCUboot blind spot) for manual `Fn + /` sleep.
2. Added `tristate_all_matrix_cols()` (`PA0–PA4`, `PB0–PB7`, `PE5–PE7` `OEN=1`) before entering `SUSPEND_MODE` and during active scanning, pulling **only Col 10 (`PB2`, `Fn`)** `100 kΩ` LOW (other 15 columns `1 MΩ` HIGH) and arming **only Row 5 (`PD6`)** + slide switch (`PD7`/`PC1`).
3. Cleared only `BIT(7)` of analog `0x0B`, put internal flash into `0xB9` deep power-down, disabled 32 kHz RC, sampled with `10 kΩ` pull-ups before issuing `SOFT_RESET` (`0x801401EF = 0x20`), and added a 2-second post-boot guard in `behavior_cidoo_os.c` so holding `Fn + /` during wake never immediately re-triggers sleep.

**Result:** Timeout sleep wakes on any key/switch/USB; manual `Fn + /` sleep ignores `Win + Z` and all other 77 keys, waking exclusively on `Fn + /` or slide switch off/on.

---

### Bug 10: USB DFU Slowdowns, `EP05` Stalls, `rtc_autosync.py` Collisions & Permanent `EP82` TX Wedges

**Symptom:**
USB CDC-ACM DFU uploads grew slower as firmware size increased (taking `85–112 s` with 5+ second freezes), began stalling and failing around `13–22%`, and left `/dev/cu.usbmodem*` completely unresponsive even to `cidoo_dfu.py list` 60 seconds later until reboot/replug — while BLE stayed fully responsive.

**Root Causes (Four Compounding Bugs, Diagnosed Live via BLE `usb_diag`):**
1. **Progressive flash erase storms:** `CONFIG_IMG_ERASE_PROGRESSIVELY=y` ran ~90 separate `40–60 ms` `irq_lock()` 4 KB sector erases mid-upload (much slower once Slot 1 held previous firmware), starving USB and triggering repeated `EP05` drops and `DATA0/DATA1` retries.
2. **Permanent `EP82` Bulk-IN TX wedge (`usb_dc_b91.c`):** `usb_dc_ep_write()` checked and **unconditionally cleared `B91_USB_EP_IRQ_STATUS` *after* arming `B91_USB_EP_BUSY`**. When macOS `AppleUSBCDC` completed a fast Bulk-IN packet during that window, the clear swallowed the real `USB_DC_EP_DATA_IN` completion IRQ, leaving Zephyr's `usb_transfer` slot for `EP82` permanently stuck at `status = -EBUSY, wflags = 0`. `cdc_acm.c` `tx_work_handler()` returned immediately on every future TX forever — completely invisible to `wstall_tick()` (which only watched `K_WORK_QUEUED`) and the starvation watchdog (which only watched `EP05` OUT).
3. **CDC-ACM TX ring-buffer use-after-release (`cdc_acm.c`):** `tx_work_handler()` called `ring_buf_get_finish(tx_ringbuf, len)` immediately after submitting async `usb_transfer(0x82, data, ...)`, allowing concurrent `LOG_INF`/`LOG_WRN` or SMP writes to overwrite in-flight TX bytes.
4. **Host port collision & one-shot `EP05` heal:** `tools/rtc_autosync.py` could open `/dev/cu.usbmodem*` mid-DFU and collide on SMP frames, and an initial one-shot `out_unarmed_ticks == 2` `EP05` self-heal never retried on ticks 3+ if `USB_WORK_Q` was transiently busy.

**Fix (`conf/app.conf`, `zmk/drivers/usb/usb_dc_b91.c`, `zephyr/subsys/usb/device/class/cdc_acm.c`, `tools/cidoo_dfu.py`, `tools/rtc_autosync.py`):**
1. Set `CONFIG_IMG_ERASE_PROGRESSIVELY=n` (single upfront Slot 1 erase at `off=0`; `openll`'s `ll_flash_wrap.c` still yields between 4 KB sectors for BLE).
2. Reordered `usb_dc_ep_write()` to fill FIFO and drain false idle completions **before** arming `BUSY`, eliminating the post-arm `EP_IRQ_STATUS` clear; added an `EP82` lost-completion self-heal (`sts == -EBUSY && wf == 0 && !(EP_CTRL & BUSY)`, safe for closed ports where `BUSY == 1`); made `EP05` self-heal periodic (`ticks 2, 4, 6, 8, 10`) with atomic `EP_PTR`/`BUSY` reset in `usb_dc_ep_read_continue()`.
3. Held `tx_ringbuf` claims (`tx_claimed`, capped at `256 B`) in `cdc_acm.c` until `cdc_acm_write_cb()` completes.
4. Tuned `cidoo_dfu.py` (`3 ms` inter-frame pacing, `2 s` timeout, `5` retries with leading `\n` parser reset) and added an `lsof` busy-port guard to `rtc_autosync.py`.

**Result:** Live stress-tested with **3/3 consecutive full-image USB DFU uploads (`359,346 B × 3 = 1.08 MB` continuous) in `21.4 s`, `21.3 s`, `21.3 s` (`16.5 KB/s`)** — ~4–5× faster, **0 stalls**, **0 `EP82` wedges**; BLE DFU runs in **`50.6 s` (`6.9 KB/s`)**.

---

### Additional Hardware, Driver & Keymap Fixes Resolved During Bring-Up

| Issue | Root Cause | Verified Fix |
|---|---|---|
| **`PB5–PB7` Matrix vs. PSPI Key Drops** | `PSPI` (LCD + `U9` flash) shares `PB5/PB6/PB7` directly with Matrix Columns 13–15 (`Del`, `PgUp`, `PgDn`, `Right`). Continuous SPI frames blocked key scanning. | Created `b91_pspi_mux.c` + `__weak kscan_pspi_mux_lock/unlock()` hooks in `kscan_gpio_matrix.c`; LCD renders in 15-row strips releasing the bus between strips. |
| **Andes D25F BTB XIP Hang in Flash Trampoline** | During Group `64` `commit` (copying stock firmware to `0x00000` from `.ram_code`), the Andes D25F Branch Target Buffer speculatively fetched instructions from XIP flash while MSPI was erasing flash, hanging the CPU. | Disabled interrupts and flushed/disabled BTB before executing MSPI erase/program inside the ILM `.ram_code` trampoline (`flash_mgmt.c`). |
| **`PE4` VBUS Polarity & Slide Switch Swap** | Initial assumptions had `PE4` active-LOW and Left=USB/Middle=2.4G; live testing and stock disassembly (`0x3744–0x3754`) proved `PE4` is **active-HIGH** and Middle physically disconnects the battery (Wired USB). | Fixed `PE4` polarity in `cidoo_hw.c` and `poweroff.c` (wake-on-HIGH), and mapped **Left = `2.4GHz`**, **Middle = `USB` (Battery OFF)**, **Right = `BLE`**. |
| **100% Battery Still Showing "Charging"** | External TP4056 charger IC briefly pulls `PC3` LOW during top-off tail even at 100% SOC. | Added `soc >= 100` + `cur_chg == FULL && soc >= 95` hysteresis in `cidoo_hw.c`. |
| **Garbled BLE Keymap (`A → M`, `Bspc → A`) After NKRO Upgrade** | macOS caches the BLE GATT HID Report Map descriptor per bonded MAC address; after enabling `CONFIG_ZMK_HID_REPORT_TYPE_NKRO=y`, macOS parsed NKRO bitmap reports using its stale 6KRO descriptor. | Forget & re-pair the keyboard on macOS/Windows whenever the HID Report Descriptor changes (documented in playbook below). |
| **`usb_dc_b91.c` Latent 8-bit SRAM Overflow** | `alloc_end` in endpoint SRAM allocation was `uint8_t`, risking silent wraparound if total endpoints reached `256 B`. | Widened `alloc_end` to `uint16_t` (`usb_dc_b91.c`). |
| **Stuck Keys on Transport Switch** | Flipping the physical slide switch while holding a key left the old transport's host thinking the key was still pressed. | Added `zmk_endpoint_clear_reports()` in `cidoo_hw.c` before entering 2.4 GHz, and best-effort zeroed 6KRO+NKRO release packets inside `exit_24g_radio()`. |
| **Disconnected 2.4 GHz Battery Drain** | Continuous `40 ms` `SEARCHING` probes when dongle was unplugged kept radio duty cycle around ~35%. | Implemented adaptive `SEARCHING` backoff (`40 ms` first 5 s → `250 ms` on `{0,4,8,12}`, full 12-ch sweep every 8th probe), reducing idle duty cycle ~25× to **~1.4%**. |
| **Keymap Output/Radio Conflicts (`Fn+Tab`, `Fn+1–5`, Missing Win Media) & BT→USB Fallback** | `&out OUT_TOG` on `Fn+Tab` hijacked HID output away from the physical slide switch; `endpoints.c` still loaded stale NVS `endpoints/preferred2` on boot and silently fell back from BLE to USB whenever BLE wasn't connected; `Fn+1/2/3/4/5` were unguarded outside their modes (`Fn+5` wiped BLE bonds on a single tap); `W-FN` had no Windows media/volume keys and duplicated `M-FN`. | Disabled `&out` globally (`status = "disabled"`), disabled both cross-transport `BLE ↔ USB` fallback and NVS `endpoints/preferred*` load/save under `CONFIG_CIDOO_HW` (keeping LCD pill bound to actual active transport for diagnostics), guarded `&bt_sel_ble` (`Fn+1–3`) to BLE mode and `&cidoo_rf24g_pair` (`Fn+4`) to 2.4G mode, replaced `Fn+5` with 2 s hold BLE-only `&cidoo_bt_clr`, and used `conditional_layers` so `W-FN` adds Windows media/system F-row keys while inheriting `M-FN`. |

---

## Practical User Troubleshooting & Recovery Playbook

### Keyboard doesn't appear on USB or CDC-ACM port is busy
- Confirm the top slide switch is in **Center (USB)** (though CDC-ACM is also exposed in wireless modes when plugged in).
- On macOS, two `/dev/cu.usbmodem*` devices appear: **always use the first (lower-numbered) port** for `cidoo_ctl.py`, `cidoo_dfu.py`, and `restore_original.py`; the second port is ZMK Studio RPC.
- If a background process (e.g., `screen`, ZMK Studio, or `rtc_autosync.py`) holds the port open, close it and retry.

### Garbled keys (`A → M`, wrong characters) over BLE after a firmware update
- macOS and Windows cache a bonded Bluetooth keyboard's GATT HID Report Map descriptor. If you upgrade across a firmware change that alters the HID Report Descriptor (such as 6KRO ↔ NKRO), the OS will misinterpret key positions.
- **Fix:** Remove/Forget **`CIDOO V75Plus`** in OS Bluetooth settings, clear the bond on the keyboard (**hold `Fn + 5` for 2 seconds** in BLE mode), and pair again.

### Updated default keymap changes don't appear after flashing
- If you previously saved custom keymap edits in **ZMK Studio**, Zephyr NVS (`storage_partition`) stores those overrides and takes priority over the compiled `cidoo_v75plus.keymap`.
- **Fix:** Open **ZMK Studio**, unlock with `Fn + Esc`, and click **Restore Stock Settings** to load the newly flashed default layers.

### Stuck in a bad test firmware build
- If you flashed with `--test --reset` (as recommended), simply unplug USB and flip the battery/mode switch or press the reset button — MCUboot automatically reverts to your confirmed Slot 0 image on the next boot.

### Keyboard is completely unresponsive / won't enumerate on USB
- ZMK keeps `PA7` in **SWS mode for the first 6 seconds of every cold boot** (Red↔Green pulses only).
- Even if a bad flash disables `PA7` early, you can always recover by wiring the ESP32 SWS programmer to `J1` (`GPIO4 → Top`, `GND → Mid`) and running `../flash_b91_flash.py` (which uses the reset-catch / `CLKEN2=0x20` SWS attach sequence) to reflash `build/combined.bin` or `../dumps/v75plus_internal_1mb.bin`. See [Hardware Dumping & SWS Recovery](./hardware-dumping.md).

### 2.4 GHz dongle won't connect
1. Flip the top slide switch to **Left (2.4 GHz)**.
2. Unplug and re-plug the CIDOO 2.4 GHz USB dongle on your computer (the stock dongle enters pairing listen mode right after power-on, or when close to the keyboard).
3. Press **`Fn + 4`** (Status LED flashes **fast Green** for 20 seconds).
4. Once paired, the LED flashes **solid Green (`2.0 s`)**, the new `dongle_id` is saved to NVS `cidoo/rf24g`, and `cidoo_ctl.py status` shows `CONNECTED` with live RSSI.

### Dashboard clock shows wrong time or `VL=1`
- Plug into USB and run `python3 tools/cidoo_ctl.py --port /dev/cu.usbmodem* sync-time` (or install the macOS `launchd` auto-sync agent described in [Flashing, Keymap & Daily Usage](./flashing-and-usage.md#macos-automatic-rtc-sync-setup)).
- `VL=1` (`Voltage Low`) simply means the battery was disconnected or fully drained; syncing the time clears `VL` back to `0`.

### LCD shows blank/empty on Slot 1 or Slot 2
- Slot 1 (`0x2A0000`) and Slot 2 (`0x550000`) require a valid `CMED` v1 header. Stock factory graphics use raw unheadered 64 KB RGB565 blocks, so ZMK won't play them directly until you upload media (`upload-media`) or re-encode from your stock dump (`import-stock`). Check `cidoo_ctl.py status` to inspect all three `CMED` partition headers.

---

## Related Documentation

- [Tri-Mode Transports (USB, BLE, 2.4 GHz)](./transports.md)
- [ZMK Firmware Architecture](./zmk-firmware.md)
- [Hardware Dumping & SWS Recovery](./hardware-dumping.md)
- [Flashing, Keymap & Daily Usage](./flashing-and-usage.md)
