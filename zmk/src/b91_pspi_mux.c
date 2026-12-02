/*
 * Copyright (c) 2026 CIDOO V75 Plus ZMK Port
 * SPDX-License-Identifier: Apache-2.0
 *
 * Shared PB5/PB6/PB7 PSPI <-> Matrix Cols 13-15 bus arbiter and U9 8MB external
 * flash (ZB25VQ64ASIG) driver for CIDOO V75 Plus.
 *
 * Hardware pin sharing:
 *   PB5 = Matrix Col 13 / PSPI_CLK  (alt func 1)
 *   PB6 = Matrix Col 14 / PSPI_MISO (alt func 1)
 *   PB7 = Matrix Col 15 / PSPI_MOSI (alt func 1)
 *   PC4 = U9 CS#  (active-LOW, GPIO-driven)
 *   PD0 = LCD CS# (active-LOW, GPIO-driven)
 *   PC2 = Peripheral 3.3V MOSFET gate (active-HIGH, feeds LCD + U9)
 *
 * Arbitration:
 *   - kscan_gpio_matrix.c wraps kscan_matrix_read() with kscan_pspi_mux_lock() /
 *     kscan_pspi_mux_unlock().
 *   - Zero irq_lock() held during SPI transfers (USB EP0 and openll BLE IRQs
 *     are never blocked).
 *   - On release, PB5/PB6/PB7 are restored to GPIO output mode WITHOUT touching
 *     PB_OUT, so any matrix GPIO ISR that updated PB_OUT during the SPI burst
 *     remains 100% consistent.
 */

#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/util.h>

#include "b91_pspi_mux.h"

LOG_MODULE_REGISTER(b91_pspi_mux, LOG_LEVEL_INF);

/* Telink B91 PSPI & clock/reset registers */
#define REG_RST1           0x801401E1UL
#define FLD_RST1_PSPI      BIT(6)
#define REG_CLK_EN1        0x801401E5UL
#define FLD_CLK1_PSPI_EN   BIT(6)

#define PSPI_BASE          0x80140040UL
#define REG_PSPI_MODE0     (PSPI_BASE + 0x00UL)
#define REG_PSPI_MODE1     (PSPI_BASE + 0x01UL)
#define REG_PSPI_MODE2     (PSPI_BASE + 0x02UL)
#define REG_PSPI_TX_CNT0   (PSPI_BASE + 0x03UL)
#define REG_PSPI_RX_CNT0   (PSPI_BASE + 0x04UL)
#define REG_PSPI_TRANS0    (PSPI_BASE + 0x05UL)
#define REG_PSPI_TRANS1    (PSPI_BASE + 0x06UL)
#define REG_PSPI_TRANS2    (PSPI_BASE + 0x07UL)
#define REG_PSPI_DATA(idx) (PSPI_BASE + 0x08UL + ((idx) & 3U))
#define REG_PSPI_DATA32    (PSPI_BASE + 0x08UL)
#define REG_PSPI_FIFO_NUM  (PSPI_BASE + 0x0CUL)
#define REG_PSPI_FIFO_STA  (PSPI_BASE + 0x0DUL)
#define REG_PSPI_STATUS    (PSPI_BASE + 0x0FUL)
#define REG_PSPI_RX_CNT1   (PSPI_BASE + 0x10UL)
#define REG_PSPI_RX_CNT2   (PSPI_BASE + 0x11UL)
#define REG_PSPI_TX_CNT1   (PSPI_BASE + 0x12UL)
#define REG_PSPI_TX_CNT2   (PSPI_BASE + 0x13UL)

#define FLD_SPI_MASTER     BIT(7)
/* In REG_PSPI_FIFO_STA (0x0D): */
#define FLD_SPI_RXF_CLR    BIT(2)
#define FLD_SPI_TXF_CLR    BIT(3)
#define FLD_SPI_RXF_EMPTY  BIT(5)
#define FLD_SPI_TXF_FULL   BIT(6)
/* In REG_PSPI_STATUS (0x0F): */
#define FLD_SPI_BUSY       BIT(7)

#define SPI_TRANS_WRITE_ONLY  (0x01U << 4)
#define SPI_TRANS_WRITE_READ  (0x03U << 4)

