/* Host-test devicetree shim for the roba_pointer processor. */
#ifndef ROBA_TEST_DT_H
#define ROBA_TEST_DT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifndef CONFIG_SETTINGS
#define CONFIG_SETTINGS 1
#endif
#define CONFIG_ZMK_LOG_LEVEL 0
#define IS_ENABLED(option) (option)

#ifndef P_scale_x
#define P_scale_x 100
#endif
#ifndef P_scale_y
#define P_scale_y 100
#endif
#ifndef P_rotation_deg
#define P_rotation_deg 0
#endif
#ifndef P_min_factor
#define P_min_factor 1000
#endif
#ifndef P_max_factor
#define P_max_factor 3500
#endif
#ifndef P_speed_threshold
#define P_speed_threshold 350
#endif
#ifndef P_speed_max
#define P_speed_max 2800
#endif
#ifndef P_accel_exp
#define P_accel_exp 2
#endif
#ifndef P_smooth
#define P_smooth 0
#endif

#define DT_INST_PROP(n, prop) P_##prop
#define DT_INST_FOREACH_STATUS_OKAY(fn) fn(0)
#define POST_KERNEL 0
#define CONFIG_KERNEL_INIT_PRIORITY_DEFAULT 0

#include "zephyr/device.h"

#define DEVICE_DT_INST_DEFINE(n, init_fn, pm, data_, cfg_, level, prio, api_) \
    static struct device roba_test_device_##n = {                             \
        .config = (cfg_),                                                     \
        .data = (data_),                                                      \
        .api = (api_),                                                        \
    };                                                                        \
    static int roba_test_init_##n(void) {                                     \
        return init_fn(&roba_test_device_##n);                                \
    }                                                                         \
    extern int roba_test_device_decl_##n

#endif
