/*
 * Copyright (c) 2026 CIDOO V75 Plus ZMK Port
 * SPDX-License-Identifier: Apache-2.0
 *
 * Strip-buffered 240x135 ST7789V IPS TFT LCD driver + live ZMK Dashboard UI.
 *
 * Hardware (verified verbatim from stock firmware 0x0000422C-0x00004A60):
 *   - Shared PSPI (PB5=CLK, PB7=MOSI) arbitrated via b91_pspi_mux
 *   - PD0 = CS# (active-LOW), PE2 = DC (0=Cmd, 1=Data)
 *   - PE3 = RST (inverted via board transistor: LOW 20ms -> HIGH 20ms -> LOW 120ms)
 *   - PE1 = BL  (active-HIGH backlight enable)
 *   - PC2 = 3.3V peripheral rail MOSFET (managed via b91_pspi_rail_acquire/release)
 *   - GRAM offsets: CASET +40, RASET +52 (240x135 window inside 320x240 GRAM)
 *
 * Memory:
 *   - Single 240 x 15 x 2 = 7,200 B strip buffer (9 strips per full screen)
 *   - Dedicated low-priority render thread so kscan/USB/BLE are never delayed
 */

#include <stdio.h>
#include <string.h>
#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>
#include <zephyr/sys/byteorder.h>

#include <zmk/battery.h>
#include <zmk/ble.h>
#include <zmk/endpoints.h>
#include <zmk/event_manager.h>
#include <zmk/events/battery_state_changed.h>
#include <zmk/events/ble_active_profile_changed.h>
#include <zmk/events/endpoint_changed.h>
#include <zmk/events/hid_indicators_changed.h>
#include <zmk/events/layer_state_changed.h>
#include <zmk/events/position_state_changed.h>
#include <zmk/hid_indicators.h>
#include <zmk/keymap.h>
#if IS_ENABLED(CONFIG_ZMK_WPM)
#include <zmk/wpm.h>
#endif
#if IS_ENABLED(CONFIG_ZMK_STUDIO)
#include <zmk/studio/core.h>
#endif

#include "clock.h"
#include "pwm.h"
#include "b91_pspi_mux.h"
#if IS_ENABLED(CONFIG_BT_HCI_B91)
#include "b91_bt.h"
#endif
#include "cidoo_hw.h"
#include "cidoo_lcd.h"
#include "cidoo_rf24g.h"
#include "cidoo_rtc.h"

LOG_MODULE_REGISTER(cidoo_lcd, LOG_LEVEL_INF);

#define LCD_BL_PIN             1  /* PE1 */
#define LCD_DC_PIN             2  /* PE2 */
#define LCD_RST_PIN            3  /* PE3 */

#define LCD_X_OFF              40U
#define LCD_Y_OFF              52U
#define LCD_NUM_STRIPS         (CIDOO_LCD_H / CIDOO_LCD_STRIP_H) /* 9 */

#define WPM_SHOW_HOLD_MS       5000LL    /* Return to clock 5 s after typing stops */
#define TOAST_SHOW_MS          2000LL    /* Show brightness/timeout toast for 2 s */
#define LCD_BRI_MIN            1U
#define LCD_BRI_MAX            5U
#define LCD_PWM_PERIOD         2000U     /* 1.0 MHz PWM tick / 2000 = 500 Hz */
#define LCD_TO_DEFAULT_IDX     3U        /* 5 min default */

/* Configurable screen idle timeout table (ms; 0 = Never turn off while awake) */
static const int64_t lcd_timeout_ms_tbl[CIDOO_LCD_TIMEOUT_COUNT] = {
	30000LL,   /* 0: 30 s */
	60000LL,   /* 1: 1 min */
	120000LL,  /* 2: 2 min */
	300000LL,  /* 3: 5 min */
	600000LL,  /* 4: 10 min */
	0LL,       /* 5: Never */
};

static const char *const lcd_timeout_labels[CIDOO_LCD_TIMEOUT_COUNT] = {
	"30 SEC", "1 MIN", "2 MIN", "5 MIN", "10 MIN", "NEVER"
};

static const char *const sleep_timeout_labels[CIDOO_SLEEP_TO_COUNT] = {
	"5 MIN", "15 MIN", "30 MIN", "60 MIN", "120 MIN", "NEVER"
};

/* RGB565 helper -> big-endian wire order stored directly in strip_buf */
#define RGB565(r, g, b) ((uint16_t)( \
	((((uint16_t)(r) & 0xF8U) << 8) | \
	 (((uint16_t)(g) & 0xFCU) << 3) | \
	 (((uint16_t)(b) & 0xF8U) >> 3))))
#define BE565(c) ((uint16_t)(((c) >> 8) | (((c) & 0xFFU) << 8)))

#include "cidoo_bongo_art.h"

/* Color palette (sleek dark slate + crisp IPS accents) */
#define COL_BG          BE565(RGB565(14, 18, 28))
#define COL_BAR_BG      BE565(RGB565(22, 28, 44))
#define COL_DIVIDER     BE565(RGB565(40, 180, 220))
#define COL_WHITE       BE565(RGB565(245, 248, 255))
#define COL_MUTED       BE565(RGB565(120, 134, 160))
#define COL_DIM         BE565(RGB565(52, 62, 84))
#define COL_CYAN        BE565(RGB565(32, 210, 245))
#define COL_CYAN_DARK   BE565(RGB565(14, 92, 128))
#define COL_GREEN       BE565(RGB565(40, 220, 120))
#define COL_GREEN_DARK  BE565(RGB565(18, 96, 56))
#define COL_AMBER       BE565(RGB565(250, 175, 32))
#define COL_AMBER_DARK  BE565(RGB565(112, 72, 12))
#define COL_YELLOW      BE565(RGB565(255, 224, 32))
#define COL_RED         BE565(RGB565(240, 68, 76))
#define COL_RED_DARK    BE565(RGB565(108, 28, 34))
#define COL_VIOLET      BE565(RGB565(168, 96, 250))
#define COL_BLUE        BE565(RGB565(56, 148, 255))
#define COL_PINK        BE565(RGB565(255, 132, 168))
#define COL_INK         BE565(RGB565(10, 12, 20))
#define COL_DESK        BE565(RGB565(74, 92, 126))

/* ========================================================================== *
 * Compact 5x7 uppercase ASCII bitmap font (0x20..0x5F, 5 column bytes/char)
 * Each byte is 1 column (bit 0 = top row, bit 6 = bottom row). 320 B ROM.
 * ========================================================================== */
static const uint8_t font5x7[64][5] = {
	{0x00,0x00,0x00,0x00,0x00}, /* ' ' 0x20 */
	{0x00,0x00,0x5F,0x00,0x00}, /* '!' */
	{0x00,0x07,0x00,0x07,0x00}, /* '"' */
	{0x14,0x7F,0x14,0x7F,0x14}, /* '#' */
	{0x24,0x2A,0x7F,0x2A,0x12}, /* '$' */
	{0x23,0x13,0x08,0x64,0x62}, /* '%' */
	{0x36,0x49,0x55,0x22,0x50}, /* '&' */
	{0x00,0x05,0x03,0x00,0x00}, /* ''' */
	{0x00,0x1C,0x22,0x41,0x00}, /* '(' */
	{0x00,0x41,0x22,0x1C,0x00}, /* ')' */
	{0x14,0x08,0x3E,0x08,0x14}, /* '*' */
	{0x08,0x08,0x3E,0x08,0x08}, /* '+' */
	{0x00,0x50,0x30,0x00,0x00}, /* ',' */
	{0x08,0x08,0x08,0x08,0x08}, /* '-' */
	{0x00,0x60,0x60,0x00,0x00}, /* '.' */
	{0x20,0x10,0x08,0x04,0x02}, /* '/' */
	{0x3E,0x51,0x49,0x45,0x3E}, /* '0' 0x30 */
	{0x00,0x42,0x7F,0x40,0x00}, /* '1' */
	{0x42,0x61,0x51,0x49,0x46}, /* '2' */
	{0x21,0x41,0x45,0x4B,0x31}, /* '3' */
	{0x18,0x14,0x12,0x7F,0x10}, /* '4' */
	{0x27,0x45,0x45,0x45,0x39}, /* '5' */
	{0x3C,0x4A,0x49,0x49,0x30}, /* '6' */
	{0x01,0x71,0x09,0x05,0x03}, /* '7' */
	{0x36,0x49,0x49,0x49,0x36}, /* '8' */
	{0x06,0x49,0x49,0x29,0x1E}, /* '9' */
	{0x00,0x36,0x36,0x00,0x00}, /* ':' */
	{0x00,0x56,0x36,0x00,0x00}, /* ';' */
	{0x08,0x14,0x22,0x41,0x00}, /* '<' */
	{0x14,0x14,0x14,0x14,0x14}, /* '=' */
	{0x00,0x41,0x22,0x14,0x08}, /* '>' */
	{0x02,0x01,0x51,0x09,0x06}, /* '?' */
	{0x32,0x49,0x79,0x41,0x3E}, /* '@' 0x40 */
	{0x7E,0x11,0x11,0x11,0x7E}, /* 'A' */
	{0x7F,0x49,0x49,0x49,0x36}, /* 'B' */
	{0x3E,0x41,0x41,0x41,0x22}, /* 'C' */
	{0x7F,0x41,0x41,0x22,0x1C}, /* 'D' */
	{0x7F,0x49,0x49,0x49,0x41}, /* 'E' */
	{0x7F,0x09,0x09,0x09,0x01}, /* 'F' */
	{0x3E,0x41,0x49,0x49,0x7A}, /* 'G' */
	{0x7F,0x08,0x08,0x08,0x7F}, /* 'H' */
	{0x00,0x41,0x7F,0x41,0x00}, /* 'I' */
	{0x20,0x40,0x41,0x3F,0x01}, /* 'J' */
	{0x7F,0x08,0x14,0x22,0x41}, /* 'K' */
	{0x7F,0x40,0x40,0x40,0x40}, /* 'L' */
	{0x7F,0x02,0x0C,0x02,0x7F}, /* 'M' */
	{0x7F,0x04,0x08,0x10,0x7F}, /* 'N' */
	{0x3E,0x41,0x41,0x41,0x3E}, /* 'O' */
	{0x7F,0x09,0x09,0x09,0x06}, /* 'P' 0x50 */
	{0x3E,0x41,0x51,0x21,0x5E}, /* 'Q' */
	{0x7F,0x09,0x19,0x29,0x46}, /* 'R' */
	{0x46,0x49,0x49,0x49,0x31}, /* 'S' */
	{0x01,0x01,0x7F,0x01,0x01}, /* 'T' */
	{0x3F,0x40,0x40,0x40,0x3F}, /* 'U' */
	{0x1F,0x20,0x40,0x20,0x1F}, /* 'V' */
	{0x3F,0x40,0x38,0x40,0x3F}, /* 'W' */
	{0x63,0x14,0x08,0x14,0x63}, /* 'X' */
	{0x07,0x08,0x70,0x08,0x07}, /* 'Y' */
	{0x61,0x51,0x49,0x45,0x43}, /* 'Z' */
	{0x00,0x7F,0x41,0x41,0x00}, /* '[' */
	{0x02,0x04,0x08,0x10,0x20}, /* '\' */
	{0x00,0x41,0x41,0x7F,0x00}, /* ']' */
	{0x04,0x02,0x01,0x02,0x04}, /* '^' */
	{0x40,0x40,0x40,0x40,0x40}, /* '_' */
};

