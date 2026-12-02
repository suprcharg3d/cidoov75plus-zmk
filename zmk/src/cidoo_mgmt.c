/*
 * Copyright (c) 2026 CIDOO V75 Plus ZMK Port
 * SPDX-License-Identifier: Apache-2.0
 *
 * Custom MCUmgr group 68 (MGMT_GROUP_ID_PERUSER + 4) for CIDOO V75 Plus:
 *   cmd 0 (READ):  status    -> mode, vbus, chg, bat, u9_id, lcd/media, RTC
 *   cmd 1 (WRITE): rtc_set   -> set H8563T RTC {year, mon, day, wday, hour, min, sec}
 *   cmd 2 (READ):  u9_read   -> read up to 256 bytes from U9 8MB flash @ off
 *   cmd 3 (WRITE): lcd       -> op: 0=off, 1=on, 2=tog, 3=cycle, 4=set_mode, 5=replay_boot
 *   cmd 4 (WRITE): u9_erase  -> erase 64KB block in U9 @ off (64KB aligned)
 *   cmd 5 (WRITE): u9_write  -> program up to 256 bytes to U9 @ off
 *   cmd 6 (WRITE): media_cfg -> update & persist U9 boot/slot1/slot2 metadata
 */

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/mgmt/mcumgr/mgmt/mgmt.h>
#include <zephyr/mgmt/mcumgr/mgmt/handlers.h>
#include <zephyr/mgmt/mcumgr/smp/smp.h>
#include <zcbor_common.h>
#include <zcbor_decode.h>
#include <zcbor_encode.h>
#include <mgmt/mcumgr/util/zcbor_bulk.h>
#include <zephyr/logging/log.h>

#include <zmk/battery.h>
#if IS_ENABLED(CONFIG_ZMK_WPM)
#include <zmk/wpm.h>
#endif

#include "cidoo_hw.h"
#include "cidoo_lcd.h"
#include "cidoo_rf24g.h"
#include "cidoo_rtc.h"
#include "b91_pspi_mux.h"

LOG_MODULE_REGISTER(cidoo_mgmt, LOG_LEVEL_INF);

#define CIDOO_MGMT_GROUP_ID    (MGMT_GROUP_ID_PERUSER + 4) /* Group 68 */
#define CIDOO_MGMT_ID_STATUS   0
#define CIDOO_MGMT_ID_RTC_SET  1
#define CIDOO_MGMT_ID_U9_READ  2
#define CIDOO_MGMT_ID_LCD      3
#define CIDOO_MGMT_ID_U9_ERASE 4
#define CIDOO_MGMT_ID_U9_WRITE 5
#define CIDOO_MGMT_ID_MEDIA    6
#define CIDOO_MGMT_ID_RF_PAIR  7
#define CIDOO_MGMT_ID_SLEEP    8

static uint32_t read_bat_mv(void)
{
#if DT_HAS_CHOSEN(zmk_battery)
	const struct device *dev = DEVICE_DT_GET(DT_CHOSEN(zmk_battery));
	struct sensor_value v;

	if (device_is_ready(dev) &&
	    sensor_sample_fetch_chan(dev, SENSOR_CHAN_GAUGE_VOLTAGE) == 0 &&
	    sensor_channel_get(dev, SENSOR_CHAN_GAUGE_VOLTAGE, &v) == 0) {
		return (uint32_t)(v.val1 * 1000 + v.val2 / 1000);
	}
#endif
	return 0;
}

