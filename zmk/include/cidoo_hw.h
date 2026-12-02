/*
 * Copyright (c) 2026 CIDOO V75 Plus ZMK Port
 * SPDX-License-Identifier: Apache-2.0
 *
 * CIDOO V75 Plus board hardware manager:
 *  - 3-position slide switch (PD7 + PC1): BLE / 2.4GHz / USB
 *  - USB 5V VBUS detect (PE4, active-LOW)
 *  - Battery charger status CHRG# (PC3, active-LOW)
 *  - 2-pin Status RGB LED (PC0, PC7, active-HIGH; PA7 preserved as SWS)
 */

#ifndef CIDOO_HW_H_
#define CIDOO_HW_H_

#include <stdbool.h>

enum cidoo_mode {
	CIDOO_MODE_BLE = 0, /* PD7=1, PC1=0 */
	CIDOO_MODE_24G = 1, /* PD7=1, PC1=1 (Phase 6) */
	CIDOO_MODE_USB = 2, /* PD7=0, PC1=x */
};

enum cidoo_charge_state {
	CIDOO_CHG_BATTERY  = 0, /* PE4=1 (no VBUS) */
	CIDOO_CHG_CHARGING = 1, /* PE4=0, PC3=0 */
	CIDOO_CHG_FULL     = 2, /* PE4=0, PC3=1 */
};

enum cidoo_os_mode {
	CIDOO_OS_MAC = 0, /* Layer 0 (MAC) active */
	CIDOO_OS_WIN = 1, /* Layer 1 (WIN) active */
};

/* 5 independent OS memory slots: USB, 2.4G, BLE1, BLE2, BLE3 */
#define CIDOO_OS_SLOT_COUNT   5U
/* 6 configurable battery deep-sleep presets: 5m, 15m, 30m, 60m, 120m, Never */
#define CIDOO_SLEEP_TO_COUNT  6U

enum cidoo_mode cidoo_hw_get_mode(void);
bool cidoo_hw_vbus_present(void);
enum cidoo_charge_state cidoo_hw_get_charge_state(void);
void cidoo_hw_led_set(bool ch1_pc0, bool ch2_pc7);
void cidoo_hw_led_set_rgb(bool red_pc0, bool green_pc7, bool blue_pa7);
bool cidoo_hw_pa7_led_active(void);

enum cidoo_os_mode cidoo_hw_get_os_mode(void);
uint8_t cidoo_hw_get_os_slot(void);
void cidoo_hw_set_os_mode(enum cidoo_os_mode os);
void cidoo_hw_toggle_os_mode(void);

uint8_t cidoo_hw_get_sleep_timeout_idx(void);
uint32_t cidoo_hw_get_sleep_timeout_min(void);
void cidoo_hw_set_sleep_timeout_idx(uint8_t idx);
void cidoo_hw_step_sleep_timeout(int delta);
void cidoo_sleep_trigger_now(void);
void cidoo_poweroff_set_manual(bool manual);
bool zmk_behavior_caps_word_is_active(void);

#endif /* CIDOO_HW_H_ */
