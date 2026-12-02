/*
 * Copyright (c) 2026 CIDOO V75 Plus ZMK Port
 * SPDX-License-Identifier: Apache-2.0
 *
 * &cidoo_os_tog: toggles Mac (Layer 0) <-> Win (Layer 1) and persists to NVS.
 * Exposed in ZMK Studio under "Mac/Win Toggle".
 */

#define DT_DRV_COMPAT cidoo_behavior_os_tog

#include <zephyr/device.h>
#include <drivers/behavior.h>
#include <zmk/behavior.h>

#include "cidoo_hw.h"

#if DT_HAS_COMPAT_STATUS_OKAY(DT_DRV_COMPAT)

static int on_os_tog_pressed(struct zmk_behavior_binding *binding,
			     struct zmk_behavior_binding_event event)
{
	ARG_UNUSED(binding);
	ARG_UNUSED(event);
#if IS_ENABLED(CONFIG_CIDOO_HW)
	cidoo_hw_toggle_os_mode();
#endif
	return ZMK_BEHAVIOR_OPAQUE;
}

static int on_os_tog_released(struct zmk_behavior_binding *binding,
			      struct zmk_behavior_binding_event event)
{
	ARG_UNUSED(binding);
	ARG_UNUSED(event);
	return ZMK_BEHAVIOR_OPAQUE;
}

static const struct behavior_driver_api behavior_cidoo_os_tog_api = {
	.binding_pressed = on_os_tog_pressed,
	.binding_released = on_os_tog_released,
#if IS_ENABLED(CONFIG_ZMK_BEHAVIOR_METADATA)
	.get_parameter_metadata = zmk_behavior_get_empty_param_metadata,
#endif
};

BEHAVIOR_DT_INST_DEFINE(0, NULL, NULL, NULL, NULL, POST_KERNEL,
			CONFIG_KERNEL_INIT_PRIORITY_DEFAULT,
			&behavior_cidoo_os_tog_api);

#endif /* DT_HAS_COMPAT_STATUS_OKAY(cidoo_behavior_os_tog) */

#undef DT_DRV_COMPAT

/* ── &cidoo_sleep_now ────────────────────────────────────────────────────── */
#define DT_DRV_COMPAT cidoo_behavior_sleep_now

#if DT_HAS_COMPAT_STATUS_OKAY(DT_DRV_COMPAT)

static int on_sleep_now_pressed(struct zmk_behavior_binding *binding,
				struct zmk_behavior_binding_event event)
{
	ARG_UNUSED(binding);
	ARG_UNUSED(event);
#if IS_ENABLED(CONFIG_RAINY75_SLEEP)
	/* Ignore Fn+/ during the first 2 s after boot so holding Fn+/ to wake
	 * from manual deep sleep never immediately re-triggers sleep. */
	if (k_uptime_get() < 2000LL) {
		return ZMK_BEHAVIOR_OPAQUE;
	}
	cidoo_sleep_trigger_now();
#endif
	return ZMK_BEHAVIOR_OPAQUE;
}

static int on_sleep_now_released(struct zmk_behavior_binding *binding,
				 struct zmk_behavior_binding_event event)
{
	ARG_UNUSED(binding);
	ARG_UNUSED(event);
	return ZMK_BEHAVIOR_OPAQUE;
}

static const struct behavior_driver_api behavior_cidoo_sleep_now_api = {
	.binding_pressed = on_sleep_now_pressed,
	.binding_released = on_sleep_now_released,
#if IS_ENABLED(CONFIG_ZMK_BEHAVIOR_METADATA)
	.get_parameter_metadata = zmk_behavior_get_empty_param_metadata,
#endif
};

BEHAVIOR_DT_INST_DEFINE(0, NULL, NULL, NULL, NULL, POST_KERNEL,
			CONFIG_KERNEL_INIT_PRIORITY_DEFAULT,
			&behavior_cidoo_sleep_now_api);

#endif /* DT_HAS_COMPAT_STATUS_OKAY(cidoo_behavior_sleep_now) */

#undef DT_DRV_COMPAT

/* ── &cidoo_sleep_to_dn ──────────────────────────────────────────────────── */
#define DT_DRV_COMPAT cidoo_behavior_sleep_to_dn

#if DT_HAS_COMPAT_STATUS_OKAY(DT_DRV_COMPAT)

static int on_sleep_to_dn_pressed(struct zmk_behavior_binding *binding,
				  struct zmk_behavior_binding_event event)
{
	ARG_UNUSED(binding);
	ARG_UNUSED(event);
#if IS_ENABLED(CONFIG_CIDOO_HW)
	cidoo_hw_step_sleep_timeout(-1);
#endif
	return ZMK_BEHAVIOR_OPAQUE;
}

static int on_sleep_to_dn_released(struct zmk_behavior_binding *binding,
				   struct zmk_behavior_binding_event event)
{
	ARG_UNUSED(binding);
	ARG_UNUSED(event);
	return ZMK_BEHAVIOR_OPAQUE;
}

static const struct behavior_driver_api behavior_cidoo_sleep_to_dn_api = {
	.binding_pressed = on_sleep_to_dn_pressed,
	.binding_released = on_sleep_to_dn_released,
#if IS_ENABLED(CONFIG_ZMK_BEHAVIOR_METADATA)
	.get_parameter_metadata = zmk_behavior_get_empty_param_metadata,
#endif
};

BEHAVIOR_DT_INST_DEFINE(0, NULL, NULL, NULL, NULL, POST_KERNEL,
			CONFIG_KERNEL_INIT_PRIORITY_DEFAULT,
			&behavior_cidoo_sleep_to_dn_api);

#endif /* DT_HAS_COMPAT_STATUS_OKAY(cidoo_behavior_sleep_to_dn) */

#undef DT_DRV_COMPAT

/* ── &cidoo_sleep_to_up ──────────────────────────────────────────────────── */
#define DT_DRV_COMPAT cidoo_behavior_sleep_to_up

#if DT_HAS_COMPAT_STATUS_OKAY(DT_DRV_COMPAT)

static int on_sleep_to_up_pressed(struct zmk_behavior_binding *binding,
				  struct zmk_behavior_binding_event event)
{
	ARG_UNUSED(binding);
	ARG_UNUSED(event);
#if IS_ENABLED(CONFIG_CIDOO_HW)
	cidoo_hw_step_sleep_timeout(+1);
#endif
	return ZMK_BEHAVIOR_OPAQUE;
}

static int on_sleep_to_up_released(struct zmk_behavior_binding *binding,
				   struct zmk_behavior_binding_event event)
{
	ARG_UNUSED(binding);
	ARG_UNUSED(event);
	return ZMK_BEHAVIOR_OPAQUE;
}

static const struct behavior_driver_api behavior_cidoo_sleep_to_up_api = {
	.binding_pressed = on_sleep_to_up_pressed,
	.binding_released = on_sleep_to_up_released,
#if IS_ENABLED(CONFIG_ZMK_BEHAVIOR_METADATA)
	.get_parameter_metadata = zmk_behavior_get_empty_param_metadata,
#endif
};

BEHAVIOR_DT_INST_DEFINE(0, NULL, NULL, NULL, NULL, POST_KERNEL,
			CONFIG_KERNEL_INIT_PRIORITY_DEFAULT,
			&behavior_cidoo_sleep_to_up_api);

#endif /* DT_HAS_COMPAT_STATUS_OKAY(cidoo_behavior_sleep_to_up) */
