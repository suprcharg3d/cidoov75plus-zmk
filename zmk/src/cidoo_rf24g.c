/*
 * Copyright (c) 2026 CIDOO V75 Plus ZMK Port
 * SPDX-License-Identifier: Apache-2.0
 *
 * Proprietary 2.4 GHz Telink Private 2M RF driver for the unmodified stock
 * CIDOO V75 Plus USB dongle (VID 0x320F, PID 0x5088).
 *
 * Protocol decoded verbatim from stock firmware (0x12C4, 0x1BEC, 0x8208,
 * 0x2000AF54, 0x20010938..0x20010DDC):
 *   - PHY: Telink Private 2M (rf_set_pri_2M_mode), 5-byte access code, 2-byte HW CRC
 *   - Turnaround: Hardware STX2RX with 400 us RX ACK window on IRQ15 (ZB_RT)
 *   - Channels (16): {5, 9, 13, 17, 22, 26, 30, 35, 40, 45, 50, 55, 60, 65, 70, 76}
 *   - Paired access code: [0..3]=(dongle_id & ~0xFF) | 0x77, [4]=dongle_id & 0xFF
 *   - Pairing access code: [0..3]=0x4A5B6C71, [4]=0x55
 *   - Integrity: CRC-16/MODBUS (init=0xFFFF, reflected poly 0xA001)
 *   - Payload: 48 B total = 3x16 B (short HID/ping) or 2x24 B (15 B NKRO)
 *   - Dongle ACK: 3x5 B redundant blocks [seq, 0x82, host_leds, crc16_lo, crc16_hi]
 */

#include <string.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/init.h>
#include <zephyr/irq.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/byteorder.h>

#include <zmk/ble.h>

#include "rf.h"
#include "stimer.h"
#include "b91_bt.h"
#include "cidoo_lcd.h"
#include "cidoo_rf24g.h"

LOG_MODULE_REGISTER(cidoo_rf24g, LOG_LEVEL_INF);

/* Unpaired default dongle ID; pair via Fn+4 to save your dongle's ID in NVS (cidoo/rf24g). */
#define DEFAULT_DONGLE_ID        0x00000000UL
#define FACTORY_MAC_FLASH_ADDR   0x200FF000UL

#define PAIR_ACCESS_CODE_BASE    0x4A5B6C71UL
#define PAIR_ACCESS_CODE_BYTE4   0x55U
#define PAIR_MATCH_KEY           0x0C0C0C0CUL
#define PAIR_TIMEOUT_MS          20000LL

#define RF24G_HID_MOUSE          0x23U /* 35: 7 bytes */
#define RF24G_HID_6KRO           0x24U /* 36: 8 bytes */
#define RF24G_HID_CONSUMER       0x25U /* 37: 2 bytes */
#define RF24G_HID_SYSTEM         0x26U /* 38: 2 bytes */
#define RF24G_HID_NKRO           0x27U /* 39: 15 bytes */

#define RF24G_TX_Q_DEPTH         32U
#define RF24G_KEEPALIVE_MS       10LL   /* Verbatim stock 0x20010660: 10 ms */
#define RF24G_SEARCH_FAST_MS     40LL   /* Fast reconnect probe cadence (first 5 s) */
#define RF24G_SEARCH_SLOW_MS     250LL  /* Low-power search cadence when PC/dongle off */
#define RF24G_SEARCH_FAST_WIN_MS 5000LL
#define RF24G_DISCONN_MS         1000LL /* Declare link lost after 1 s without ACK */

static const int8_t ch_table[16] = {
	5, 9, 13, 17, 22, 26, 30, 35, 40, 45, 50, 55, 60, 65, 70, 76
};

struct rf24g_tx_item {
	uint8_t hid_type;
	uint8_t len;
	uint8_t data[16];
};

/* Shared DMA RX ring owned by openll (4 x 272 B, configured once at boot;
 * re-calling rf_set_rx_dma/rf_set_tx_dma at runtime freezes B91 SoC!). */
static const uint8_t *rx_ring_base;
static size_t rx_ring_stride;
static uint8_t rx_ring_slots;

/* DMA-aligned RF TX buffers (4-byte aligned in DLM; rf_start_stx2rx only updates DMA0 src) */
static uint8_t rf_tx_buf[64] __aligned(4);
static uint8_t rf_pair_buf[64] __aligned(4);

K_MSGQ_DEFINE(rf24g_tx_q, sizeof(struct rf24g_tx_item), RF24G_TX_Q_DEPTH, 4);
static K_SEM_DEFINE(rf24g_evt_sem, 0, 1);
static K_SEM_DEFINE(rf24g_cmd_sem, 0, 1);

static volatile bool active_req;
static volatile bool active_now;
static volatile bool ble_req = true;
static volatile bool ble_now = true;
static volatile bool pair_req;
static volatile enum cidoo_rf24g_state cur_state = CIDOO_RF24G_OFF;

static uint32_t dev_id;
static uint32_t dongle_id = DEFAULT_DONGLE_ID;
static volatile uint8_t tx_seq;
static uint8_t  ch_idx;
static uint8_t  rx_rptr;
static volatile uint8_t host_leds;
static volatile int8_t  last_rssi;

static volatile bool isr_rx_ack;
static volatile bool isr_pair_ok;
static volatile bool isr_timeout;
static volatile uint32_t isr_new_dongle_id;
static volatile uint8_t  isr_new_leds;

static uint32_t stat_tx_ok;
static uint32_t stat_tx_fail;
static uint32_t stat_rx_ack;
static uint32_t stat_rx_raw;
static uint32_t stat_rx_to;
static uint32_t stat_recover;
static uint8_t  no_irq_streak;

/* Cached active HID reports (rf24g_thread-only) so held keys/modifiers are
 * immediately re-synced if a genuine SEARCHING -> CONNECTED relink occurs. */