static const char *const wday_names[7] = {
	"SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT"
};
static const char *const mon_names[12] = {
	"JAN", "FEB", "MAR", "APR", "MAY", "JUN",
	"JUL", "AUG", "SEP", "OCT", "NOV", "DEC"
};

/* ========================================================================== *
 * State, Strip Buffer (7,200 B) & PAL8 Palette Buffer (512 B)
 * ========================================================================== */
static uint16_t strip_buf[CIDOO_LCD_STRIP_PX] __aligned(4);
static uint16_t pal_buf[256] __aligned(4);

static const struct device *gpioe;
static K_SEM_DEFINE(lcd_wake_sem, 0, 1);
static K_MUTEX_DEFINE(media_lock);

static volatile bool user_enabled = true;
static volatile uint8_t lcd_brightness = LCD_BRI_MAX; /* 1..5 */
static volatile uint8_t lcd_timeout_idx = LCD_TO_DEFAULT_IDX; /* 0..5 */
static volatile bool lcd_clock_12h;
static volatile uint8_t sleep_toast_idx = 1U;
static volatile bool show_sleeping_screen;
static volatile uint8_t sleeping_countdown;
static volatile uint32_t key_tap_count;
static bool pwm1_inited;
static volatile bool hw_awake;
static volatile bool backlight_on;
static volatile bool first_frame_lit;
static volatile int64_t last_activity_ms;
static volatile int64_t last_key_ms;
static volatile int64_t bri_toast_until_ms;
static volatile int64_t to_toast_until_ms;
static volatile int64_t clk_toast_until_ms;
static volatile int64_t sleep_toast_until_ms;
static volatile int64_t u9_pause_until_ms;
static volatile bool force_full_redraw = true;
static volatile bool play_boot_anim = true;
static volatile bool need_media_scan = true;

static struct cidoo_media_status media_st = {
	.mode = CIDOO_LCD_MODE_DASHBOARD,
};

static uint16_t media_cur_frame;
static bool media_static_drawn;
static uint8_t last_rendered_mode = 0xFFU;
static int64_t anim_epoch_ms;
static uint32_t anim_tick;

static __attribute__((section(".ram_code"), noinline))
void ram_pal8_expand(uint16_t *dst, const uint8_t *src,
		     const uint16_t *pal, size_t count)
{
	/* Safe in-place expansion when src == ((uint8_t *)dst) + 3600 and count == 3600:
	 * read index (3600 + i) is always strictly >= write bytes (2*i .. 2*i + 1). */
	for (size_t i = 0; i < count; i++) {
		dst[i] = pal[src[i]];
	}
}

struct lcd_snapshot {
	enum zmk_transport transport;
	enum cidoo_mode hw_mode;
	uint8_t rf24g_state;
	uint8_t ble_idx;
	bool ble_conn[3];
	bool ble_open[3];
	bool passkey;
	uint8_t layer_idx;
	char layer_name[10];
	uint8_t hid_leds; /* BIT(0)=Num, BIT(1)=Caps, BIT(2)=Scroll */
	bool caps_word;   /* ZMK Caps Word active */
	int8_t rssi;      /* Live RSSI in dBm (<0 when connected, 0 otherwise) */
	bool studio_unlocked;
	bool vbus;
	enum cidoo_charge_state chg;
	uint8_t bat_pct;
	uint16_t bat_mv;
	bool rtc_ok;
	struct cidoo_datetime dt;
	bool show_wpm;
	uint16_t wpm;
	uint8_t bongo_frame; /* 0=idle paws up, 1=left paw tap, 2=right paw tap */
	bool clock_12h;
	bool show_bri_toast;
	uint8_t bri_level;
	bool show_to_toast;
	uint8_t to_idx;
	bool show_clk_toast;
	bool show_sleep_toast;
	uint8_t sleep_to_idx;
	bool sleeping_now;
	uint8_t sleep_sec;
};

static struct lcd_snapshot prev_snap;
static bool have_prev_snap;

/* ========================================================================== *
 * Low-level ST7789V SPI primitives (arbitrated via b91_pspi_mux)
 * ========================================================================== */
static void lcd_send_cmd(uint8_t cmd, const uint8_t *data, size_t len)
{
	/* clk_div = 0 -> fastest PSPI clock (24 MHz / 2 = 12 MHz or HCLK/2) */
	b91_pspi_acquire(0);

	gpio_pin_set_raw(gpioe, LCD_DC_PIN, 0); /* Command */
	b91_pspi_cs_set(B91_PSPI_TARGET_LCD, true);
	b91_pspi_write(&cmd, 1);

	if (data && len > 0) {
		gpio_pin_set_raw(gpioe, LCD_DC_PIN, 1); /* Data */
		b91_pspi_write(data, len);
	}

	b91_pspi_cs_set(B91_PSPI_TARGET_LCD, false);
	b91_pspi_release();
}

void cidoo_lcd_blit_rect(uint16_t x0, uint16_t y0, uint16_t w, uint16_t h,
			 const uint8_t *rgb565_be)
{
	if (w == 0 || h == 0 || !rgb565_be) {
		return;
	}

	uint16_t xs = x0 + LCD_X_OFF;
	uint16_t xe = x0 + w - 1U + LCD_X_OFF;
	uint16_t ys = y0 + LCD_Y_OFF;
	uint16_t ye = y0 + h - 1U + LCD_Y_OFF;

	uint8_t caset[4] = { xs >> 8, xs & 0xFF, xe >> 8, xe & 0xFF };
	uint8_t raset[4] = { ys >> 8, ys & 0xFF, ye >> 8, ye & 0xFF };
	uint8_t cmd;

	b91_pspi_acquire(B91_PSPI_CLK_24MHZ);
	b91_pspi_cs_set(B91_PSPI_TARGET_LCD, true);

	cmd = 0x2A;
	gpio_pin_set_raw(gpioe, LCD_DC_PIN, 0);
	b91_pspi_write(&cmd, 1);
	gpio_pin_set_raw(gpioe, LCD_DC_PIN, 1);
	b91_pspi_write(caset, 4);

	cmd = 0x2B;
	gpio_pin_set_raw(gpioe, LCD_DC_PIN, 0);
	b91_pspi_write(&cmd, 1);
	gpio_pin_set_raw(gpioe, LCD_DC_PIN, 1);
	b91_pspi_write(raset, 4);

	cmd = 0x2C;
	gpio_pin_set_raw(gpioe, LCD_DC_PIN, 0);
	b91_pspi_write(&cmd, 1);
	gpio_pin_set_raw(gpioe, LCD_DC_PIN, 1);
	b91_pspi_write(rgb565_be, (size_t)w * (size_t)h * 2U);

	b91_pspi_cs_set(B91_PSPI_TARGET_LCD, false);
	b91_pspi_release();
}

static void lcd_hw_power_on(void)
{
	if (hw_awake) {
		return;
	}

	/* Acquire 3.3V peripheral rail (PC2=HIGH, CS# HIGH) */
	b91_pspi_rail_acquire();

	/* Keep backlight OFF during init to prevent white flash */
	pwm_stop(PWM1_ID);
	gpio_function_en(GPIO_PE1);
	gpio_pin_configure(gpioe, LCD_BL_PIN, GPIO_OUTPUT_LOW);
	gpio_pin_configure(gpioe, LCD_DC_PIN, GPIO_OUTPUT_LOW);
	gpio_pin_configure(gpioe, LCD_RST_PIN, GPIO_OUTPUT_LOW);

	/* Stock inverted hardware reset pulse (0x0000422C): LOW 20ms -> HIGH 20ms -> LOW 120ms */
	k_msleep(20);
	gpio_pin_set_raw(gpioe, LCD_RST_PIN, 1);
	k_msleep(20);
	gpio_pin_set_raw(gpioe, LCD_RST_PIN, 0);
	k_msleep(120);

	/* Verbatim ST7789V init stream from stock firmware */
	lcd_send_cmd(0x11, NULL, 0); /* SLPOUT */
	k_msleep(120);

	static const uint8_t d_madctl[] = { 0xA0 };
	static const uint8_t d_colmod[] = { 0x05 };
	static const uint8_t d_porch[]  = { 0x05, 0x05, 0x00, 0x33, 0x33 };
	static const uint8_t d_gctrl[]  = { 0x23 };
	static const uint8_t d_vcoms[]  = { 0x22 };
	static const uint8_t d_lcm[]    = { 0x2C };
	static const uint8_t d_vdv_en[] = { 0x01 };
	static const uint8_t d_vrhs[]   = { 0x13 };
	static const uint8_t d_vdvs[]   = { 0x20 };
	static const uint8_t d_frctrl[] = { 0x0F };
	static const uint8_t d_pwctrl[] = { 0xA4, 0xA1 };
	static const uint8_t d_d6[]     = { 0xA1 };
	static const uint8_t d_pvgam[]  = { 0x70,0x06,0x0C,0x08,0x09,0x27,0x2E,
					    0x34,0x46,0x37,0x13,0x13,0x25,0x2A };
	static const uint8_t d_nvgam[]  = { 0x70,0x04,0x08,0x09,0x07,0x03,0x2C,
					    0x42,0x42,0x38,0x14,0x14,0x27,0x2C };

	lcd_send_cmd(0x36, d_madctl, sizeof(d_madctl));
	lcd_send_cmd(0x3A, d_colmod, sizeof(d_colmod));
	lcd_send_cmd(0x21, NULL, 0); /* INVON */
	lcd_send_cmd(0xB2, d_porch, sizeof(d_porch));
	lcd_send_cmd(0xB7, d_gctrl, sizeof(d_gctrl));
	lcd_send_cmd(0xBB, d_vcoms, sizeof(d_vcoms));
	lcd_send_cmd(0xC0, d_lcm, sizeof(d_lcm));
	lcd_send_cmd(0xC2, d_vdv_en, sizeof(d_vdv_en));
	lcd_send_cmd(0xC3, d_vrhs, sizeof(d_vrhs));
	lcd_send_cmd(0xC4, d_vdvs, sizeof(d_vdvs));
	lcd_send_cmd(0xC6, d_frctrl, sizeof(d_frctrl));
	lcd_send_cmd(0xD0, d_pwctrl, sizeof(d_pwctrl));
	lcd_send_cmd(0xD6, d_d6, sizeof(d_d6));
	lcd_send_cmd(0xE0, d_pvgam, sizeof(d_pvgam));
	lcd_send_cmd(0xE1, d_nvgam, sizeof(d_nvgam));
	lcd_send_cmd(0x29, NULL, 0); /* DISPON */
	k_msleep(20);

	hw_awake = true;
	backlight_on = false;
	have_prev_snap = false;
	media_static_drawn = false;
	force_full_redraw = true;
	LOG_INF("ST7789V LCD initialized");
}

