# ZMK Firmware Architecture

This document covers the software architecture of the CIDOO V75 Plus ZMK port (`cidoov75plus-zmk`), derived from the `rainy75-zmk` Telink B91 platform and extended with CIDOO-specific hardware drivers, tri-mode arbitration, TFT LCD/media playback, external RTC, and transport optimizations.

---

## Repository Layout

```text
cidoov75plus-zmk/
├── build.sh                     # End-to-end build wrapper (patch check, west build, signing, OTA/bridge)
├── conf/
│   ├── app.conf                 # Main ZMK application Kconfig
│   ├── openll.conf              # Default open-source BLE Link Layer overrides (DLE 251 / MTU 247)
│   ├── blob.conf                # Optional Telink proprietary BLE controller blob (--blob)
│   ├── privacy.conf             # Optional BT_PRIVACY RPA support (--privacy, openll only)
│   ├── mcuboot.conf             # MCUboot bootloader Kconfig (128 KB slot 0x00000..0x1FFFF)
│   ├── mcuboot.overlay          # MCUboot devicetree overlay
│   ├── mcumgr.overlay           # USB CDC-ACM 0 -> Zephyr console + MCUmgr SMP
│   ├── studio-usb.overlay       # USB CDC-ACM 1 -> ZMK Studio RPC
│   ├── ota-bridge.conf          # Monolithic stock-to-ZMK OTA bridge Kconfig
│   └── test-image.conf          # Unconfirmed MCUboot test image flag (--test-image)
├── patches/                     # Automated patchset applied by build.sh via west / git am
│   ├── hal_telink/              # 1 patch  (sys.c build selection for openll vs blob)
│   ├── mcuboot/                 # 1 patch  (B91 RISC-V boot fixes)
│   ├── zephyr/                  # 12 patches (GPIO, flash, USB transfer/CDC, uart_mcumgr)
│   └── zmk-src/                 # 8 patches  (USB VBUS/wakeup, BLE adv/passkey, Studio multi-transport)
├── zmk/                         # Out-of-tree Zephyr module & board definition
│   ├── boards/cidoo_v75plus/    # DTS, Kconfig, defconfig, board_init.c, 4-layer keymap
│   ├── drivers/
│   │   ├── bluetooth/           # hci_b91.c, b91_bt.c, b91_mac.c, openll/* (open-source BLE LL)
│   │   ├── sensor/              # battery_b91_adc.c (PD1 SARADC + 0xFE0C4 factory calibration)
│   │   ├── usb/                 # usb_dc_b91.c (composite HID + 2x CDC-ACM driver)
│   │   └── watchdog/            # wdt_b91.c
│   ├── dts/                     # Custom behavior bindings & DTSI includes (cidoo_lcd, rainy75_ble)
│   ├── include/                 # Public C headers (cidoo_hw, cidoo_lcd, cidoo_rf24g, cidoo_rtc, ...)
│   └── src/                     # Hardware manager, PSPI mux, LCD, 2.4 GHz, RTC, SMP handlers, sleep
├── tools/                       # Host Python/C utilities (cidoo_ctl, cidoo_dfu, cidoo_ota_flash, ...)
└── docs/                        # Project documentation (this folder)
```

---

## Build System (`build.sh`)

The workspace uses a local Python `.venv` and Zephyr SDK `0.17.0` (`riscv64-zephyr-elf` targeting `rv32imac` Andes D25F).

```bash
./build.sh [-p] [-v] [-m] [-c] [-o] [-b] [-a] [--blob | --privacy] [--test-image]
```

| Flag | Description |
|---|---|
| *(none)* | Incremental build of the signed ZMK application (`build/zephyr/zmk.signed.bin`) with `openll`. |
| `-p` | Pristine build (`west build -p always`). |
| `-v` | Verbose CMake/Ninja output. |
| `-m` | Build the MCUboot bootloader (`build_mcuboot/zephyr/zephyr.bin`). |
| `-c` | Create combined flash image (MCUboot + signed app at `0x20000`) for direct SWS flashing. |
| `-o` | Create Telink Evision OTA-ready image (`KNLT` magic at `0x20`, `5D 02` CRC marker, trailing CRC32). |
| `-b` | Build monolithic OTA bridge (`ota-bridge`) for zero-disassembly Stock → ZMK installation over USB HID. |
| `-a` | Build everything: MCUboot + app + combined + OTA + bridge. |
| `--blob` | Select Telink's proprietary BLE controller blob (`conf/blob.conf`) instead of `openll`. |
| `--privacy` | Enable `CONFIG_BT_PRIVACY` (Resolvable Private Addresses; `openll` only). |
| `--test-image` | Mark signed image as unconfirmed so MCUboot auto-reverts to Slot 0 on the next reset if not explicitly confirmed. |

