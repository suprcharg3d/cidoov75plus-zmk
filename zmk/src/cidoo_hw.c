/*
 * Copyright (c) 2026 CIDOO V75 Plus ZMK Port
 * SPDX-License-Identifier: Apache-2.0
 *
 * Board hardware manager for CIDOO V75 Plus:
 *  - 3-position slide switch on PD7 + PC1 (active-LOW with pull-ups)
 *  - USB 5V VBUS detect on PE4 (active-LOW, external divider)
 *  - Charger CHRG# on PC3 (active-LOW with pull-up)
 *  - 2-channel Status LED on PC0 & PC7 (active-HIGH; PA7 kept as SWS)
 */

#include <string.h>
#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/init.h>
#include <zephyr/irq.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>
#include <zephyr/sys/sys_io.h>

#include <zmk/battery.h>
#include <zmk/ble.h>
#include <zmk/endpoints.h>
#include <zmk/event_manager.h>
#include <zmk/events/ble_active_profile_changed.h>
#include <zmk/events/endpoint_changed.h>
#include <zmk/keymap.h>
#if IS_ENABLED(CONFIG_ZMK_HID_INDICATORS)
#include <zmk/events/hid_indicators_changed.h>
#include <zmk/hid_indicators.h>
#endif

#include "cidoo_hw.h"
#if IS_ENABLED(CONFIG_CIDOO_LCD)
#include "cidoo_lcd.h"
#endif
#if IS_ENABLED(CONFIG_CIDOO_RF24G)
#include "cidoo_rf24g.h"
#endif

LOG_MODULE_REGISTER(cidoo_hw, LOG_LEVEL_INF);

#define POLL_MS              100
#define MODE_DEBOUNCE_TICKS  2
#define CHRG_DEBOUNCE_TICKS  5
#define CONFIRM_MS           2000
#define LOW_BAT_PCT          15
/* Keep PA7 in hardware SWS mode during boot + 5s boot animation (>= 6s total) */
#define PA7_SWS_HOLD_MS      6000LL

/* Telink B91 Port A digital GPIO registers (for surgical PA7 SWS <-> Blue LED) */
#define B91_PA_OEN_REG       0x80140302UL /* 0 = output enabled */
#define B91_PA_OUT_REG       0x80140303UL /* 1 = HIGH (Blue LED ON) */
#define B91_PA_GPIO_REG      0x80140306UL /* 1 = GPIO mode, 0 = SWS alt fn */

#define LED_R                BIT(0)
#define LED_G                BIT(1)
#define LED_B                BIT(2)
#define LED_YELLOW           (LED_R | LED_G)
#define LED_PURPLE           (LED_R | LED_B)
#define LED_CYAN             (LED_G | LED_B)
#define LED_WHITE            (LED_R | LED_G | LED_B)

static const struct device *gpioc;
static const struct device *gpiod;
static const struct device *gpioe;

static volatile enum cidoo_mode cur_mode = CIDOO_MODE_USB;
static volatile enum cidoo_os_mode cur_os = CIDOO_OS_MAC;
static uint8_t os_per_slot[CIDOO_OS_SLOT_COUNT]; /* 0=USB, 1=2.4G, 2=BLE1, 3=BLE2, 4=BLE3 */
static volatile uint8_t sleep_to_idx = 1U;       /* 1 = 15 min default */
static volatile bool cur_vbus = true;
static volatile enum cidoo_charge_state cur_chg = CIDOO_CHG_BATTERY;
static volatile bool pa7_led_unlocked;

static enum cidoo_mode raw_mode = CIDOO_MODE_USB;
static uint8_t mode_stable_cnt;
static bool mode_applied;

static enum cidoo_charge_state raw_chg = CIDOO_CHG_BATTERY;
static uint8_t chg_stable_cnt;

static bool prev_ble_conn;
static bool prev_rf24g_conn;
static int64_t led_confirm_until;
static uint8_t led_confirm_mask; /* bit0 = PC0 (R), bit1 = PC7 (G), bit2 = PA7 (B) */
static uint8_t led_confirm_dbl_step; /* 0=inactive, 1..4 = 400ms double-blink steps */
static uint32_t led_tick;