/* Port B GPIO registers (PB5/PB6/PB7) */
#define GPIO_PB_IE         0x80140309UL
#define GPIO_PB_OEN        0x8014030AUL
#define GPIO_PB_GPIO       0x8014030EUL
#define GPIO_PB_FUC_H      0x80140333UL
#define PB_PSPI_MASK       (BIT(5) | BIT(6) | BIT(7))
/* PB5=func1 [3:2]=01, PB6=func1 [5:4]=01, PB7=func1 [7:6]=01 -> 0x54 */
#define PB_FUC_H_PSPI_MASK 0xFCU
#define PB_FUC_H_PSPI_VAL  0x54U

#define U9_FLASH_SIZE      (8U * 1024U * 1024U)
#define U9_BLOCK_64K       (64U * 1024U)
#define U9_PAGE_SIZE       256U
#define U9_CHUNK_MAX       3600U /* 1 PAL8 strip (~1.2 ms per mutex hold @ 24 MHz) */

#define RAM_CODE __attribute__((section(".ram_code"), noinline))

static K_MUTEX_DEFINE(pspi_mux_lock);
static K_MUTEX_DEFINE(pspi_rail_lock);

static const struct device *gpioc;
static const struct device *gpiod;
static const struct device *gpioe;

static int rail_refcnt;
static bool pspi_hw_inited;
static uint32_t cached_jedec;
static uint16_t cached_mfr_dev;

/* Strong overrides for kscan_gpio_matrix.c weak hooks */
void kscan_pspi_mux_lock(void)
{
	k_mutex_lock(&pspi_mux_lock, K_FOREVER);
}

void kscan_pspi_mux_unlock(void)
{
	k_mutex_unlock(&pspi_mux_lock);
}

static void pspi_hw_init_once(void)
{
	if (pspi_hw_inited) {
		return;
	}

	/* Enable PSPI clock and release PSPI reset */
	sys_write8(sys_read8(REG_CLK_EN1) | FLD_CLK1_PSPI_EN, REG_CLK_EN1);
	sys_write8(sys_read8(REG_RST1) & ~FLD_RST1_PSPI, REG_RST1);
	sys_write8(sys_read8(REG_RST1) | FLD_RST1_PSPI, REG_RST1);

	/* Master mode, SPI Mode 0 (CPOL=0, CPHA=0), MSB first, single-wire */
	sys_write8(FLD_SPI_MASTER, REG_PSPI_MODE0);
	/* Default clock div = 2 (PCLK 24MHz / 6 = 4MHz or HCLK 48MHz / 6 = 8MHz) */
	sys_write8(2, REG_PSPI_MODE1);
	/* Command phase disabled (we drive CS# via GPIO and send raw bytes) */
	sys_write8(0x20, REG_PSPI_MODE2);

	pspi_hw_inited = true;
}

void b91_pspi_rail_acquire(void)
{
	k_mutex_lock(&pspi_rail_lock, K_FOREVER);
	if (rail_refcnt == 0) {
		/* Deassert both CS# HIGH before powering up the 3.3V rail */
		if (gpioc) {
			gpio_pin_configure(gpioc, 4, GPIO_OUTPUT_HIGH); /* U9 CS# */
		}
		if (gpiod) {
			gpio_pin_configure(gpiod, 0, GPIO_OUTPUT_HIGH); /* LCD CS# */
		}
		if (gpioc) {
			gpio_pin_configure(gpioc, 2, GPIO_OUTPUT_HIGH); /* PC2 3.3V ON */
		}
		/* Allow U9 flash & rail cap to stabilize (tVSL) */
		k_msleep(5);
	}
	rail_refcnt++;
	k_mutex_unlock(&pspi_rail_lock);
}

void b91_pspi_rail_release(void)
{
	k_mutex_lock(&pspi_rail_lock, K_FOREVER);
	if (rail_refcnt > 0) {
		rail_refcnt--;
		if (rail_refcnt == 0) {
			/* Power down 3.3V rail and pull control lines LOW (no ESD backfeed) */
			if (gpioe) {
				gpio_pin_configure(gpioe, 1, GPIO_OUTPUT_LOW); /* LCD_BL */
				gpio_pin_configure(gpioe, 2, GPIO_OUTPUT_LOW); /* LCD_DC */
				gpio_pin_configure(gpioe, 3, GPIO_OUTPUT_LOW); /* LCD_RST */
			}
			if (gpioc) {
				gpio_pin_configure(gpioc, 2, GPIO_OUTPUT_LOW); /* PC2 OFF */
				gpio_pin_configure(gpioc, 4, GPIO_OUTPUT_LOW); /* U9 CS# */
			}
			if (gpiod) {
				gpio_pin_configure(gpiod, 0, GPIO_OUTPUT_LOW); /* LCD CS# */
			}
		}
	}
	k_mutex_unlock(&pspi_rail_lock);
}

