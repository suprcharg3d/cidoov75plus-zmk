/*
 * Copyright (c) 2025 scholzri
 * Copyright (c) 2026 CIDOO V75 Plus ZMK Port
 * SPDX-License-Identifier: Apache-2.0
 *
 * Dual-mode low-power sleep implementation for Telink B91 on CIDOO V75 Plus:
 *
 *  1. Timeout sleep (manual = false) -> DEEPSLEEP_MODE (0x30, ~2 uA):
 *     - All 16 columns 100K pull-down, all 6 rows 1M pull-up + LOW wakeup
 *     - Slide switch (PD7, PC1) opposite-level wakeup
 *     - USB VBUS (PE4) HIGH wakeup if sleeping on battery
 *     -> Cold-boots cleanly on ANY keypress, slide switch change, or USB plug-in.
 *
 *  2. Manual Fn+/ sleep (manual = true) -> SUSPEND_MODE (0x00, ~20 uA, flash in
 *     0xB9 deep power-down, 32 kHz RC auto-off, PC2 3.3V rail & LEDs & USB OFF):
 *     - ONLY Col 10 (PB2, Fn column) 100K pull-down; all other 15 columns 1M up
 *     - ONLY Row 5 (PD6, Fn row) + slide switch (PD7, PC1) wakeup enabled;
 *       rows 0..4 and PE4 VBUS wakeup disabled.
 *     - Pressing any of the other 78 keys NEVER wakes the CPU.
 *     - When Fn or slide switch triggers, SUSPEND_MODE resumes in < 1 ms (zero
 *       MCUboot SHA-256 blind spot, zero USB D+ glitch, zero LED/LCD flash):
 *         * Slide switch changed (even a fast off->on flick on USB) -> SOFT_RESET
 *         * Fn + '/' pressed (polled at 1 ms with 10K pull-ups while Fn held,
 *           up to 2 s) -> SOFT_RESET (clean cold boot into ZMK!)
 *         * Fn bumped alone without '/' -> silently re-enters SUSPEND_MODE (< 1 ms)
 *         * On battery, sliding switch to Middle (OFF) cuts battery power -> POR!
 *
 * CIDOO V75 Plus pin mapping:
 *   Matrix Columns (16): PE5-PE7, PA0-PA4, PB0-PB7  (Col 10 = PB2 [Fn], Col 11 = PB3 ['/'])
 *   Matrix Rows    (6):  PE0, PD2-PD6               (Row 4 = PD5 ['/'], Row 5 = PD6 [Fn])
 *   Peripheral 3.3V:     PC2 (LCD+U9 MOSFET)        -> LOW + 100K pull-down
 *   LCD Backlight/Ctrl:  PE1, PE2, PE3, PD0, PC4    -> LOW + 100K pull-down
 *   Status LED:          PC0, PC7                   -> LOW + 100K pull-down
 *   Mode switch:         PD7, PC1                   -> 1M up in sleep / 10K up when sampling
 *   USB VBUS detect:     PE4 (active-HIGH)          -> preserved (+ HIGH wakeup in timeout sleep)
 *   SWS debug pin:       PA7                        -> restored to SWS before sleep
 */

#include <stdbool.h>
#include <stdint.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/poweroff.h>
#include <zephyr/logging/log.h>
#include <zephyr/arch/riscv/csr.h>

#ifdef CONFIG_BT_HCI_B91
#include "b91_bt.h"
#endif

LOG_MODULE_REGISTER(poweroff_b91, LOG_LEVEL_INF);

/* Digital GPIO registers (Port A: 0x300..0x306, B: 0x308..0x30E, C: 0x310..0x316, D: 0x318..0x31E, E: 0x320..0x326) */
#define GPIO_PA_OEN_REG  0x80140302UL

#define GPIO_PB_OEN_REG  0x8014030AUL
#define GPIO_PB_OUT_REG  0x8014030BUL
#define GPIO_PB_GPIO_REG 0x8014030EUL

#define GPIO_PC_IN_REG   0x80140310UL
#define GPIO_PC_OEN_REG  0x80140312UL
#define GPIO_PC_OUT      0x80140313UL
#define GPIO_PC_GPIO_REG 0x80140316UL