static void kick_led_update(void);

static const char *mode_str(enum cidoo_mode m)
{
	switch (m) {
	case CIDOO_MODE_BLE: return "BLE";
	case CIDOO_MODE_24G: return "2.4GHz";
	case CIDOO_MODE_USB: return "USB";
	default: return "?";
	}
}

static const char *chg_str(enum cidoo_charge_state c)
{
	switch (c) {
	case CIDOO_CHG_BATTERY:  return "battery";
	case CIDOO_CHG_CHARGING: return "charging";
	case CIDOO_CHG_FULL:     return "full";
	default: return "?";
	}
}

static enum cidoo_mode sample_mode_pins(void)
{
	int pd7 = gpio_pin_get_raw(gpiod, 7);
	int pc1 = gpio_pin_get_raw(gpioc, 1);

	/* Physical 3-pos slide switch (CIDOO V75 Plus):
	 *   Left   (PD7=0, PC1=1, battery ON)  -> 2.4 GHz
	 *   Middle (PD7=1, PC1=1, battery OFF) -> USB Wired
	 *   Right  (PD7=1, PC1=0, battery ON)  -> BLE
	 */
	if (pd7 == 0) {
		return CIDOO_MODE_24G;
	}
	return (pc1 == 0) ? CIDOO_MODE_BLE : CIDOO_MODE_USB;
}

static bool sample_vbus_pin(void)
{
	/* PE4 active-HIGH: 1 = USB 5V present (via divider), 0 = battery */
	return gpio_pin_get_raw(gpioe, 4) != 0;
}

static enum cidoo_charge_state sample_chg_state(bool vbus)
{
	if (!vbus) {
		return CIDOO_CHG_BATTERY;
	}
	uint8_t soc = zmk_battery_state_of_charge();

	/* Never show "Charging" at 100% — treat top-off tail as Full */
	if (soc >= 100U) {
		return CIDOO_CHG_FULL;
	}
	/* PC3 active-LOW: 0 = charging, 1 = full */
	bool pin_chg = (gpio_pin_get_raw(gpioc, 3) == 0);

	if (!pin_chg) {
		return CIDOO_CHG_FULL;
	}
	/* Once Full on USB, ignore brief charger IC top-off blips while >= 95% */
	if (cur_chg == CIDOO_CHG_FULL && soc >= 95U) {
		return CIDOO_CHG_FULL;
	}
	return CIDOO_CHG_CHARGING;
}

static void maybe_unlock_pa7_led(int64_t now)
{
	if (pa7_led_unlocked) {
		return;
	}
	/* Keep PA7 in hardware SWS mode for at least 6 seconds AND until the
	 * 5-second boot animation has finished rendering. */
	if (now < PA7_SWS_HOLD_MS) {
		return;
	}
#if IS_ENABLED(CONFIG_CIDOO_LCD)
	if (cidoo_lcd_is_boot_anim_active()) {
		return;
	}
#endif

	unsigned int key = irq_lock();

	sys_write8(sys_read8(B91_PA_OUT_REG) & ~BIT(7), B91_PA_OUT_REG);  /* OFF first */
	sys_write8(sys_read8(B91_PA_OEN_REG) & ~BIT(7), B91_PA_OEN_REG);  /* output enable */
	sys_write8(sys_read8(B91_PA_GPIO_REG) | BIT(7), B91_PA_GPIO_REG); /* GPIO mode */
	pa7_led_unlocked = true;
	irq_unlock(key);

	LOG_INF("PA7 Blue LED unlocked (SWS boot window closed at %lld ms)",
		(long long)now);
}

bool cidoo_hw_pa7_led_active(void)
{
	return pa7_led_unlocked;
}

void cidoo_hw_led_set_rgb(bool red_pc0, bool green_pc7, bool blue_pa7)
{
	if (!gpioc) {
		return;
	}
	gpio_pin_set_raw(gpioc, 0, red_pc0 ? 1 : 0);
	gpio_pin_set_raw(gpioc, 7, green_pc7 ? 1 : 0);

	if (pa7_led_unlocked) {
		unsigned int key = irq_lock();
		uint8_t out = sys_read8(B91_PA_OUT_REG);

		if (blue_pa7) {
			out |= BIT(7);
		} else {
			out &= ~BIT(7);
		}
		sys_write8(out, B91_PA_OUT_REG);
		irq_unlock(key);
	}
}