bool b91_pspi_rail_is_on(void)
{
	return rail_refcnt > 0;
}

void b91_pspi_acquire(uint8_t clk_div)
{
	k_mutex_lock(&pspi_mux_lock, K_FOREVER);

	pspi_hw_init_once();

	/* Ensure both CS# idle HIGH before touching bus */
	if (gpioc) {
		gpio_pin_set_raw(gpioc, 4, 1);
	}
	if (gpiod) {
		gpio_pin_set_raw(gpiod, 0, 1);
	}

	/* Configure SPI clock divider, Mode 0, single-wire master */
	sys_write8(FLD_SPI_MASTER, REG_PSPI_MODE0);
	sys_write8(clk_div, REG_PSPI_MODE1);
	sys_write8(0x20, REG_PSPI_MODE2);

	/* Mux PB5 (CLK), PB6 (MISO), PB7 (MOSI) to PSPI alt function 1 */
	uint8_t fuc = sys_read8(GPIO_PB_FUC_H);
	sys_write8((fuc & ~PB_FUC_H_PSPI_MASK) | PB_FUC_H_PSPI_VAL, GPIO_PB_FUC_H);
	sys_write8(sys_read8(GPIO_PB_IE) | PB_PSPI_MASK, GPIO_PB_IE);
	sys_write8(sys_read8(GPIO_PB_GPIO) & ~PB_PSPI_MASK, GPIO_PB_GPIO);
}

static void pspi_wait_idle(void);

void b91_pspi_release(void)
{
	/* Wait for any in-flight shift to complete */
	pspi_wait_idle();

	/* Deassert both CS# HIGH */
	if (gpioc) {
		gpio_pin_set_raw(gpioc, 4, 1);
	}
	if (gpiod) {
		gpio_pin_set_raw(gpiod, 0, 1);
	}

	/* Restore PB5/PB6/PB7 to GPIO push-pull outputs WITHOUT clobbering PB_OUT
	 * (preserves kscan_gpio_matrix's exact active/inactive column state). */
	sys_write8(sys_read8(GPIO_PB_OEN) & ~PB_PSPI_MASK, GPIO_PB_OEN);
	sys_write8(sys_read8(GPIO_PB_GPIO) | PB_PSPI_MASK, GPIO_PB_GPIO);

	k_mutex_unlock(&pspi_mux_lock);
}

void b91_pspi_cs_set(enum b91_pspi_target target, bool active)
{
	if (target == B91_PSPI_TARGET_U9 && gpioc) {
		gpio_pin_set_raw(gpioc, 4, active ? 0 : 1);
	} else if (target == B91_PSPI_TARGET_LCD && gpiod) {
		gpio_pin_set_raw(gpiod, 0, active ? 0 : 1);
	}
}

static void pspi_set_tx_cnt(uint32_t len)
{
	uint32_t v = len - 1U;

	sys_write8(v & 0xFFU, REG_PSPI_TX_CNT0);
	sys_write8((v >> 8) & 0xFFU, REG_PSPI_TX_CNT1);
	sys_write8((v >> 16) & 0xFFU, REG_PSPI_TX_CNT2);
}

static void pspi_set_rx_cnt(uint32_t len)
{
	uint32_t v = len - 1U;

	sys_write8(v & 0xFFU, REG_PSPI_RX_CNT0);
	sys_write8((v >> 8) & 0xFFU, REG_PSPI_RX_CNT1);
	sys_write8((v >> 16) & 0xFFU, REG_PSPI_RX_CNT2);
}

static void pspi_clear_fifos(void)
{
	sys_write8(sys_read8(REG_PSPI_FIFO_STA) | FLD_SPI_TXF_CLR | FLD_SPI_RXF_CLR,
		   REG_PSPI_FIFO_STA);
}

static RAM_CODE bool pspi_wait_idle_ram(void)
{
	volatile uint8_t *status = (volatile uint8_t *)REG_PSPI_STATUS;

	for (uint32_t t = 0; t < 200000U; t++) {
		if (!(*status & FLD_SPI_BUSY)) {
			return true;
		}
	}
	return false;
}