/* Hardware PWM1 on PE1 (500 Hz, gamma 2.2 logarithmic duty) for levels 1..4;
 * DC GPIO for OFF and level 5 (100%). 500 Hz avoids flicker while staying slow
 * enough for the LCD backlight transistor / boost driver to dim cleanly. */
static void lcd_backlight_apply(bool on, uint8_t level)
{
	/* Gamma-corrected duty out of LCD_PWM_PERIOD (2000 @ 1 MHz = 500 Hz):
	 *   1:  2% (  40 us ON / 1960 us OFF) -> very dim night mode
	 *   2:  8% ( 160 us ON / 1840 us OFF) -> dim
	 *   3: 22% ( 440 us ON / 1560 us OFF) -> medium
	 *   4: 52% (1040 us ON /  960 us OFF) -> bright
	 *   5: 100% DC HIGH                   -> max
	 */
	static const uint16_t duty_tbl[4] = { 40U, 160U, 440U, 1040U };

	if (!gpioe) {
		return;
	}

	if (!on) {
		pwm_stop(PWM1_ID);
		gpio_function_en(GPIO_PE1);
		gpio_pin_configure(gpioe, LCD_BL_PIN, GPIO_OUTPUT_LOW);
		backlight_on = false;
		return;
	}

	if (level < LCD_BRI_MIN) {
		level = LCD_BRI_MIN;
	} else if (level > LCD_BRI_MAX) {
		level = LCD_BRI_MAX;
	}

	if (level >= LCD_BRI_MAX) {
		pwm_stop(PWM1_ID);
		gpio_function_en(GPIO_PE1);
		gpio_pin_configure(gpioe, LCD_BL_PIN, GPIO_OUTPUT_HIGH);
	} else {
		if (!pwm1_inited) {
			reg_rst0 &= (uint8_t)~FLD_RST0_PWM;
			reg_rst0 |= FLD_RST0_PWM;
			reg_clk_en0 |= FLD_CLK0_PWM_EN;
			pwm1_inited = true;
		} else {
			reg_rst0 |= FLD_RST0_PWM;
			reg_clk_en0 |= FLD_CLK0_PWM_EN;
		}
		pwm_stop(PWM1_ID);
		BM_CLR(reg_pwm_mode32k, BIT(PWM1_ID));
		uint8_t clk_div = (sys_clk.pclk > 1U) ? (uint8_t)(sys_clk.pclk - 1U) : 23U;
		pwm_set_clk(clk_div); /* exact 1.0 MHz PWM tick */
		pwm_invert_dis(PWM1_ID);
		BM_CLR(reg_pwm_pol, BIT(PWM1_ID)); /* HIGH during 0..tcmp */
		pwm_set_tcmp(PWM1_ID, duty_tbl[level - 1U]);
		pwm_set_tmax(PWM1_ID, LCD_PWM_PERIOD);
		/* Ensure PE1 output buffer is enabled and muxed to PWM1 (Pad Mux 2) */
		reg_gpio_pe_oen &= (uint8_t)~BIT(1);
		reg_gpio_pe_ie  &= (uint8_t)~BIT(1);
		reg_gpio_pad_mul_sel |= BIT(0);
		reg_gpio_func_mux(GPIO_PE1) =
			(reg_gpio_func_mux(GPIO_PE1) & (uint8_t)~(0x03U << 2)) | (2U << 2);
		gpio_function_dis(GPIO_PE1);
		pwm_start(PWM1_ID);
	}
	backlight_on = true;
}

static void lcd_hw_power_off(void)
{
	if (!hw_awake) {
		return;
	}

	lcd_backlight_apply(false, 0);          /* Backlight OFF first */
	lcd_send_cmd(0x10, NULL, 0);            /* SLPIN */
	k_msleep(10);

	hw_awake = false;
	have_prev_snap = false;
	media_static_drawn = false;
	b91_pspi_rail_release(); /* Cuts PC2 3.3V rail if U9 idle */
	LOG_INF("ST7789V LCD asleep");
}

static void lcd_backlight_enable_once(void)
{
	if (!backlight_on && hw_awake) {
		k_msleep(25);
		lcd_backlight_apply(true, lcd_brightness);
		first_frame_lit = true;
	}
}

/* Parse 64-byte self-describing CMED header at U9 partition start */
static void scan_cmed_partition(uint32_t base_addr, uint32_t part_size,
				struct cidoo_slot_info *out)
{
	struct cidoo_cmed_hdr hdr;

	memset(out, 0, sizeof(*out));
	out->base_addr = base_addr;

	if (b91_u9_read(base_addr, (uint8_t *)&hdr, sizeof(hdr)) != 0) {
		return;
	}
	if (hdr.magic != CIDOO_CMED_MAGIC || hdr.version != CIDOO_CMED_VERSION ||
	    hdr.width != CIDOO_LCD_W || hdr.height != CIDOO_LCD_H ||
	    hdr.frame_count == 0U) {
		return;
	}

	uint32_t expected_fb = 0;
	if (hdr.format == CIDOO_CMED_FMT_RAW565) {
		expected_fb = CIDOO_LCD_RAW565_BYTES;
	} else if (hdr.format == CIDOO_CMED_FMT_PAL8) {
		expected_fb = CIDOO_LCD_PAL8_BYTES;
	} else {
		return;
	}

	if (hdr.frame_bytes != expected_fb) {
		return;
	}

	uint32_t max_frames = (part_size - CIDOO_CMED_HDR_SIZE) / expected_fb;
	if (hdr.frame_count > max_frames) {
		hdr.frame_count = (uint16_t)max_frames;
	}

	out->valid       = true;
	out->format      = hdr.format;
	out->fps         = (hdr.fps >= 1U && hdr.fps <= 30U) ? hdr.fps : 15U;
	out->frame_count = hdr.frame_count;
	out->frame_bytes = hdr.frame_bytes;
}

static void rescan_all_partitions_locked(void)
{
	struct cidoo_slot_info b, s1, s2;

	scan_cmed_partition(CIDOO_U9_PART_BOOT_ADDR,  CIDOO_U9_PART_BOOT_SIZE,  &b);
	scan_cmed_partition(CIDOO_U9_PART_SLOT1_ADDR, CIDOO_U9_PART_SLOT1_SIZE, &s1);
	scan_cmed_partition(CIDOO_U9_PART_SLOT2_ADDR, CIDOO_U9_PART_SLOT2_SIZE, &s2);

	k_mutex_lock(&media_lock, K_FOREVER);
	media_st.boot  = b;
	media_st.slot1 = s1;
	media_st.slot2 = s2;
	k_mutex_unlock(&media_lock);

	LOG_INF("CMED scan: Boot=%uf(%u@%ufps) S1=%uf(%u@%ufps) S2=%uf(%u@%ufps)",
		b.frame_count, b.format, b.fps,
		s1.frame_count, s1.format, s1.fps,
		s2.frame_count, s2.format, s2.fps);
}

/* Stream one packed CMED frame (RAW565 or PAL8) via strip_buf @ 24 MHz */
static int lcd_stream_cmed_frame(const struct cidoo_slot_info *slot, uint16_t frame_idx)
{
	if (!slot || !slot->valid || frame_idx >= slot->frame_count) {
		return -EINVAL;
	}

	int64_t t0 = k_uptime_get();
	uint32_t frame_addr = slot->base_addr + CIDOO_CMED_HDR_SIZE +
			      (uint32_t)frame_idx * slot->frame_bytes;

	if (slot->format == CIDOO_CMED_FMT_PAL8) {
		/* Read 512-byte big-endian RGB565 palette */
		int rc = b91_u9_read(frame_addr, (uint8_t *)pal_buf, sizeof(pal_buf));
		if (rc != 0) {
			return rc;
		}
		uint32_t idx_base = frame_addr + sizeof(pal_buf);
		uint8_t *idx_in_strip = ((uint8_t *)strip_buf) + CIDOO_LCD_STRIP_PX;

		for (uint16_t st = 0; st < LCD_NUM_STRIPS; st++) {
			if (!user_enabled || k_uptime_get() < u9_pause_until_ms) {
				return -ECANCELED;
			}
			rc = b91_u9_read(idx_base + (uint32_t)st * CIDOO_LCD_STRIP_PX,
					 idx_in_strip, CIDOO_LCD_STRIP_PX);
			if (rc != 0) {
				return rc;
			}
			ram_pal8_expand(strip_buf, idx_in_strip, pal_buf, CIDOO_LCD_STRIP_PX);
			cidoo_lcd_blit_rect(0, st * CIDOO_LCD_STRIP_H, CIDOO_LCD_W,
					    CIDOO_LCD_STRIP_H, (const uint8_t *)strip_buf);
		}
	} else {
		/* RAW565: 64,800 B direct 9-strip stream */
		for (uint16_t st = 0; st < LCD_NUM_STRIPS; st++) {
			if (!user_enabled || k_uptime_get() < u9_pause_until_ms) {
				return -ECANCELED;
			}
			int rc = b91_u9_read(frame_addr + (uint32_t)st * sizeof(strip_buf),
					     (uint8_t *)strip_buf, sizeof(strip_buf));
			if (rc != 0) {
				return rc;
			}
			cidoo_lcd_blit_rect(0, st * CIDOO_LCD_STRIP_H, CIDOO_LCD_W,
					    CIDOO_LCD_STRIP_H, (const uint8_t *)strip_buf);
		}
	}

	int64_t dt = k_uptime_get() - t0;
	if (dt < 0) dt = 0;
	if (dt > 65535) dt = 65535;
	media_st.last_frame_ms = (uint16_t)dt;
	return 0;
}

/* ========================================================================== *
 * Strip-clipped 2D drawing primitives
 * ========================================================================== */
static inline void strip_px(int y0, int x, int y, uint16_t c)
{
	if (x >= 0 && x < (int)CIDOO_LCD_W && y >= y0 && y < y0 + (int)CIDOO_LCD_STRIP_H) {
		strip_buf[(y - y0) * CIDOO_LCD_W + x] = c;
	}
}