#define GPIO_PD_IN_REG   0x80140318UL
#define GPIO_PD_OEN_REG  0x8014031AUL
#define GPIO_PD_OUT_REG  0x8014031BUL
#define GPIO_PD_GPIO_REG 0x8014031EUL

#define GPIO_PE_IN_REG   0x80140320UL
#define GPIO_PE_OEN_REG  0x80140322UL
#define GPIO_PE_OUT_REG  0x80140323UL

/* Hardware watchdog control & soft-reset registers */
#define REG_WDT_CTRL2    0x80140142UL
#define REG_SOFT_RESET   0x801401EFUL

/* Analog GPIO input-enable registers for Ports C & D */
#define AREG_GPIO_PC_IE  0xBD
#define AREG_GPIO_PD_IE  0xC0

/* Analog register serial interface */
#define ANA_ADDR_REG     0x80140180UL
#define ANA_CTRL_REG     0x80140182UL
#define ANA_LEN_REG      0x80140183UL
#define ANA_DATA_REG     0x80140184UL
#define ANA_CTRL_CYC     BIT(6)
#define ANA_CTRL_RW      BIT(5)
#define ANA_CTRL_BUSY    BIT(7)

/* PM sleep modes and wakeup sources (from SDK pm.h) */
#define SUSPEND_MODE     0x00
#define DEEPSLEEP_MODE   0x30
#define PM_WAKEUP_PAD    BIT(3)
#define PM_TICK_STIMER_16M 0

/* GPIO pin encoding (from SDK gpio.h): group | bit */
#define GPIO_GROUPC      0x200
#define GPIO_GROUPD      0x300
#define GPIO_GROUPE      0x400
#define GPIO_PC1         (GPIO_GROUPC | BIT(1))
#define GPIO_PD2         (GPIO_GROUPD | BIT(2))
#define GPIO_PD3         (GPIO_GROUPD | BIT(3))
#define GPIO_PD4         (GPIO_GROUPD | BIT(4))
#define GPIO_PD5         (GPIO_GROUPD | BIT(5))
#define GPIO_PD6         (GPIO_GROUPD | BIT(6))
#define GPIO_PD7         (GPIO_GROUPD | BIT(7))
#define GPIO_PE0         (GPIO_GROUPE | BIT(0))
#define GPIO_PE4         (GPIO_GROUPE | BIT(4))

#define WAKEUP_LEVEL_LOW  0
#define WAKEUP_LEVEL_HIGH 1

/* Analog pull resistor encodings (2 bits/pin, 4 pins/reg) */
#define PULL_UP          1  /* 1M pull-up */
#define PULL_DOWN        2  /* 100K pull-down */
#define PULL_UP_10K      3  /* 10K pull-up (strong active sampling) */

typedef unsigned int gpio_pin_e;
typedef unsigned int pm_gpio_wakeup_level_e;
typedef unsigned int pm_sleep_mode_e;
typedef unsigned int pm_sleep_wakeup_src_e;
typedef unsigned int pm_wakeup_tick_type_e;

extern void pm_set_gpio_wakeup(gpio_pin_e pin, pm_gpio_wakeup_level_e pol,
			       int en);
extern int pm_sleep_wakeup(pm_sleep_mode_e sleep_mode,
			   pm_sleep_wakeup_src_e wakeup_src,
			   pm_wakeup_tick_type_e wakeup_tick_type,
			   unsigned int wakeup_tick);

static volatile bool manual_sleep_req;

void cidoo_poweroff_set_manual(bool manual)
{
	manual_sleep_req = manual;
}

static uint8_t analog_read(uint8_t addr)
{
	unsigned int key = irq_lock();

	sys_write8(addr, ANA_ADDR_REG);
	sys_write8(1, ANA_LEN_REG);
	sys_write8(ANA_CTRL_CYC, ANA_CTRL_REG);
	while (sys_read8(ANA_CTRL_REG) & ANA_CTRL_BUSY) {
	}
	uint8_t val = sys_read8(ANA_DATA_REG);

	irq_unlock(key);
	return val;
}

static void analog_write(uint8_t addr, uint8_t val)
{
	unsigned int key = irq_lock();

	sys_write8(addr, ANA_ADDR_REG);
	sys_write8(val, ANA_DATA_REG);
	sys_write8(1, ANA_LEN_REG);
	sys_write8(ANA_CTRL_CYC | ANA_CTRL_RW, ANA_CTRL_REG);
	while (sys_read8(ANA_CTRL_REG) & ANA_CTRL_BUSY) {
	}

	irq_unlock(key);
}