void cidoo_hw_led_set(bool ch1_pc0, bool ch2_pc7)
{
	cidoo_hw_led_set_rgb(ch1_pc0, ch2_pc7, false);
}

static bool is_caps_lock_on(void)
{
#if IS_ENABLED(CONFIG_CIDOO_RF24G)
	if (cur_mode == CIDOO_MODE_24G && cidoo_rf24g_is_active()) {
		return (cidoo_rf24g_get_leds() & BIT(1)) != 0;
	}
#endif
#if IS_ENABLED(CONFIG_ZMK_HID_INDICATORS)
	return (zmk_hid_indicators_get_current_profile() & BIT(1)) != 0;
#else
	return false;
#endif
}

enum cidoo_mode cidoo_hw_get_mode(void)
{
	return cur_mode;
}

bool cidoo_hw_vbus_present(void)
{
	return cur_vbus;
}

enum cidoo_charge_state cidoo_hw_get_charge_state(void)
{
	return cur_chg;
}

/* ========================================================================== *
 * Per-Mode / Per-BLE-Profile OS Mode (cidoo/os, 5 B) + Deep Sleep Timeout
 * (cidoo/sleep, 1 B) persisted in NVS (uniform 5 s debounce, change-tracked)
 * ========================================================================== */
#define NVS_SAVE_DEBOUNCE_MS 5000

static const uint16_t sleep_timeout_min_tbl[CIDOO_SLEEP_TO_COUNT] = {
	5U, 15U, 30U, 60U, 120U, 0U /* 0 = Never */
};

static uint8_t saved_os_per_slot[CIDOO_OS_SLOT_COUNT];
static bool saved_os_valid;
static uint8_t saved_sleep_to_idx = 1U;
static bool saved_sleep_valid;

static void os_save_work_cb(struct k_work *work)
{
	ARG_UNUSED(work);
#if IS_ENABLED(CONFIG_SETTINGS)
	if (saved_os_valid &&
	    memcmp(os_per_slot, saved_os_per_slot, sizeof(os_per_slot)) == 0) {
		return;
	}
	int rc = settings_save_one("cidoo/os", os_per_slot, sizeof(os_per_slot));
	if (rc != 0) {
		LOG_WRN("Failed to save cidoo/os (%d)", rc);
	} else {
		memcpy(saved_os_per_slot, os_per_slot, sizeof(saved_os_per_slot));
		saved_os_valid = true;
	}
#endif
}

static void sleep_save_work_cb(struct k_work *work)
{
	ARG_UNUSED(work);
#if IS_ENABLED(CONFIG_SETTINGS)
	uint8_t val = sleep_to_idx;
	if (saved_sleep_valid && val == saved_sleep_to_idx) {
		return;
	}
	int rc = settings_save_one("cidoo/sleep", &val, sizeof(val));
	if (rc != 0) {
		LOG_WRN("Failed to save cidoo/sleep (%d)", rc);
	} else {
		saved_sleep_to_idx = val;
		saved_sleep_valid = true;
	}
#endif
}

static K_WORK_DELAYABLE_DEFINE(os_save_dwork, os_save_work_cb);
static K_WORK_DELAYABLE_DEFINE(sleep_save_dwork, sleep_save_work_cb);

uint8_t cidoo_hw_get_os_slot(void)
{
	if (cur_mode == CIDOO_MODE_USB) {
		return 0U;
	}
	if (cur_mode == CIDOO_MODE_24G) {
		return 1U;
	}
#if IS_ENABLED(CONFIG_ZMK_BLE)
	int idx = zmk_ble_active_profile_index();
	if (idx >= 0 && idx < 3) {
		return (uint8_t)(2U + idx);
	}
#endif
	return 2U;
}

