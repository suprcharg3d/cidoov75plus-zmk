/*
 * Copyright (c) 2026 CIDOO V75 Plus ZMK Port
 * SPDX-License-Identifier: Apache-2.0
 *
 * Lean bit-banged open-drain I2C driver for the H8563T (PCF8563-compatible)
 * RTC on PC5 (SCL) and PC6 (SDA), 7-bit address 0x51 (~100 kHz, zero irq_lock).
 */

#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "cidoo_rtc.h"

LOG_MODULE_REGISTER(cidoo_rtc, LOG_LEVEL_INF);

#define RTC_SCL_PIN     5     /* PC5 */
#define RTC_SDA_PIN     6     /* PC6 */
#define RTC_I2C_ADDR    0x51U /* 0xA2 write, 0xA3 read */
#define I2C_HALF_US     5     /* ~100 kHz */

static const struct device *gpioc;
static K_MUTEX_DEFINE(rtc_lock);

static inline void scl_high(void)
{
	gpio_pin_configure(gpioc, RTC_SCL_PIN, GPIO_INPUT | GPIO_PULL_UP);
}

static inline void scl_low(void)
{
	gpio_pin_configure(gpioc, RTC_SCL_PIN, GPIO_OUTPUT_LOW);
}

static inline void sda_high(void)
{
	gpio_pin_configure(gpioc, RTC_SDA_PIN, GPIO_INPUT | GPIO_PULL_UP);
}

static inline void sda_low(void)
{
	gpio_pin_configure(gpioc, RTC_SDA_PIN, GPIO_OUTPUT_LOW);
}

static inline int sda_read(void)
{
	return gpio_pin_get_raw(gpioc, RTC_SDA_PIN) != 0 ? 1 : 0;
}

static void i2c_delay(void)
{
	k_busy_wait(I2C_HALF_US);
}

static void i2c_start(void)
{
	sda_high();
	scl_high();
	i2c_delay();
	sda_low();
	i2c_delay();
	scl_low();
	i2c_delay();
}

static void i2c_stop(void)
{
	sda_low();
	i2c_delay();
	scl_high();
	i2c_delay();
	sda_high();
	i2c_delay();
}

static bool i2c_write_byte(uint8_t byte)
{
	for (int i = 7; i >= 0; i--) {
		if (byte & BIT(i)) {
			sda_high();
		} else {
			sda_low();
		}
		i2c_delay();
		scl_high();
		i2c_delay();
		scl_low();
	}

	/* Read ACK */
	sda_high();
	i2c_delay();
	scl_high();
	i2c_delay();
	bool ack = (sda_read() == 0);
	scl_low();
	i2c_delay();
	return ack;
}

static uint8_t i2c_read_byte(bool send_ack)
{
	uint8_t val = 0;

	sda_high();
	for (int i = 7; i >= 0; i--) {
		i2c_delay();
		scl_high();
		i2c_delay();
		if (sda_read()) {
			val |= BIT(i);
		}
		scl_low();
	}

	/* Send ACK (0) or NACK (1) */
	if (send_ack) {
		sda_low();
	} else {
		sda_high();
	}
	i2c_delay();
	scl_high();
	i2c_delay();
	scl_low();
	sda_high();
	i2c_delay();
	return val;
}

static int rtc_read_regs(uint8_t start_reg, uint8_t *buf, size_t len)
{
	i2c_start();
	if (!i2c_write_byte((RTC_I2C_ADDR << 1) | 0U)) {
		i2c_stop();
		return -EIO;
	}
	if (!i2c_write_byte(start_reg)) {
		i2c_stop();
		return -EIO;
	}

	i2c_start(); /* repeated START */
	if (!i2c_write_byte((RTC_I2C_ADDR << 1) | 1U)) {
		i2c_stop();
		return -EIO;
	}

	for (size_t i = 0; i < len; i++) {
		buf[i] = i2c_read_byte(i + 1 < len);
	}
	i2c_stop();
	return 0;
}

static int rtc_write_regs(uint8_t start_reg, const uint8_t *buf, size_t len)
{
	i2c_start();
	if (!i2c_write_byte((RTC_I2C_ADDR << 1) | 0U)) {
		i2c_stop();
		return -EIO;
	}
	if (!i2c_write_byte(start_reg)) {
		i2c_stop();
		return -EIO;
	}
	for (size_t i = 0; i < len; i++) {
		if (!i2c_write_byte(buf[i])) {
			i2c_stop();
			return -EIO;
		}
	}
	i2c_stop();
	return 0;
}