/* Cycle-accurate microsecond delay at 48 MHz CCLK (works with IRQs locked). */
static void busy_delay_us(uint32_t us)
{
	uint32_t cycles = us * 48U;
	uint32_t start = csr_read(mcycle);

	while ((uint32_t)(csr_read(mcycle) - start) < cycles) {
	}
}

static void configure_board_sleep_pulls(bool manual)
{
	/* Column pulls:
	 *  - Timeout sleep: all 16 cols 100K pull-down (any key pulls its row LOW)
	 *  - Manual Fn+/ sleep: ONLY Col 10 (PB2, Fn) 100K pull-down; all other
	 *    15 columns 1M pull-up (same rail as rows -> zero current & cannot wake) */
	uint8_t other_col_pull = manual ? PULL_UP : PULL_DOWN;

	/* 0x0E: PA0-PA3 (Cols 3-6) */
	analog_write(0x0E, (other_col_pull << 0) | (other_col_pull << 2) |
			   (other_col_pull << 4) | (other_col_pull << 6));
	/* 0x0F: PA4 (Col 7); PA5-PA7 (USB/SWS) unchanged */
	analog_write(0x0F, (analog_read(0x0F) & 0xFC) | (other_col_pull << 0));

	/* 0x10: PB0-PB1 (Cols 8-9), PB2 (Col 10 = Fn -> always PULL_DOWN), PB3 (Col 11) */
	analog_write(0x10, (other_col_pull << 0) | (other_col_pull << 2) |
			   (PULL_DOWN << 4) | (other_col_pull << 6));
	/* 0x11: PB4-PB7 (Cols 12-15) */
	analog_write(0x11, (other_col_pull << 0) | (other_col_pull << 2) |
			   (other_col_pull << 4) | (other_col_pull << 6));

	/* 0x12: PC0 (LED1) & PC2 (3.3V MOSFET) -> 100K down;
	 *       PC1 (mode switch) -> 1M up; PC3 (CHRG#) unchanged */
	analog_write(0x12, (analog_read(0x12) & 0xC0) |
			   (PULL_DOWN << 0) | (PULL_UP << 2) | (PULL_DOWN << 4));
	/* 0x13: PC7 (LED2) -> 100K down; PC4-PC6 unchanged */
	analog_write(0x13, (analog_read(0x13) & 0x3F) | (PULL_DOWN << 6));

	/* 0x14: PD2-PD3 (Rows 1-2) -> 1M up; PD0-PD1 unchanged */
	analog_write(0x14, (analog_read(0x14) & 0x0F) |
			   (PULL_UP << 4) | (PULL_UP << 6));
	/* 0x15: PD4-PD6 (Rows 3-5) & PD7 (mode switch) -> 1M up */
	analog_write(0x15, (PULL_UP << 0) | (PULL_UP << 2) |
			   (PULL_UP << 4) | (PULL_UP << 6));

	/* 0x16: PE0 (Row 0) -> 1M up; PE1-PE3 (LCD BL/DC/RST) -> 100K down */
	analog_write(0x16, (PULL_UP << 0) | (PULL_DOWN << 2) |
			   (PULL_DOWN << 4) | (PULL_DOWN << 6));
	/* 0x17: PE4 (VBUS detect) unchanged; PE5-PE7 (Cols 0-2) */
	analog_write(0x17, (analog_read(0x17) & 0x03) |
			   (other_col_pull << 2) | (other_col_pull << 4) |
			   (other_col_pull << 6));
}

/* Tristate all 16 matrix columns (PA0-PA4, PB0-PB7, PE5-PE7) so kscan's
 * active-LOW digital outputs never pull rows LOW during manual sleep or scan. */
static void tristate_all_matrix_cols(void)
{
	sys_write8(sys_read8(GPIO_PA_OEN_REG) | 0x1FU, GPIO_PA_OEN_REG); /* PA0-PA4 (leave PA5-PA7 untouched) */
	sys_write8(0xFFU, GPIO_PB_OEN_REG);                              /* PB0-PB7 */
	sys_write8(sys_read8(GPIO_PE_OEN_REG) | 0xE0U, GPIO_PE_OEN_REG); /* PE5-PE7 (leave PE0-PE4 untouched) */
}

