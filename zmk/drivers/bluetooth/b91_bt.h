/*
 * Copyright (c) 2022 Telink Semiconductor (Shanghai) Co., Ltd.
 * Copyright (c) 2025 scholzri
 * SPDX-License-Identifier: Apache-2.0
 *
 * BLE controller shim for Telink B91 (TLSR951x).
 * API-compatible with hal_telink's b91_bt.h, but compiled against
 * standard Zephyr headers to avoid SDK conflicts.
 */

#ifndef B91_BT_H_
#define B91_BT_H_

#include <stdint.h>

typedef struct b91_bt_host_callback {
	void (*host_send_available)(void);
	void (*host_read_packet)(uint8_t *data, uint16_t len);
} b91_bt_host_callback_t;

void b91_bt_host_callback_register(const b91_bt_host_callback_t *callback);
void b91_bt_host_send_packet(uint8_t type, uint8_t *data, uint16_t len);
int b91_bt_controller_init(void);

/* Called from z_sys_poweroff() (IRQs locked) before the SoC enters deep sleep.
 * Open controller: stop the radio, drop both stimer alarm slots, mask the RF
 * and stimer PLIC IRQs. Blob: no-op, its own sleep path is not used for deep
 * sleep and behaviour stays as before. */
void b91_bt_controller_poweroff(void);

/* Open controller only (BT_HCI_B91_CTLR_OPEN): controller-thread wakeups since
 * boot, a power counter read by openll_mgmt. */
uint32_t b91_bt_controller_wakeups(void);

/* Hand off the B91 RF baseband & IRQ15 (ZB_RT) between openll BLE and 2.4 GHz
 * proprietary RF mode. Caller must stop BLE advertising / disconnect links
 * before suspending, and restart advertising after resuming. */
bool b91_bt_controller_is_ready(void);
void b91_bt_radio_suspend_for_24g(void (*rf24g_isr)(uint16_t irq_status));
void b91_bt_radio_resume_from_24g(void);
void b91_bt_radio_get_rx_ring(const uint8_t **base, size_t *entry_size,
			      uint8_t *slot_count);
int8_t b91_bt_get_last_rssi(void);

#endif /* B91_BT_H_ */