static void strip_fill(uint16_t c)
{
	for (size_t i = 0; i < CIDOO_LCD_W * CIDOO_LCD_STRIP_H; i++) {
		strip_buf[i] = c;
	}
}

static void strip_rect(int y0, int x, int y, int w, int h, uint16_t c)
{
	int x1 = x + w;
	int y1 = y + h;

	if (x < 0) x = 0;
	if (x1 > (int)CIDOO_LCD_W) x1 = CIDOO_LCD_W;
	if (y < y0) y = y0;
	if (y1 > y0 + (int)CIDOO_LCD_STRIP_H) y1 = y0 + CIDOO_LCD_STRIP_H;
	if (x >= x1 || y >= y1) return;

	for (int py = y; py < y1; py++) {
		uint16_t *row = &strip_buf[(py - y0) * CIDOO_LCD_W + x];
		for (int px = x; px < x1; px++) {
			*row++ = c;
		}
	}
}

static void strip_pill(int y0, int x, int y, int w, int h, uint16_t c)
{
	if (w < 4 || h < 4) {
		strip_rect(y0, x, y, w, h, c);
		return;
	}
	strip_rect(y0, x + 2, y,         w - 4, 1,     c);
	strip_rect(y0, x + 1, y + 1,     w - 2, 1,     c);
	strip_rect(y0, x,     y + 2,     w,     h - 4, c);
	strip_rect(y0, x + 1, y + h - 2, w - 2, 1,     c);
	strip_rect(y0, x + 2, y + h - 1, w - 4, 1,     c);
}

static void strip_char(int y0, int x, int y, int scale, uint16_t c, char ch)
{
	if (ch >= 'a' && ch <= 'z') {
		ch = (char)(ch - 'a' + 'A');
	}
	if (ch < 0x20 || ch > 0x5F) {
		ch = ' ';
	}
	/* Quick vertical reject */
	if (y + 7 * scale <= y0 || y >= y0 + (int)CIDOO_LCD_STRIP_H) {
		return;
	}

	const uint8_t *cols = font5x7[(uint8_t)(ch - 0x20)];

	for (int col = 0; col < 5; col++) {
		uint8_t bits = cols[col];
		if (!bits) continue;
		for (int row = 0; row < 7; row++) {
			if (bits & BIT(row)) {
				strip_rect(y0, x + col * scale, y + row * scale,
					   scale, scale, c);
			}
		}
	}
}

static void strip_text(int y0, int x, int y, int scale, uint16_t c, const char *s)
{
	int step = 6 * scale;
	while (*s) {
		strip_char(y0, x, y, scale, c, *s++);
		x += step;
	}
}

/* Scale-1 text with per-pixel foreground contrast split at split_x (for battery %) */
static void strip_text_split(int y0, int x, int y, int split_x,
			     uint16_t c_left, uint16_t c_right, const char *s)
{
	if (y + 7 <= y0 || y >= y0 + (int)CIDOO_LCD_STRIP_H) {
		return;
	}
	while (*s) {
		char ch = *s++;
		if (ch >= 'a' && ch <= 'z') {
			ch = (char)(ch - 'a' + 'A');
		}
		if (ch < 0x20 || ch > 0x5F) {
			ch = ' ';
		}
		const uint8_t *cols = font5x7[(uint8_t)(ch - 0x20)];
		for (int col = 0; col < 5; col++) {
			uint8_t bits = cols[col];
			if (!bits) {
				continue;
			}
			int px = x + col;
			uint16_t col_use = (px < split_x) ? c_left : c_right;
			for (int row = 0; row < 7; row++) {
				if (bits & BIT(row)) {
					strip_px(y0, px, y + row, col_use);
				}
			}
		}
		x += 6;
	}
}

/* Crisp 9x13 charging / full lightning bolt icon */
static void strip_bolt(int y0, int ox, int oy, uint16_t c)
{
	static const uint16_t rows[13] = {
		0x018U, /* .....XX.. */
		0x038U, /* ....XXX.. */
		0x078U, /* ...XXXX.. */
		0x0F0U, /* ..XXXX... */
		0x1E0U, /* .XXXX.... */
		0x3FCU, /* XXXXXXXX. */
		0x3FCU, /* XXXXXXXX. */
		0x03CU, /* ....XXXX. */
		0x078U, /* ...XXXX.. */
		0x0F0U, /* ..XXXX... */
		0x0E0U, /* ..XXX.... */
		0x180U, /* .XX...... */
		0x100U, /* .X....... */
	};
	if (oy + 13 <= y0 || oy >= y0 + (int)CIDOO_LCD_STRIP_H) {
		return;
	}
	for (int r = 0; r < 13; r++) {
		int py = oy + r;
		if (py < y0 || py >= y0 + (int)CIDOO_LCD_STRIP_H) {
			continue;
		}
		uint16_t m = rows[r];
		for (int col = 0; col < 9; col++) {
			if (m & (0x200U >> col)) {
				strip_px(y0, ox + col, py, c);
			}
		}
	}
}

/* ========================================================================== *
 * Real Bongo Cat Sprite Renderer (110x72 4-bit indexed from bongo-cat.gif)
 * 0 = idle (both paws up), 1 = left paw green key, 2 = right paw cyan key
 * ========================================================================== */
static void strip_bongo_cat(int y0, int ox, int oy, uint8_t frame)
{
	if (frame >= BONGO_FRAMES) {
		frame = 0U;
	}
	int row_start = y0 - oy;
	int row_end = row_start + (int)CIDOO_LCD_STRIP_H;

	if (row_start < 0) {
		row_start = 0;
	}
	if (row_end > BONGO_IMG_H) {
		row_end = BONGO_IMG_H;
	}
	if (row_start >= row_end) {
		return;
	}

	const uint8_t *img = bongo_img[frame];
	const int row_bytes = BONGO_IMG_W / 2;

	for (int r = row_start; r < row_end; r++) {
		int sy = (oy + r) - y0;
		uint16_t *dst = &strip_buf[sy * CIDOO_LCD_W + ox];
		const uint8_t *src = &img[r * row_bytes];

		for (int b = 0; b < row_bytes; b++) {
			uint8_t pair = src[b];
			uint8_t p0 = pair >> 4;
			uint8_t p1 = pair & 0x0FU;
			int px = ox + b * 2;

			if (p0 != 0U && px >= 0 && px < (int)CIDOO_LCD_W) {
				dst[b * 2] = bongo_pal[p0];
			}
			if (p1 != 0U && (px + 1) >= 0 && (px + 1) < (int)CIDOO_LCD_W) {
				dst[b * 2 + 1] = bongo_pal[p1];
			}
		}
	}
}

/* ========================================================================== *
 * Dashboard UI Renderer (called once per dirty 15-row strip)
 * ========================================================================== */