static void pspi_wait_idle(void)
{
	if (!pspi_wait_idle_ram()) {
		LOG_WRN("PSPI busy timeout");
	}
}

static RAM_CODE void pspi_write_ram(const uint8_t *tx, size_t len)
{
	volatile uint8_t *fifo_num = (volatile uint8_t *)REG_PSPI_FIFO_NUM;
	volatile uint8_t *fifo_sta = (volatile uint8_t *)REG_PSPI_FIFO_STA;
	volatile uint32_t *data32  = (volatile uint32_t *)REG_PSPI_DATA32;
	volatile uint8_t *data8    = (volatile uint8_t *)REG_PSPI_DATA32;
	size_t i = 0;

	/* 32-bit word FIFO burst fast-path (PSPI TX FIFO is 8 bytes deep -> 4x fewer APB stalls) */
	if ((((uintptr_t)tx & 3U) == 0U) && (len >= 4U)) {
		const uint32_t *tx32 = (const uint32_t *)tx;
		size_t words = len >> 2;

		for (size_t w = 0; w < words; w++) {
			uint32_t t = 0;
			while ((*fifo_num >> 4) > 4U) {
				if (++t >= 100000U) {
					break;
				}
			}
			*data32 = tx32[w];
		}
		i = words << 2;
	}

	for (; i < len; i++) {
		uint32_t t = 0;
		while (*fifo_sta & FLD_SPI_TXF_FULL) {
			if (++t >= 100000U) {
				break;
			}
		}
		data8[i & 3U] = tx[i];
	}
	(void)pspi_wait_idle_ram();
}

static RAM_CODE void pspi_write_read_ram(const uint8_t *tx, size_t tx_len,
					 uint8_t *rx, size_t rx_len)
{
	volatile uint8_t *fifo_num = (volatile uint8_t *)REG_PSPI_FIFO_NUM;
	volatile uint8_t *fifo_sta = (volatile uint8_t *)REG_PSPI_FIFO_STA;
	volatile uint32_t *data32  = (volatile uint32_t *)REG_PSPI_DATA32;
	volatile uint8_t *data8    = (volatile uint8_t *)REG_PSPI_DATA32;

	for (size_t i = 0; i < tx_len; i++) {
		uint32_t t = 0;
		while (*fifo_sta & FLD_SPI_TXF_FULL) {
			if (++t >= 100000U) {
				break;
			}
		}
		data8[i & 3U] = tx[i];
	}

	size_t i = 0;

	/* 32-bit word RX burst fast-path (4x fewer APB polls when 4-byte aligned) */
	if ((((uintptr_t)rx & 3U) == 0U) && (rx_len >= 4U)) {
		uint32_t *rx32 = (uint32_t *)rx;
		size_t words = rx_len >> 2;

		for (size_t w = 0; w < words; w++) {
			uint32_t t = 0;
			while ((*fifo_num & 0x0FU) < 4U) {
				if (++t >= 100000U) {
					break;
				}
			}
			rx32[w] = *data32;
		}
		i = words << 2;
	}

	for (; i < rx_len; i++) {
		uint32_t t = 0;
		while (*fifo_sta & FLD_SPI_RXF_EMPTY) {
			if (++t >= 100000U) {
				break;
			}
		}
		rx[i] = data8[i & 3U];
	}
	(void)pspi_wait_idle_ram();
}

void b91_pspi_write(const uint8_t *tx, size_t len)
{
	if (len == 0) {
		return;
	}

	pspi_clear_fifos();
	pspi_set_tx_cnt(len);
	sys_write8(SPI_TRANS_WRITE_ONLY, REG_PSPI_TRANS0);
	sys_write8(0x00, REG_PSPI_TRANS1); /* trigger */

	pspi_write_ram(tx, len);
}

void b91_pspi_write_read(const uint8_t *tx, size_t tx_len,
			 uint8_t *rx, size_t rx_len)
{
	if (tx_len == 0 || rx_len == 0) {
		return;
	}

	pspi_clear_fifos();
	pspi_set_tx_cnt(tx_len);
	pspi_set_rx_cnt(rx_len);
	sys_write8(SPI_TRANS_WRITE_READ, REG_PSPI_TRANS0);
	sys_write8(0x00, REG_PSPI_TRANS1); /* trigger */

	pspi_write_read_ram(tx, tx_len, rx, rx_len);
}