static int cidoo_mgmt_status(struct smp_streamer *ctxt)
{
	zcbor_state_t *zse = ctxt->writer->zs;
	struct cidoo_datetime dt = { 0 };
	int rtc_rc = -ENODEV;

#if IS_ENABLED(CONFIG_CIDOO_RTC)
	rtc_rc = cidoo_rtc_get(&dt);
#endif

	uint32_t jedec = 0;
	uint16_t mfr_dev = 0;
#if IS_ENABLED(CONFIG_CIDOO_PSPI_MUX)
	jedec = b91_u9_cached_jedec();
	mfr_dev = b91_u9_cached_mfr_dev();
	if (jedec == 0) {
		uint8_t j[3];
		if (b91_u9_read_ids(j, &mfr_dev) == 0) {
			jedec = b91_u9_cached_jedec();
		}
	}
#endif

	bool ok = zcbor_tstr_put_lit(zse, "rc") && zcbor_int32_put(zse, 0);
#if IS_ENABLED(CONFIG_CIDOO_HW)
	ok = ok && zcbor_tstr_put_lit(zse, "mode")     && zcbor_uint32_put(zse, cidoo_hw_get_mode());
	ok = ok && zcbor_tstr_put_lit(zse, "os")       && zcbor_uint32_put(zse, cidoo_hw_get_os_mode());
	ok = ok && zcbor_tstr_put_lit(zse, "os_slot")  && zcbor_uint32_put(zse, cidoo_hw_get_os_slot());
	ok = ok && zcbor_tstr_put_lit(zse, "sleep_to") && zcbor_uint32_put(zse, cidoo_hw_get_sleep_timeout_idx());
	ok = ok && zcbor_tstr_put_lit(zse, "vbus")     && zcbor_uint32_put(zse, cidoo_hw_vbus_present() ? 1 : 0);
	ok = ok && zcbor_tstr_put_lit(zse, "chg")      && zcbor_uint32_put(zse, cidoo_hw_get_charge_state());
#endif
	ok = ok && zcbor_tstr_put_lit(zse, "bat_mv")   && zcbor_uint32_put(zse, read_bat_mv());
	ok = ok && zcbor_tstr_put_lit(zse, "bat_pct")  && zcbor_uint32_put(zse, zmk_battery_state_of_charge());
	ok = ok && zcbor_tstr_put_lit(zse, "u9_jedec") && zcbor_uint32_put(zse, jedec);
	ok = ok && zcbor_tstr_put_lit(zse, "u9_id")    && zcbor_uint32_put(zse, mfr_dev);
#if IS_ENABLED(CONFIG_CIDOO_LCD)
	struct cidoo_media_status mst;
	cidoo_lcd_get_media_status(&mst);
	ok = ok && zcbor_tstr_put_lit(zse, "lcd_on")   && zcbor_uint32_put(zse, cidoo_lcd_is_on() ? 1 : 0);
	ok = ok && zcbor_tstr_put_lit(zse, "lcd_mode") && zcbor_uint32_put(zse, mst.mode);
	ok = ok && zcbor_tstr_put_lit(zse, "lcd_bri")  && zcbor_uint32_put(zse, cidoo_lcd_get_brightness());
	ok = ok && zcbor_tstr_put_lit(zse, "lcd_to")   && zcbor_uint32_put(zse, cidoo_lcd_get_timeout_idx());
	ok = ok && zcbor_tstr_put_lit(zse, "lcd_12h")  && zcbor_uint32_put(zse, cidoo_lcd_get_clock_12h() ? 1 : 0);
	ok = ok && zcbor_tstr_put_lit(zse, "pwm_cnt")  && zcbor_uint32_put(zse, cidoo_lcd_get_pwm_cnt());
	ok = ok && zcbor_tstr_put_lit(zse, "f_ms")     && zcbor_uint32_put(zse, mst.last_frame_ms);
#if IS_ENABLED(CONFIG_ZMK_WPM)
	ok = ok && zcbor_tstr_put_lit(zse, "wpm")      && zcbor_uint32_put(zse, (uint32_t)MAX(0, zmk_wpm_get_state()));
#endif
	ok = ok && zcbor_tstr_put_lit(zse, "boot_f")   && zcbor_uint32_put(zse, mst.boot.frame_count);
	ok = ok && zcbor_tstr_put_lit(zse, "boot_fmt") && zcbor_uint32_put(zse, mst.boot.format);
	ok = ok && zcbor_tstr_put_lit(zse, "boot_fps") && zcbor_uint32_put(zse, mst.boot.fps);
	ok = ok && zcbor_tstr_put_lit(zse, "s1_f")     && zcbor_uint32_put(zse, mst.slot1.frame_count);
	ok = ok && zcbor_tstr_put_lit(zse, "s1_fmt")   && zcbor_uint32_put(zse, mst.slot1.format);
	ok = ok && zcbor_tstr_put_lit(zse, "s1_fps")   && zcbor_uint32_put(zse, mst.slot1.fps);
	ok = ok && zcbor_tstr_put_lit(zse, "s2_f")     && zcbor_uint32_put(zse, mst.slot2.frame_count);
	ok = ok && zcbor_tstr_put_lit(zse, "s2_fmt")   && zcbor_uint32_put(zse, mst.slot2.format);
	ok = ok && zcbor_tstr_put_lit(zse, "s2_fps")   && zcbor_uint32_put(zse, mst.slot2.fps);
#endif
#if IS_ENABLED(CONFIG_CIDOO_RF24G)
	struct cidoo_rf24g_stats rfst;
	cidoo_rf24g_get_stats(&rfst);
	ok = ok && zcbor_tstr_put_lit(zse, "rf_st")   && zcbor_uint32_put(zse, (uint32_t)rfst.state);
	ok = ok && zcbor_tstr_put_lit(zse, "rf_id")   && zcbor_uint32_put(zse, rfst.dongle_id);
	ok = ok && zcbor_tstr_put_lit(zse, "rf_ok")   && zcbor_uint32_put(zse, rfst.tx_ok);
	ok = ok && zcbor_tstr_put_lit(zse, "rf_fail") && zcbor_uint32_put(zse, rfst.tx_fail);
	ok = ok && zcbor_tstr_put_lit(zse, "rf_ack")  && zcbor_uint32_put(zse, rfst.rx_ack);
	ok = ok && zcbor_tstr_put_lit(zse, "rf_raw")  && zcbor_uint32_put(zse, rfst.rx_raw);
	ok = ok && zcbor_tstr_put_lit(zse, "rf_to")   && zcbor_uint32_put(zse, rfst.rx_to);
	ok = ok && zcbor_tstr_put_lit(zse, "rf_rec")  && zcbor_uint32_put(zse, rfst.recover);
	ok = ok && zcbor_tstr_put_lit(zse, "rf_ch")   && zcbor_uint32_put(zse, rfst.ch_idx);
	ok = ok && zcbor_tstr_put_lit(zse, "rf_leds") && zcbor_uint32_put(zse, rfst.leds);
	ok = ok && zcbor_tstr_put_lit(zse, "rf_rssi") && zcbor_int32_put(zse, (int32_t)rfst.last_rssi);
#endif
	ok = ok && zcbor_tstr_put_lit(zse, "rtc_ok")   && zcbor_uint32_put(zse, rtc_rc == 0 ? 1 : 0);
	if (rtc_rc == 0) {
		ok = ok && zcbor_tstr_put_lit(zse, "vl")   && zcbor_uint32_put(zse, dt.voltage_low ? 1 : 0);
		ok = ok && zcbor_tstr_put_lit(zse, "year") && zcbor_uint32_put(zse, dt.year);
		ok = ok && zcbor_tstr_put_lit(zse, "mon")  && zcbor_uint32_put(zse, dt.month);
		ok = ok && zcbor_tstr_put_lit(zse, "day")  && zcbor_uint32_put(zse, dt.day);
		ok = ok && zcbor_tstr_put_lit(zse, "wday") && zcbor_uint32_put(zse, dt.weekday);
		ok = ok && zcbor_tstr_put_lit(zse, "hour") && zcbor_uint32_put(zse, dt.hour);
		ok = ok && zcbor_tstr_put_lit(zse, "min")  && zcbor_uint32_put(zse, dt.minute);
		ok = ok && zcbor_tstr_put_lit(zse, "sec")  && zcbor_uint32_put(zse, dt.second);
	}

	return ok ? MGMT_ERR_EOK : MGMT_ERR_EMSGSIZE;
}