static uint8_t held_6kro[8];
static bool    has_held_6kro;
static uint8_t held_nkro[15];
static bool    has_held_nkro;
static uint8_t held_consumer[2];
static bool    has_held_consumer;
static bool    last_hb_acked = true;
static int64_t search_fast_until;
static uint8_t search_probe_cnt;

static bool rf24g_buf_nonzero(const uint8_t *buf, size_t len)
{
	for (size_t i = 0; i < len; i++) {
		if (buf[i] != 0U) {
			return true;
		}
	}
	return false;
}

static void rf24g_clear_held_cache(void)
{
	memset(held_6kro, 0, sizeof(held_6kro));
	memset(held_nkro, 0, sizeof(held_nkro));
	memset(held_consumer, 0, sizeof(held_consumer));
	has_held_6kro = false;
	has_held_nkro = false;
	has_held_consumer = false;
}

static void rf24g_update_held_cache(const struct rf24g_tx_item *item)
{
	switch (item->hid_type) {
	case RF24G_HID_6KRO:
		memset(held_6kro, 0, sizeof(held_6kro));
		memcpy(held_6kro, item->data, MIN(item->len, sizeof(held_6kro)));
		has_held_6kro = rf24g_buf_nonzero(held_6kro, sizeof(held_6kro));
		break;
	case RF24G_HID_NKRO:
		memset(held_nkro, 0, sizeof(held_nkro));
		memcpy(held_nkro, item->data, MIN(item->len, sizeof(held_nkro)));
		has_held_nkro = rf24g_buf_nonzero(held_nkro, sizeof(held_nkro));
		break;
	case RF24G_HID_CONSUMER:
		memset(held_consumer, 0, sizeof(held_consumer));
		memcpy(held_consumer, item->data, MIN(item->len, sizeof(held_consumer)));
		has_held_consumer = rf24g_buf_nonzero(held_consumer, sizeof(held_consumer));
		break;
	default:
		break;
	}
}

/* ========================================================================== *
 * CRC-16/MODBUS (verbatim 0x00001224: init=0xFFFF, reflected poly 0xA001)
 * ========================================================================== */
static _attribute_ram_code_sec_noinline_
uint16_t crc16_modbus(const uint8_t *data, size_t len)
{
	uint16_t crc = 0xFFFFU;

	for (size_t i = 0; i < len; i++) {
		crc ^= data[i];
		for (int b = 0; b < 8; b++) {
			if (crc & 1U) {
				crc = (crc >> 1) ^ 0xA001U;
			} else {
				crc >>= 1;
			}
		}
	}
	return crc;
}

/* ========================================================================== *
 * NVS Persistence (cidoo/rf24g -> 4-byte paired dongle_id)
 * ========================================================================== */
static void rf24g_save_id_work(struct k_work *work)
{
	ARG_UNUSED(work);
#if IS_ENABLED(CONFIG_SETTINGS)
	uint32_t id = dongle_id;
	int rc = settings_save_one("cidoo/rf24g", &id, sizeof(id));

	if (rc == 0) {
		LOG_INF("Saved paired 2.4G dongle_id=0x%08x to NVS", id);
	} else {
		LOG_WRN("Failed to save cidoo/rf24g (%d)", rc);
	}
#endif
}

static K_WORK_DEFINE(rf24g_save_work, rf24g_save_id_work);

#if IS_ENABLED(CONFIG_SETTINGS)
static int rf24g_settings_set(const char *name, size_t len,
			      settings_read_cb read_cb, void *cb_arg)
{
	if ((name != NULL && name[0] != '\0') || len != sizeof(uint32_t)) {
		return -ENOENT;
	}
	uint32_t loaded = 0;
	int rc = read_cb(cb_arg, &loaded, sizeof(loaded));

	if (rc != (int)sizeof(loaded)) {
		return -EIO;
	}
	if (loaded != 0U && loaded != 0xFFFFFFFFUL) {
		dongle_id = loaded;
		LOG_INF("Loaded 2.4G dongle_id=0x%08x from NVS", dongle_id);
	}
	return 0;
}

SETTINGS_STATIC_HANDLER_DEFINE(cidoo_rf24g, "cidoo/rf24g", NULL,
			       rf24g_settings_set, NULL, NULL);
#endif

/* ========================================================================== *
 * RF Baseband Hardware Setup & RAM ISR (IRQ15 ZB_RT via ll_radio ext hook)
 * ========================================================================== */
static void rf24g_set_paired_access_code(uint32_t id)
{
	write_reg32(0x140808, (id & 0xFFFFFF00UL) | 0x77UL);
	write_reg8(0x14080C, (uint8_t)(id & 0xFFU));
	write_reg8(0x140C25, read_reg8(0x140C25) | 0x01U); /* enable pipe 0 */
}

static void rf24g_set_pair_access_code(void)
{
	write_reg32(0x140808, PAIR_ACCESS_CODE_BASE);
	write_reg8(0x14080C, PAIR_ACCESS_CODE_BYTE4);
	write_reg8(0x140C25, read_reg8(0x140C25) | 0x01U); /* enable pipe 0 */
}

/* Verbatim Telink B91 rf_set_pri_2M_mode() extracted from stock 0x1378..0x14CE
 * (omitted from hal_telink's stripped rf.c, present in stock B91 SDK). */
