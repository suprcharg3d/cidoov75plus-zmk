/*
 * Copyright (c) 2025 scholzri
 * Copyright (c) 2026 CIDOO V75 Plus ZMK Port
 * SPDX-License-Identifier: Apache-2.0
 *
 * Telink B91 SAR ADC battery voltage sensor with factory calibration.
 *
 * Reads battery voltage via the B91's 10-channel SAR ADC through a resistor
 * divider (PD1 = ch 0x0A on CIDOO V75 Plus). Applies factory two-point /
 * single-point calibration from internal flash 0xFE0C0..0xFE0C6 (XIP
 * 0x200FE0C0) and 8-sample trimmed median-4 averaging matching stock firmware.
 */

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/util.h>

LOG_MODULE_REGISTER(bat_b91_adc, LOG_LEVEL_INF);

#define DT_DRV_COMPAT telink_b91_battery_adc

/* ========================================================================
 * Analog register access (serial interface)
 * ======================================================================== */

#define ANA_ADDR_REG    0x80140180UL
#define ANA_CTRL_REG    0x80140182UL
#define ANA_LEN_REG     0x80140183UL
#define ANA_DATA_REG    0x80140184UL
#define ANA_CTRL_RW     BIT(5)  /* 1=write, 0=read */
#define ANA_CTRL_CYC    BIT(6)  /* cycle/trigger */
#define ANA_CTRL_BUSY   BIT(7)  /* busy status */
#define ANA_BUF_CNT_REG 0x80140188UL
#define ANA_TX_BUFCNT   0xF0    /* bits 4-7: TX buffer count */

/* Digital reset register RST3 (bit 6 = SARADC reset) */
#define REG_RST3        0x801401E3UL

/* Port D registers for configuring PD1 as pure analog input (IE is analog 0xC0) */
#define GPIO_PD_OEN     0x8014031AUL
#define GPIO_PD_OUT     0x8014031BUL
#define GPIO_PD_GPIO    0x8014031EUL
#define AREG_GPIO_PD_IE 0xC0

/* Factory calibration sector in internal 1 MB flash (XIP mapped) */
#define FLASH_ADC_CAL_XIP_ADDR 0x200FE0C0UL

#define ADC_SAMPLES     8

static uint16_t cal_vref_mv = 1175;
static int8_t cal_offset_mv;

static void ana_wait(void)
{
	while (sys_read8(ANA_CTRL_REG) & ANA_CTRL_BUSY) {
	}
}

static void ana_wait_txbuf(void)
{
	while (!(sys_read8(ANA_BUF_CNT_REG) & ANA_TX_BUFCNT)) {
	}
}

static uint8_t ana_read(uint8_t addr)
{
	unsigned int key = irq_lock();

	sys_write8(addr, ANA_ADDR_REG);
	sys_write8(1, ANA_LEN_REG);
	sys_write8(ANA_CTRL_CYC, ANA_CTRL_REG);
	ana_wait();
	uint8_t val = sys_read8(ANA_DATA_REG);

	irq_unlock(key);
	return val;
}

static void ana_write(uint8_t addr, uint8_t data)
{
	unsigned int key = irq_lock();

	sys_write8(addr, ANA_ADDR_REG);
	sys_write8(data, ANA_DATA_REG);
	ana_wait_txbuf();
	sys_write8(ANA_CTRL_CYC | ANA_CTRL_RW, ANA_CTRL_REG);
	ana_wait();
	sys_write8(0, ANA_CTRL_REG);

	irq_unlock(key);
}

/* ========================================================================
 * Load Telink B91 factory ADC calibration (0xFE0C0..0xFE0C6)
 *
 * Verified verbatim from CIDOO V75 Plus stock firmware (0x2D08, 0x4C5C):
 *  - Two-point (0xFE0C4..0xFE0C6): if b[4] != 0xFF and u16(b[5..6]) != 0xFFFF:
 *      vref_mv   = 1000 + (b[5] | (b[6] << 8))
 *      offset_mv = (int8_t)(b[4] - 20)
 *  - Single-point fallback (0xFE0C0..0xFE0C1): if u16(b[0..1]) != 0xFFFF:
 *      vref_mv   = 920 + b[0] + b[1]
 *      offset_mv = 0
 *  - Default: vref_mv = 1175, offset_mv = 0
 * ======================================================================== */