static void render_dashboard_strip(int y0, const struct lcd_snapshot *s)
{
	strip_fill(COL_BG);

	/* ── Top Status Bar (y = 0..31) ───────────────────────────────────── */
	strip_rect(y0, 0, 0, CIDOO_LCD_W, 31, COL_BAR_BG);
	strip_rect(y0, 0, 31, CIDOO_LCD_W, 2, COL_DIVIDER);

	/* Connection Mode + Live RSSI unified badge (dynamically sized, zero overflow) */
	char mode_txt[8];
	char rssi_txt[10] = "";
	uint16_t mode_bg = COL_CYAN_DARK;
	uint16_t mode_fg = COL_WHITE;

	if (s->hw_mode == CIDOO_MODE_24G) {
		snprintf(mode_txt, sizeof(mode_txt), "2.4G");
		if (s->rf24g_state == CIDOO_RF24G_CONNECTED) {
			mode_bg = COL_GREEN_DARK;
			mode_fg = COL_GREEN;
			if (s->rssi < 0) {
				snprintf(rssi_txt, sizeof(rssi_txt), "%ddBm", (int)s->rssi);
			}
		} else if (s->rf24g_state == CIDOO_RF24G_PAIRING) {
			mode_bg = COL_BLUE;
			mode_fg = COL_WHITE;
		} else {
			mode_bg = COL_AMBER_DARK;
			mode_fg = COL_AMBER;
		}
	} else if (s->transport == ZMK_TRANSPORT_USB) {
		snprintf(mode_txt, sizeof(mode_txt), "USB");
		mode_bg = COL_CYAN_DARK;
		mode_fg = COL_CYAN;
	} else {
		uint8_t idx = (s->ble_idx < 3) ? s->ble_idx : 0;
		snprintf(mode_txt, sizeof(mode_txt), "BT%u", idx + 1U);
		if (s->ble_conn[idx]) {
			mode_bg = COL_GREEN_DARK;
			mode_fg = COL_GREEN;
			if (s->rssi < 0) {
				snprintf(rssi_txt, sizeof(rssi_txt), "%ddBm", (int)s->rssi);
			}
		} else if (s->ble_open[idx]) {
			mode_bg = COL_BLUE;
			mode_fg = COL_WHITE;
		} else {
			mode_bg = COL_AMBER_DARK;
			mode_fg = COL_AMBER;
		}
	}

	int mode_w = (int)strlen(mode_txt) * 12 - 2;
	int mode_pill_w = 8 + mode_w;
	if (rssi_txt[0] != '\0') {
		int rssi_w = (int)strlen(rssi_txt) * 6 - 1;
		mode_pill_w = 4 + mode_w + 4 + rssi_w + 4;
	}
	strip_pill(y0, 4, 5, mode_pill_w, 21, mode_bg);
	strip_text(y0, 8, 9, 2, mode_fg, mode_txt);
	if (rssi_txt[0] != '\0') {
		strip_text(y0, 8 + mode_w + 4, 13, 1, COL_WHITE, rssi_txt);
	}

	/* Layer pill immediately to the right of Mode+RSSI badge */
	int lay_x = 4 + mode_pill_w + 4;
	int lay_w = (int)strlen(s->layer_name) * 12 - 2 + 8;
	uint16_t lay_bg = (s->layer_idx == 0) ? COL_DIM
			: (s->layer_idx == 1) ? COL_BLUE : COL_VIOLET;
	strip_pill(y0, lay_x, 5, lay_w, 21, lay_bg);
	strip_text(y0, lay_x + 4, 9, 2, COL_WHITE, s->layer_name);

	/* Battery Status Indicator to the left of battery:
	 *   Charging -> Yellow lightning bolt
	 *   Full     -> Green lightning bolt
	 *   Battery  -> Voltage readout (e.g. 4.1V)
	 */
	if (s->chg == CIDOO_CHG_CHARGING) {
		strip_bolt(y0, 188, 9, COL_YELLOW);
	} else if (s->chg == CIDOO_CHG_FULL) {
		strip_bolt(y0, 188, 9, COL_GREEN);
	} else {
		char vtxt[8];
		snprintf(vtxt, sizeof(vtxt), "%u.%uV",
			 s->bat_mv / 1000U, (s->bat_mv % 1000U) / 100U);
		strip_text(y0, 174, 12, 1, COL_WHITE, vtxt);
	}

	/* Battery icon (x=200..235, y=7..23) with high-contrast % inside */
	uint16_t bat_col = COL_GREEN;
	if (s->chg == CIDOO_CHG_CHARGING) {
		bat_col = COL_CYAN;
	} else if (s->bat_pct <= 20) {
		bat_col = COL_RED;
	} else if (s->bat_pct <= 40) {
		bat_col = COL_AMBER;
	}
	strip_rect(y0, 200, 7,  33, 1, COL_WHITE);
	strip_rect(y0, 200, 23, 33, 1, COL_WHITE);
	strip_rect(y0, 200, 7,  1, 17, COL_WHITE);
	strip_rect(y0, 232, 7,  1, 17, COL_WHITE);
	strip_rect(y0, 233, 12, 3,  7, COL_WHITE);
	int fill_w = (s->bat_pct * 29 + 50) / 100;
	if (fill_w > 29) {
		fill_w = 29;
	}
	if (fill_w > 0) {
		strip_rect(y0, 202, 9, fill_w, 13, bat_col);
	}
	char bat_txt[6];
	snprintf(bat_txt, sizeof(bat_txt), "%u%%", s->bat_pct);
	int ptw = (int)strlen(bat_txt) * 6 - 1;
	int ptx = 202 + (29 - ptw) / 2;
	strip_text_split(y0, ptx, 12, 202 + fill_w, COL_BG, COL_WHITE, bat_txt);

	/* ── Center Area (y = 36..104) ────────────────────────────────────── */
	if (s->sleeping_now) {
		strip_pill(y0, 14, 40, 212, 60, COL_BAR_BG);
		if (s->sleep_sec > 0U) {
			char sbuf[16];
			snprintf(sbuf, sizeof(sbuf), "SLEEP IN %uS", s->sleep_sec);
			strip_text(y0, 54, 50, 2, COL_VIOLET, sbuf);
			strip_text(y0, 69, 76, 1, COL_WHITE, "ANY KEY TO CANCEL");
		} else {
			strip_text(y0, 44, 50, 2, COL_VIOLET, "SLEEPING...");
			strip_text(y0, 57, 76, 1, COL_MUTED, "KEY OR SWITCH TO WAKE");
		}
	} else if (s->passkey) {
		strip_pill(y0, 14, 42, 212, 56, COL_AMBER_DARK);
		strip_text(y0, 34, 52, 2, COL_AMBER, "BLE PASSKEY");
		strip_text(y0, 32, 76, 1, COL_WHITE, "TYPE 6-DIGIT CODE + ENTER");
	} else if (s->show_sleep_toast) {
		uint8_t idx = (s->sleep_to_idx < CIDOO_SLEEP_TO_COUNT) ? s->sleep_to_idx : 1U;
		char sstr[20];

		strip_pill(y0, 14, 40, 212, 60, COL_BAR_BG);
		snprintf(sstr, sizeof(sstr), "SLEEP %s", sleep_timeout_labels[idx]);
		strip_text(y0, 26, 49, 2, COL_VIOLET, sstr);
		for (int i = 0; i < (int)CIDOO_SLEEP_TO_COUNT; i++) {
			uint16_t sc = (i <= (int)idx) ? COL_VIOLET : COL_DIM;
			strip_pill(y0, 26 + i * 32, 74, 26, 14, sc);
		}
	} else if (s->show_clk_toast) {
		strip_pill(y0, 14, 42, 212, 56, COL_BAR_BG);
		strip_text(y0, 46, 54, 2, COL_CYAN,
			   s->clock_12h ? "CLOCK  12H" : "CLOCK  24H");
		strip_text(y0, 62, 78, 1, COL_MUTED,
			   s->clock_12h ? "AM / PM FORMAT" : "24-HOUR FORMAT");
	} else if (s->show_to_toast) {
		uint8_t idx = (s->to_idx < CIDOO_LCD_TIMEOUT_COUNT) ? s->to_idx : LCD_TO_DEFAULT_IDX;
		char tstr[20];

		strip_pill(y0, 14, 40, 212, 60, COL_BAR_BG);
		snprintf(tstr, sizeof(tstr), "IDLE %s", lcd_timeout_labels[idx]);
		strip_text(y0, 32, 49, 2, COL_CYAN, tstr);
		for (int i = 0; i < (int)CIDOO_LCD_TIMEOUT_COUNT; i++) {
			uint16_t sc = (i <= (int)idx) ? COL_CYAN : COL_DIM;
			strip_pill(y0, 26 + i * 32, 74, 26, 14, sc);
		}
	} else if (s->show_bri_toast) {
		static const uint8_t pct_tbl[5] = { 20U, 40U, 60U, 80U, 100U };
		uint8_t lv = (s->bri_level >= 1U && s->bri_level <= 5U) ? s->bri_level : 5U;
		char bstr[16];

		strip_pill(y0, 14, 40, 212, 60, COL_BAR_BG);
		snprintf(bstr, sizeof(bstr), "BRIGHT %3u%%", pct_tbl[lv - 1U]);
		strip_text(y0, 44, 49, 2, COL_AMBER, bstr);
		for (int i = 0; i < 5; i++) {
			uint16_t sc = (i < (int)lv) ? COL_AMBER : COL_DIM;
			strip_pill(y0, 28 + i * 38, 74, 32, 14, sc);
		}
	} else if (s->show_wpm) {
		/* Real Bongo Cat (left, 110x72) + Live WPM counter & speed bar (right) */
		strip_bongo_cat(y0, 0, 36, s->bongo_frame);

		uint16_t w = s->wpm;
		uint16_t wcol = COL_CYAN;
		if (w >= 120U) {
			wcol = COL_VIOLET;
		} else if (w >= 80U) {
			wcol = COL_AMBER;
		} else if (w >= 40U) {
			wcol = COL_GREEN;
		}

		char wbuf[8];
		snprintf(wbuf, sizeof(wbuf), "%3u", (unsigned)w);
		strip_text(y0, 118, 42, 3, wcol, wbuf);
		strip_text(y0, 178, 49, 2, COL_MUTED, "WPM");

		/* Horizontal speed bar (0..140 WPM) */
		strip_pill(y0, 118, 74, 114, 10, COL_DIM);
		int bw = ((int)w * 110) / 140;
		if (bw > 110) {
			bw = 110;
		}
		if (bw >= 4) {
			strip_pill(y0, 120, 76, bw, 6, wcol);
		}

		if (s->rtc_ok) {
			char hm[12];
			if (s->clock_12h) {
				uint8_t h12 = s->dt.hour % 12U;
				if (h12 == 0U) {
					h12 = 12U;
				}
				snprintf(hm, sizeof(hm), "%02u:%02u %s",
					 h12, s->dt.minute % 100U,
					 (s->dt.hour >= 12U) ? "PM" : "AM");
			} else {
				snprintf(hm, sizeof(hm), "%02u:%02u",
					 s->dt.hour % 100U, s->dt.minute % 100U);
			}
			strip_text(y0, 118, 92, 1, COL_MUTED, hm);
		}
	} else if (s->rtc_ok) {
		/* Big HH:MM (scale=5 -> 30px/char, 5 chars = 145px; x=8..153, y=46..81) */
		char hm[10];
		uint8_t disp_h = s->dt.hour % 24U;
		bool is_pm = (disp_h >= 12U);

		if (s->clock_12h) {
			disp_h = disp_h % 12U;
			if (disp_h == 0U) {
				disp_h = 12U;
			}
		}
		snprintf(hm, sizeof(hm), "%02u:%02u", disp_h, s->dt.minute % 100U);
		strip_text(y0, 8, 46, 5, COL_WHITE, hm);

		/* Live :SS in cyan + optional AM/PM pill in 12h mode */
		char sec_txt[8];
		snprintf(sec_txt, sizeof(sec_txt), ":%02u", s->dt.second % 100U);
		if (s->clock_12h) {
			strip_text(y0, 158, 46, 2, COL_CYAN, sec_txt);
			strip_pill(y0, 198, 44, 34, 18, is_pm ? COL_AMBER_DARK : COL_CYAN_DARK);
			strip_text(y0, 203, 46, 2, is_pm ? COL_AMBER : COL_CYAN,
				   is_pm ? "PM" : "AM");
		} else {
			strip_text(y0, 160, 48, 2, COL_CYAN, sec_txt);
		}

		/* Weekday + Date on right column (x=160..234, y=68..96) */
		const char *wd = wday_names[s->dt.weekday % 7];
		const char *mn = mon_names[(s->dt.month >= 1 && s->dt.month <= 12)
					   ? (s->dt.month - 1) : 0];
		strip_text(y0, 166, 68, 2, COL_AMBER, wd);

		char dt_txt[12];
		snprintf(dt_txt, sizeof(dt_txt), "%s %02u", mn, s->dt.day);
		strip_text(y0, 10, 90, 2, COL_CYAN, dt_txt);

		char yr_txt[6];
		snprintf(yr_txt, sizeof(yr_txt), "%04u", s->dt.year);
		strip_text(y0, 96, 90, 2, COL_MUTED, yr_txt);
	} else {
		strip_text(y0, 24, 54, 3, COL_CYAN, "CIDOO V75+");
		strip_text(y0, 44, 84, 2, COL_MUTED, "ZMK FIRMWARE");
	}

	/* ── Bottom Status Bar (y = 109..134) ─────────────────────────────── */
	strip_rect(y0, 0, 108, CIDOO_LCD_W, 1, COL_DIM);
	strip_rect(y0, 0, 109, CIDOO_LCD_W, 26, COL_BAR_BG);

	/* 3 BLE Slot pills: [BT1] [BT2] [BT3] — visible ONLY in BT mode */
	if (s->hw_mode == CIDOO_MODE_BLE) {
		for (int i = 0; i < 3; i++) {
			int bx = 6 + i * 34;
			bool is_active_ble = (s->ble_idx == i);
			uint16_t bg, fg;

			if (is_active_ble && s->ble_conn[i]) {
				bg = COL_GREEN;
				fg = COL_BG;
			} else if (is_active_ble && s->ble_open[i]) {
				bg = COL_BLUE;
				fg = COL_WHITE;
			} else if (is_active_ble) {
				bg = COL_AMBER;
				fg = COL_BG;
			} else if (s->ble_conn[i]) {
				bg = COL_GREEN_DARK;
				fg = COL_GREEN;
			} else if (!s->ble_open[i]) {
				bg = COL_DIM;
				fg = COL_WHITE;
			} else {
				bg = COL_BG;
				fg = COL_MUTED;
			}
			strip_pill(y0, bx, 114, 30, 17, bg);
			char btxt[4] = { 'B', 'T', (char)('1' + i), '\0' };
			strip_text(y0, bx + 6, 119, 1, fg, btxt);
		}
	}

	/* Compact ZMK Studio indicator in middle when unlocked */
	if (s->studio_unlocked) {
		strip_pill(y0, 114, 114, 52, 17, COL_VIOLET);
		strip_text(y0, 122, 119, 1, COL_WHITE, "STUDIO");
	}

	/* Caps / Num / Scroll Lock indicators (C / N / S) in bottom-right corner */
	static const struct {
		char ch;
		uint8_t bit;
		uint16_t active_col;
	} lock_tbl[3] = {
		{ 'C', BIT(1), COL_AMBER }, /* Caps Lock */
		{ 'N', BIT(0), COL_CYAN  }, /* Num Lock */
		{ 'S', BIT(2), COL_GREEN }, /* Scroll Lock */
	};
	for (int i = 0; i < 3; i++) {
		int lx = 179 + i * 20;
		if (i == 0 && s->caps_word) {
			/* Reuse Caps slot for Caps Word: purple pill with 'W' */
			strip_pill(y0, lx, 114, 17, 17, COL_VIOLET);
			strip_char(y0, lx + 6, 119, 1, COL_WHITE, 'W');
			continue;
		}
		bool on = (s->hid_leds & lock_tbl[i].bit) != 0U;
		strip_pill(y0, lx, 114, 17, 17, on ? lock_tbl[i].active_col : COL_BG);
		strip_char(y0, lx + 6, 119, 1, on ? COL_BG : COL_DIM, lock_tbl[i].ch);
	}
}

