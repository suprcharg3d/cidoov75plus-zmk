/*
 * Copyright (c) 2026 CIDOO V75 Plus ZMK Port
 * SPDX-License-Identifier: Apache-2.0
 *
 * H8563T (PCF8563-compatible) Real-Time Clock driver over bit-banged I2C
 * on PC5 (SCL) and PC6 (SDA), 7-bit address 0x51.
 */

#ifndef CIDOO_RTC_H_
#define CIDOO_RTC_H_

#include <stdbool.h>
#include <stdint.h>

struct cidoo_datetime {
	uint16_t year;    /* 2000..2099 */
	uint8_t month;    /* 1..12 */
	uint8_t day;      /* 1..31 */
	uint8_t weekday;  /* 0=Sun..6=Sat */
	uint8_t hour;     /* 0..23 */
	uint8_t minute;   /* 0..59 */
	uint8_t second;   /* 0..59 */
	bool voltage_low; /* VL flag from reg 0x02 bit 7 */
};

int cidoo_rtc_get(struct cidoo_datetime *dt);
int cidoo_rtc_set(const struct cidoo_datetime *dt);

#endif /* CIDOO_RTC_H_ */