static int cidoo_mgmt_rtc_set(struct smp_streamer *ctxt)
{
#if IS_ENABLED(CONFIG_CIDOO_RTC)
	zcbor_state_t *zsd = ctxt->reader->zs;
	zcbor_state_t *zse = ctxt->writer->zs;
	uint32_t year = 0, mon = 0, day = 0, wday = 0, hour = 0, min = 0, sec = 0;
	size_t decoded = 0;

	struct zcbor_map_decode_key_val params[] = {
		ZCBOR_MAP_DECODE_KEY_DECODER("year", zcbor_uint32_decode, &year),
		ZCBOR_MAP_DECODE_KEY_DECODER("mon",  zcbor_uint32_decode, &mon),
		ZCBOR_MAP_DECODE_KEY_DECODER("day",  zcbor_uint32_decode, &day),
		ZCBOR_MAP_DECODE_KEY_DECODER("wday", zcbor_uint32_decode, &wday),
		ZCBOR_MAP_DECODE_KEY_DECODER("hour", zcbor_uint32_decode, &hour),
		ZCBOR_MAP_DECODE_KEY_DECODER("min",  zcbor_uint32_decode, &min),
		ZCBOR_MAP_DECODE_KEY_DECODER("sec",  zcbor_uint32_decode, &sec),
	};

	if (zcbor_map_decode_bulk(zsd, params, ARRAY_SIZE(params), &decoded) != 0) {
		return MGMT_ERR_EINVAL;
	}

	struct cidoo_datetime dt = {
		.year = (uint16_t)year,
		.month = (uint8_t)mon,
		.day = (uint8_t)day,
		.weekday = (uint8_t)wday,
		.hour = (uint8_t)hour,
		.minute = (uint8_t)min,
		.second = (uint8_t)sec,
	};

	int rc = cidoo_rtc_set(&dt);
	bool ok = zcbor_tstr_put_lit(zse, "rc") && zcbor_int32_put(zse, rc);

	return ok ? MGMT_ERR_EOK : MGMT_ERR_EMSGSIZE;
#else
	ARG_UNUSED(ctxt);
	return MGMT_ERR_ENOTSUP;
#endif
}

