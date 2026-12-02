/*
 * Copyright (c) 2026 CIDOO V75 Plus ZMK Port
 * SPDX-License-Identifier: Apache-2.0
 *
 * Custom LCD behaviors (all exposed & configurable in ZMK Studio):
 *   &cidoo_lcd_tog    : toggles the 1.14" ST7789V TFT LCD on/off (Fn+RShift)
 *   &cidoo_lcd_mode   : cycles Dashboard -> Slot 1 -> Slot 2 (Fn+Enter)
 *   &cidoo_lcd_bri_up : steps LCD backlight brightness up 1..5 (Fn+Up)
 *   &cidoo_lcd_bri_dn : steps LCD backlight brightness down 1..5 (Fn+Down)
 */

#include <zephyr/device.h>
#include <drivers/behavior.h>
#include <zmk/behavior.h>

#include "cidoo_lcd.h"

/* ── &cidoo_lcd_tog ──────────────────────────────────────────────────────── */
#define DT_DRV_COMPAT cidoo_behavior_lcd_tog

#if DT_HAS_COMPAT_STATUS_OKAY(DT_DRV_COMPAT)

static int on_lcd_tog_pressed(struct zmk_behavior_binding *binding,
			      struct zmk_behavior_binding_event event)
{
	ARG_UNUSED(binding);
	ARG_UNUSED(event);
	cidoo_lcd_toggle();
	return ZMK_BEHAVIOR_OPAQUE;
}

static int on_lcd_tog_released(struct zmk_behavior_binding *binding,
			       struct zmk_behavior_binding_event event)
{
	ARG_UNUSED(binding);
	ARG_UNUSED(event);
	return ZMK_BEHAVIOR_OPAQUE;
}

static const struct behavior_driver_api behavior_cidoo_lcd_tog_api = {
	.binding_pressed = on_lcd_tog_pressed,
	.binding_released = on_lcd_tog_released,
#if IS_ENABLED(CONFIG_ZMK_BEHAVIOR_METADATA)
	.get_parameter_metadata = zmk_behavior_get_empty_param_metadata,
#endif
};

BEHAVIOR_DT_INST_DEFINE(0, NULL, NULL, NULL, NULL, POST_KERNEL,
			CONFIG_KERNEL_INIT_PRIORITY_DEFAULT,
			&behavior_cidoo_lcd_tog_api);

#endif /* DT_HAS_COMPAT_STATUS_OKAY(cidoo_behavior_lcd_tog) */

#undef DT_DRV_COMPAT

/* ── &cidoo_lcd_mode ─────────────────────────────────────────────────────── */
#define DT_DRV_COMPAT cidoo_behavior_lcd_mode

#if DT_HAS_COMPAT_STATUS_OKAY(DT_DRV_COMPAT)

static int on_lcd_mode_pressed(struct zmk_behavior_binding *binding,
			       struct zmk_behavior_binding_event event)
{
	ARG_UNUSED(binding);
	ARG_UNUSED(event);
	cidoo_lcd_cycle_mode();
	return ZMK_BEHAVIOR_OPAQUE;
}

static int on_lcd_mode_released(struct zmk_behavior_binding *binding,
				struct zmk_behavior_binding_event event)
{
	ARG_UNUSED(binding);
	ARG_UNUSED(event);
	return ZMK_BEHAVIOR_OPAQUE;
}

static const struct behavior_driver_api behavior_cidoo_lcd_mode_api = {
	.binding_pressed = on_lcd_mode_pressed,
	.binding_released = on_lcd_mode_released,
#if IS_ENABLED(CONFIG_ZMK_BEHAVIOR_METADATA)
	.get_parameter_metadata = zmk_behavior_get_empty_param_metadata,
#endif
};

BEHAVIOR_DT_INST_DEFINE(0, NULL, NULL, NULL, NULL, POST_KERNEL,
			CONFIG_KERNEL_INIT_PRIORITY_DEFAULT,
			&behavior_cidoo_lcd_mode_api);

#endif /* DT_HAS_COMPAT_STATUS_OKAY(cidoo_behavior_lcd_mode) */

#undef DT_DRV_COMPAT