/* ========================================================================== *
 * Snapshot Capture & Dirty Strip Diffing
 * ========================================================================== */
static void capture_snapshot(struct lcd_snapshot *s)
{
	memset(s, 0, sizeof(*s));

	s->transport = zmk_endpoint_get_selected().transport;
	if (s->transport == ZMK_TRANSPORT_NONE) {
		s->transport = zmk_endpoint_get_preferred_transport();
	}

#if IS_ENABLED(CONFIG_CIDOO_HW)
	s->hw_mode = cidoo_hw_get_mode();
	s->vbus = cidoo_hw_vbus_present();
	s->chg = cidoo_hw_get_charge_state();
#endif

#if IS_ENABLED(CONFIG_ZMK_BLE)
	int idx = zmk_ble_active_profile_index();
	s->ble_idx = (idx >= 0 && idx < 3) ? (uint8_t)idx : 0;
	for (int i = 0; i < 3; i++) {
		s->ble_conn[i] = zmk_ble_profile_is_connected(i);
		s->ble_open[i] = zmk_ble_profile_is_open(i);
	}
#if IS_ENABLED(CONFIG_ZMK_BLE_PASSKEY_ENTRY)
	s->passkey = zmk_ble_passkey_entry_active();
#endif
#endif

	zmk_keymap_layer_index_t li = zmk_keymap_highest_layer_active();
	s->layer_idx = (uint8_t)li;
	const char *lname = zmk_keymap_layer_name(zmk_keymap_layer_index_to_id(li));
	if (lname && lname[0]) {
		strncpy(s->layer_name, lname, 4);
		s->layer_name[4] = '\0';
	} else {
		snprintf(s->layer_name, sizeof(s->layer_name), "L%u", (unsigned)li);
	}

#if IS_ENABLED(CONFIG_CIDOO_RF24G)
	s->rf24g_state = (uint8_t)cidoo_rf24g_get_state();
	if (s->rf24g_state != CIDOO_RF24G_OFF) {
		s->hid_leds = cidoo_rf24g_get_leds();
		if (s->rf24g_state == CIDOO_RF24G_CONNECTED) {
			s->rssi = cidoo_rf24g_get_rssi();
		}
	}
#endif
#if IS_ENABLED(CONFIG_ZMK_HID_INDICATORS)
	if (s->rf24g_state == CIDOO_RF24G_OFF) {
		s->hid_leds = zmk_hid_indicators_get_current_profile();
	}
#endif
#if IS_ENABLED(CONFIG_CIDOO_HW)
	s->caps_word = zmk_behavior_caps_word_is_active();
#endif
#if IS_ENABLED(CONFIG_BT_HCI_B91) && IS_ENABLED(CONFIG_ZMK_BLE)
	if (s->hw_mode == CIDOO_MODE_BLE && s->ble_conn[s->ble_idx]) {
		s->rssi = b91_bt_get_last_rssi();
	}
#endif

#if IS_ENABLED(CONFIG_ZMK_STUDIO)
	s->studio_unlocked =
		(zmk_studio_core_get_lock_state() == ZMK_STUDIO_CORE_LOCK_STATE_UNLOCKED);
#endif

	s->bat_pct = zmk_battery_state_of_charge();

#if DT_HAS_CHOSEN(zmk_battery)
	const struct device *bdev = DEVICE_DT_GET(DT_CHOSEN(zmk_battery));
	struct sensor_value v;
	if (device_is_ready(bdev) &&
	    sensor_channel_get(bdev, SENSOR_CHAN_GAUGE_VOLTAGE, &v) == 0) {
		s->bat_mv = (uint16_t)(v.val1 * 1000 + v.val2 / 1000);
	}
#endif

#if IS_ENABLED(CONFIG_CIDOO_RTC)
	s->rtc_ok = (cidoo_rtc_get(&s->dt) == 0);
#endif

	int64_t now = k_uptime_get();
	s->clock_12h = lcd_clock_12h;
	s->sleeping_now = show_sleeping_screen;
	s->sleep_sec = sleeping_countdown;
	s->bri_level = lcd_brightness;
	s->show_bri_toast = (now < bri_toast_until_ms);
	s->to_idx = lcd_timeout_idx;
	s->show_to_toast = (now < to_toast_until_ms);
	s->show_clk_toast = (now < clk_toast_until_ms);
	s->sleep_to_idx = sleep_toast_idx;
	s->show_sleep_toast = (now < sleep_toast_until_ms);

#if IS_ENABLED(CONFIG_ZMK_WPM)
	int w = zmk_wpm_get_state();
	s->wpm = (w > 0 && w <= 999) ? (uint16_t)w : 0U;
	int64_t since_key = (last_key_ms > 0) ? (now - last_key_ms) : WPM_SHOW_HOLD_MS;
	s->show_wpm = (last_key_ms > 0) && (since_key < WPM_SHOW_HOLD_MS) &&
		      (s->wpm > 0U || since_key < 1500LL);
	if (s->show_wpm && since_key < 220LL) {
		s->bongo_frame = (key_tap_count & 1U) ? 1U : 2U;
	} else {
		s->bongo_frame = 0U;
	}
#endif
}

static uint16_t compute_dirty_strips(const struct lcd_snapshot *a,
				     const struct lcd_snapshot *b)
{
	if (!have_prev_snap || force_full_redraw) {
		return (1U << LCD_NUM_STRIPS) - 1U; /* all 9 strips */
	}

	uint16_t mask = 0;

	/* Top bar (strips 0..2, y=0..44) */
	if (a->transport != b->transport || a->hw_mode != b->hw_mode ||
	    a->rf24g_state != b->rf24g_state ||
	    a->ble_idx != b->ble_idx ||
	    a->ble_conn[a->ble_idx] != b->ble_conn[b->ble_idx] ||
	    a->ble_open[a->ble_idx] != b->ble_open[b->ble_idx] ||
	    a->rssi != b->rssi ||
	    a->layer_idx != b->layer_idx ||
	    strcmp(a->layer_name, b->layer_name) != 0 ||
	    a->bat_pct != b->bat_pct || a->chg != b->chg ||
	    (a->bat_mv / 100U) != (b->bat_mv / 100U)) {
		mask |= BIT(0) | BIT(1) | BIT(2);
	}

	/* Center area (strips 2..7, y=30..119) */
	if (a->sleeping_now != b->sleeping_now ||
	    (a->sleeping_now && a->sleep_sec != b->sleep_sec) ||
	    a->passkey != b->passkey || a->rtc_ok != b->rtc_ok ||
	    a->clock_12h != b->clock_12h ||
	    a->show_sleep_toast != b->show_sleep_toast ||
	    (a->show_sleep_toast && a->sleep_to_idx != b->sleep_to_idx) ||
	    a->show_clk_toast != b->show_clk_toast ||
	    a->show_to_toast != b->show_to_toast ||
	    (a->show_to_toast && a->to_idx != b->to_idx) ||
	    a->show_bri_toast != b->show_bri_toast ||
	    (a->show_bri_toast && a->bri_level != b->bri_level) ||
	    a->show_wpm != b->show_wpm ||
	    (a->show_wpm && (a->wpm != b->wpm || a->bongo_frame != b->bongo_frame)) ||
	    a->dt.second != b->dt.second || a->dt.minute != b->dt.minute ||
	    a->dt.hour != b->dt.hour || a->dt.day != b->dt.day ||
	    a->dt.month != b->dt.month || a->dt.year != b->dt.year ||
	    a->dt.weekday != b->dt.weekday) {
		mask |= BIT(2) | BIT(3) | BIT(4) | BIT(5) | BIT(6) | BIT(7);
	}

	/* Bottom bar (strips 7..8, y=105..134) */
	if (a->hw_mode != b->hw_mode || a->ble_idx != b->ble_idx ||
	    memcmp(a->ble_conn, b->ble_conn, sizeof(a->ble_conn)) != 0 ||
	    memcmp(a->ble_open, b->ble_open, sizeof(a->ble_open)) != 0 ||
	    a->studio_unlocked != b->studio_unlocked ||
	    a->hid_leds != b->hid_leds ||
	    a->caps_word != b->caps_word) {
		mask |= BIT(7) | BIT(8);
	}

	return mask;
}

/* ========================================================================== *
 * NVS Persistence (cidoo/lcd -> {mode, brightness, enabled, timeout_idx, clock_12h})
 * ========================================================================== */
#define LCD_SAVE_DEBOUNCE_MS 5000

struct __packed cidoo_lcd_prefs {
	uint8_t mode;
	uint8_t brightness;
	uint8_t enabled;
	uint8_t timeout_idx;
	uint8_t clock_12h;
};

static struct cidoo_lcd_prefs saved_lcd_prefs;
static bool saved_lcd_valid;