static void apply_os_layer(enum cidoo_os_mode os)
{
	if (os == CIDOO_OS_WIN) {
		(void)zmk_keymap_layer_activate(1, false);
	} else {
		(void)zmk_keymap_layer_deactivate(1, false);
	}
}

static void sync_os_for_active_slot(void)
{
	uint8_t slot = cidoo_hw_get_os_slot();
	enum cidoo_os_mode next = (os_per_slot[slot] == CIDOO_OS_WIN)
				  ? CIDOO_OS_WIN : CIDOO_OS_MAC;

	cur_os = next;
	apply_os_layer(cur_os);
#if IS_ENABLED(CONFIG_CIDOO_LCD)
	cidoo_lcd_request_redraw();
#endif
}

#if IS_ENABLED(CONFIG_SETTINGS)
static int cidoo_os_settings_set(const char *name, size_t len,
				 settings_read_cb read_cb, void *cb_arg)
{
	if (name != NULL && name[0] != '\0') {
		return -ENOENT;
	}
	if (len == sizeof(os_per_slot)) {
		uint8_t buf[CIDOO_OS_SLOT_COUNT] = { 0 };
		if (read_cb(cb_arg, buf, sizeof(buf)) != (int)sizeof(buf)) {
			return -EIO;
		}
		for (size_t i = 0; i < CIDOO_OS_SLOT_COUNT; i++) {
			os_per_slot[i] = (buf[i] == CIDOO_OS_WIN)
					 ? CIDOO_OS_WIN : CIDOO_OS_MAC;
		}
		memcpy(saved_os_per_slot, os_per_slot, sizeof(saved_os_per_slot));
		saved_os_valid = true;
		return 0;
	}
	/* Legacy 1-byte cidoo/os backward compatibility */
	if (len == sizeof(uint8_t)) {
		uint8_t val = 0;
		if (read_cb(cb_arg, &val, sizeof(val)) != (int)sizeof(val)) {
			return -EIO;
		}
		uint8_t m = (val == CIDOO_OS_WIN) ? CIDOO_OS_WIN : CIDOO_OS_MAC;
		memset(os_per_slot, m, sizeof(os_per_slot));
		return 0;
	}
	return -EINVAL;
}

static int cidoo_sleep_settings_set(const char *name, size_t len,
				    settings_read_cb read_cb, void *cb_arg)
{
	if (name != NULL && name[0] != '\0') {
		return -ENOENT;
	}
	if (len != sizeof(uint8_t)) {
		return -EINVAL;
	}
	uint8_t idx = 1U;
	if (read_cb(cb_arg, &idx, sizeof(idx)) != (int)sizeof(idx)) {
		return -EIO;
	}
	if (idx >= CIDOO_SLEEP_TO_COUNT) {
		idx = 1U;
	}
	sleep_to_idx = idx;
	saved_sleep_to_idx = idx;
	saved_sleep_valid = true;
	return 0;
}

static int cidoo_hw_settings_commit(void)
{
	sync_os_for_active_slot();
	LOG_INF("Restored OS(slot %u)=%s, sleep_to=%u min",
		cidoo_hw_get_os_slot(),
		cur_os == CIDOO_OS_WIN ? "Win" : "Mac",
		cidoo_hw_get_sleep_timeout_min());
	return 0;
}

SETTINGS_STATIC_HANDLER_DEFINE(cidoo_os, "cidoo/os", NULL,
			       cidoo_os_settings_set,
			       cidoo_hw_settings_commit, NULL);
SETTINGS_STATIC_HANDLER_DEFINE(cidoo_sleep, "cidoo/sleep", NULL,
			       cidoo_sleep_settings_set, NULL, NULL);
#endif

enum cidoo_os_mode cidoo_hw_get_os_mode(void)
{
	return cur_os;
}