static void rf24g_set_pri_2M_mode(void)
{
	write_reg8(0x140e3d, 0x41); /* bw_code */
	write_reg8(0x140e20, 0x06); /* sc_code */
	write_reg8(0x140e21, 0x2a); /* if_freq */
	write_reg8(0x140e22, 0x43); /* HPMC_EXP_DIFF_COUNT_L */
	write_reg8(0x140e23, 0x26); /* HPMC_EXP_DIFF_COUNT_H */
	write_reg8(0x140e3f, 0x00); /* modulation index */
	write_reg8(0x140c3f, 0x00); /* LOW_RATE_EN */
	write_reg8(0x140c20, 0x84); /* script cc */
	write_reg8(0x140c22, 0x01); /* modem: 2MBPS */
	write_reg8(0x140c4e, 0x1e); /* sync threshold (overridden to 38 below) */
	write_reg8(0x140c4d, 0x01); /* r_rxchn_en_i: pipe 0 */
	write_reg8(0x140c21, 0x00);
	write_reg8(0x140c23, 0x00);
	write_reg8(0x140c26, 0x00);
	write_reg8(0x140c2a, 0x10);
	write_reg8(0x140c3d, 0x00);
	write_reg8(0x140c2c, 0x38);
	write_reg8(0x140c36, 0xb7);
	write_reg8(0x140c37, 0x0e);
	write_reg8(0x140c38, 0xc4);
	write_reg8(0x140c39, 0x71);
	write_reg8(0x140c73, 0x01);
	write_reg8(0x140c79, 0x30);
	write_reg8(0x140c9a, 0x00);
	write_reg8(0x140cc2, 0x36);
	write_reg8(0x140cc3, 0x48);
	write_reg8(0x140cc4, 0x54);
	write_reg8(0x140cc5, 0x62);
	write_reg8(0x140cc6, 0x6e);
	write_reg8(0x140cc7, 0x79);

	write_reg8(0x140800, 0x1f); /* Pri 2M tx_mode */
	write_reg8(0x140801, 0x00); /* PN off */
	write_reg8(0x140802, 0x43); /* preamble len */
	write_reg8(0x140803, 0x44); /* private mode control */
	write_reg8(0x140804, 0xea); /* Pri 2M header format */
	write_reg8(0x140805, 0x04); /* access code len (set to 5 below) */
	write_reg32(0x140808, 0xf8118ac9UL);
	write_reg32(0x140810, 0xd3f03577UL);
	write_reg8(0x140818, 0x03);
	write_reg8(0x140819, 0x0c);
	write_reg8(0x140821, 0xa1); /* rx_mode */
	write_reg8(0x140822, 0x00);
	write_reg8(0x140c4c, 0x4c); /* access code len in modem */

	write_reg8(0x140e3c, read_reg8(0x140e3c) & 0xbfU);
	write_reg8(0x140e26, read_reg8(0x140e26) | 0x80U);
	write_reg8(0x140e27, read_reg8(0x140e27) | 0x1fU);
}

static void rf24g_hw_init(void)
{
	rf_set_tx_rx_off_auto_mode();
	rf_baseband_reset();
	rf_mode_init();
	rf24g_set_pri_2M_mode();
	rf_set_power_level_index(RF_POWER_INDEX_P9p11dBm);

	/* Verbatim 0x14D0..0x14FA: 5-byte access code & correlator threshold */
	write_reg8(0x140805, read_reg8(0x140805) | 0x05U);
	write_reg8(0x140C4C, (read_reg8(0x140C4C) & 0xF8U) | 0x05U);
	write_reg8(0x140C4E, 38U);

	/* Reuse openll's boot-time RX/TX DMA rings (4 x 272 B). NEVER call
	 * rf_set_rx_dma() or rf_set_tx_dma() at runtime on B91 (freezes SoC!).
	 * CRITICAL (openll S3 round 1): rf_baseband_reset() does NOT reset TX
	 * FIFO pointers, and STX2RX with a non-empty TX FIFO wedges the B91 FSM
	 * in 0x03 forever after any BLE connection! Empty TX FIFO explicitly. */
	b91_bt_radio_get_rx_ring(&rx_ring_base, &rx_ring_stride, &rx_ring_slots);
	rx_rptr = rf_get_rx_wptr() & 0x1FU;
	rf_set_tx_wptr(0, rf_get_tx_rptr(0));
	rf_set_rx_maxlen(64U);

	/* Verbatim 0x1588..0x15A0: TX settle 112 us, RX settle 84 us */
	rf_set_tx_settle_time(112U);
	rf_set_rx_settle_time(84U);

	/* Enable hardware RX timeout (disable BLE conn first-RX timeout) */
	reg_rf_ll_ctrl_1 = (reg_rf_ll_ctrl_1 & ~FLD_RF_RX_FIRST_TIMEOUT_EN) |
			   FLD_RF_RX_TIMEOUT_EN;

	rf_clr_irq_status(FLD_RF_IRQ_ALL);
	reg_rf_irq_mask = FLD_RF_IRQ_RX | FLD_RF_IRQ_RX_TIMEOUT | FLD_RF_IRQ_FSM_TIMEOUT;
}