static void adc_load_factory_cal(void)
{
	const volatile uint8_t *cal = (const volatile uint8_t *)FLASH_ADC_CAL_XIP_ADDR;
	uint8_t b[7];

	for (int i = 0; i < 7; i++) {
		b[i] = cal[i];
	}

	uint16_t tp_vref = (uint16_t)b[5] | ((uint16_t)b[6] << 8);
	uint16_t sp_vref = (uint16_t)b[0] | ((uint16_t)b[1] << 8);

	if (b[4] != 0xFF && tp_vref != 0xFFFF && tp_vref <= 400) {
		cal_vref_mv = 1000 + tp_vref;
		cal_offset_mv = (int8_t)((int)b[4] - 20);
		LOG_INF("ADC factory 2-point cal: vref=%u mV, offset=%d mV",
			cal_vref_mv, cal_offset_mv);
	} else if (sp_vref != 0xFFFF) {
		uint16_t v = 920 + b[0] + b[1];
		if (v >= 950 && v <= 1400) {
			cal_vref_mv = v;
			cal_offset_mv = 0;
			LOG_INF("ADC factory 1-point cal: vref=%u mV", cal_vref_mv);
		}
	} else {
		LOG_INF("ADC default cal: vref=%u mV, offset=0 mV", cal_vref_mv);
	}
}

/* ========================================================================
 * SAR ADC initialization (matches stock 0x00003314 + datasheet Section 11.4)
 * ======================================================================== */

static void adc_init(uint8_t channel_code)
{
	/* Power off ADC */
	ana_write(0xFC, ana_read(0xFC) | BIT(5));

	/* Reset SARADC block (RST3 = 0x801401E3, bit 6) */
	sys_write8(sys_read8(REG_RST3) & ~BIT(6), REG_RST3);
	sys_write8(sys_read8(REG_RST3) | BIT(6), REG_RST3);

	/* Enable 24MHz clock to SAR ADC */
	ana_write(0x82, ana_read(0x82) | BIT(6));

	/* Clock divider: 24MHz/(5+1) = 4 MHz ADC clock */
	ana_write(0xF4, 5);

	/* Vref = 1.2V */
	ana_write(0xEA, 0x02);

	/* Vref buffer bias 150% + comparator bias 100% (0x3D), prescale 1/4 (0x80) */
	ana_write(0xFA, (ana_read(0xFA) & 0xC0) | 0x3D);
	ana_write(0xFA, (ana_read(0xFA) & 0x3F) | 0x80);

	/* Capture timing: r_max_mc = 240, r_max_s = 10 */
	ana_write(0xEF, 0xF0);
	ana_write(0xF1, 0x0A);

	/* Sampling cycles: 6 cycles */
	ana_write(0xEE, 0x01);

	/* Resolution: 14-bit + differential mode */
	ana_write(0xEC, (ana_read(0xEC) & 0xFC) | 0x03);
	ana_write(0xEC, ana_read(0xEC) | BIT(6));

	/* Enable Misc channel, max state index = 2 */
	ana_write(0xF2, 0x24);

	/* Clear extra misc control bits */
	ana_write(0xF9, ana_read(0xF9) & 0xF3);

	/* Configure PD1 (ch 0x0A) as pure analog input (disable digital IE & OEN) */
	if (channel_code == 0x0A) {
		sys_write8(sys_read8(GPIO_PD_GPIO) | BIT(1), GPIO_PD_GPIO);
		sys_write8(sys_read8(GPIO_PD_OEN) | BIT(1), GPIO_PD_OEN);
		sys_write8(sys_read8(GPIO_PD_OUT) & ~BIT(1), GPIO_PD_OUT);
		ana_write(AREG_GPIO_PD_IE, ana_read(AREG_GPIO_PD_IE) & ~BIT(1));
	}

	/* Power on ADC */
	ana_write(0xFC, ana_read(0xFC) & ~BIT(5));

	/* Wait for ADC reference & PD1 divider to stabilize */
	k_busy_wait(3000);
}

/* ========================================================================
 * Read ADC channel with 8-sample trimmed median-4 average
 * ======================================================================== */

static uint16_t adc_read_raw_once(void)
{
	k_busy_wait(200);

	/* Lock ADC output register */
	ana_write(0xF3, ana_read(0xF3) | BIT(0));

	/* Read 16-bit result */
	uint16_t code = ana_read(0xF7) | ((uint16_t)ana_read(0xF8) << 8);

	/* Unlock */
	ana_write(0xF3, ana_read(0xF3) & ~BIT(0));

	/* Discard negative values (bit 13 = sign) */
	if (code & BIT(13)) {
		return 0;
	}
	return code & 0x1FFF;
}