void cidoo_hw_set_os_mode(enum cidoo_os_mode os)
{
	uint8_t slot = cidoo_hw_get_os_slot();
	cur_os = (os == CIDOO_OS_WIN) ? CIDOO_OS_WIN : CIDOO_OS_MAC;
	os_per_slot[slot] = (uint8_t)cur_os;
	apply_os_layer(cur_os);
	LOG_INF("OS mode [slot %u] -> %s", slot, cur_os == CIDOO_OS_WIN ? "Win" : "Mac");

	/* Brief visual confirm on Status LED: Purple double-blink once (400 ms total) */
	led_confirm_mask = LED_PURPLE;
	led_confirm_dbl_step = 1U;
	led_confirm_until = k_uptime_get() + 450;
	kick_led_update();

	if (saved_os_valid &&
	    memcmp(os_per_slot, saved_os_per_slot, sizeof(os_per_slot)) == 0) {
		k_work_cancel_delayable(&os_save_dwork);
	} else {
		k_work_reschedule(&os_save_dwork, K_MSEC(NVS_SAVE_DEBOUNCE_MS));
	}
#if IS_ENABLED(CONFIG_CIDOO_LCD)
	cidoo_lcd_request_redraw();
#endif
}

void cidoo_hw_toggle_os_mode(void)
{
	cidoo_hw_set_os_mode((cur_os == CIDOO_OS_MAC) ? CIDOO_OS_WIN : CIDOO_OS_MAC);
}

uint8_t cidoo_hw_get_sleep_timeout_idx(void)
{
	return sleep_to_idx;
}

uint32_t cidoo_hw_get_sleep_timeout_min(void)
{
	uint8_t idx = (sleep_to_idx < CIDOO_SLEEP_TO_COUNT) ? sleep_to_idx : 1U;
	return (uint32_t)sleep_timeout_min_tbl[idx];
}

void cidoo_hw_set_sleep_timeout_idx(uint8_t idx)
{
	if (idx >= CIDOO_SLEEP_TO_COUNT) {
		idx = CIDOO_SLEEP_TO_COUNT - 1U;
	}
	sleep_to_idx = idx;
	LOG_INF("Deep sleep timeout -> %u min (idx=%u)",
		cidoo_hw_get_sleep_timeout_min(), idx);
	if (saved_sleep_valid && sleep_to_idx == saved_sleep_to_idx) {
		k_work_cancel_delayable(&sleep_save_dwork);
	} else {
		k_work_reschedule(&sleep_save_dwork, K_MSEC(NVS_SAVE_DEBOUNCE_MS));
	}
#if IS_ENABLED(CONFIG_CIDOO_LCD)
	cidoo_lcd_show_sleep_toast(idx);
#endif
}

void cidoo_hw_step_sleep_timeout(int delta)
{
	int next = (int)sleep_to_idx + delta;
	if (next < 0) {
		next = 0;
	} else if (next >= (int)CIDOO_SLEEP_TO_COUNT) {
		next = (int)CIDOO_SLEEP_TO_COUNT - 1;
	}
	cidoo_hw_set_sleep_timeout_idx((uint8_t)next);
}

static void apply_mode(enum cidoo_mode m, bool show_led)
{
	cur_mode = m;
	LOG_INF("Mode switch -> %s (VBUS=%d, chg=%s, bat=%u%%)",
		mode_str(m), cur_vbus ? 1 : 0, chg_str(cur_chg),
		zmk_battery_state_of_charge());

	switch (m) {
	case CIDOO_MODE_USB:
#if IS_ENABLED(CONFIG_CIDOO_RF24G)
		cidoo_rf24g_set_radio_mode(false, false);
#endif
		zmk_endpoint_set_preferred_transport(ZMK_TRANSPORT_USB);
		if (show_led) {
			led_confirm_dbl_step = 0U;
			led_confirm_mask = LED_PURPLE; /* Solid Purple 1s on Switch -> USB */
			led_confirm_until = k_uptime_get() + 1000;
		}
		break;

	case CIDOO_MODE_BLE:
#if IS_ENABLED(CONFIG_CIDOO_RF24G)
		cidoo_rf24g_set_radio_mode(false, true);
#endif
		zmk_endpoint_set_preferred_transport(ZMK_TRANSPORT_BLE);
		if (show_led) {
			led_confirm_dbl_step = 0U;
			led_confirm_mask = LED_B; /* Solid Blue 1s on Switch -> BLE */
			led_confirm_until = k_uptime_get() + 1000;
		}
		break;

	case CIDOO_MODE_24G:
		/* Release any keys held on USB/BLE before handing HID routing to 2.4 GHz */
		zmk_endpoint_clear_reports();
#if IS_ENABLED(CONFIG_CIDOO_RF24G)
		cidoo_rf24g_set_radio_mode(true, false);
#else
		zmk_endpoint_set_preferred_transport(ZMK_TRANSPORT_BLE);
#endif
		if (show_led) {
			led_confirm_dbl_step = 0U;
			led_confirm_mask = LED_G; /* Solid Green 1s on Switch -> 2.4G */
			led_confirm_until = k_uptime_get() + 1000;
		}
		break;
	}

	/* Auto-switch MAC/WIN layer to the remembered OS for this mode/profile */
	sync_os_for_active_slot();
}