static _attribute_ram_code_sec_noinline_
void rf24g_isr(uint16_t st)
{
	if (st & FLD_RF_IRQ_RX) {
		uint8_t wptr = rf_get_rx_wptr() & 0x1FU;
		uint8_t mask = (rx_ring_slots > 0U) ? (rx_ring_slots - 1U) : 3U;
		uint8_t guard = 0;

		stat_rx_raw++;

		while (rx_rptr != wptr && guard < rx_ring_slots) {
			const uint8_t *rx = rx_ring_base +
					    (size_t)(rx_rptr & mask) * rx_ring_stride;
			rx_rptr = (rx_rptr + 1U) & 0x1FU;
			guard++;

			if (!rf_pri_esb_packet_crc_ok(rx)) {
				continue;
			}

			uint8_t rflen = rx[4] & 0x3FU;
			if (rflen + 13U < rx_ring_stride) {
				last_rssi = (int8_t)rx[rflen + 13U] - 110;
			}

			if (cur_state == CIDOO_RF24G_PAIRING) {
				/* Pairing response (verbatim 0x1CB8..0x1CE8):
				 * rx[8]==0x80, rx[21..24]==0x0C0C0C0C, rx[17..20]=new dongle_id */
				if (rflen >= 21U && rx[8] == 0x80U &&
				    rx[21] == 0x0CU && rx[22] == 0x0CU &&
				    rx[23] == 0x0CU && rx[24] == 0x0CU) {
					uint32_t nid = (uint32_t)rx[17] |
						       ((uint32_t)rx[18] << 8) |
						       ((uint32_t)rx[19] << 16) |
						       ((uint32_t)rx[20] << 24);
					if (nid != 0U && nid != 0xFFFFFFFFUL) {
						isr_new_dongle_id = nid;
						isr_pair_ok = true;
						stat_rx_ack++;
					}
				}
			} else {
				/* Normal ACK (verbatim 0x1C38..0x1D74):
				 * 3 redundant 5-byte copies at rx[6 + k*5] */
				for (int k = 0; k < 3; k++) {
					const uint8_t *sub = &rx[6 + k * 5];
					uint16_t got_crc = (uint16_t)sub[3] |
							   ((uint16_t)sub[4] << 8);
					if (crc16_modbus(sub, 3) == got_crc &&
					    sub[1] == 0x82U) {
						isr_new_leds = sub[2];
						isr_rx_ack = true;
						stat_rx_ack++;
						break;
					}
				}
				/* Also accept 41-byte extended ACK (0x1C5C..0x1C80) */
				if (!isr_rx_ack && rflen >= 43U) {
					uint16_t got_crc = (uint16_t)rx[47] |
							   ((uint16_t)rx[48] << 8);
					if (crc16_modbus(&rx[6], 41) == got_crc &&
					    rx[8] == 0x8CU) {
						isr_rx_ack = true;
						stat_rx_ack++;
					}
				}
			}
		}

		rf_set_tx_rx_off_auto_mode();
		k_sem_give(&rf24g_evt_sem);
		return;
	}

	if (st & (FLD_RF_IRQ_RX_TIMEOUT | FLD_RF_IRQ_FSM_TIMEOUT)) {
		rf_set_tx_rx_off_auto_mode();
		stat_rx_to++;
		isr_timeout = true;
		k_sem_give(&rf24g_evt_sem);
	}
}

/* ========================================================================== *
 * Packet Builders (verbatim 0x20010938, 0x20010A50, 0x20010D64, 0x80568)
 * ========================================================================== */
static void build_short_pkt(uint8_t cmd, uint8_t seq, uint8_t hid_type,
			    const uint8_t *data, uint8_t len)
{
	uint32_t dlen = rf_tx_packet_dma_len(50U); /* 0x0080000D */

	memset(rf_tx_buf, 0, 56);
	sys_put_le32(dlen, &rf_tx_buf[0]);
	rf_tx_buf[4] = 0x31U; /* 49 = 1 + 48 */
	rf_tx_buf[5] = 0x06U;

	uint8_t *s = &rf_tx_buf[6];
	s[0] = cmd;
	s[1] = seq;
	s[2] = (uint8_t)(dev_id & 0xFFU);
	s[3] = (uint8_t)((dev_id >> 8) & 0xFFU);

	if (cmd == 0x0CU) {
		/* Keepalive / ping (verbatim 0x2001094C) */
		s[4] = 0xB7U;
		s[5] = 0x00U;
	} else {
		s[4] = hid_type;
		s[5] = len;
		if (data && len > 0U) {
			memcpy(&s[6], data, MIN(len, 8U));
		}
	}

	uint16_t crc = crc16_modbus(s, 14U);
	s[14] = (uint8_t)(crc & 0xFFU);
	s[15] = (uint8_t)(crc >> 8);

	/* 3x redundant FEC copies (0x20010A78) */
	memcpy(&rf_tx_buf[22], s, 16U);
	memcpy(&rf_tx_buf[38], s, 16U);
}

static void build_long_pkt(uint8_t seq, uint8_t hid_type,
			   const uint8_t *data, uint8_t len)
{
	uint32_t dlen = rf_tx_packet_dma_len(50U); /* 0x0080000D */

	memset(rf_tx_buf, 0, 56);
	sys_put_le32(dlen, &rf_tx_buf[0]);
	rf_tx_buf[4] = 0x31U;
	rf_tx_buf[5] = 0x06U;

	uint8_t *s = &rf_tx_buf[6];
	s[0] = 0x0DU; /* 13 = long payload */
	s[1] = seq;
	s[2] = (uint8_t)(dev_id & 0xFFU);
	s[3] = (uint8_t)((dev_id >> 8) & 0xFFU);
	s[4] = hid_type;
	s[5] = len;
	if (data && len > 0U) {
		memcpy(&s[6], data, MIN(len, 16U));
	}

	uint16_t crc = crc16_modbus(s, 22U);
	s[22] = (uint8_t)(crc & 0xFFU);
	s[23] = (uint8_t)(crc >> 8);

	/* 2x redundant FEC copies (0x20010DCC) */
	memcpy(&rf_tx_buf[30], s, 24U);
}

static void build_pair_pkt(void)
{
	uint32_t dlen = rf_tx_packet_dma_len(25U); /* 0x00400007 */

	memset(rf_pair_buf, 0, 32);
	sys_put_le32(dlen, &rf_pair_buf[0]);
	rf_pair_buf[4] = 0x18U; /* 24 */
	rf_pair_buf[5] = 0x02U;
	rf_pair_buf[6] = 0x57U;
	rf_pair_buf[7] = 0x10U; /* active pair request (0x20010B30) */
	rf_pair_buf[8] = 0x02U; /* device type = keyboard */
	sys_put_le32(dev_id, &rf_pair_buf[9]);
	sys_put_le32(PAIR_MATCH_KEY, &rf_pair_buf[13]);
}

/* Recover B91 RF baseband after an STX2RX FSM wedge (same mechanism as
 * openll adv_guard: rf_baseband_reset + Pri 2M re-init, NEVER touching DMA!). */