static int cidoo_mgmt_u9_read(struct smp_streamer *ctxt)
{
#if IS_ENABLED(CONFIG_CIDOO_PSPI_MUX)
	zcbor_state_t *zsd = ctxt->reader->zs;
	zcbor_state_t *zse = ctxt->writer->zs;
	uint32_t off = 0, len = 64;
	size_t decoded = 0;

	struct zcbor_map_decode_key_val params[] = {
		ZCBOR_MAP_DECODE_KEY_DECODER("off", zcbor_uint32_decode, &off),
		ZCBOR_MAP_DECODE_KEY_DECODER("len", zcbor_uint32_decode, &len),
	};

	if (zcbor_map_decode_bulk(zsd, params, ARRAY_SIZE(params), &decoded) != 0) {
		return MGMT_ERR_EINVAL;
	}
	if (len == 0 || len > 256U) {
		len = 256U;
	}

	uint8_t buf[256];
	int rc = b91_u9_read(off, buf, len);

	bool ok = zcbor_tstr_put_lit(zse, "rc") && zcbor_int32_put(zse, rc);
	if (rc == 0) {
		ok = ok && zcbor_tstr_put_lit(zse, "data") &&
		     zcbor_bstr_encode_ptr(zse, buf, len);
	}
	return ok ? MGMT_ERR_EOK : MGMT_ERR_EMSGSIZE;
#else
	ARG_UNUSED(ctxt);
	return MGMT_ERR_ENOTSUP;
#endif
}