/* Re-apply digital safe states & GPIO inputs after SUSPEND_MODE wakeup. */
static void prepare_sample_gpios(void)
{
	/* Keep PA7 in SWS and peripheral/LED outputs solidly LOW */
	sys_write8(sys_read8(0x80140303UL) & ~BIT(7), 0x80140303UL);
	sys_write8(sys_read8(0x80140306UL) & ~BIT(7), 0x80140306UL);
	sys_write8(sys_read8(GPIO_PC_OUT) & ~(BIT(0) | BIT(2) | BIT(4) | BIT(7)), GPIO_PC_OUT);
	sys_write8(sys_read8(GPIO_PE_OUT_REG) & ~(BIT(1) | BIT(2) | BIT(3)), GPIO_PE_OUT_REG);

	/* Ensure all 16 matrix columns are high-Z (no column driven LOW!) */
	tristate_all_matrix_cols();

	/* Enable analog input buffers for PC1 and PD5/PD6/PD7 */
	analog_write(AREG_GPIO_PC_IE, analog_read(AREG_GPIO_PC_IE) | BIT(1));
	analog_write(AREG_GPIO_PD_IE,
		     analog_read(AREG_GPIO_PD_IE) | BIT(5) | BIT(6) | BIT(7));

	/* Switch PC1 and PD5..PD7 to strong 10K pull-ups, and PB2 to 1M pull-up
	 * while actively scanning so ONLY our driven column can pull a row LOW. */
	analog_write(0x10, (PULL_UP << 0) | (PULL_UP << 2) |
			   (PULL_UP << 4) | (PULL_UP << 6));
	analog_write(0x12, (analog_read(0x12) & 0xC0) |
			   (PULL_DOWN << 0) | (PULL_UP_10K << 2) | (PULL_DOWN << 4));
	analog_write(0x15, (PULL_UP << 0) | (PULL_UP_10K << 2) |
			   (PULL_UP_10K << 4) | (PULL_UP_10K << 6));

	/* Configure PC1 & PD5..PD7 as GPIO inputs, PB2..PB3 as high-Z GPIO */
	sys_write8(sys_read8(GPIO_PC_GPIO_REG) | BIT(1), GPIO_PC_GPIO_REG);
	sys_write8(sys_read8(GPIO_PC_OEN_REG)  | BIT(1), GPIO_PC_OEN_REG);
	sys_write8(sys_read8(GPIO_PD_GPIO_REG) | BIT(5) | BIT(6) | BIT(7),
		   GPIO_PD_GPIO_REG);
	sys_write8(sys_read8(GPIO_PD_OEN_REG)  | BIT(5) | BIT(6) | BIT(7),
		   GPIO_PD_OEN_REG);
	sys_write8(sys_read8(GPIO_PB_GPIO_REG) | BIT(2) | BIT(3), GPIO_PB_GPIO_REG);
	sys_write8(sys_read8(GPIO_PB_OEN_REG)  | BIT(2) | BIT(3), GPIO_PB_OEN_REG);

	busy_delay_us(200);
}

/* Scan Fn (Col 10 = PB2, Row 5 = PD6) and '/' (Col 11 = PB3, Row 4 = PD5)
 * one column at a time using strong 10K row pull-ups. */
static void scan_fn_slash(bool *fn_down, bool *slash_down)
{
	/* Sample Fn: drive PB2 LOW, keep PB3 high-Z, read PD6 */
	sys_write8(sys_read8(GPIO_PB_OEN_REG) | BIT(3), GPIO_PB_OEN_REG);
	sys_write8(sys_read8(GPIO_PB_OUT_REG) & ~BIT(2), GPIO_PB_OUT_REG);
	sys_write8(sys_read8(GPIO_PB_OEN_REG) & ~BIT(2), GPIO_PB_OEN_REG);
	busy_delay_us(40);
	*fn_down = (sys_read8(GPIO_PD_IN_REG) & BIT(6)) == 0;
	sys_write8(sys_read8(GPIO_PB_OEN_REG) | BIT(2), GPIO_PB_OEN_REG);

	/* Sample '/': drive PB3 LOW, keep PB2 high-Z, read PD5 */
	sys_write8(sys_read8(GPIO_PB_OUT_REG) & ~BIT(3), GPIO_PB_OUT_REG);
	sys_write8(sys_read8(GPIO_PB_OEN_REG) & ~BIT(3), GPIO_PB_OEN_REG);
	busy_delay_us(40);
	*slash_down = (sys_read8(GPIO_PD_IN_REG) & BIT(5)) == 0;
	sys_write8(sys_read8(GPIO_PB_OEN_REG) | BIT(3), GPIO_PB_OEN_REG);
}