int b91_u9_read_ids(uint8_t jedec[3], uint16_t *mfr_dev_id)
{
	uint8_t cmd_jedec = 0x9F;
	uint8_t cmd_mfr[4] = { 0x90, 0x00, 0x00, 0x00 };
	uint8_t mfr[2] = { 0, 0 };

	b91_pspi_rail_acquire();
	b91_pspi_acquire(2);

	/* Release from deep power-down just in case (0xAB) */
	uint8_t cmd_wake = 0xAB;
	b91_pspi_cs_set(B91_PSPI_TARGET_U9, true);
	b91_pspi_write(&cmd_wake, 1);
	b91_pspi_cs_set(B91_PSPI_TARGET_U9, false);
	k_busy_wait(50);

	/* 0x9F: Read JEDEC ID (3 bytes: 5E 40 17 for ZB25VQ64ASIG) */
	b91_pspi_cs_set(B91_PSPI_TARGET_U9, true);
	b91_pspi_write_read(&cmd_jedec, 1, jedec, 3);
	b91_pspi_cs_set(B91_PSPI_TARGET_U9, false);

	/* 0x90: Read Manufacturer / Device ID (2 bytes: 5E 16) */
	b91_pspi_cs_set(B91_PSPI_TARGET_U9, true);
	b91_pspi_write_read(cmd_mfr, 4, mfr, 2);
	b91_pspi_cs_set(B91_PSPI_TARGET_U9, false);

	b91_pspi_release();
	b91_pspi_rail_release();

	uint16_t mid = ((uint16_t)mfr[1] << 8) | mfr[0]; /* 0x165E matches stock */
	if (mfr_dev_id) {
		*mfr_dev_id = mid;
	}
	cached_jedec = ((uint32_t)jedec[0] << 16) | ((uint32_t)jedec[1] << 8) | jedec[2];
	cached_mfr_dev = mid;

	if (jedec[0] == 0x00 || jedec[0] == 0xFF) {
		return -EIO;
	}
	return 0;
}

int b91_u9_read(uint32_t addr, uint8_t *buf, size_t len)
{
	if (!buf || addr >= U9_FLASH_SIZE || len > U9_FLASH_SIZE - addr) {
		return -EINVAL;
	}

	b91_pspi_rail_acquire();

	size_t off = 0;
	while (off < len) {
		size_t chunk = MIN(len - off, U9_CHUNK_MAX);
		uint32_t a = addr + off;
		/* 0x0B Fast Read (1 dummy byte, rated up to 104 MHz on ZB25VQ64ASIG) */
		uint8_t cmd[5] = {
			0x0B,
			(uint8_t)((a >> 16) & 0xFFU),
			(uint8_t)((a >> 8) & 0xFFU),
			(uint8_t)(a & 0xFFU),
			0x00, /* dummy byte */
		};

		/* Acquire per <=3600 B chunk @ 24 MHz (~1.2 ms max mutex hold) */
		b91_pspi_acquire(B91_PSPI_CLK_24MHZ);
		b91_pspi_cs_set(B91_PSPI_TARGET_U9, true);
		b91_pspi_write_read(cmd, sizeof(cmd), buf + off, chunk);
		b91_pspi_cs_set(B91_PSPI_TARGET_U9, false);
		b91_pspi_release();

		off += chunk;
	}

	b91_pspi_rail_release();
	return 0;
}

static void u9_wren_locked(void)
{
	uint8_t cmd = 0x06; /* WREN */

	b91_pspi_cs_set(B91_PSPI_TARGET_U9, true);
	b91_pspi_write(&cmd, 1);
	b91_pspi_cs_set(B91_PSPI_TARGET_U9, false);
}

static int u9_wait_wip(uint32_t timeout_ms, uint32_t poll_ms)
{
	int64_t deadline = k_uptime_get() + (int64_t)timeout_ms;

	for (;;) {
		uint8_t cmd = 0x05; /* RDSR1 */
		uint8_t sr = 0xFF;

		b91_pspi_acquire(1);
		b91_pspi_cs_set(B91_PSPI_TARGET_U9, true);
		b91_pspi_write_read(&cmd, 1, &sr, 1);
		b91_pspi_cs_set(B91_PSPI_TARGET_U9, false);
		b91_pspi_release();

		if ((sr & 0x01U) == 0U) {
			return 0;
		}
		if (k_uptime_get() >= deadline) {
			LOG_ERR("U9 WIP timeout (sr=0x%02x)", sr);
			return -ETIMEDOUT;
		}
		if (poll_ms > 0U) {
			k_msleep(poll_ms);
		} else {
			k_busy_wait(100);
			k_yield();
		}
	}
}

