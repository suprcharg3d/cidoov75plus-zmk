/*
 * Copyright (c) 2026 CIDOO V75 Plus ZMK Port
 * SPDX-License-Identifier: Apache-2.0
 *
 * Early safe-state initialization for board peripheral GPIOs.
 *
 * Prevents floating MOSFET gates (PC2 peripheral 3.3V rail, PE1 LCD backlight)
 * and prevents back-powering unpowered peripherals (ST7789V LCD, U9 SPI flash)
 * before their dedicated Phase 2-5 drivers take ownership.
 *
 * NOTE: PA7 is intentionally untouched so Telink SWS stays available.
 */

#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/init.h>

static int cidoo_v75plus_board_init(void)
{
	const struct device *gpioc = DEVICE_DT_GET(DT_NODELABEL(gpioc));
	const struct device *gpiod = DEVICE_DT_GET(DT_NODELABEL(gpiod));
	const struct device *gpioe = DEVICE_DT_GET(DT_NODELABEL(gpioe));

	if (device_is_ready(gpioc)) {
		/* PC0, PC7: Status RGB LED Ch 1 & 2 OFF */
		gpio_pin_configure(gpioc, 0, GPIO_OUTPUT_LOW);
		gpio_pin_configure(gpioc, 7, GPIO_OUTPUT_LOW);
		/* PC2: Peripheral 3.3V rail MOSFET (LCD + U9) solidly OFF */
		gpio_pin_configure(gpioc, 2, GPIO_OUTPUT_LOW);
		/* PC4: U9 CS# LOW while PC2 rail is unpowered (no ESD back-feed) */
		gpio_pin_configure(gpioc, 4, GPIO_OUTPUT_LOW);
	}

	if (device_is_ready(gpiod)) {
		/* PD0: ST7789V LCD CS# LOW while PC2 rail is unpowered */
		gpio_pin_configure(gpiod, 0, GPIO_OUTPUT_LOW);
	}

	if (device_is_ready(gpioe)) {
		/* PE1: LCD Backlight driver solidly OFF (no floating gate whine) */
		gpio_pin_configure(gpioe, 1, GPIO_OUTPUT_LOW);
		/* PE2 (LCD_DC), PE3 (LCD_RST): LOW while PC2 rail is unpowered */
		gpio_pin_configure(gpioe, 2, GPIO_OUTPUT_LOW);
		gpio_pin_configure(gpioe, 3, GPIO_OUTPUT_LOW);
	}

	return 0;
}

SYS_INIT(cidoo_v75plus_board_init, POST_KERNEL, 60);