static int adc_read_channel_mv(uint8_t channel_code)
{
	uint16_t samples[ADC_SAMPLES];

	/* Set input: positive = channel, negative = GND (0xF) */
	ana_write(0xEB, (channel_code << 4) | 0x0F);

	/* Discard two warmup conversions after mux settle */
	(void)adc_read_raw_once();
	(void)adc_read_raw_once();

	for (int i = 0; i < ADC_SAMPLES; i++) {
		samples[i] = adc_read_raw_once();
	}

	/* Insertion sort ascending */
	for (int i = 1; i < ADC_SAMPLES; i++) {
		uint16_t v = samples[i];
		int j = i - 1;

		while (j >= 0 && samples[j] > v) {
			samples[j + 1] = samples[j];
			j--;
		}
		samples[j + 1] = v;
	}

	/* Average middle 4 samples (drop 2 lowest and 2 highest) */
	uint32_t avg = ((uint32_t)samples[2] + samples[3] + samples[4] + samples[5]) >> 2;

	/* v_pin_mV = ((raw * 4 * cal_vref_mv) >> 13) + cal_offset_mv */
	int mv = (int)(((avg * 4U * cal_vref_mv) >> 13)) + (int)cal_offset_mv;

	return (mv > 0) ? mv : 0;
}

/* ========================================================================
 * Battery sensor driver (Zephyr sensor API)
 * ======================================================================== */

struct b91_battery_config {
	uint8_t adc_channel;
	uint16_t div_num;
	uint16_t div_den;
	uint16_t full_mv;
	uint16_t empty_mv;
};

struct b91_battery_data {
	int voltage_mv;
	int state_of_charge;
};

static int b91_battery_sample_fetch(const struct device *dev,
				    enum sensor_channel chan)
{
	const struct b91_battery_config *cfg = dev->config;
	struct b91_battery_data *data = dev->data;

	if (chan != SENSOR_CHAN_ALL &&
	    chan != SENSOR_CHAN_GAUGE_VOLTAGE &&
	    chan != SENSOR_CHAN_GAUGE_STATE_OF_CHARGE) {
		return -ENOTSUP;
	}

	int pin_mv = adc_read_channel_mv(cfg->adc_channel);

	/* Undo voltage divider: battery_mv = pin_mv x den / num */
	data->voltage_mv = pin_mv * cfg->div_den / cfg->div_num;

	/* Linear percentage */
	int range = cfg->full_mv - cfg->empty_mv;
	if (range <= 0) {
		data->state_of_charge = 0;
	} else {
		data->state_of_charge = (data->voltage_mv - cfg->empty_mv) * 100 / range;
		data->state_of_charge = CLAMP(data->state_of_charge, 0, 100);
	}

	LOG_DBG("Battery: %d mV (%d%%)", data->voltage_mv, data->state_of_charge);
	return 0;
}

static int b91_battery_channel_get(const struct device *dev,
				   enum sensor_channel chan,
				   struct sensor_value *val)
{
	struct b91_battery_data *data = dev->data;

	switch (chan) {
	case SENSOR_CHAN_GAUGE_VOLTAGE:
		val->val1 = data->voltage_mv / 1000;
		val->val2 = (data->voltage_mv % 1000) * 1000;
		return 0;
	case SENSOR_CHAN_GAUGE_STATE_OF_CHARGE:
		val->val1 = data->state_of_charge;
		val->val2 = 0;
		return 0;
	default:
		return -ENOTSUP;
	}
}

static int b91_battery_init(const struct device *dev)
{
	const struct b91_battery_config *cfg = dev->config;

	adc_load_factory_cal();
	adc_init(cfg->adc_channel);

	/* Take an initial sample for boot diagnostics */
	struct b91_battery_data *data = dev->data;

	if (b91_battery_sample_fetch(dev, SENSOR_CHAN_ALL) == 0) {
		LOG_INF("Battery sensor: ch 0x%x, div %d/%d, range %d-%d mV -> %d mV (%d%%)",
			cfg->adc_channel, cfg->div_num, cfg->div_den,
			cfg->empty_mv, cfg->full_mv,
			data->voltage_mv, data->state_of_charge);
	}

	return 0;
}

static DEVICE_API(sensor, b91_battery_api) = {
	.sample_fetch = b91_battery_sample_fetch,
	.channel_get = b91_battery_channel_get,
};

#define B91_BATTERY_INIT(inst)                                              \
	static const struct b91_battery_config b91_bat_cfg_##inst = {           \
		.adc_channel = DT_INST_PROP(inst, adc_channel),                     \
		.div_num = DT_INST_PROP(inst, divider_numerator),                   \
		.div_den = DT_INST_PROP(inst, divider_denominator),                 \
		.full_mv = DT_INST_PROP(inst, full_mv),                             \
		.empty_mv = DT_INST_PROP(inst, empty_mv),                           \
	};                                                                      \
	static struct b91_battery_data b91_bat_data_##inst;                     \
	DEVICE_DT_INST_DEFINE(inst, b91_battery_init, NULL,                     \
			      &b91_bat_data_##inst, &b91_bat_cfg_##inst,        \
			      POST_KERNEL,                                      \
			      CONFIG_SENSOR_INIT_PRIORITY,                      \
			      &b91_battery_api);

DT_INST_FOREACH_STATUS_OKAY(B91_BATTERY_INIT)
