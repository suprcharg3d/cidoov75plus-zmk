/*
 * Copyright (c) 2026 CIDOO V75 Plus ZMK Port
 * SPDX-License-Identifier: Apache-2.0
 *
 * Shared PB5/PB6/PB7 PSPI <-> Matrix Cols 13-15 bus arbiter and U9 8MB flash
 * access for CIDOO V75 Plus.
 */

#ifndef B91_PSPI_MUX_H_
#define B91_PSPI_MUX_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum b91_pspi_target {
	B91_PSPI_TARGET_NONE = 0,
	B91_PSPI_TARGET_U9   = 1, /* CS# = PC4 */
	B91_PSPI_TARGET_LCD  = 2, /* CS# = PD0 */
};

/* Reference-counted peripheral 3.3V power rail (PC2 MOSFET gate).
 * Powers both ST7789V LCD and U9 (ZB25VQ64ASIG) external flash. */
void b91_pspi_rail_acquire(void);
void b91_pspi_rail_release(void);
bool b91_pspi_rail_is_on(void);

/* Acquire/release PB5/PB6/PB7 for PSPI (arbitrated with kscan_gpio_matrix).
 * clk_div: 0xFF = PCLK (24 MHz max speed), 0 = PCLK/2 (12 MHz), 1 = PCLK/4 (6 MHz). */
#define B91_PSPI_CLK_24MHZ 0xFFU
#define B91_PSPI_CLK_12MHZ 0x00U
#define B91_PSPI_CLK_6MHZ  0x01U
void b91_pspi_acquire(uint8_t clk_div);
void b91_pspi_release(void);

/* Assert/deassert chip select while bus is acquired. */
void b91_pspi_cs_set(enum b91_pspi_target target, bool active);

/* Polled SPI transfers (caller holds b91_pspi_acquire and CS). */
void b91_pspi_write(const uint8_t *tx, size_t len);
void b91_pspi_write_read(const uint8_t *tx, size_t tx_len,
			 uint8_t *rx, size_t rx_len);

/* External 8MB SPI Flash U9 (ZB25VQ64ASIG, CS=PC4) helpers */
int b91_u9_read_ids(uint8_t jedec[3], uint16_t *mfr_dev_id);
int b91_u9_read(uint32_t addr, uint8_t *buf, size_t len);
int b91_u9_erase_block_64k(uint32_t addr);
int b91_u9_write(uint32_t addr, const uint8_t *buf, size_t len);

/* Cached boot-time U9 IDs (0 if probe failed / not run yet) */
uint32_t b91_u9_cached_jedec(void);
uint16_t b91_u9_cached_mfr_dev(void);

#endif /* B91_PSPI_MUX_H_ */