static void rf24g_recover_baseband(void)
{
	unsigned int key = irq_lock();

	rf24g_hw_init();
	if (cur_state == CIDOO_RF24G_PAIRING) {
		rf24g_set_pair_access_code();
	} else {
		rf24g_set_paired_access_code(dongle_id);
	}
	no_irq_streak = 0U;
	stat_recover++;
	irq_unlock(key);
}

/* Transmit one packet via STX2RX (450 us RX ACK window; stock uses 400 us) */
static bool rf24g_tx_once(uint8_t *pkt_buf, uint8_t ch)
{
	isr_rx_ack = false;
	isr_pair_ok = false;
	isr_timeout = false;
	k_sem_reset(&rf24g_evt_sem);

	unsigned int key = irq_lock();

	rf_set_tx_rx_off_auto_mode();
	reg_rf_rx_timeout = 450U;
	rf_set_chn(ch_table[ch & 15U]);
	rx_rptr = rf_get_rx_wptr() & 0x1FU;
	rf_clr_irq_status(FLD_RF_IRQ_ALL);
	/* +50 us lead (800 ticks) prevents XIP cache miss from wrapping 268 s stimer */
	rf_start_stx2rx(pkt_buf, stimer_get_tick() + 800U);
	irq_unlock(key);

	/* Wait up to 3 ms for RX ACK or RX_TIMEOUT IRQ */
	int rc = k_sem_take(&rf24g_evt_sem, K_MSEC(3));
	if (rc != 0) {
		rf_set_tx_rx_off_auto_mode();
		if (++no_irq_streak >= 3U) {
			rf24g_recover_baseband();
		}
		return false;
	}
	no_irq_streak = 0U;
	return isr_rx_ack || isr_pair_ok;
}

static void handle_ack_success(void)
{
	stat_tx_ok++;
	if (isr_new_leds != host_leds) {
		host_leds = isr_new_leds;
#if IS_ENABLED(CONFIG_CIDOO_LCD)
		cidoo_lcd_request_redraw();
#endif
	}
}

/* Stock-matched stride-4 reliable TX (verbatim 0x2000AF80..0x2000B008):
 * - Stock firmware and dongle only hop across 4 channels spaced by +4 mod 16
 *   ({0, 4, 8, 12} -> 2405, 2422, 2440, 2460 MHz), retrying 3x on the current
 *   channel (~1.2 ms cadence) before hopping ch_idx = (ch_idx + 4) & 15.
 * - Probing the 4 stride-4 channels FIRST avoids burning 12 dead channels on
 *   every hop; a fallback sweep of the remaining 12 channels is kept only if
 *   all stride-4 channels fail (for full compatibility with any dongle). */
static bool rf24g_tx_reliable(uint8_t *pkt_buf, bool is_hid)
{
	uint8_t start_ch = ch_idx & 15U;

	if (cur_state == CIDOO_RF24G_CONNECTED) {
		/* Phase 1: Sticky retries on current dongle channel (stock: 3x) */
		uint32_t sticky = is_hid ? 4U : 3U;

		for (uint32_t i = 0; i < sticky; i++) {
			if (!active_req || (!is_hid && k_msgq_num_used_get(&rf24g_tx_q) > 0U)) {
				return false;
			}
			if (rf24g_tx_once(pkt_buf, ch_idx)) {
				handle_ack_success();
				return true;
			}
			k_busy_wait(250);
		}

		/* Phase 2: Stock +4 channel hop group (1 pass for heartbeat, 2 passes for HID) */
		uint32_t passes = is_hid ? 2U : 1U;

		for (uint32_t p = 0; p < passes; p++) {
			for (uint32_t s = 1; s <= 4U; s++) {
				if (p == 0U && s == 4U) {
					continue; /* already tried start_ch in Phase 1 */
				}
				ch_idx = (start_ch + s * 4U) & 15U;
				if (!active_req || (!is_hid && k_msgq_num_used_get(&rf24g_tx_q) > 0U)) {
					return false;
				}
				if (rf24g_tx_once(pkt_buf, ch_idx)) {
					handle_ack_success();
					return true;
				}
				k_busy_wait(250);
			}
		}

		/* Phase 3: Fallback sweep of non-stride channels only for real HID */
		if (is_hid) {
			for (uint32_t step = 1; step < 16U; step++) {
				if ((step & 3U) == 0U) {
					continue;
				}
				ch_idx = (start_ch + step) & 15U;
				if (!active_req) {
					return false;
				}
				if (rf24g_tx_once(pkt_buf, ch_idx)) {
					handle_ack_success();
					return true;
				}
				k_busy_wait(250);
			}
		}

		ch_idx = start_ch;
		if (is_hid) {
			stat_tx_fail++;
		}
		return false;
	}

	/* SEARCHING: probe stock {0, 4, 8, 12} group first; only include the 12
	 * non-stride fallback channels on real HID reports or every 8th search
	 * probe so battery duty cycle stays low when the PC/dongle is off. */
	uint8_t base = start_ch & 0x0CU;
	uint32_t per_ch = is_hid ? 2U : 1U;

	for (uint32_t s = 0; s < 4U; s++) {
		ch_idx = (base + s * 4U) & 15U;
		for (uint32_t t = 0; t < per_ch; t++) {
			if (!active_req || (!is_hid && k_msgq_num_used_get(&rf24g_tx_q) > 0U)) {
				return false;
			}
			if (rf24g_tx_once(pkt_buf, ch_idx)) {
				handle_ack_success();
				return true;
			}
			k_busy_wait(250);
		}
	}

	if (is_hid || ((search_probe_cnt++ & 7U) == 0U)) {
		for (uint32_t step = 1; step < 16U; step++) {
			if ((step & 3U) == 0U) {
				continue;
			}
			ch_idx = step & 15U;
			if (!active_req || (!is_hid && k_msgq_num_used_get(&rf24g_tx_q) > 0U)) {
				return false;
			}
			if (rf24g_tx_once(pkt_buf, ch_idx)) {
				handle_ack_success();
				return true;
			}
			k_busy_wait(250);
		}
	}

	ch_idx = 0U;
	if (is_hid) {
		stat_tx_fail++;
	}
	return false;
}