/* ── &cidoo_lcd_bri_up ───────────────────────────────────────────────────── */
#define DT_DRV_COMPAT cidoo_behavior_lcd_bri_up

#if DT_HAS_COMPAT_STATUS_OKAY(DT_DRV_COMPAT)

static int on_lcd_bri_up_pressed(struct zmk_behavior_binding *binding,
				 struct zmk_behavior_binding_event event)
{
	ARG_UNUSED(binding);
	ARG_UNUSED(event);
	cidoo_lcd_step_brightness(+1);
	return ZMK_BEHAVIOR_OPAQUE;
}

static int on_lcd_bri_up_released(struct zmk_behavior_binding *binding,
				  struct zmk_behavior_binding_event event)
{
	ARG_UNUSED(binding);
	ARG_UNUSED(event);
	return ZMK_BEHAVIOR_OPAQUE;
}

static const struct behavior_driver_api behavior_cidoo_lcd_bri_up_api = {
	.binding_pressed = on_lcd_bri_up_pressed,
	.binding_released = on_lcd_bri_up_released,
#if IS_ENABLED(CONFIG_ZMK_BEHAVIOR_METADATA)
	.get_parameter_metadata = zmk_behavior_get_empty_param_metadata,
#endif
};

BEHAVIOR_DT_INST_DEFINE(0, NULL, NULL, NULL, NULL, POST_KERNEL,
			CONFIG_KERNEL_INIT_PRIORITY_DEFAULT,
			&behavior_cidoo_lcd_bri_up_api);

#endif /* DT_HAS_COMPAT_STATUS_OKAY(cidoo_behavior_lcd_bri_up) */

#undef DT_DRV_COMPAT

/* ── &cidoo_lcd_bri_dn ───────────────────────────────────────────────────── */
#define DT_DRV_COMPAT cidoo_behavior_lcd_bri_dn

#if DT_HAS_COMPAT_STATUS_OKAY(DT_DRV_COMPAT)

static int on_lcd_bri_dn_pressed(struct zmk_behavior_binding *binding,
				 struct zmk_behavior_binding_event event)
{
	ARG_UNUSED(binding);
	ARG_UNUSED(event);
	cidoo_lcd_step_brightness(-1);
	return ZMK_BEHAVIOR_OPAQUE;
}

static int on_lcd_bri_dn_released(struct zmk_behavior_binding *binding,
				  struct zmk_behavior_binding_event event)
{
	ARG_UNUSED(binding);
	ARG_UNUSED(event);
	return ZMK_BEHAVIOR_OPAQUE;
}

static const struct behavior_driver_api behavior_cidoo_lcd_bri_dn_api = {
	.binding_pressed = on_lcd_bri_dn_pressed,
	.binding_released = on_lcd_bri_dn_released,
#if IS_ENABLED(CONFIG_ZMK_BEHAVIOR_METADATA)
	.get_parameter_metadata = zmk_behavior_get_empty_param_metadata,
#endif
};

BEHAVIOR_DT_INST_DEFINE(0, NULL, NULL, NULL, NULL, POST_KERNEL,
			CONFIG_KERNEL_INIT_PRIORITY_DEFAULT,
			&behavior_cidoo_lcd_bri_dn_api);

#endif /* DT_HAS_COMPAT_STATUS_OKAY(cidoo_behavior_lcd_bri_dn) */

#undef DT_DRV_COMPAT

/* ── &cidoo_lcd_to_dn ────────────────────────────────────────────────────── */
#define DT_DRV_COMPAT cidoo_behavior_lcd_to_dn

#if DT_HAS_COMPAT_STATUS_OKAY(DT_DRV_COMPAT)

static int on_lcd_to_dn_pressed(struct zmk_behavior_binding *binding,
				struct zmk_behavior_binding_event event)
{
	ARG_UNUSED(binding);
	ARG_UNUSED(event);
	cidoo_lcd_step_timeout(-1);
	return ZMK_BEHAVIOR_OPAQUE;
}

static int on_lcd_to_dn_released(struct zmk_behavior_binding *binding,
				 struct zmk_behavior_binding_event event)
{
	ARG_UNUSED(binding);
	ARG_UNUSED(event);
	return ZMK_BEHAVIOR_OPAQUE;
}