static FUNC_NORETURN void b91_soft_reboot(void)
{
	sys_write8(0x20U, REG_SOFT_RESET);
	for (;;) {
	}
}

static FUNC_NORETURN void b91_manual_suspend_loop(bool saved_pd7, bool saved_pc1)
{
	bool fn_wake_high = false;

	/* Disable all other row/VBUS wakeups once */
	pm_set_gpio_wakeup(GPIO_PE0, WAKEUP_LEVEL_LOW, 0);
	pm_set_gpio_wakeup(GPIO_PD2, WAKEUP_LEVEL_LOW, 0);
	pm_set_gpio_wakeup(GPIO_PD3, WAKEUP_LEVEL_LOW, 0);
	pm_set_gpio_wakeup(GPIO_PD4, WAKEUP_LEVEL_LOW, 0);
	pm_set_gpio_wakeup(GPIO_PD5, WAKEUP_LEVEL_LOW, 0);
	pm_set_gpio_wakeup(GPIO_PE4, WAKEUP_LEVEL_HIGH, 0);

	/* Arm slide switch opposite-level wakeup */
	pm_set_gpio_wakeup(GPIO_PD7, saved_pd7 ? WAKEUP_LEVEL_LOW : WAKEUP_LEVEL_HIGH, 1);
	pm_set_gpio_wakeup(GPIO_PC1, saved_pc1 ? WAKEUP_LEVEL_LOW : WAKEUP_LEVEL_HIGH, 1);

	for (;;) {
		/* Restore ultra-low-power 1M/100K sleep pulls and tristate all 16 cols */
		tristate_all_matrix_cols();
		configure_board_sleep_pulls(true);
		pm_set_gpio_wakeup(GPIO_PD6,
				   fn_wake_high ? WAKEUP_LEVEL_HIGH : WAKEUP_LEVEL_LOW,
				   1);
		busy_delay_us(200);

		/* Enter B91 SUSPEND_MODE (~20 uA, flash in 0xB9 deep sleep, 32K RC off).
		 * Resumes directly on the next line in < 1 ms when PD6, PD7, or PC1 fires! */
		pm_sleep_wakeup(SUSPEND_MODE, PM_WAKEUP_PAD, PM_TICK_STIMER_16M, 0);

		/* Woke up in < 1 ms: enable crisp 10K pull-ups and sample switch + Fn + '/' */
		prepare_sample_gpios();

		/* 1. Slide switch moved (caught within 1 ms even on fast off->on flick!) */
		bool cur_pd7 = (sys_read8(GPIO_PD_IN_REG) & BIT(7)) != 0;
		bool cur_pc1 = (sys_read8(GPIO_PC_IN_REG) & BIT(1)) != 0;

		if (cur_pd7 != saved_pd7 || cur_pc1 != saved_pc1) {
			b91_soft_reboot();
		}

		/* 2. Fn+/ combo check: poll every 1 ms while Fn stays held (up to 2 s;
		 *    first 15 ms ignores switch bounce on Fn). */
		bool fn_down = false;
		bool slash_down = false;

		for (uint32_t ms = 0; ms < 2000U; ms++) {
			scan_fn_slash(&fn_down, &slash_down);

			cur_pd7 = (sys_read8(GPIO_PD_IN_REG) & BIT(7)) != 0;
			cur_pc1 = (sys_read8(GPIO_PC_IN_REG) & BIT(1)) != 0;
			if (cur_pd7 != saved_pd7 || cur_pc1 != saved_pc1) {
				b91_soft_reboot();
			}

			if (fn_down && slash_down) {
				b91_soft_reboot();
			}

			if (!fn_down && ms >= 15U) {
				break;
			}

			busy_delay_us(1000);
		}

		/* False wake (Fn bumped alone, or held >2 s without '/'):
		 * if Fn is still held LOW after 2 s, arm HIGH wake so SUSPEND_MODE
		 * sleeps cleanly without wake-looping until Fn is released. */
		fn_wake_high = fn_down;
	}
}