/* ========================================================================== *
 * Clean BLE Disconnect Helper (before suspending openll for 2.4 GHz)
 * ========================================================================== */
#if IS_ENABLED(CONFIG_ZMK_BLE)
static void count_ble_cb(struct bt_conn *conn, void *data)
{
	ARG_UNUSED(conn);
	int *cnt = (int *)data;
	(*cnt)++;
}

static void disc_ble_cb(struct bt_conn *conn, void *data)
{
	ARG_UNUSED(data);
	(void)bt_conn_disconnect(conn, BT_HCI_ERR_REMOTE_USER_TERM_CONN);
}

static void stop_ble_cleanly(void)
{
	/* Stop advertising through ZMK so advertising_status stays in sync! */
	(void)zmk_ble_pause_advertising();
	bt_conn_foreach(BT_CONN_TYPE_LE, disc_ble_cb, NULL);

	/* Wait up to 400 ms for active LE links to finish LL_TERMINATE_IND */
	for (int i = 0; i < 20; i++) {
		int cnt = 0;
		bt_conn_foreach(BT_CONN_TYPE_LE, count_ble_cb, &cnt);
		if (cnt == 0) {
			break;
		}
		k_msleep(20);
	}
	/* Brief settle so any in-flight openll adv/conn slot completes cleanly */
	k_msleep(30);
}
#endif

static void enter_24g_radio(void)
{
	if (active_now) {
		return;
	}
	LOG_INF("Entering 2.4GHz RF mode (dongle_id=0x%08x, dev_id=0x%08x)",
		dongle_id, dev_id);

#if IS_ENABLED(CONFIG_ZMK_BLE)
	stop_ble_cleanly();
	ble_now = false;
#endif
	b91_bt_radio_suspend_for_24g(rf24g_isr);
	rf24g_hw_init();
	rf24g_set_paired_access_code(dongle_id);

	active_now = true;
	cur_state = CIDOO_RF24G_SEARCHING;
	last_hb_acked = true;
	search_probe_cnt = 0U;
	search_fast_until = k_uptime_get() + RF24G_SEARCH_FAST_WIN_MS;
	rf24g_clear_held_cache();
#if IS_ENABLED(CONFIG_CIDOO_LCD)
	cidoo_lcd_request_redraw();
#endif
}

static void rf24g_send_release_best_effort(uint8_t *pkt_buf)
{
	for (int i = 0; i < 3; i++) {
		if (rf24g_tx_once(pkt_buf, ch_idx)) {
			handle_ack_success();
			return;
		}
		k_busy_wait(250);
	}
}

static void exit_24g_radio(bool resume_ble)
{
	if (!active_now) {
		return;
	}
	LOG_INF("Exiting 2.4GHz RF mode -> %s",
		resume_ble ? "resuming BLE radio" : "USB mode (BLE stays paused)");

	/* Release any held keys on the dongle before tearing down 2.4 GHz */
	if (cur_state == CIDOO_RF24G_CONNECTED) {
		static const uint8_t zeros[15] = { 0 };

		if (has_held_6kro) {
			tx_seq++;
			build_short_pkt(0x01U, tx_seq, RF24G_HID_6KRO, zeros, 8U);
			rf24g_send_release_best_effort(rf_tx_buf);
		}
		if (has_held_nkro) {
			tx_seq++;
			build_long_pkt(tx_seq, RF24G_HID_NKRO, zeros, 15U);
			rf24g_send_release_best_effort(rf_tx_buf);
		}
		if (has_held_consumer) {
			tx_seq++;
			build_short_pkt(0x01U, tx_seq, RF24G_HID_CONSUMER, zeros, 2U);
			rf24g_send_release_best_effort(rf_tx_buf);
		}
	}

	rf_set_tx_rx_off_auto_mode();
	active_now = false;
	cur_state = CIDOO_RF24G_OFF;
	k_msgq_purge(&rf24g_tx_q);
	rf24g_clear_held_cache();

	b91_bt_radio_resume_from_24g();

#if IS_ENABLED(CONFIG_ZMK_BLE)
	if (resume_ble) {
		/* Force ZMK to restart advertising for the active BLE profile */
		k_msleep(40);
		(void)zmk_ble_resume_advertising();
		ble_now = true;
	} else {
		ble_now = false;
	}
#endif

#if IS_ENABLED(CONFIG_CIDOO_LCD)
	cidoo_lcd_request_redraw();
#endif
}

/* ========================================================================== *
 * Dedicated 2.4 GHz RF Worker Thread
 * ========================================================================== */