Before invoking `west build`, `build.sh` verifies every patch listed in [`zmk/zephyr/patches.yml`](../zmk/zephyr/patches.yml) by comparing `git patch-id` against commits on `manifest-rev..HEAD` in each submodule (`hal_telink`, `mcuboot`, `zephyr`, `zmk-src`) and automatically applies missing patches.

---

## Upstream Patchsets & CIDOO-Specific Modifications

### Tracked Patches (`patches/`)

| Module | Count | Summary |
|---|---|---|
| `hal_telink` | 1 | `0001`: Build `sys.c` unless the proprietary BLE blob is selected. |
| `mcuboot` | 1 | `0001`: Telink B91 RISC-V MCUboot boot fixes (XIP jump, trap vector teardown, cache/BTB handling). |
| `zephyr` | 12 | `0001–0002`: `gpio_b91` double-`BIT()` fix & GPIO interrupt support.<br>`0003`: `flash_b91` erase sector geometry reporting.<br>`0004–0009`: USB device transfer-slot leak fixes, CDC-ACM RX retry, stale-slot reclaim & diagnostics.<br>`0010–0011`: Keep Zephyr log output out of `uart_mcumgr` SMP frames and block up to `500 ms` (`CONFIG_UART_MCUMGR_TX_WAIT_MS=500`) instead of dropping TX bytes.<br>`0012`: Set CDC-ACM Call Management `bDataInterface` to the correct data interface index (critical for Windows `usbser.sys` composite binding). |
| `zmk-src` | 8 | `0001–0004`: `ZMK_USB_NO_VBUS_DETECT`, dead-USB-bus recovery while suspended (`ZMK_USB_SUSPEND_REATTACH`), host HID bind window guard, USB remote wakeup from HID send path.<br>`0005–0007`: Workqueue-deferred BLE advertising after `settings_load()`, BLE auth-state events, keep passkey-entry keystrokes out of HID reports.<br>`0008`: Serve ZMK Studio RPC simultaneously over USB CDC-ACM and BLE GATT. |

### CIDOO V75 Plus Local Modifications in `zmk-src` & `zephyr`

On top of the 8 Rainy75 patches, 11 files in `zmk-src/` carry targeted CIDOO V75 Plus adaptations:

| File | Purpose |
|---|---|
| `app/src/main.c`, `app/src/usb.c` | Defer `zmk_usb_init()` until **after** `settings_load()` completes. NVS flash reads take `irq_lock()` around MSPI access; attaching USB before `settings_load()` stalled early Windows `GET_DESCRIPTOR` requests. |
| `app/include/zmk/hid.h`, `app/src/usb_hid.c` | Omit a redundant `HID_USAGE_KEY` global item on `CONFIG_USB_DC_B91` so `sizeof(zmk_hid_report_desc)` is **94 bytes** instead of 96 bytes (a multiple of B91's 8-byte EP0 MPS), enforced by a `BUILD_ASSERT((sizeof(zmk_hid_report_desc) % 8) != 0)`. Prevents Windows `hidusb.sys` Code 10 (see [Troubleshooting & Bug Post-Mortems](./troubleshooting-and-bugs.md)). |
| `app/module/drivers/kscan/kscan_gpio_matrix.c` | Add `__weak void kscan_pspi_mux_lock(void)` / `kscan_pspi_mux_unlock(void)` around `kscan_matrix_read()` so `b91_pspi_mux.c` arbitrates `PB5–PB7` cleanly between Matrix Cols 13–15 and the `PSPI` LCD/U9 bus. |
| `app/include/zmk/ble.h`, `app/src/ble.c` | Add `zmk_ble_pause_advertising()` and `zmk_ble_resume_advertising()` so 2.4 GHz mode cleanly suppresses BLE advertising without tearing down stored bonds. |
| `app/src/endpoints.c` | Route keyboard (NKRO with 4-bit `Usage 0x04` right-shift + separate 6KRO modifier packet) and consumer reports to `cidoo_rf24g` when 2.4 GHz mode is active; when `CONFIG_CIDOO_HW=y`, disable both cross-transport `USB ↔ BLE` fallback and NVS `endpoints/preferred*` load/save so each slide-switch position exclusively owns its transport. |
| `app/src/hog.c` | Implement monotonic pure-add/pure-release HID report coalescing + 3 ms non-extending micro-batching (`zmk_hog_keyboard_msgq`) to eliminate multi-key BLE stagger, plus reset `last_sent_kb_conn`/`last_sent_kb_report` on GATT notification errors. |
| `app/src/studio/uart_rpc_transport.c` | Break out of the `serial_cb` TX loop if `uart_fifo_fill() <= 0` so a stalled/unopened CDC-ACM port never spins `USB_WORK_Q`. |
| `app/src/behaviors/behavior_caps_word.c` | Expose `zmk_behavior_caps_word_is_active()` and `__weak zmk_caps_word_state_changed_cb(bool)` so `cidoo_hw.c` (Cyan LED) and `cidoo_lcd.c` (purple `W` badge) update instantaneously on Caps Word activation/exit. |

And 2 files in `zephyr/` carry targeted USB fixes on top of the 12 tracked Zephyr patches:

| File | Purpose |
|---|---|
| `subsys/usb/device/class/hid/core.c` | Accept `SET_IDLE(duration == 0)` cleanly (`return 0`) instead of stalling, matching Windows `hidusb.sys` `IRP_MN_START_DEVICE` expectations. |
| `subsys/usb/device/class/cdc_acm.c` | Hold `tx_ringbuf` claims (`tx_claimed`, capped at `256 B`) until `cdc_acm_write_cb()` completes (and release cleanly on reset/error), preventing concurrent log/SMP writers from overwriting in-flight USB TX bytes. |

---

## Boot Sequence & Critical Timing

```mermaid
sequenceDiagram
    participant Boot as MCUboot (0x00000)
    participant Early as SYS_INIT (PRE_KERNEL / POST_KERNEL)
    participant Main as ZMK main()
    participant HW as cidoo_hw / LCD / Radio

    Boot->>Early: Verify Slot 0 image, jump to 0x20200
    Note over Early: board_init.c: keep PC2 MOSFET rail, safe GPIO defaults
    Note over Early: boot_diag.c: restore PA7 SWS mux & pull-up (CONFIG_BOOT_DIAG_GPIO=n)
    Early->>Main: Kernel threads started
    Main->>Main: settings_subsys_init() + settings_load() (NVS @ 0xF0000)
    Main->>Main: zmk_usb_init() (attach USB D+ ONLY after NVS reads finish)
    Main->>HW: cidoo_hw_init(): read slide switch (PD7/PC1) & VBUS (PE4)
    HW->>HW: Start 5x 200 ms Red<->Green boot LED pulse (PC0/PC7, avoids PA7!)
    HW->>HW: Start 5 s CMED boot animation on ST7789V LCD
    Note over HW: At t >= 6,000 ms uptime & after boot anim: unlock PA7 for Status LED Blue<br/>(6 s SWS rescue window remains open on every cold boot)
    HW->>HW: Activate transport: USB / BLE (openll) / 2.4 GHz (cidoo_rf24g)
```

### Boot Timing Invariants

1. **6-Second `PA7` SWS Rescue Window:** `PA7` is both the Telink Single-Wire Debug (`SWS`) pin and the Status LED Blue output. `boot_diag.c` explicitly keeps `PA7` in `SWS` alternate function on boot, and `cidoo_hw.c` refuses to claim `PA7` as a GPIO until `k_uptime_get() >= 6000 ms` **and** the 5-second boot animation finishes. During the first second (`5 × 200 ms`), the boot indicator alternates **Red (`PC0`) ↔ Green (`PC7`)** only, guaranteeing an unbrickable SWS attach window on every power cycle.
2. **USB Attach After `settings_load()`:** `CONFIG_ZMK_USB` attaches only after `settings_load()` finishes reading NVS (`0xF0000..0xFDFFF`), preventing MSPI `irq_lock()` flash reads from causing USB EP0 timeouts on strict Windows xHCI controllers.
3. **Zero-Latency First Frame:** During the 5-second LCD boot animation (`CMED` Boot partition on `U9`), the boot LED pulse stops early as soon as the LCD renders its first frame (or after the 5th 200 ms pulse, `1,000 ms` max).
4. **Watchdog-Guarded MCUboot Confirmation (`mcuboot_confirm.c`):** At `POST_KERNEL/1`, `mcuboot_confirm.c` starts the hardware watchdog (`11 s` timeout), feeds it at `APPLICATION/90`, and auto-confirms Slot 0 **5 seconds after ZMK init finishes** (then disables the watchdog). If a `--test` image crashes, hangs, or fails to reach healthy post-init scheduling within the watchdog window, the B91 resets and MCUboot automatically reverts to the previous confirmed Slot 0 image. Building with `--test-image` disables auto-confirmation so manual `cidoo_dfu.py confirm` is required.

---

## Memory Budget

Current production build (Slot 0 confirmed, `openll` + USB + 2.4 GHz + LCD + RTC + ZMK Studio + MCUmgr):

| Region | Used | Capacity | Utilization | Notes |
|---|---:|---:|---:|---|
| **Flash (`ROM` Slot 0)** | 359,306 B | 458,752 B (`0x70000` minus header/trailer) | **78.32%** | ~99 KB headroom remaining in Slot 0 |
| **SRAM (`RAM` DLM + BSS)** | 125,040 B | 131,072 B (128 KB DLM) | **95.40%** | Tight — monitor closely when adding buffers or stacks |
| **Instruction SRAM (`RAM_ILM`)** | 8,838 B | 131,072 B (128 KB ILM) | **6.74%** | Holds `.ram_code` hot paths (PSPI 24 MHz LCD blit, `PAL8` palette expander, flash trampoline, RF/openll ISR) |

Key RAM consumers that were explicitly sized for B91's 128 KB DLM:
- **LCD strip framebuffer:** `7,200 B` (`240 × 15 × 2 B` RGB565 strip, vs. `64,800 B` full-frame in stock firmware — a **9× RAM savings**).
- **USB CDC-ACM ring buffer:** `CONFIG_USB_CDC_ACM_RINGBUF_SIZE=4096` (required so `2048 B` ZMK Studio RPC responses never stall `USB_WORK_Q`).
- **BLE TX buffers:** `BT_ATT_TX_COUNT=6`, `BT_L2CAP_TX_BUF_COUNT=6`, `BT_BUF_ACL_TX_COUNT=6` with `251 B` ACL buffers.
- **MCUmgr netbufs:** `4 × 512 B` (`CONFIG_MCUMGR_TRANSPORT_NETBUF_SIZE=512`, `COUNT=4`).

---

## Persistent NVS Settings (`0xF0000..0xFDFFF`)

The 56 KB Zephyr NVS partition stores Bluetooth bonds, ZMK Studio keymap overrides, and five CIDOO-specific setting trees:

| Settings Key | Size | Format / Contents | Write Policy |
|---|---:|---|---|
| `cidoo/lcd` | 5 B | `{mode, brightness (1..5), enabled (0/1), timeout_idx (0..5), clock_12h (0/1)}` | Debounced 5 s, change-tracked (prevents NVS wear when stepping brightness/modes) |
| `cidoo/os` | 5 B | Per-slot OS layer (`0 = MAC`, `1 = WIN`) indexed by slot: `[0]=USB`, `[1]=2.4G`, `[2]=BLE1`, `[3]=BLE2`, `[4]=BLE3` | Debounced 5 s, change-tracked on `Fn+RAlt/RCmd` (`&cidoo_os_tog`) |
| `cidoo/sleep` | 1 B | Battery deep-sleep timeout index (`0..5` → `5m, 15m, 30m, 60m, 120m, Never`; default `1 = 15m`) | Debounced 5 s, change-tracked on `Fn+,` / `Fn+.` or SMP `sleep` command |
| `cidoo/rf24g` | 4 B | Paired 2.4 GHz `dongle_id` (little-endian `uint32_t`, defaults to factory paired ID until re-paired via `Fn+4`) | Saved on successful 2.4 GHz pairing ACK |
| `b91usb/ring` | 16 B | Persistent USB event ring / last error diagnostics across reboots | Written on fatal USB fault (minimal wear) |

> **Note:** `bt/ccc` is loaded eagerly at boot (`CONFIG_BT_SETTINGS_CCC_LAZY_LOADING=n`) to eliminate the ~1-second interrupt-locked NVS scan stall that otherwise occurs on every BLE reconnect.

---

## Power Management & Deep Sleep

The stock ZMK sleep manager is disabled (`CONFIG_ZMK_SLEEP=n`) in favor of `CONFIG_RAINY75_SLEEP=y` (`zmk/src/sleep/sleep_policy.c`, `sleep_adapter.c`) paired with Telink B91 native deep sleep (`zmk/src/poweroff.c`):

- **Policy (Dual-Mode Sleep in `poweroff.c`):**
  - **Timeout Sleep (`DEEPSLEEP_MODE 0x30`, `~2 µA`):** On USB VBUS (`PE4 == HIGH`), never auto-sleeps (LCD still obeys its own idle screen-off timer). On battery (`PE4 == LOW`), enters B91 `DEEPSLEEP_MODE` (`0x30`, SRAM non-retention cold wake) after the configured inactivity timeout (`5m / 15m / 30m / 60m / 120m / Never`, default `15m`). All 16 columns are pulled `100 kΩ` LOW and all 6 rows + slide switch (`PD7`/`PC1`) + USB VBUS (`PE4`) are armed → **wakes on any keypress, slide switch change, or USB plug-in**.
  - **Manual Deep Sleep (`Fn + /` or SMP `sleep now`, `SUSPEND_MODE 0x00`, `~20 µA`):** Triggers a **2-second abortable countdown** (`cidoo_sleep_trigger_now()`), displaying a `"Sleeping..."` toast on the LCD (pressing any key or moving the slide switch during the countdown cancels sleep). On entry, `PC2` (3.3 V LCD/U9 rail), LEDs, BLE/2.4G RF, USB DP pull-up (`analog 0x0B BIT(7)`), flash (`0xB9` deep power-down), and 32 kHz RC are all shut down, and all 16 matrix columns are tristated (`tristate_all_matrix_cols()`, `OEN=1`) so `kscan`'s retained digital outputs cannot cause false wakes. **Only Col 10 (`PB2`, `Fn`)** is pulled `100 kΩ` LOW (all other 15 columns are pulled `1 MΩ` HIGH) and **only Row 5 (`PD6`, `Fn`)** + slide switch (`PD7`/`PC1`) are armed (`PE4` disabled). Pressing any of the other 78 keys (including Row 5 + Row 4 combos like `Win + Z`) never wakes the CPU. When `Fn` or the slide switch triggers, `SUSPEND_MODE` resumes directly in **`< 1 ms`** (zero MCUboot SHA-256 blind spot), switches `PC1`/`PD5–PD7` to strong `10 kΩ` pull-ups, and triggers a clean `SOFT_RESET` (`0x1401EF = 0x20`) cold boot if the slide switch moved (even a fast off→on flick on USB) or `Fn + /` is pressed (polled every `1 ms` while `Fn` stays held, up to `2 s`); bumping `Fn` alone silently re-enters `SUSPEND_MODE` in `< 1 ms` with zero USB/LED/LCD glitch. On battery, sliding the switch to Middle (Battery OFF) triggers a full hardware POR. A 2-second post-boot guard in `behavior_cidoo_os.c` prevents holding `Fn + /` during wake from re-triggering sleep.
- **Pre-Sleep Teardown (`poweroff.c`):**
  1. Quiesces BLE/2.4G radio (`b91_bt_controller_poweroff()`), locks interrupts, and disables the hardware watchdog (`0x80140142`).
  2. Stops `PWM1` on `PE1`, restores `PA7` back to `SWS`, drives `PC0/PC2/PC4/PC7` and `PE1/PE2/PE3` LOW (cutting the `PC2` 3.3 V peripheral MOSFET rail with zero ESD diode backfeed; see [Hardware Architecture](./architecture.md#43-pc2-peripheral-33-v-power-rail--esd-backfeed-prevention)), and clears `BIT(7)` of analog `0x0B` (USB `D+` pull-up detach while preserving LDO bits `0..5`).
  3. Enters `DEEPSLEEP_MODE (0x30)` for timeout sleep or `b91_manual_suspend_loop()` (`SUSPEND_MODE 0x00`) for manual `Fn + /` sleep.

---

## Watchdog, Diagnostics & Safety

- **Hardware Watchdog (`wdt_b91.c`):** Protects against deadlocks; fed continuously by normal kernel scheduling.
- **Stack Safety:** `CONFIG_STACK_SENTINEL=y` and `CONFIG_INIT_STACKS=y` are enabled in `conf/app.conf`.
- **USB CDC Recovery (`usb_cdc_recover.c`):** Monitors the MCUmgr CDC-ACM transfer ring and automatically recovers from host-side disconnect/stalled endpoint conditions without resetting the keyboard.
- **Host Unit Tests:** Pure-C state machines (`ble_open_profile`, `os_key`, `sleep_policy`) ship with standalone host test suites under `zmk/src/*/tests/run_host_tests.sh`.

---

## Related Documentation

- [Hardware Architecture & Pinout](./architecture.md)
- [Tri-Mode Transports (USB, BLE, 2.4 GHz)](./transports.md)
- [LCD, CMED Media & H8563T RTC](./lcd-media-rtc.md)
- [SMP Management Protocol & CLI Tools](./config-protocol.md)
- [Troubleshooting & Bug Post-Mortems](./troubleshooting-and-bugs.md)