void z_sys_poweroff(void)
{
	bool manual = manual_sleep_req;

	manual_sleep_req = false;
	LOG_INF("Entering %s sleep (CIDOO V75 Plus %s wakeup)",
		manual ? "manual suspend" : "deep",
		manual ? "Fn+/" : "any-key timeout");

#ifdef CONFIG_BT_HCI_B91
	/* Quiesce the BLE/2.4G controller first: no RF/stimer IRQ during entry. */
	b91_bt_controller_poweroff();
#endif

	/* Lock interrupts permanently and disable hardware WDT */
	(void)irq_lock();
	sys_write8(sys_read8(REG_WDT_CTRL2) & ~BIT(7), REG_WDT_CTRL2);

	/* Cut peripheral 3.3V rail (PC2), Status LED (PC0, PC7), U9 CS (PC4),
	 * stop PWM1 + restore PE1 to GPIO before pulling LCD BL/DC/RST (PE1..PE3) LOW,
	 * and restore PA7 (Blue LED) back to SWS. */
	sys_write8(sys_read8(0x80140400UL) & ~BIT(1), 0x80140400UL); /* PWM1 stop */
	sys_write8(sys_read8(0x80140326UL) | BIT(1),  0x80140326UL); /* PE1 -> GPIO */
	sys_write8(sys_read8(0x80140303UL) & ~BIT(7), 0x80140303UL); /* PA7 OUT=0 */
	sys_write8(sys_read8(0x80140306UL) & ~BIT(7), 0x80140306UL); /* PA7 -> SWS */
	sys_write8(sys_read8(GPIO_PC_OUT) & ~(BIT(0) | BIT(2) | BIT(4) | BIT(7)), GPIO_PC_OUT);
	sys_write8(sys_read8(GPIO_PE_OUT_REG) & ~(BIT(1) | BIT(2) | BIT(3)), GPIO_PE_OUT_REG);

	/* Disable ONLY USB DP pull-up (BIT(7) of analog 0x0B) so LDO bits 0..5 stay intact */
	analog_write(0x0B, analog_read(0x0B) & ~BIT(7));

	/* Sample VBUS (PE4) and 3-pos slide switch (PD7, PC1) cleanly with 10K pull-ups */
	bool on_battery = (sys_read8(GPIO_PE_IN_REG) & BIT(4)) == 0;
	prepare_sample_gpios();
	bool pd7_high   = (sys_read8(GPIO_PD_IN_REG) & BIT(7)) != 0;
	bool pc1_high   = (sys_read8(GPIO_PC_IN_REG) & BIT(1)) != 0;

	if (manual) {
		b91_manual_suspend_loop(pd7_high, pc1_high);
	}

	/* Timeout sleep: true DEEPSLEEP_MODE (0x30), wakes on any key / switch / USB */
	configure_board_sleep_pulls(false);

	pm_set_gpio_wakeup(GPIO_PE0, WAKEUP_LEVEL_LOW, 1);
	pm_set_gpio_wakeup(GPIO_PD2, WAKEUP_LEVEL_LOW, 1);
	pm_set_gpio_wakeup(GPIO_PD3, WAKEUP_LEVEL_LOW, 1);
	pm_set_gpio_wakeup(GPIO_PD4, WAKEUP_LEVEL_LOW, 1);
	pm_set_gpio_wakeup(GPIO_PD5, WAKEUP_LEVEL_LOW, 1);
	pm_set_gpio_wakeup(GPIO_PD6, WAKEUP_LEVEL_LOW, 1);

	pm_set_gpio_wakeup(GPIO_PD7, pd7_high ? WAKEUP_LEVEL_LOW : WAKEUP_LEVEL_HIGH, 1);
	pm_set_gpio_wakeup(GPIO_PC1, pc1_high ? WAKEUP_LEVEL_LOW : WAKEUP_LEVEL_HIGH, 1);
	pm_set_gpio_wakeup(GPIO_PE4, WAKEUP_LEVEL_HIGH, on_battery ? 1 : 0);

	pm_sleep_wakeup(DEEPSLEEP_MODE, PM_WAKEUP_PAD, PM_TICK_STIMER_16M, 0);

	CODE_UNREACHABLE;
}
