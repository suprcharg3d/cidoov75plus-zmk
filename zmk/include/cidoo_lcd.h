/*
 * Copyright (c) 2026 CIDOO V75 Plus ZMK Port
 * SPDX-License-Identifier: Apache-2.0
 *
 * Strip-buffered ST7789V 240x135 TFT LCD driver, ZMK status dashboard,
 * and self-describing CMED v1 U9 8MB media player (RAW565 + PAL8 @ 15 FPS).
 *
 * Fixed 8 MB U9 Partition Table (128 x 64 KB blocks, zero overlap):
 *   Boot  : 0x000000..0x29FFFF (42 blocks = 2,688 KB -> up to 83 frames PAL8 = 5.5s @ 15fps)
 *   Slot 1: 0x2A0000..0x54FFFF (43 blocks = 2,752 KB -> up to 85 frames PAL8 = 5.6s @ 15fps)
 *   Slot 2: 0x550000..0x7FFFFF (43 blocks = 2,752 KB -> up to 85 frames PAL8 = 5.6s @ 15fps)
 */

#ifndef CIDOO_LCD_H_
#define CIDOO_LCD_H_

#include <stdbool.h>
#include <stdint.h>

#define CIDOO_LCD_W             240U
#define CIDOO_LCD_H             135U
#define CIDOO_LCD_STRIP_H       15U    /* 9 strips x 15 rows = 135 rows, 7200 B buffer */
#define CIDOO_LCD_STRIP_PX      (CIDOO_LCD_W * CIDOO_LCD_STRIP_H) /* 3600 px */
#define CIDOO_LCD_RAW565_BYTES  (CIDOO_LCD_W * CIDOO_LCD_H * 2U)  /* 64,800 B */
#define CIDOO_LCD_PAL8_BYTES    (512U + CIDOO_LCD_W * CIDOO_LCD_H) /* 32,912 B */

#define CIDOO_CMED_MAGIC        0x44454D43UL /* "CMED" little-endian */
#define CIDOO_CMED_VERSION      1U
#define CIDOO_CMED_HDR_SIZE     64U
#define CIDOO_CMED_FMT_RAW565   1U
#define CIDOO_CMED_FMT_PAL8     2U

#define CIDOO_U9_PART_BOOT_ADDR  0x000000UL
#define CIDOO_U9_PART_BOOT_SIZE  (42UL * 65536UL)
#define CIDOO_U9_PART_SLOT1_ADDR 0x2A0000UL
#define CIDOO_U9_PART_SLOT1_SIZE (43UL * 65536UL)
#define CIDOO_U9_PART_SLOT2_ADDR 0x550000UL
#define CIDOO_U9_PART_SLOT2_SIZE (43UL * 65536UL)

enum cidoo_lcd_mode {
	CIDOO_LCD_MODE_DASHBOARD = 0,
	CIDOO_LCD_MODE_SLOT1     = 1,
	CIDOO_LCD_MODE_SLOT2     = 2,
	CIDOO_LCD_MODE_COUNT     = 3,
};

struct __packed cidoo_cmed_hdr {
	uint32_t magic;       /* CIDOO_CMED_MAGIC ("CMED") */
	uint8_t  version;     /* CIDOO_CMED_VERSION (1) */
	uint8_t  format;      /* 1=RAW565, 2=PAL8 */
	uint16_t fps;         /* Target FPS (1..30, default 15) */
	uint16_t frame_count; /* Number of packed frames */
	uint16_t width;       /* 240 */
	uint16_t height;      /* 135 */
	uint16_t reserved0;
	uint32_t frame_bytes; /* 64800 (RAW565) or 32912 (PAL8) */
	uint8_t  reserved[44];
};

struct cidoo_slot_info {
	bool     valid;
	uint8_t  format;
	uint16_t fps;
	uint16_t frame_count;
	uint32_t frame_bytes;
	uint32_t base_addr;
};

struct cidoo_media_status {
	uint8_t  mode;
	uint16_t last_frame_ms;
	struct cidoo_slot_info boot;
	struct cidoo_slot_info slot1;
	struct cidoo_slot_info slot2;
};

void cidoo_lcd_set_enabled(bool on);
void cidoo_lcd_toggle(void);
bool cidoo_lcd_is_on(void);
bool cidoo_lcd_is_boot_anim_active(void);
bool cidoo_lcd_has_lit_first_frame(void);
void cidoo_lcd_request_redraw(void);

/* Hardware PWM1 backlight brightness (levels 1..5 = 2%..100% gamma-corrected @ 500 Hz) */
void cidoo_lcd_set_brightness(uint8_t level);
void cidoo_lcd_step_brightness(int delta);
uint8_t cidoo_lcd_get_brightness(void);

/* Configurable screen idle timeout (0=30s, 1=1m, 2=2m, 3=5m, 4=10m, 5=Never) */
#define CIDOO_LCD_TIMEOUT_COUNT 6U
void cidoo_lcd_set_timeout_idx(uint8_t idx);
void cidoo_lcd_step_timeout(int delta);
uint8_t cidoo_lcd_get_timeout_idx(void);
uint16_t cidoo_lcd_get_pwm_cnt(void);

/* 12-hour (AM/PM) vs 24-hour clock format (persisted in cidoo/lcd) */
void cidoo_lcd_set_clock_12h(bool enable_12h);
void cidoo_lcd_toggle_clock_12h(void);
bool cidoo_lcd_get_clock_12h(void);

/* Toast / overlay notifications for deep sleep timeout & manual sleep */
void cidoo_lcd_show_sleep_toast(uint8_t sleep_to_idx);
void cidoo_lcd_show_sleeping(uint8_t countdown_sec);
void cidoo_lcd_cancel_sleeping(void);

/* Display mode control (Dashboard -> Slot 1 -> Slot 2) */
void cidoo_lcd_cycle_mode(void);
void cidoo_lcd_set_mode(enum cidoo_lcd_mode mode);
enum cidoo_lcd_mode cidoo_lcd_get_mode(void);
void cidoo_lcd_replay_boot(void);

/* Re-reads CMED headers from all 3 U9 partitions (call after upload) */
void cidoo_lcd_rescan_media(void);
void cidoo_lcd_get_media_status(struct cidoo_media_status *out);

/* Briefly pauses LCD U9 streaming while host is erasing/writing U9 over SMP */
void cidoo_lcd_notify_u9_activity(uint32_t pause_ms);

/* Low-level strip blit (big-endian RGB565) */
void cidoo_lcd_blit_rect(uint16_t x0, uint16_t y0, uint16_t w, uint16_t h,
			 const uint8_t *rgb565_be);

#endif /* CIDOO_LCD_H_ */
