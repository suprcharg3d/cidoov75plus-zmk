/*
 * Copyright (c) 2026 CIDOO V75 Plus ZMK Port
 * SPDX-License-Identifier: Apache-2.0
 *
 * &cidoo_rf24g_pair: triggers 2.4 GHz dongle pairing (bound to Fn+4).
 */

#define DT_DRV_COMPAT cidoo_behavior_rf24g_pair

#include <zephyr/device.h>
#include <drivers/behavior.h>
#include <zmk/behavior.h>

#include "cidoo_rf24g.h"

#if DT_HAS_COMPAT_STATUS_OKAY(DT_DRV_COMPAT)

static int on_rf24g_pair_pressed(struct zmk_behavior_binding *binding,
				 struct zmk_behavior_binding_event event)
{
	ARG_UNUSED(binding);
	ARG_UNUSED(event);
#if IS_ENABLED(CONFIG_CIDOO_RF24G)
	cidoo_rf24g_start_pairing();
#endif
	return ZMK_BEHAVIOR_OPAQUE;
}

static int on_rf24g_pair_released(struct zmk_behavior_binding *binding,
				  struct zmk_behavior_binding_event event)
{
	ARG_UNUSED(binding);
	ARG_UNUSED(event);
	return ZMK_BEHAVIOR_OPAQUE;
}

static const struct behavior_driver_api behavior_cidoo_rf24g_pair_api = {
	.binding_pressed = on_rf24g_pair_pressed,
	.binding_released = on_rf24g_pair_released,
#if IS_ENABLED(CONFIG_ZMK_BEHAVIOR_METADATA)
	.get_parameter_metadata = zmk_behavior_get_empty_param_metadata,
#endif
};

BEHAVIOR_DT_INST_DEFINE(0, NULL, NULL, NULL, NULL, POST_KERNEL,
			CONFIG_KERNEL_INIT_PRIORITY_DEFAULT,
			&behavior_cidoo_rf24g_pair_api);

#endif /* DT_HAS_COMPAT_STATUS_OKAY(DT_DRV_COMPAT) */