static void lcd_build_prefs(struct cidoo_lcd_prefs *out)
{
	k_mutex_lock(&media_lock, K_FOREVER);
	out->mode = media_st.mode;
	k_mutex_unlock(&media_lock);
	out->brightness = lcd_brightness;
	out->enabled = user_enabled ? 1U : 0U;
	out->timeout_idx = lcd_timeout_idx;
	out->clock_12h = lcd_clock_12h ? 1U : 0U;
}

static void lcd_save_work_cb(struct k_work *work)
{
	ARG_UNUSED(work);
#if IS_ENABLED(CONFIG_SETTINGS)
	struct cidoo_lcd_prefs prefs;

	lcd_build_prefs(&prefs);
	if (saved_lcd_valid &&
	    memcmp(&prefs, &saved_lcd_prefs, sizeof(prefs)) == 0) {
		return;
	}

	int rc = settings_save_one("cidoo/lcd", &prefs, sizeof(prefs));
	if (rc != 0) {
		LOG_WRN("Failed to save cidoo/lcd (%d)", rc);
	} else {
		saved_lcd_prefs = prefs;
		saved_lcd_valid = true;
		LOG_INF("Saved LCD prefs (mode=%u, bri=%u, en=%u, to=%u, 12h=%u)",
			prefs.mode, prefs.brightness, prefs.enabled,
			prefs.timeout_idx, prefs.clock_12h);
	}
#endif
}

static K_WORK_DELAYABLE_DEFINE(lcd_save_dwork, lcd_save_work_cb);

static void lcd_schedule_save_if_changed(void)
{
	struct cidoo_lcd_prefs cur;

	lcd_build_prefs(&cur);
	if (saved_lcd_valid &&
	    memcmp(&cur, &saved_lcd_prefs, sizeof(cur)) == 0) {
		k_work_cancel_delayable(&lcd_save_dwork);
		return;
	}
	k_work_reschedule(&lcd_save_dwork, K_MSEC(LCD_SAVE_DEBOUNCE_MS));
}

#if IS_ENABLED(CONFIG_SETTINGS)
static int cidoo_lcd_settings_set(const char *name, size_t len,
				  settings_read_cb read_cb, void *cb_arg)
{
	if (name != NULL && name[0] != '\0') {
		return -ENOENT;
	}
	if (len != sizeof(struct cidoo_lcd_prefs) && len != 4U && len != 3U) {
		return -EINVAL;
	}

	struct cidoo_lcd_prefs prefs = {
		.mode = CIDOO_LCD_MODE_DASHBOARD,
		.brightness = LCD_BRI_MAX,
		.enabled = 1U,
		.timeout_idx = LCD_TO_DEFAULT_IDX,
		.clock_12h = 0U,
	};
	int rc = read_cb(cb_arg, &prefs, len);
	if (rc != (int)len) {
		return -EIO;
	}
	if (prefs.mode >= CIDOO_LCD_MODE_COUNT) {
		prefs.mode = CIDOO_LCD_MODE_DASHBOARD;
	}
	if (prefs.brightness < LCD_BRI_MIN || prefs.brightness > LCD_BRI_MAX) {
		prefs.brightness = LCD_BRI_MAX;
	}
	if (prefs.timeout_idx >= CIDOO_LCD_TIMEOUT_COUNT) {
		prefs.timeout_idx = LCD_TO_DEFAULT_IDX;
	}
	prefs.enabled = prefs.enabled ? 1U : 0U;
	prefs.clock_12h = prefs.clock_12h ? 1U : 0U;
	k_mutex_lock(&media_lock, K_FOREVER);
	media_st.mode = prefs.mode;
	k_mutex_unlock(&media_lock);
	lcd_brightness = prefs.brightness;
	lcd_timeout_idx = prefs.timeout_idx;
	lcd_clock_12h = (prefs.clock_12h != 0U);
	user_enabled = (prefs.enabled != 0U);
	if (len == sizeof(struct cidoo_lcd_prefs)) {
		saved_lcd_prefs = prefs;
		saved_lcd_valid = true;
	}
	if (!user_enabled) {
		/* Do not stall PA7 Blue LED unlock when user saved LCD OFF */
		play_boot_anim = false;
	}
	LOG_INF("Restored LCD prefs (mode=%u, bri=%u, en=%u, to=%u, 12h=%u)",
		prefs.mode, prefs.brightness, prefs.enabled,
		prefs.timeout_idx, prefs.clock_12h);
	return 0;
}

SETTINGS_STATIC_HANDLER_DEFINE(cidoo_lcd, "cidoo/lcd", NULL,
			       cidoo_lcd_settings_set, NULL, NULL);
#endif

void cidoo_lcd_set_enabled(bool on)
{
	user_enabled = on;
	if (on) {
		last_activity_ms = k_uptime_get();
		force_full_redraw = true;
		media_static_drawn = false;
	} else {
		play_boot_anim = false;
	}
	lcd_schedule_save_if_changed();
	k_sem_give(&lcd_wake_sem);
}

void cidoo_lcd_set_brightness(uint8_t level)
{
	if (level < LCD_BRI_MIN) {
		level = LCD_BRI_MIN;
	} else if (level > LCD_BRI_MAX) {
		level = LCD_BRI_MAX;
	}
	lcd_brightness = level;
	last_activity_ms = k_uptime_get();
	to_toast_until_ms = 0;
	clk_toast_until_ms = 0;
	sleep_toast_until_ms = 0;
	bri_toast_until_ms = last_activity_ms + TOAST_SHOW_MS;
	if (backlight_on && hw_awake) {
		lcd_backlight_apply(true, lcd_brightness);
	}
	lcd_schedule_save_if_changed();
	k_sem_give(&lcd_wake_sem);
}

void cidoo_lcd_step_brightness(int delta)
{
	int next = (int)lcd_brightness + delta;
	if (next < (int)LCD_BRI_MIN) {
		next = (int)LCD_BRI_MIN;
	} else if (next > (int)LCD_BRI_MAX) {
		next = (int)LCD_BRI_MAX;
	}
	if (!user_enabled) {
		user_enabled = true;
	}
	cidoo_lcd_set_brightness((uint8_t)next);
}

uint8_t cidoo_lcd_get_brightness(void)
{
	return lcd_brightness;
}

void cidoo_lcd_set_timeout_idx(uint8_t idx)
{
	if (idx >= CIDOO_LCD_TIMEOUT_COUNT) {
		idx = CIDOO_LCD_TIMEOUT_COUNT - 1U;
	}
	lcd_timeout_idx = idx;
	last_activity_ms = k_uptime_get();
	bri_toast_until_ms = 0;
	clk_toast_until_ms = 0;
	sleep_toast_until_ms = 0;
	to_toast_until_ms = last_activity_ms + TOAST_SHOW_MS;
	if (!user_enabled) {
		user_enabled = true;
	}
	lcd_schedule_save_if_changed();
	k_sem_give(&lcd_wake_sem);
}

void cidoo_lcd_step_timeout(int delta)
{
	int next = (int)lcd_timeout_idx + delta;
	if (next < 0) {
		next = 0;
	} else if (next >= (int)CIDOO_LCD_TIMEOUT_COUNT) {
		next = (int)CIDOO_LCD_TIMEOUT_COUNT - 1;
	}
	cidoo_lcd_set_timeout_idx((uint8_t)next);
}

uint8_t cidoo_lcd_get_timeout_idx(void)
{
	return lcd_timeout_idx;
}

void cidoo_lcd_set_clock_12h(bool enable_12h)
{
	lcd_clock_12h = enable_12h;
	last_activity_ms = k_uptime_get();
	bri_toast_until_ms = 0;
	to_toast_until_ms = 0;
	sleep_toast_until_ms = 0;
	clk_toast_until_ms = last_activity_ms + TOAST_SHOW_MS;
	if (!user_enabled) {
		user_enabled = true;
	}
	lcd_schedule_save_if_changed();
	k_sem_give(&lcd_wake_sem);
}

void cidoo_lcd_toggle_clock_12h(void)
{
	cidoo_lcd_set_clock_12h(!lcd_clock_12h);
}

bool cidoo_lcd_get_clock_12h(void)
{
	return lcd_clock_12h;
}

void cidoo_lcd_show_sleep_toast(uint8_t idx)
{
	if (idx >= CIDOO_SLEEP_TO_COUNT) {
		idx = CIDOO_SLEEP_TO_COUNT - 1U;
	}
	sleep_toast_idx = idx;
	last_activity_ms = k_uptime_get();
	bri_toast_until_ms = 0;
	to_toast_until_ms = 0;
	clk_toast_until_ms = 0;
	sleep_toast_until_ms = last_activity_ms + TOAST_SHOW_MS;
	if (!user_enabled) {
		user_enabled = true;
	}
	k_sem_give(&lcd_wake_sem);
}

void cidoo_lcd_show_sleeping(uint8_t countdown_sec)
{
	bool changed = (!show_sleeping_screen || sleeping_countdown != countdown_sec);

	sleeping_countdown = countdown_sec;
	show_sleeping_screen = true;
	last_activity_ms = k_uptime_get();
	user_enabled = true;
	if (changed) {
		force_full_redraw = true;
		k_sem_give(&lcd_wake_sem);
	}
}

void cidoo_lcd_cancel_sleeping(void)
{
	if (!show_sleeping_screen) {
		return;
	}
	show_sleeping_screen = false;
	sleeping_countdown = 0U;
	last_activity_ms = k_uptime_get();
	force_full_redraw = true;
	k_sem_give(&lcd_wake_sem);
}

uint16_t cidoo_lcd_get_pwm_cnt(void)
{
	if (!pwm1_inited || !backlight_on || lcd_brightness >= LCD_BRI_MAX) {
		return 0U;
	}
	return reg_pwm_cnt(PWM1_ID);
}

void cidoo_lcd_toggle(void)
{
	cidoo_lcd_set_enabled(!user_enabled);
}

bool cidoo_lcd_is_on(void)
{
	return hw_awake;
}

bool cidoo_lcd_is_boot_anim_active(void)
{
	return play_boot_anim;
}

bool cidoo_lcd_has_lit_first_frame(void)
{
	return first_frame_lit;
}

void cidoo_lcd_request_redraw(void)
{
	force_full_redraw = true;
	media_static_drawn = false;
	k_sem_give(&lcd_wake_sem);
}

void cidoo_lcd_set_mode(enum cidoo_lcd_mode mode)
{
	if (mode >= CIDOO_LCD_MODE_COUNT) {
		mode = CIDOO_LCD_MODE_DASHBOARD;
	}
	k_mutex_lock(&media_lock, K_FOREVER);
	media_st.mode = (uint8_t)mode;
	k_mutex_unlock(&media_lock);

	user_enabled = true;
	last_activity_ms = k_uptime_get();
	force_full_redraw = true;
	media_static_drawn = false;
	media_cur_frame = 0;
	anim_tick = 0;
	lcd_schedule_save_if_changed();
	k_sem_give(&lcd_wake_sem);
}