static uint8_t bcd_to_bin(uint8_t bcd)
{
	return (uint8_t)(((bcd >> 4) * 10U) + (bcd & 0x0FU));
}

static uint8_t bin_to_bcd(uint8_t bin)
{
	return (uint8_t)(((bin / 10U) << 4) | (bin % 10U));
}

int cidoo_rtc_get(struct cidoo_datetime *dt)
{
	if (!dt || !gpioc || !device_is_ready(gpioc)) {
		return -ENODEV;
	}

	uint8_t raw[7];
	int rc;

	k_mutex_lock(&rtc_lock, K_FOREVER);
	rc = rtc_read_regs(0x02, raw, sizeof(raw));
	k_mutex_unlock(&rtc_lock);

	if (rc != 0) {
		return rc;
	}

	dt->voltage_low = (raw[0] & 0x80U) != 0;
	dt->second  = bcd_to_bin(raw[0] & 0x7FU);
	dt->minute  = bcd_to_bin(raw[1] & 0x7FU);
	dt->hour    = bcd_to_bin(raw[2] & 0x3FU);
	dt->day     = bcd_to_bin(raw[3] & 0x3FU);
	dt->weekday = raw[4] & 0x07U;
	dt->month   = bcd_to_bin(raw[5] & 0x1FU);
	dt->year    = 2000U + bcd_to_bin(raw[6]);
	return 0;
}

int cidoo_rtc_set(const struct cidoo_datetime *dt)
{
	if (!dt || !gpioc || !device_is_ready(gpioc)) {
		return -ENODEV;
	}
	if (dt->year < 2000 || dt->year > 2099 ||
	    dt->month < 1 || dt->month > 12 ||
	    dt->day < 1 || dt->day > 31 ||
	    dt->weekday > 6 || dt->hour > 23 ||
	    dt->minute > 59 || dt->second > 59) {
		return -EINVAL;
	}

	uint8_t ctrl[2] = { 0x00, 0x00 }; /* Normal mode, clock running */
	uint8_t raw[7] = {
		bin_to_bcd(dt->second) & 0x7FU, /* clears VL bit */
		bin_to_bcd(dt->minute) & 0x7FU,
		bin_to_bcd(dt->hour) & 0x3FU,
		bin_to_bcd(dt->day) & 0x3FU,
		dt->weekday & 0x07U,
		bin_to_bcd(dt->month) & 0x1FU,
		bin_to_bcd((uint8_t)(dt->year - 2000U)),
	};
	int rc;

	k_mutex_lock(&rtc_lock, K_FOREVER);
	rc = rtc_write_regs(0x00, ctrl, sizeof(ctrl));
	if (rc == 0) {
		rc = rtc_write_regs(0x02, raw, sizeof(raw));
	}
	k_mutex_unlock(&rtc_lock);

	if (rc == 0) {
		LOG_INF("RTC set -> %04u-%02u-%02u (w%u) %02u:%02u:%02u",
			dt->year, dt->month, dt->day, dt->weekday,
			dt->hour, dt->minute, dt->second);
	}
	return rc;
}

static void rtc_boot_log_work(struct k_work *work)
{
	ARG_UNUSED(work);

	struct cidoo_datetime dt;
	int rc = cidoo_rtc_get(&dt);

	if (rc == 0) {
		LOG_INF("H8563T RTC OK: %04u-%02u-%02u (w%u) %02u:%02u:%02u (VL=%d)",
			dt.year, dt.month, dt.day, dt.weekday,
			dt.hour, dt.minute, dt.second, dt.voltage_low ? 1 : 0);
	} else {
		LOG_WRN("H8563T RTC read failed (rc=%d)", rc);
	}
}

static K_WORK_DELAYABLE_DEFINE(rtc_boot_dwork, rtc_boot_log_work);

static int cidoo_rtc_init(void)
{
	gpioc = DEVICE_DT_GET(DT_NODELABEL(gpioc));
	if (!device_is_ready(gpioc)) {
		return -ENODEV;
	}

	/* Release both lines HIGH via internal pull-up (idle I2C bus) */
	scl_high();
	sda_high();

	k_work_schedule(&rtc_boot_dwork, K_MSEC(1200));
	return 0;
}

SYS_INIT(cidoo_rtc_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);