static void update_status_led(void)
{
	int64_t now = k_uptime_get();
	bool red = false;   /* PC0 = Red */
	bool green = false; /* PC7 = Green */
	bool blue = false;  /* PA7 = Blue (unlocked after boot animation + 6s SWS window) */

	maybe_unlock_pa7_led(now);
	led_tick++;

	/* Brief Red <-> Green boot pulse (PC0/PC7 only; PA7 SWS untouched):
	 * exact 200 ms cadence, up to 5 pulses (1.0 s) until LCD lights Frame 0. */
	if (now < 1000LL
#if IS_ENABLED(CONFIG_CIDOO_LCD)
	    && !cidoo_lcd_has_lit_first_frame()
#endif
	   ) {
		bool red_phase = ((now / 200LL) & 1LL) == 0LL;
		cidoo_hw_led_set_rgb(red_phase, !red_phase, false);
		return;
	}

#if IS_ENABLED(CONFIG_ZMK_BLE)
	bool ble_conn = zmk_ble_active_profile_is_connected();

	if (ble_conn && !prev_ble_conn) {
		LOG_INF("BLE profile %d connected", zmk_ble_active_profile_index());
		led_confirm_dbl_step = 0U;
		led_confirm_mask = LED_B; /* Solid Blue 2s on BLE connect */
		led_confirm_until = now + CONFIRM_MS;
	}
	prev_ble_conn = ble_conn;
#endif

#if IS_ENABLED(CONFIG_CIDOO_RF24G)
	bool rf_conn = (cur_mode == CIDOO_MODE_24G) && cidoo_rf24g_is_connected();

	if (rf_conn && !prev_rf24g_conn) {
		led_confirm_dbl_step = 0U;
		led_confirm_mask = LED_G; /* Solid Green 2s on 2.4G connect */
		led_confirm_until = now + CONFIRM_MS;
	}
	prev_rf24g_conn = rf_conn;
#endif

#if IS_ENABLED(CONFIG_ZMK_BLE) && IS_ENABLED(CONFIG_ZMK_BLE_PASSKEY_ENTRY)
	if (zmk_ble_passkey_entry_active()) {
		/* Fast alternate Blue <-> Yellow (200 ms) while awaiting 6-digit passkey */
		bool blue_phase = ((led_tick / 2) & 1) != 0;
		cidoo_hw_led_set_rgb(!blue_phase, !blue_phase, blue_phase);
		return;
	}
#endif

	/* Explicit confirmation flash (connect / mode switch / OS double-blink) */
	if (led_confirm_dbl_step != 0U) {
		/* Exact 400 ms double-blink: 100ms ON, 100ms OFF, 100ms ON, 100ms OFF */
		bool on = (led_confirm_dbl_step == 1U || led_confirm_dbl_step == 3U);
		led_confirm_dbl_step++;
		if (led_confirm_dbl_step > 4U) {
			led_confirm_dbl_step = 0U;
			led_confirm_until = 0;
		}
		cidoo_hw_led_set_rgb(on && ((led_confirm_mask & LED_R) != 0),
				     on && ((led_confirm_mask & LED_G) != 0),
				     on && ((led_confirm_mask & LED_B) != 0));
		return;
	}
	if (now < led_confirm_until) {
		cidoo_hw_led_set_rgb((led_confirm_mask & LED_R) != 0,
				     (led_confirm_mask & LED_G) != 0,
				     (led_confirm_mask & LED_B) != 0);
		return;
	}

#if IS_ENABLED(CONFIG_CIDOO_RF24G)
	/* 2.4 GHz pairing (fast Green) & searching (slow Yellow) */
	if (cur_mode == CIDOO_MODE_24G) {
		enum cidoo_rf24g_state rst = cidoo_rf24g_get_state();
		if (rst == CIDOO_RF24G_PAIRING) {
			bool on = ((led_tick / 2) & 1) == 0;
			cidoo_hw_led_set_rgb(false, on, false); /* Fast Green blink */
			return;
		}
		if (rst == CIDOO_RF24G_SEARCHING) {
			bool on = (led_tick % 16) < 4;
			cidoo_hw_led_set_rgb(on, on, false); /* Slow Yellow blink */
			return;
		}
	}
#endif

#if IS_ENABLED(CONFIG_ZMK_BLE)
	/* BLE advertising / reconnecting indicator on Blue (PA7) */
	if (cur_mode == CIDOO_MODE_BLE &&
	    zmk_endpoint_get_preferred_transport() == ZMK_TRANSPORT_BLE && !ble_conn) {
		if (zmk_ble_active_profile_is_open()) {
			/* Fast Blue blink (200 ms): open profile, ready to pair */
			bool on = ((led_tick / 2) & 1) == 0;
			cidoo_hw_led_set_rgb(false, false, on);
			return;
		} else {
			/* Slow Blue blink: reconnecting to bonded host */
			bool on = (led_tick % 16) < 4;
			cidoo_hw_led_set_rgb(false, false, on);
			return;
		}
	}
#endif

	/* Under-Caps-Lock LED: Solid Cyan for Caps Word, Solid White for Caps Lock */
	if (zmk_behavior_caps_word_is_active()) {
		cidoo_hw_led_set_rgb(false, true, true);
		return;
	}
	if (is_caps_lock_on()) {
		cidoo_hw_led_set_rgb(true, true, true);
		return;
	}

	/* Low-battery indicator on Red (PC0): 1 s ON / 1 s OFF on battery only;
	 * charging LED intentionally OFF (LCD shows charging bolt). */
	if (!cur_vbus) {
		uint8_t soc = zmk_battery_state_of_charge();

		if (soc > 0 && soc <= LOW_BAT_PCT) {
			if ((led_tick % 20) < 10) {
				red = true;
			}
		}
	}

	cidoo_hw_led_set_rgb(red, green, blue);
}

