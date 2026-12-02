/*
 * Copyright (c) 2026 scholzri
 * SPDX-License-Identifier: Apache-2.0
 *
 * &bt_sel_ble N: select BLE profile N, like &bt BT_SEL N, and switch the
 * output from USB to BLE: pressing a profile key means the user wants to
 * type over BLE. Connection events and the open profile timeout's return
 * call zmk_ble_prof_select() directly and keep the output as it is.
 */

#define DT_DRV_COMPAT rainy_behavior_bt_sel_ble

#include <errno.h>
#include <zephyr/device.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <drivers/behavior.h>
#include <zmk/behavior.h>
#include <zmk/ble.h>
#include <zmk/endpoints.h>
#if IS_ENABLED(CONFIG_CIDOO_HW)
#include "cidoo_hw.h"
#endif

LOG_MODULE_REGISTER(behavior_bt_sel_ble, CONFIG_ZMK_LOG_LEVEL);

#if DT_HAS_COMPAT_STATUS_OKAY(DT_DRV_COMPAT)

#if IS_ENABLED(CONFIG_ZMK_BEHAVIOR_METADATA)

static const struct behavior_parameter_value_metadata profile_values[] = {
    {
        .display_name = "Profile",
        .type = BEHAVIOR_PARAMETER_VALUE_TYPE_RANGE,
        .range = {.min = 0, .max = ZMK_BLE_PROFILE_COUNT - 1},
    },
};

static const struct behavior_parameter_metadata_set profile_set = {
    .param1_values = profile_values,
    .param1_values_len = ARRAY_SIZE(profile_values),
};

static const struct behavior_parameter_metadata metadata = {
    .sets_len = 1,
    .sets = &profile_set,
};

#endif // IS_ENABLED(CONFIG_ZMK_BEHAVIOR_METADATA)

static int on_bt_sel_ble_pressed(struct zmk_behavior_binding *binding,
                                 struct zmk_behavior_binding_event event) {
    ARG_UNUSED(event);
#if IS_ENABLED(CONFIG_CIDOO_HW)
    /* Slide switch exclusively controls transport: ignore BLE profile selection
     * when the switch is in USB or 2.4 GHz mode. */
    if (cidoo_hw_get_mode() != CIDOO_MODE_BLE) {
        return ZMK_BEHAVIOR_OPAQUE;
    }
#endif
    int err = zmk_ble_prof_select(binding->param1);

    if (err) {
        LOG_ERR("Selecting BLE profile %d failed (%d)", binding->param1, err);
        return err;
    }
#if !IS_ENABLED(CONFIG_CIDOO_HW)
    if (zmk_endpoint_get_preferred_transport() == ZMK_TRANSPORT_USB) {
        zmk_endpoint_set_preferred_transport(ZMK_TRANSPORT_BLE);
    }
#endif
    return ZMK_BEHAVIOR_OPAQUE;
}

static int on_bt_sel_ble_released(struct zmk_behavior_binding *binding,
                                  struct zmk_behavior_binding_event event) {
    ARG_UNUSED(binding);
    ARG_UNUSED(event);
    return ZMK_BEHAVIOR_OPAQUE;
}

static const struct behavior_driver_api behavior_bt_sel_ble_api = {
    .binding_pressed = on_bt_sel_ble_pressed,
    .binding_released = on_bt_sel_ble_released,
#if IS_ENABLED(CONFIG_ZMK_BEHAVIOR_METADATA)
    .parameter_metadata = &metadata,
#endif
};

BEHAVIOR_DT_INST_DEFINE(0, NULL, NULL, NULL, NULL, POST_KERNEL,
                        CONFIG_KERNEL_INIT_PRIORITY_DEFAULT, &behavior_bt_sel_ble_api);

#endif /* DT_HAS_COMPAT_STATUS_OKAY(rainy_behavior_bt_sel_ble) */

#undef DT_DRV_COMPAT

/* ── &cidoo_bt_clr: hold 2 s to clear active BLE bond (BLE mode only) ────── */
#define DT_DRV_COMPAT cidoo_behavior_bt_clr

#if DT_HAS_COMPAT_STATUS_OKAY(DT_DRV_COMPAT)

#define BT_CLR_HOLD_MS 2000

static void bt_clr_hold_work_cb(struct k_work *work) {
    ARG_UNUSED(work);
#if IS_ENABLED(CONFIG_CIDOO_HW)
    if (cidoo_hw_get_mode() != CIDOO_MODE_BLE) {
        return;
    }
#endif
    LOG_INF("BLE clear hold (%d ms) reached: clearing active profile %d bond",
            BT_CLR_HOLD_MS, zmk_ble_active_profile_index());
    zmk_ble_clear_bonds();
}

static K_WORK_DELAYABLE_DEFINE(bt_clr_hold_work, bt_clr_hold_work_cb);

static int on_bt_clr_pressed(struct zmk_behavior_binding *binding,
                             struct zmk_behavior_binding_event event) {
    ARG_UNUSED(binding);
    ARG_UNUSED(event);
#if IS_ENABLED(CONFIG_CIDOO_HW)
    if (cidoo_hw_get_mode() != CIDOO_MODE_BLE) {
        return ZMK_BEHAVIOR_OPAQUE;
    }
#endif
    k_work_reschedule(&bt_clr_hold_work, K_MSEC(BT_CLR_HOLD_MS));
    return ZMK_BEHAVIOR_OPAQUE;
}

static int on_bt_clr_released(struct zmk_behavior_binding *binding,
                              struct zmk_behavior_binding_event event) {
    ARG_UNUSED(binding);
    ARG_UNUSED(event);
    k_work_cancel_delayable(&bt_clr_hold_work);
    return ZMK_BEHAVIOR_OPAQUE;
}

static const struct behavior_driver_api behavior_cidoo_bt_clr_api = {
    .binding_pressed = on_bt_clr_pressed,
    .binding_released = on_bt_clr_released,
#if IS_ENABLED(CONFIG_ZMK_BEHAVIOR_METADATA)
    .get_parameter_metadata = zmk_behavior_get_empty_param_metadata,
#endif
};

BEHAVIOR_DT_INST_DEFINE(0, NULL, NULL, NULL, NULL, POST_KERNEL,
                        CONFIG_KERNEL_INIT_PRIORITY_DEFAULT, &behavior_cidoo_bt_clr_api);

#endif /* DT_HAS_COMPAT_STATUS_OKAY(cidoo_behavior_bt_clr) */