int b91_u9_erase_block_64k(uint32_t addr)
{
	if ((addr & (U9_BLOCK_64K - 1U)) != 0U || addr >= U9_FLASH_SIZE) {
		return -EINVAL;
	}

	b91_pspi_rail_acquire();

	uint8_t cmd[4] = {
		0xD8, /* 64 KB Block Erase */
		(uint8_t)((addr >> 16) & 0xFFU),
		(uint8_t)((addr >> 8) & 0xFFU),
		(uint8_t)(addr & 0xFFU),
	};

	b91_pspi_acquire(1);
	u9_wren_locked();
	k_busy_wait(2);
	b91_pspi_cs_set(B91_PSPI_TARGET_U9, true);
	b91_pspi_write(cmd, sizeof(cmd));
	b91_pspi_cs_set(B91_PSPI_TARGET_U9, false);
	b91_pspi_release();

	int rc = u9_wait_wip(3000U, 5U);

	b91_pspi_rail_release();
	return rc;
}

int b91_u9_write(uint32_t addr, const uint8_t *buf, size_t len)
{
	if (!buf || addr >= U9_FLASH_SIZE || len > U9_FLASH_SIZE - addr) {
		return -EINVAL;
	}
	if (len == 0U) {
		return 0;
	}

	b91_pspi_rail_acquire();

	uint8_t page_buf[4 + U9_PAGE_SIZE];
	size_t off = 0;
	int rc = 0;

	while (off < len) {
		uint32_t a = addr + (uint32_t)off;
		size_t page_rem = U9_PAGE_SIZE - (a & (U9_PAGE_SIZE - 1U));
		size_t chunk = MIN(len - off, page_rem);

		page_buf[0] = 0x02; /* Page Program */
		page_buf[1] = (uint8_t)((a >> 16) & 0xFFU);
		page_buf[2] = (uint8_t)((a >> 8) & 0xFFU);
		page_buf[3] = (uint8_t)(a & 0xFFU);
		memcpy(&page_buf[4], buf + off, chunk);

		b91_pspi_acquire(0);
		u9_wren_locked();
		k_busy_wait(2);
		b91_pspi_cs_set(B91_PSPI_TARGET_U9, true);
		b91_pspi_write(page_buf, 4U + chunk);
		b91_pspi_cs_set(B91_PSPI_TARGET_U9, false);
		b91_pspi_release();

		rc = u9_wait_wip(50U, 0U);
		if (rc != 0) {
			break;
		}
		off += chunk;
	}

	b91_pspi_rail_release();
	return rc;
}

uint32_t b91_u9_cached_jedec(void)
{
	return cached_jedec;
}

uint16_t b91_u9_cached_mfr_dev(void)
{
	return cached_mfr_dev;
}

static void u9_boot_probe_work(struct k_work *work)
{
	ARG_UNUSED(work);

	uint8_t jedec[3] = { 0 };
	uint16_t mfr_dev = 0;
	int rc = b91_u9_read_ids(jedec, &mfr_dev);

	if (rc == 0) {
		LOG_INF("U9 external flash OK: JEDEC=%02x %02x %02x, ID=0x%04x",
			jedec[0], jedec[1], jedec[2], mfr_dev);
	} else {
		LOG_WRN("U9 external flash probe failed (rc=%d, JEDEC=%02x %02x %02x)",
			rc, jedec[0], jedec[1], jedec[2]);
	}
}

static K_WORK_DELAYABLE_DEFINE(u9_probe_dwork, u9_boot_probe_work);

static int b91_pspi_mux_init(void)
{
	gpioc = DEVICE_DT_GET(DT_NODELABEL(gpioc));
	gpiod = DEVICE_DT_GET(DT_NODELABEL(gpiod));
	gpioe = DEVICE_DT_GET(DT_NODELABEL(gpioe));

	/* Probe U9 shortly after settings_load() so LCD boot animation starts fast */
	k_work_schedule(&u9_probe_dwork, K_MSEC(150));
	return 0;
}

SYS_INIT(b91_pspi_mux_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);