static void hw_poll_work_handler(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(hw_poll_work, hw_poll_work_handler);

static void kick_led_update(void)
{
	k_work_reschedule(&hw_poll_work, K_NO_WAIT);
}

void zmk_caps_word_state_changed_cb(bool active)
{
	ARG_UNUSED(active);
	kick_led_update();
#if IS_ENABLED(CONFIG_CIDOO_LCD)
	cidoo_lcd_request_redraw();
#endif
}

static void hw_poll_work_handler(struct k_work *work)
{
	ARG_UNUSED(work);

	/* 1. VBUS & Charger state */
	bool vbus = sample_vbus_pin();

	if (vbus != cur_vbus) {
		cur_vbus = vbus;
		LOG_INF("USB VBUS %s (bat=%u%%)",
			vbus ? "connected" : "disconnected (battery)",
			zmk_battery_state_of_charge());
	}

	enum cidoo_charge_state chg = sample_chg_state(vbus);

	if (chg == raw_chg) {
		if (chg_stable_cnt < CHRG_DEBOUNCE_TICKS) {
			chg_stable_cnt++;
		}
		if (chg_stable_cnt == CHRG_DEBOUNCE_TICKS && chg != cur_chg) {
			cur_chg = chg;
			LOG_INF("Charge state -> %s (bat=%u%%)",
				chg_str(chg), zmk_battery_state_of_charge());
		}
	} else {
		raw_chg = chg;
		chg_stable_cnt = 1;
	}

	/* 2. 3-position slide switch (defer initial apply until 400 ms so BLE/USB init finishes) */
	enum cidoo_mode m = sample_mode_pins();

	if (!mode_applied) {
		if (k_uptime_get() >= 400LL) {
			raw_mode = m;
			mode_stable_cnt = MODE_DEBOUNCE_TICKS;
			mode_applied = true;
			apply_mode(m, false);
		}
	} else if (m == raw_mode) {
		if (mode_stable_cnt < MODE_DEBOUNCE_TICKS) {
			mode_stable_cnt++;
		}
		if (mode_stable_cnt == MODE_DEBOUNCE_TICKS && m != cur_mode) {
			apply_mode(m, true);
		}
	} else {
		raw_mode = m;
		mode_stable_cnt = 1;
	}

	/* 3. Status LED */
	update_status_led();

	k_work_schedule(&hw_poll_work, K_MSEC(POLL_MS));
}

static int cidoo_hw_event_listener(const zmk_event_t *eh)
{
#if IS_ENABLED(CONFIG_ZMK_BLE)
	if (as_zmk_ble_active_profile_changed(eh) != NULL) {
		sync_os_for_active_slot();
	}
#else
	ARG_UNUSED(eh);
#endif
	/* Nudge LED promptly on BLE profile or endpoint changes */
	update_status_led();
	return ZMK_EV_EVENT_BUBBLE;
}

ZMK_LISTENER(cidoo_hw, cidoo_hw_event_listener);
ZMK_SUBSCRIPTION(cidoo_hw, zmk_endpoint_changed);
#if IS_ENABLED(CONFIG_ZMK_HID_INDICATORS)
ZMK_SUBSCRIPTION(cidoo_hw, zmk_hid_indicators_changed);
#endif
#if IS_ENABLED(CONFIG_ZMK_BLE)
ZMK_SUBSCRIPTION(cidoo_hw, zmk_ble_active_profile_changed);
#endif

static int cidoo_hw_init(void)
{
	gpioc = DEVICE_DT_GET(DT_NODELABEL(gpioc));
	gpiod = DEVICE_DT_GET(DT_NODELABEL(gpiod));
	gpioe = DEVICE_DT_GET(DT_NODELABEL(gpioe));

	if (!device_is_ready(gpioc) || !device_is_ready(gpiod) || !device_is_ready(gpioe)) {
		LOG_ERR("GPIO ports not ready");
		return -ENODEV;
	}

	/* 3-position slide switch: PD7 + PC1 (inputs with internal pull-up) */
	gpio_pin_configure(gpiod, 7, GPIO_INPUT | GPIO_PULL_UP);
	gpio_pin_configure(gpioc, 1, GPIO_INPUT | GPIO_PULL_UP);

	/* USB 5V VBUS detect: PE4 (external divider, active-HIGH) */
	gpio_pin_configure(gpioe, 4, GPIO_INPUT);

	/* Charger CHRG#: PC3 (open-drain, active-LOW with internal pull-up) */
	gpio_pin_configure(gpioc, 3, GPIO_INPUT | GPIO_PULL_UP);

	/* Status RGB LED Ch 1 (PC0=Red) starts ON immediately for boot Red-Green pulse;
	 * Ch 2 (PC7=Green) starts OFF. PA7 stays SWS for >= 6 s. */
	gpio_pin_configure(gpioc, 0, GPIO_OUTPUT_HIGH);
	gpio_pin_configure(gpioc, 7, GPIO_OUTPUT_LOW);

	/* Read initial VBUS & mode switch immediately so sleep/OS restore see accurate state */
	cur_mode = sample_mode_pins();
	cur_vbus = sample_vbus_pin();
	cur_chg = sample_chg_state(cur_vbus);
	raw_chg = cur_chg;
	chg_stable_cnt = CHRG_DEBOUNCE_TICKS;

	/* Start LED/HW poll promptly (100 ms) for Red-Green boot pulse; mode apply waits 400 ms */
	k_work_schedule(&hw_poll_work, K_MSEC(100));

	LOG_INF("CIDOO HW init: VBUS=%d, chg=%s", cur_vbus ? 1 : 0, chg_str(cur_chg));
	return 0;
}

SYS_INIT(cidoo_hw_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);
