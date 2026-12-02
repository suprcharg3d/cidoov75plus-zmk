/*
 * Copyright (c) 2026 CIDOO V75 Plus ZMK Port
 * SPDX-License-Identifier: Apache-2.0
 *
 * Proprietary 2.4 GHz Telink Private 2M RF transport compatible with the
 * unmodified stock CIDOO V75 Plus USB dongle (VID 0x320F, PID 0x5088).
 */

#ifndef CIDOO_RF24G_H_
#define CIDOO_RF24G_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum cidoo_rf24g_state {
	CIDOO_RF24G_OFF       = 0,
	CIDOO_RF24G_SEARCHING = 1,
	CIDOO_RF24G_CONNECTED = 2,
	CIDOO_RF24G_PAIRING   = 3,
};

struct cidoo_rf24g_stats {
	enum cidoo_rf24g_state state;
	uint32_t dongle_id;
	uint32_t tx_ok;
	uint32_t tx_fail;
	uint32_t rx_ack;
	uint32_t rx_raw;
	uint32_t rx_to;
	uint32_t recover;
	uint8_t  ch_idx;
	uint8_t  leds;
	int8_t   last_rssi;
};

/* Enable/disable 2.4 GHz & BLE radio gating (serialized inside rf24g_thread) */
void cidoo_rf24g_enable(void);
void cidoo_rf24g_disable(void);
void cidoo_rf24g_set_radio_mode(bool rf24g_on, bool ble_on);
bool cidoo_rf24g_is_active(void);
bool cidoo_rf24g_is_connected(void);
enum cidoo_rf24g_state cidoo_rf24g_get_state(void);

/* Enter pairing mode (broadcasts on fixed pairing access code 0x4A5B6C71/0x55) */
void cidoo_rf24g_start_pairing(void);

/* Queue HID reports for transmission over 2.4 GHz */
int cidoo_rf24g_send_keyboard_6kro(const uint8_t report[8]);
int cidoo_rf24g_send_keyboard_nkro(const uint8_t report[15]);
int cidoo_rf24g_send_consumer(uint16_t usage);
int cidoo_rf24g_send_mouse(const uint8_t report[7]);

/* Host indicator LEDs received from dongle ACK (bit0=Num, bit1=Caps, bit2=Scroll) */
uint8_t cidoo_rf24g_get_leds(void);
int8_t cidoo_rf24g_get_rssi(void);

/* Telemetry for Group 68 status / debugging */
void cidoo_rf24g_get_stats(struct cidoo_rf24g_stats *out);

#endif /* CIDOO_RF24G_H_ */