static int cidoo_mgmt_lcd(struct smp_streamer *ctxt)
{
#if IS_ENABLED(CONFIG_CIDOO_LCD)
	zcbor_state_t *zsd = ctxt->reader->zs;
	zcbor_state_t *zse = ctxt->writer->zs;
	uint32_t op = 2; /* 0=off, 1=on, 2=toggle, 3=cycle, 4=set_mode, 5=replay_boot, 6=set_bri, 7=set_to, 8=set_12h */
	uint32_t mode = 0;
	uint32_t bri = 5;
	uint32_t to = 3;
	uint32_t clk12 = 0;
	size_t decoded = 0;

	struct zcbor_map_decode_key_val params[] = {
		ZCBOR_MAP_DECODE_KEY_DECODER("op",   zcbor_uint32_decode, &op),
		ZCBOR_MAP_DECODE_KEY_DECODER("mode", zcbor_uint32_decode, &mode),
		ZCBOR_MAP_DECODE_KEY_DECODER("bri",  zcbor_uint32_decode, &bri),
		ZCBOR_MAP_DECODE_KEY_DECODER("to",   zcbor_uint32_decode, &to),
		ZCBOR_MAP_DECODE_KEY_DECODER("c12",  zcbor_uint32_decode, &clk12),
	};

	if (zcbor_map_decode_bulk(zsd, params, ARRAY_SIZE(params), &decoded) != 0) {
		return MGMT_ERR_EINVAL;
	}

	switch (op) {
	case 0:
		cidoo_lcd_set_enabled(false);
		break;
	case 1:
		cidoo_lcd_set_enabled(true);
		break;
	case 2:
		cidoo_lcd_toggle();
		break;
	case 3:
		cidoo_lcd_cycle_mode();
		break;
	case 4:
		cidoo_lcd_set_mode((enum cidoo_lcd_mode)mode);
		break;
	case 5:
		cidoo_lcd_replay_boot();
		break;
	case 6:
		cidoo_lcd_set_brightness((uint8_t)bri);
		break;
	case 7:
		cidoo_lcd_set_timeout_idx((uint8_t)to);
		break;
	case 8:
		cidoo_lcd_set_clock_12h(clk12 != 0U);
		break;
	default:
		return MGMT_ERR_EINVAL;
	}

	bool ok = zcbor_tstr_put_lit(zse, "rc") && zcbor_int32_put(zse, 0) &&
		  zcbor_tstr_put_lit(zse, "lcd_mode") &&
		  zcbor_uint32_put(zse, (uint32_t)cidoo_lcd_get_mode()) &&
		  zcbor_tstr_put_lit(zse, "lcd_bri") &&
		  zcbor_uint32_put(zse, (uint32_t)cidoo_lcd_get_brightness()) &&
		  zcbor_tstr_put_lit(zse, "lcd_to") &&
		  zcbor_uint32_put(zse, (uint32_t)cidoo_lcd_get_timeout_idx()) &&
		  zcbor_tstr_put_lit(zse, "lcd_12h") &&
		  zcbor_uint32_put(zse, cidoo_lcd_get_clock_12h() ? 1U : 0U);
	return ok ? MGMT_ERR_EOK : MGMT_ERR_EMSGSIZE;
#else
	ARG_UNUSED(ctxt);
	return MGMT_ERR_ENOTSUP;
#endif
}