static void rf24g_thread(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	/* Derive keyboard dev_id verbatim from 0x4D16: *(u32 *)0x200FF000 | 0x02000000 */
	uint32_t raw_mac = *(volatile uint32_t *)FACTORY_MAC_FLASH_ADDR;
	if (raw_mac == 0U || raw_mac == 0xFFFFFFFFUL) {
		raw_mac = 0x12345678UL;
	}
	dev_id = raw_mac | 0x02000000UL;

	/* Wait for openll (ll_radio_init + boot-time DMA0/DMA1 + IRQ15) and ZMK
	 * BLE init to finish before touching the RF hardware on cold boot! */
	while (!b91_bt_controller_is_ready()) {
		k_msleep(20);
	}
	k_msleep(250);

	int64_t last_ack_ms = 0;
	int64_t last_ping_ms = 0;

	for (;;) {
		if (!active_req) {
			if (active_now) {
				exit_24g_radio(ble_req);
			}
#if IS_ENABLED(CONFIG_ZMK_BLE)
			if (ble_req && !ble_now) {
				LOG_INF("BLE radio enabled (Right switch)");
				(void)zmk_ble_resume_advertising();
				ble_now = true;
#if IS_ENABLED(CONFIG_CIDOO_LCD)
				cidoo_lcd_request_redraw();
#endif
			} else if (!ble_req && ble_now) {
				LOG_INF("BLE radio paused (USB mode)");
				stop_ble_cleanly();
				ble_now = false;
#if IS_ENABLED(CONFIG_CIDOO_LCD)
				cidoo_lcd_request_redraw();
#endif
			}
#endif
			k_sem_take(&rf24g_cmd_sem, K_MSEC(500));
			continue;
		}

		if (!active_now) {
			enter_24g_radio();
			last_ack_ms = 0;
			last_ping_ms = 0;
		}

		/* ── Pairing Mode (Fn + 4) ─────────────────────────────────── */
		if (pair_req) {
			pair_req = false;
			cur_state = CIDOO_RF24G_PAIRING;
			LOG_INF("2.4GHz pairing started (20 s window)...");
#if IS_ENABLED(CONFIG_CIDOO_LCD)
			cidoo_lcd_request_redraw();
#endif
			rf24g_set_pair_access_code();
			build_pair_pkt();

			int64_t deadline = k_uptime_get() + PAIR_TIMEOUT_MS;
			bool paired = false;

			while (active_req && k_uptime_get() < deadline) {
				if (rf24g_tx_once(rf_pair_buf, ch_idx) && isr_pair_ok) {
					dongle_id = isr_new_dongle_id;
					paired = true;
					break;
				}
				ch_idx = (ch_idx + 1U) & 15U;
				k_msleep(4);
			}

			rf24g_set_paired_access_code(dongle_id);
			if (paired) {
				LOG_INF("2.4GHz paired! New dongle_id=0x%08x", dongle_id);
				cur_state = CIDOO_RF24G_CONNECTED;
				last_ack_ms = k_uptime_get();
				k_work_submit(&rf24g_save_work);
			} else {
				LOG_WRN("2.4GHz pairing timed out (keeping 0x%08x)", dongle_id);
				cur_state = CIDOO_RF24G_SEARCHING;
			}
#if IS_ENABLED(CONFIG_CIDOO_LCD)
			cidoo_lcd_request_redraw();
#endif
			continue;
		}

		/* ── Drain Queued HID Reports (1 ms ultra-low latency!) ────── */
		struct rf24g_tx_item item;

		if (k_msgq_get(&rf24g_tx_q, &item, K_NO_WAIT) == 0) {
			rf24g_update_held_cache(&item);
			search_fast_until = k_uptime_get() + RF24G_SEARCH_FAST_WIN_MS;
			tx_seq++;
			if (item.len <= 8U) {
				build_short_pkt(0x01U, tx_seq, item.hid_type,
						item.data, item.len);
			} else {
				build_long_pkt(tx_seq, item.hid_type,
					       item.data, item.len);
			}
			if (rf24g_tx_reliable(rf_tx_buf, true)) {
				last_ack_ms = k_uptime_get();
				last_ping_ms = last_ack_ms;
				last_hb_acked = true;
				if (cur_state != CIDOO_RF24G_CONNECTED) {
					cur_state = CIDOO_RF24G_CONNECTED;
					LOG_INF("2.4GHz dongle connected (ch=%u, rssi=%d dBm)",
						ch_idx, last_rssi);
#if IS_ENABLED(CONFIG_CIDOO_LCD)
					cidoo_lcd_request_redraw();
#endif
				}
			}
			continue;
		}

		/* ── Periodic Keepalive & LED Sync (verbatim stock 0x20010658) ── */
		int64_t now = k_uptime_get();
		int64_t search_int = (now < search_fast_until)
				     ? RF24G_SEARCH_FAST_MS : RF24G_SEARCH_SLOW_MS;
		int64_t ping_int = (cur_state == CIDOO_RF24G_CONNECTED)
				   ? RF24G_KEEPALIVE_MS : search_int;

		if ((now - last_ping_ms) >= ping_int) {
			bool any_held = has_held_6kro || has_held_nkro || has_held_consumer;
			bool acked = false;

			if (last_hb_acked) {
				tx_seq++;
			}
			if (cur_state == CIDOO_RF24G_CONNECTED) {
				/* Stock connected heartbeat (0x20010666..0x20010674):
				 * cmd=0x01, hid_type=0x00, len=1, data={0x00} every 10 ms.
				 * Keeps the dongle locked on-channel so its link-loss /
				 * stuck-key watchdog never drops held keys! */
				static const uint8_t hb_byte = 0x00U;

				build_short_pkt(0x01U, tx_seq, 0x00U, &hb_byte, 1U);
			} else {
				/* Stock reconnect/sync probe (0x20010938): cmd=0x0C */
				build_short_pkt(0x0CU, tx_seq, 0U, NULL, 0U);
			}
			acked = rf24g_tx_reliable(rf_tx_buf, false);
			last_hb_acked = acked;
			last_ping_ms = k_uptime_get();

			if (acked) {
				bool relinked = (cur_state != CIDOO_RF24G_CONNECTED);

				last_ack_ms = last_ping_ms;
				if (relinked) {
					cur_state = CIDOO_RF24G_CONNECTED;
					LOG_INF("2.4GHz dongle linked (ch=%u, rssi=%d dBm)",
						ch_idx, last_rssi);
#if IS_ENABLED(CONFIG_CIDOO_LCD)
					cidoo_lcd_request_redraw();
#endif
					/* Re-sync any held keys once after a genuine link drop */
					if (any_held && k_msgq_num_used_get(&rf24g_tx_q) == 0U) {
						if (has_held_6kro) {
							tx_seq++;
							build_short_pkt(0x01U, tx_seq, RF24G_HID_6KRO,
									held_6kro, sizeof(held_6kro));
							(void)rf24g_tx_reliable(rf_tx_buf, true);
						}
						if (has_held_nkro) {
							tx_seq++;
							build_long_pkt(tx_seq, RF24G_HID_NKRO,
								       held_nkro, sizeof(held_nkro));
							(void)rf24g_tx_reliable(rf_tx_buf, true);
						}
						if (has_held_consumer) {
							tx_seq++;
							build_short_pkt(0x01U, tx_seq, RF24G_HID_CONSUMER,
									held_consumer, sizeof(held_consumer));
							(void)rf24g_tx_reliable(rf_tx_buf, true);
						}
						last_ack_ms = k_uptime_get();
						last_ping_ms = last_ack_ms;
						last_hb_acked = true;
					}
				}
			} else if (cur_state == CIDOO_RF24G_CONNECTED &&
				   k_msgq_num_used_get(&rf24g_tx_q) == 0U &&
				   (last_ping_ms - last_ack_ms) >= RF24G_DISCONN_MS) {
				cur_state = CIDOO_RF24G_SEARCHING;
				search_probe_cnt = 0U;
				search_fast_until = last_ping_ms + RF24G_SEARCH_FAST_WIN_MS;
				rf24g_recover_baseband();
				LOG_INF("2.4GHz dongle link lost, baseband reset & searching...");
#if IS_ENABLED(CONFIG_CIDOO_LCD)
				cidoo_lcd_request_redraw();
#endif
			} else if (cur_state == CIDOO_RF24G_SEARCHING) {
				static int64_t last_rec_ms;

				if ((last_ping_ms - last_rec_ms) >= 2000LL) {
					last_rec_ms = last_ping_ms;
					rf24g_recover_baseband();
				}
			}
		}

		/* Sleep until next keepalive deadline or immediate keypress */
		int64_t now_sleep = k_uptime_get();
		int64_t next_int = (cur_state == CIDOO_RF24G_CONNECTED)
				   ? RF24G_KEEPALIVE_MS
				   : ((now_sleep < search_fast_until)
				      ? RF24G_SEARCH_FAST_MS : RF24G_SEARCH_SLOW_MS);
		int64_t rem = (last_ping_ms + next_int) - now_sleep;

		if (rem > 0) {
			k_sem_take(&rf24g_cmd_sem, K_MSEC(rem));
		}
	}
}