void cidoo_lcd_cycle_mode(void)
{
	k_mutex_lock(&media_lock, K_FOREVER);
	uint8_t cur = media_st.mode;
	uint8_t next = cur;

	for (int step = 1; step <= CIDOO_LCD_MODE_COUNT; step++) {
		uint8_t cand = (cur + step) % CIDOO_LCD_MODE_COUNT;
		if (cand == CIDOO_LCD_MODE_DASHBOARD ||
		    (cand == CIDOO_LCD_MODE_SLOT1 && media_st.slot1.valid) ||
		    (cand == CIDOO_LCD_MODE_SLOT2 && media_st.slot2.valid)) {
			next = cand;
			break;
		}
	}
	media_st.mode = next;
	k_mutex_unlock(&media_lock);

	user_enabled = true;
	last_activity_ms = k_uptime_get();
	force_full_redraw = true;
	media_static_drawn = false;
	media_cur_frame = 0;
	anim_tick = 0;
	lcd_schedule_save_if_changed();
	k_sem_give(&lcd_wake_sem);
}

enum cidoo_lcd_mode cidoo_lcd_get_mode(void)
{
	enum cidoo_lcd_mode m;

	k_mutex_lock(&media_lock, K_FOREVER);
	m = (enum cidoo_lcd_mode)media_st.mode;
	k_mutex_unlock(&media_lock);
	return m;
}

void cidoo_lcd_replay_boot(void)
{
	user_enabled = true;
	last_activity_ms = k_uptime_get();
	need_media_scan = true;
	play_boot_anim = true;
	force_full_redraw = true;
	media_static_drawn = false;
	k_sem_give(&lcd_wake_sem);
}

void cidoo_lcd_rescan_media(void)
{
	need_media_scan = true;
	force_full_redraw = true;
	media_static_drawn = false;
	media_cur_frame = 0;
	anim_tick = 0;
	last_activity_ms = k_uptime_get();
	k_sem_give(&lcd_wake_sem);
}

void cidoo_lcd_get_media_status(struct cidoo_media_status *out)
{
	if (!out) {
		return;
	}
	k_mutex_lock(&media_lock, K_FOREVER);
	*out = media_st;
	k_mutex_unlock(&media_lock);
}

void cidoo_lcd_notify_u9_activity(uint32_t pause_ms)
{
	if (pause_ms == 0U) {
		u9_pause_until_ms = 0;
		k_sem_give(&lcd_wake_sem);
		return;
	}
	int64_t until = k_uptime_get() + (int64_t)pause_ms;

	if (until > u9_pause_until_ms) {
		u9_pause_until_ms = until;
	}
	last_activity_ms = k_uptime_get();
}

static int cidoo_lcd_event_listener(const zmk_event_t *eh)
{
	const struct zmk_position_state_changed *pos = as_zmk_position_state_changed(eh);
	if (pos != NULL) {
		int64_t now = k_uptime_get();
		last_activity_ms = now;
		if (pos->state) {
			last_key_ms = now;
			key_tap_count++;
		}
	}
	k_sem_give(&lcd_wake_sem);
	return ZMK_EV_EVENT_BUBBLE;
}

ZMK_LISTENER(cidoo_lcd, cidoo_lcd_event_listener);
ZMK_SUBSCRIPTION(cidoo_lcd, zmk_position_state_changed);
ZMK_SUBSCRIPTION(cidoo_lcd, zmk_endpoint_changed);
ZMK_SUBSCRIPTION(cidoo_lcd, zmk_layer_state_changed);
ZMK_SUBSCRIPTION(cidoo_lcd, zmk_battery_state_changed);
#if IS_ENABLED(CONFIG_ZMK_BLE)
ZMK_SUBSCRIPTION(cidoo_lcd, zmk_ble_active_profile_changed);
#endif
#if IS_ENABLED(CONFIG_ZMK_HID_INDICATORS)
ZMK_SUBSCRIPTION(cidoo_lcd, zmk_hid_indicators_changed);
#endif

/* ========================================================================== *
 * Low-Priority Render Thread (never blocks kscan / USB / BLE)
 * ========================================================================== */
static void cidoo_lcd_thread(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	gpioe = DEVICE_DT_GET(DT_NODELABEL(gpioe));
	if (!device_is_ready(gpioe)) {
		LOG_ERR("GPIOE not ready");
		return;
	}

	/* Wait briefly for settings_load() and U9 JEDEC probe (~150 ms) */
	k_msleep(200);
	for (int i = 0; i < 12 && b91_u9_cached_jedec() == 0U; i++) {
		k_msleep(25);
	}
	last_activity_ms = k_uptime_get();

	for (;;) {
		int64_t now = k_uptime_get();
		uint8_t tidx = (lcd_timeout_idx < CIDOO_LCD_TIMEOUT_COUNT)
			       ? lcd_timeout_idx : LCD_TO_DEFAULT_IDX;
		int64_t idle_limit = lcd_timeout_ms_tbl[tidx];
		bool want_on = user_enabled &&
			       (idle_limit == 0LL || ((now - last_activity_ms) < idle_limit));

		if (want_on && !hw_awake) {
			lcd_hw_power_on();
		} else if (!want_on && hw_awake) {
			lcd_hw_power_off();
		}

		if (hw_awake) {
			/* Pause LCD U9/PSPI traffic briefly while host is erasing/writing U9 */
			if (k_uptime_get() < u9_pause_until_ms) {
				k_msleep(50);
				continue;
			}

			if (need_media_scan && b91_u9_cached_jedec() != 0U) {
				need_media_scan = false;
				rescan_all_partitions_locked();
			}

			struct cidoo_media_status st;
			cidoo_lcd_get_media_status(&st);

			/* ── 1. Boot Animation (locked exact FPS via deadline pacer) ─ */
			if (play_boot_anim) {
				play_boot_anim = false;
				if (st.boot.valid) {
					uint16_t fps = st.boot.fps ? st.boot.fps : 15U;
					int64_t start_ms = k_uptime_get();

					LOG_INF("Playing CMED boot (%u frames @ %u fps, fmt=%u)",
						st.boot.frame_count, fps, st.boot.format);
					for (uint16_t f = 0; f < st.boot.frame_count; f++) {
						if (!user_enabled ||
						    k_uptime_get() < u9_pause_until_ms) {
							break;
						}
						if (lcd_stream_cmed_frame(&st.boot, f) != 0) {
							break;
						}
						if (f == 0U) {
							lcd_backlight_enable_once();
						}
						int64_t target = start_ms +
								 ((int64_t)(f + 1U) * 1000LL) / fps;
						int64_t rem = target - k_uptime_get();
						if (rem > 1) {
							k_msleep((int32_t)rem);
						}
					}
					last_activity_ms = k_uptime_get();
					force_full_redraw = true;
					media_static_drawn = false;
					have_prev_snap = false;
				}
			}

			if (!user_enabled) {
				continue;
			}

			if (st.mode != last_rendered_mode) {
				last_rendered_mode = st.mode;
				force_full_redraw = true;
				media_static_drawn = false;
				have_prev_snap = false;
				media_cur_frame = 0;
				anim_tick = 0;
			}

			/* ── 2. Custom CMED Slot 1 or Slot 2 ───────────────────────── */
			if (!show_sleeping_screen &&
			    (st.mode == CIDOO_LCD_MODE_SLOT1 ||
			     st.mode == CIDOO_LCD_MODE_SLOT2)) {
				const struct cidoo_slot_info *slot =
					(st.mode == CIDOO_LCD_MODE_SLOT1) ? &st.slot1 : &st.slot2;

				if (!slot->valid) {
					/* Empty slot -> gracefully show Dashboard */
					st.mode = CIDOO_LCD_MODE_DASHBOARD;
				} else if (slot->frame_count == 1U) {
					if (!media_static_drawn || force_full_redraw) {
						if (lcd_stream_cmed_frame(slot, 0) == 0) {
							media_static_drawn = true;
							force_full_redraw = false;
							lcd_backlight_enable_once();
						}
					}
					k_sem_take(&lcd_wake_sem, K_MSEC(500));
					continue;
				} else {
					uint16_t fps = slot->fps ? slot->fps : 15U;
					if (anim_tick == 0U) {
						anim_epoch_ms = k_uptime_get();
					}
					if (media_cur_frame >= slot->frame_count) {
						media_cur_frame = 0;
					}
					if (lcd_stream_cmed_frame(slot, media_cur_frame) == 0) {
						force_full_redraw = false;
						lcd_backlight_enable_once();
						media_cur_frame = (media_cur_frame + 1U) %
								  slot->frame_count;
					}
					anim_tick++;
					int64_t target = anim_epoch_ms +
							 ((int64_t)anim_tick * 1000LL) / fps;
					int64_t now_ms = k_uptime_get();
					int64_t rem = target - now_ms;
					if (rem < -200 || anim_tick > 60000U) {
						/* Resync epoch if stalled or wrapping */
						anim_epoch_ms = now_ms;
						anim_tick = 0;
						rem = 1;
					}
					k_sem_take(&lcd_wake_sem,
						   K_MSEC(rem > 1 ? (int32_t)rem : 1));
					continue;
				}
			}

			/* ── 3. Live ZMK Status / Clock Dashboard ──────────────────── */
			struct lcd_snapshot snap;

			capture_snapshot(&snap);
			uint16_t dirty = compute_dirty_strips(&snap, &prev_snap);

			if (dirty != 0) {
				for (uint16_t st = 0; st < LCD_NUM_STRIPS; st++) {
					if (!(dirty & BIT(st))) {
						continue;
					}
					uint16_t y0 = st * CIDOO_LCD_STRIP_H;
					render_dashboard_strip(y0, &snap);
					cidoo_lcd_blit_rect(0, y0, CIDOO_LCD_W,
							    CIDOO_LCD_STRIP_H,
							    (const uint8_t *)strip_buf);
				}
				prev_snap = snap;
				have_prev_snap = true;
				force_full_redraw = false;
				lcd_backlight_enable_once();
			}
		}

		/* Wake faster (~150 ms) while Bongo Cat paw animation is active */
		int32_t wait_ms = hw_awake
			? ((last_key_ms > 0 && (k_uptime_get() - last_key_ms) < 500LL) ? 140 : 500)
			: 1000;
		k_sem_take(&lcd_wake_sem, K_MSEC(wait_ms));
	}
}

K_THREAD_DEFINE(cidoo_lcd_tid, 2048, cidoo_lcd_thread, NULL, NULL, NULL,
		10, 0, 0);