static const struct behavior_driver_api behavior_cidoo_lcd_to_dn_api = {
	.binding_pressed = on_lcd_to_dn_pressed,
	.binding_released = on_lcd_to_dn_released,
#if IS_ENABLED(CONFIG_ZMK_BEHAVIOR_METADATA)
	.get_parameter_metadata = zmk_behavior_get_empty_param_metadata,
#endif
};

BEHAVIOR_DT_INST_DEFINE(0, NULL, NULL, NULL, NULL, POST_KERNEL,
			CONFIG_KERNEL_INIT_PRIORITY_DEFAULT,
			&behavior_cidoo_lcd_to_dn_api);

#endif /* DT_HAS_COMPAT_STATUS_OKAY(cidoo_behavior_lcd_to_dn) */

#undef DT_DRV_COMPAT

/* ── &cidoo_lcd_to_up ────────────────────────────────────────────────────── */
#define DT_DRV_COMPAT cidoo_behavior_lcd_to_up

#if DT_HAS_COMPAT_STATUS_OKAY(DT_DRV_COMPAT)

static int on_lcd_to_up_pressed(struct zmk_behavior_binding *binding,
				struct zmk_behavior_binding_event event)
{
	ARG_UNUSED(binding);
	ARG_UNUSED(event);
	cidoo_lcd_step_timeout(+1);
	return ZMK_BEHAVIOR_OPAQUE;
}

static int on_lcd_to_up_released(struct zmk_behavior_binding *binding,
				 struct zmk_behavior_binding_event event)
{
	ARG_UNUSED(binding);
	ARG_UNUSED(event);
	return ZMK_BEHAVIOR_OPAQUE;
}

static const struct behavior_driver_api behavior_cidoo_lcd_to_up_api = {
	.binding_pressed = on_lcd_to_up_pressed,
	.binding_released = on_lcd_to_up_released,
#if IS_ENABLED(CONFIG_ZMK_BEHAVIOR_METADATA)
	.get_parameter_metadata = zmk_behavior_get_empty_param_metadata,
#endif
};

BEHAVIOR_DT_INST_DEFINE(0, NULL, NULL, NULL, NULL, POST_KERNEL,
			CONFIG_KERNEL_INIT_PRIORITY_DEFAULT,
			&behavior_cidoo_lcd_to_up_api);

#endif /* DT_HAS_COMPAT_STATUS_OKAY(cidoo_behavior_lcd_to_up) */

#undef DT_DRV_COMPAT

/* ── &cidoo_lcd_clk_fmt ──────────────────────────────────────────────────── */
#define DT_DRV_COMPAT cidoo_behavior_lcd_clk_fmt

#if DT_HAS_COMPAT_STATUS_OKAY(DT_DRV_COMPAT)

static int on_lcd_clk_fmt_pressed(struct zmk_behavior_binding *binding,
				  struct zmk_behavior_binding_event event)
{
	ARG_UNUSED(binding);
	ARG_UNUSED(event);
	cidoo_lcd_toggle_clock_12h();
	return ZMK_BEHAVIOR_OPAQUE;
}

static int on_lcd_clk_fmt_released(struct zmk_behavior_binding *binding,
				   struct zmk_behavior_binding_event event)
{
	ARG_UNUSED(binding);
	ARG_UNUSED(event);
	return ZMK_BEHAVIOR_OPAQUE;
}

static const struct behavior_driver_api behavior_cidoo_lcd_clk_fmt_api = {
	.binding_pressed = on_lcd_clk_fmt_pressed,
	.binding_released = on_lcd_clk_fmt_released,
#if IS_ENABLED(CONFIG_ZMK_BEHAVIOR_METADATA)
	.get_parameter_metadata = zmk_behavior_get_empty_param_metadata,
#endif
};

BEHAVIOR_DT_INST_DEFINE(0, NULL, NULL, NULL, NULL, POST_KERNEL,
			CONFIG_KERNEL_INIT_PRIORITY_DEFAULT,
			&behavior_cidoo_lcd_clk_fmt_api);

#endif /* DT_HAS_COMPAT_STATUS_OKAY(cidoo_behavior_lcd_clk_fmt) */