static int cidoo_mgmt_u9_erase(struct smp_streamer *ctxt)
{
#if IS_ENABLED(CONFIG_CIDOO_PSPI_MUX)
	zcbor_state_t *zsd = ctxt->reader->zs;
	zcbor_state_t *zse = ctxt->writer->zs;
	uint32_t off = 0;
	size_t decoded = 0;

	struct zcbor_map_decode_key_val params[] = {
		ZCBOR_MAP_DECODE_KEY_DECODER("off", zcbor_uint32_decode, &off),
	};

	if (zcbor_map_decode_bulk(zsd, params, ARRAY_SIZE(params), &decoded) != 0) {
		return MGMT_ERR_EINVAL;
	}

#if IS_ENABLED(CONFIG_CIDOO_LCD)
	cidoo_lcd_notify_u9_activity(2000U);
#endif
	int rc = b91_u9_erase_block_64k(off);
	bool ok = zcbor_tstr_put_lit(zse, "rc") && zcbor_int32_put(zse, rc);
	return ok ? MGMT_ERR_EOK : MGMT_ERR_EMSGSIZE;
#else
	ARG_UNUSED(ctxt);
	return MGMT_ERR_ENOTSUP;
#endif
}

static int cidoo_mgmt_u9_write(struct smp_streamer *ctxt)
{
#if IS_ENABLED(CONFIG_CIDOO_PSPI_MUX)
	zcbor_state_t *zsd = ctxt->reader->zs;
	zcbor_state_t *zse = ctxt->writer->zs;
	uint32_t off = 0;
	struct zcbor_string data = { 0 };
	size_t decoded = 0;

	struct zcbor_map_decode_key_val params[] = {
		ZCBOR_MAP_DECODE_KEY_DECODER("off",  zcbor_uint32_decode, &off),
		ZCBOR_MAP_DECODE_KEY_DECODER("data", zcbor_bstr_decode, &data),
	};

	if (zcbor_map_decode_bulk(zsd, params, ARRAY_SIZE(params), &decoded) != 0 ||
	    data.len == 0 || data.len > 384U) {
		return MGMT_ERR_EINVAL;
	}

#if IS_ENABLED(CONFIG_CIDOO_LCD)
	cidoo_lcd_notify_u9_activity(1500U);
#endif
	int rc = b91_u9_write(off, data.value, data.len);
	bool ok = zcbor_tstr_put_lit(zse, "rc") && zcbor_int32_put(zse, rc);
	return ok ? MGMT_ERR_EOK : MGMT_ERR_EMSGSIZE;
#else
	ARG_UNUSED(ctxt);
	return MGMT_ERR_ENOTSUP;
#endif
}

static int cidoo_mgmt_media_cfg(struct smp_streamer *ctxt)
{
#if IS_ENABLED(CONFIG_CIDOO_LCD)
	zcbor_state_t *zsd = ctxt->reader->zs;
	zcbor_state_t *zse = ctxt->writer->zs;

	uint32_t mode = 0xFFU;
	uint32_t replay = 0U;
	size_t decoded = 0;

	struct zcbor_map_decode_key_val params[] = {
		ZCBOR_MAP_DECODE_KEY_DECODER("mode",   zcbor_uint32_decode, &mode),
		ZCBOR_MAP_DECODE_KEY_DECODER("replay", zcbor_uint32_decode, &replay),
	};

	if (zcbor_map_decode_bulk(zsd, params, ARRAY_SIZE(params), &decoded) != 0) {
		return MGMT_ERR_EINVAL;
	}

	/* Clear upload pause immediately and rescan U9 CMED partition headers */
	cidoo_lcd_notify_u9_activity(0U);
	cidoo_lcd_rescan_media();
	if (mode < CIDOO_LCD_MODE_COUNT) {
		cidoo_lcd_set_mode((enum cidoo_lcd_mode)mode);
	}
	if (replay != 0U) {
		cidoo_lcd_replay_boot();
	}

	bool ok = zcbor_tstr_put_lit(zse, "rc") && zcbor_int32_put(zse, 0);
	return ok ? MGMT_ERR_EOK : MGMT_ERR_EMSGSIZE;
#else
	ARG_UNUSED(ctxt);
	return MGMT_ERR_ENOTSUP;
#endif
}