K_THREAD_DEFINE(cidoo_rf24g_tid, 1280, rf24g_thread, NULL, NULL, NULL,
		7, 0, 0);

/* ========================================================================== *
 * Public API
 * ========================================================================== */
void cidoo_rf24g_set_radio_mode(bool rf24g_on, bool ble_on)
{
	active_req = rf24g_on;
	ble_req = ble_on;
	if (!rf24g_on) {
		pair_req = false;
	}
	k_sem_give(&rf24g_cmd_sem);
}

void cidoo_rf24g_enable(void)
{
	cidoo_rf24g_set_radio_mode(true, false);
}

void cidoo_rf24g_disable(void)
{
	cidoo_rf24g_set_radio_mode(false, ble_req);
}

bool cidoo_rf24g_is_active(void)
{
	return active_req;
}

bool cidoo_rf24g_is_connected(void)
{
	return cur_state == CIDOO_RF24G_CONNECTED;
}

enum cidoo_rf24g_state cidoo_rf24g_get_state(void)
{
	return cur_state;
}

void cidoo_rf24g_start_pairing(void)
{
	/* Only allow 2.4 GHz pairing when the slide switch is in 2.4 GHz mode
	 * so pressing Fn+4 in USB or BLE mode never hijacks the radio. */
	if (!active_req) {
		return;
	}
	pair_req = true;
	k_sem_give(&rf24g_cmd_sem);
}

static int queue_hid(uint8_t hid_type, const uint8_t *data, uint8_t len)
{
	if (!active_req) {
		return -ENODEV;
	}
	struct rf24g_tx_item item = {
		.hid_type = hid_type,
		.len = MIN(len, (uint8_t)sizeof(item.data)),
	};
	memcpy(item.data, data, item.len);

	if (k_msgq_put(&rf24g_tx_q, &item, K_NO_WAIT) != 0) {
		/* Drop oldest entry so latest key release is never lost */
		struct rf24g_tx_item drop;
		(void)k_msgq_get(&rf24g_tx_q, &drop, K_NO_WAIT);
		(void)k_msgq_put(&rf24g_tx_q, &item, K_NO_WAIT);
	}
	k_sem_give(&rf24g_cmd_sem);
	return 0;
}

int cidoo_rf24g_send_keyboard_6kro(const uint8_t report[8])
{
	return queue_hid(RF24G_HID_6KRO, report, 8U);
}

int cidoo_rf24g_send_keyboard_nkro(const uint8_t report[15])
{
	return queue_hid(RF24G_HID_NKRO, report, 15U);
}

int cidoo_rf24g_send_consumer(uint16_t usage)
{
	uint8_t buf[2] = { (uint8_t)(usage & 0xFFU), (uint8_t)(usage >> 8) };
	return queue_hid(RF24G_HID_CONSUMER, buf, 2U);
}

int cidoo_rf24g_send_mouse(const uint8_t report[7])
{
	return queue_hid(RF24G_HID_MOUSE, report, 7U);
}

uint8_t cidoo_rf24g_get_leds(void)
{
	return host_leds;
}

int8_t cidoo_rf24g_get_rssi(void)
{
	return (cur_state == CIDOO_RF24G_CONNECTED) ? last_rssi : 0;
}

void cidoo_rf24g_get_stats(struct cidoo_rf24g_stats *out)
{
	if (!out) {
		return;
	}
	out->state     = cur_state;
	out->dongle_id = dongle_id;
	out->tx_ok     = stat_tx_ok;
	out->tx_fail   = stat_tx_fail;
	out->rx_ack    = stat_rx_ack;
	out->rx_raw    = stat_rx_raw;
	out->rx_to     = stat_rx_to;
	out->recover   = stat_recover;
	out->ch_idx    = ch_idx;
	out->leds      = host_leds;
	out->last_rssi = last_rssi;
}