static int cidoo_mgmt_rf_pair(struct smp_streamer *ctxt)
{
#if IS_ENABLED(CONFIG_CIDOO_RF24G)
	zcbor_state_t *zse = ctxt->writer->zs;

	cidoo_rf24g_start_pairing();
	bool ok = zcbor_tstr_put_lit(zse, "rc") && zcbor_int32_put(zse, 0);
	return ok ? MGMT_ERR_EOK : MGMT_ERR_EMSGSIZE;
#else
	ARG_UNUSED(ctxt);
	return MGMT_ERR_ENOTSUP;
#endif
}

static int cidoo_mgmt_sleep(struct smp_streamer *ctxt)
{
#if IS_ENABLED(CONFIG_CIDOO_HW)
	zcbor_state_t *zsd = ctxt->reader->zs;
	zcbor_state_t *zse = ctxt->writer->zs;
	uint32_t op = 0; /* 0 = set_timeout (to=0..5), 1 = sleep_now */
	uint32_t to = 1;
	size_t decoded = 0;

	struct zcbor_map_decode_key_val params[] = {
		ZCBOR_MAP_DECODE_KEY_DECODER("op", zcbor_uint32_decode, &op),
		ZCBOR_MAP_DECODE_KEY_DECODER("to", zcbor_uint32_decode, &to),
	};

	if (zcbor_map_decode_bulk(zsd, params, ARRAY_SIZE(params), &decoded) != 0) {
		return MGMT_ERR_EINVAL;
	}

	if (op == 1U) {
#if IS_ENABLED(CONFIG_RAINY75_SLEEP)
		cidoo_sleep_trigger_now();
#endif
	} else {
		cidoo_hw_set_sleep_timeout_idx((uint8_t)to);
	}

	bool ok = zcbor_tstr_put_lit(zse, "rc") && zcbor_int32_put(zse, 0) &&
		  zcbor_tstr_put_lit(zse, "sleep_to") &&
		  zcbor_uint32_put(zse, (uint32_t)cidoo_hw_get_sleep_timeout_idx());
	return ok ? MGMT_ERR_EOK : MGMT_ERR_EMSGSIZE;
#else
	ARG_UNUSED(ctxt);
	return MGMT_ERR_ENOTSUP;
#endif
}

static const struct mgmt_handler cidoo_mgmt_handlers[] = {
	[CIDOO_MGMT_ID_STATUS]   = { .mh_read  = cidoo_mgmt_status },
	[CIDOO_MGMT_ID_RTC_SET]  = { .mh_write = cidoo_mgmt_rtc_set },
	[CIDOO_MGMT_ID_U9_READ]  = { .mh_read  = cidoo_mgmt_u9_read },
	[CIDOO_MGMT_ID_LCD]      = { .mh_write = cidoo_mgmt_lcd },
	[CIDOO_MGMT_ID_U9_ERASE] = { .mh_write = cidoo_mgmt_u9_erase },
	[CIDOO_MGMT_ID_U9_WRITE] = { .mh_write = cidoo_mgmt_u9_write },
	[CIDOO_MGMT_ID_MEDIA]    = { .mh_write = cidoo_mgmt_media_cfg },
	[CIDOO_MGMT_ID_RF_PAIR]  = { .mh_write = cidoo_mgmt_rf_pair },
	[CIDOO_MGMT_ID_SLEEP]    = { .mh_write = cidoo_mgmt_sleep },
};

static struct mgmt_group cidoo_mgmt_group = {
	.mg_handlers = cidoo_mgmt_handlers,
	.mg_handlers_count = ARRAY_SIZE(cidoo_mgmt_handlers),
	.mg_group_id = CIDOO_MGMT_GROUP_ID,
};

static void cidoo_mgmt_register(void)
{
	mgmt_register_group(&cidoo_mgmt_group);
	LOG_INF("cidoo_mgmt registered (group %d)", CIDOO_MGMT_GROUP_ID);
}

MCUMGR_HANDLER_DEFINE(cidoo_mgmt, cidoo_mgmt_register);
