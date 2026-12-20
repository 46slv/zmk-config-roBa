/*
 * roBa vector pointer input processor.
 *
 * Processes relative X/Y trackball events as one 2D vector so that:
 *   - a single vector-speed gain is applied to both axes (no diagonal
 *     angle distortion from per-axis acceleration),
 *   - an optional integer-degree rotation mixes axes (X-only input can
 *     correctly produce Y output),
 *   - per-axis fractional remainders preserve smoothness at low speed,
 *   - per-axis sign reversal only clears that axis's remainder/EMA and
 *     never forces the shared acceleration gain back to min-factor,
 *   - speed is EMA-smoothed from the current report's predicted vector
 *     (first report uses the nominal 8ms period) and committed from the
 *     exact 2D pair so there is no two-frame lag or abrupt jump,
 *   - dt is clamped to [6, 40] ms for speed evaluation,
 *   - outputs are saturated to the int16 HID boundary before leaving,
 *     eliminating the strong-flick overflow reversal.
 *
 * The processor mutates each incoming REL_X / REL_Y event in place and
 * returns ZMK_INPUT_PROC_CONTINUE, so downstream zip_temp_layer (AML) and
 * zip_mouse_gesture see both axes in their normal X-then-Y order.
 * Input events arrive as X(sync=false) followed by Y(sync=true); the X
 * axis is transformed as soon as X arrives, and the Y axis is transformed
 * when Y arrives using the X value held for the same report.  Rotation's
 * X coefficient uses the previous report's Y for the exact steady-state
 * matrix; Y-only rotation therefore converges from the second report.
 * Because both axes of a report use the same stored gain, the output angle
 * is preserved even while accelerating (per-axis gain skew is impossible).
 *
 * Runtime configuration + NVS persistence mirror the roba_scroll runtime
 * design: a dedicated io_lock serialises flash operations outside
 * runtime_lock so input handling and status reads never block during NVS
 * I/O.
 *
 * Self-contained MIT implementation; SPDX-License-Identifier: MIT
 */

#define DT_DRV_COMPAT zmk_input_processor_roba_pointer

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/input/input.h>
#include <drivers/input_processor.h>

#if IS_ENABLED(CONFIG_SETTINGS)
#include <zephyr/settings/settings.h>
#endif

#include <zmk/roba_pointer_runtime.h>

#include "roba_pointer_math.h"

LOG_MODULE_REGISTER(roba_pointer, CONFIG_ZMK_LOG_LEVEL);

struct roba_pointer_data {
    const struct device *dev;

    /* Active (RAM) and persisted-baseline copies of the DT configuration.
     * active_cfg is the only config read by the event path. */
    struct roba_pointer_config active_cfg;
    struct roba_pointer_config saved_cfg;
    bool has_saved;
    bool dirty;
    struct k_mutex runtime_lock;

    /* Per-report / vector state. */
    bool report_open;
    bool timing_valid;
    int32_t cur_raw_x;
    int32_t cur_raw_y;
    int32_t last_raw_x;
    int32_t last_raw_y;
    bool have_prev_pair;
    int64_t last_pair_time_ms;
    int64_t last_event_time_ms;
    int32_t gain_current;
    int32_t speed_ema_cps;
    bool speed_ema_valid;

    /* Fractional remainders in milli-counts (1/1000 output count). */
    int64_t rem_x_milli;
    int64_t rem_y_milli;

    /* Optional output EMA state in milli-counts. */
    int64_t ema_x_milli;
    int64_t ema_y_milli;
    bool ema_x_valid;
    bool ema_y_valid;
};

static struct roba_pointer_data *roba_pointer_runtime_target;
static const struct roba_pointer_config *roba_pointer_runtime_defaults;

static void roba_pointer_reset_state(struct roba_pointer_data *data) {
    data->report_open = false;
    data->timing_valid = false;
    data->cur_raw_x = 0;
    data->cur_raw_y = 0;
    data->last_raw_x = 0;
    data->last_raw_y = 0;
    data->have_prev_pair = false;
    data->last_pair_time_ms = 0;
    data->last_event_time_ms = 0;
    data->gain_current = data->active_cfg.min_factor;
    data->speed_ema_cps = 0;
    data->speed_ema_valid = false;
    data->rem_x_milli = 0;
    data->rem_y_milli = 0;
    data->ema_x_milli = 0;
    data->ema_y_milli = 0;
    data->ema_x_valid = false;
    data->ema_y_valid = false;
}

static int32_t roba_pointer_clamp_dt_ms(int64_t dt) {
    if (dt < ROBA_POINTER_MIN_DT_MS) return ROBA_POINTER_MIN_DT_MS;
    if (dt > ROBA_POINTER_MAX_DT_MS) return ROBA_POINTER_MAX_DT_MS;
    return (int32_t)dt;
}

static void roba_pointer_begin_report(struct roba_pointer_data *data,
                                      int32_t first_raw_x, int32_t first_raw_y,
                                      int64_t now) {
    const struct roba_pointer_config *cfg = &data->active_cfg;
    bool idle = !data->timing_valid ||
                (now - data->last_event_time_ms) > ROBA_POINTER_IDLE_MS;

    if (idle) {
        data->last_raw_x = 0;
        data->last_raw_y = 0;
        data->have_prev_pair = false;
        data->rem_x_milli = 0;
        data->rem_y_milli = 0;
        data->ema_x_milli = 0;
        data->ema_y_milli = 0;
        data->ema_x_valid = false;
        data->ema_y_valid = false;
        data->speed_ema_cps = 0;
        data->speed_ema_valid = false;
    }

    /* Predict this report's vector before the full 2D pair is known: an
     * X-first report pairs the new X with the previous Y; a Y-only start
     * has no X component.  The first report uses the nominal 125Hz period
     * so it accelerates immediately without a dt=1ms spike. */
    bool y_only = (first_raw_x == 0 && first_raw_y != 0);
    int32_t pred_x = y_only ? 0 : first_raw_x;
    int32_t pred_y = y_only ? first_raw_y : data->last_raw_y;
    bool pred_zero = (pred_x == 0 && pred_y == 0);

    int32_t eff_speed;
    if (idle || !data->have_prev_pair || !data->speed_ema_valid) {
        int32_t inst_speed =
            pred_zero ? 0
                      : roba_pointer_vector_speed_cps(pred_x, pred_y,
                                                      ROBA_POINTER_NOMINAL_DT_MS);
        data->speed_ema_cps = inst_speed;
        data->speed_ema_valid = true;
        eff_speed = inst_speed;
    } else {
        int32_t dt_ms = roba_pointer_clamp_dt_ms(now - data->last_pair_time_ms);
        int32_t inst_speed =
            pred_zero ? data->speed_ema_cps
                      : roba_pointer_vector_speed_cps(pred_x, pred_y, dt_ms);
        eff_speed = roba_pointer_speed_ema(data->speed_ema_cps, inst_speed);
    }

    data->gain_current = roba_pointer_accel_factor(
        eff_speed, cfg->min_factor, cfg->max_factor, cfg->speed_threshold,
        cfg->speed_max, cfg->accel_exp);
    data->last_event_time_ms = now;
    data->timing_valid = true;
    data->report_open = true;
}

static void roba_pointer_finish_report(struct roba_pointer_data *data, int32_t raw_x,
                                       int32_t raw_y, int64_t now) {
    if (data->have_prev_pair) {
        if (data->last_raw_x != 0 && raw_x != 0 &&
            ((data->last_raw_x > 0) != (raw_x > 0))) {
            /* Clear only the reversing axis; the other axis keeps its
             * fractional remainder, EMA and the shared acceleration gain. */
            data->rem_x_milli = 0;
            data->ema_x_milli = 0;
            data->ema_x_valid = false;
        }
        if (data->last_raw_y != 0 && raw_y != 0 &&
            ((data->last_raw_y > 0) != (raw_y > 0))) {
            data->rem_y_milli = 0;
            data->ema_y_milli = 0;
            data->ema_y_valid = false;
        }
    }

    /* Commit the speed EMA from the exact completed 2D pair so the next
     * report's first axis starts from the true vector speed.  A zero report
     * never crushes the EMA to zero. */
    if (raw_x != 0 || raw_y != 0) {
        bool first_report = !data->have_prev_pair;
        int32_t dt_ms =
            first_report
                ? ROBA_POINTER_NOMINAL_DT_MS
                : roba_pointer_clamp_dt_ms(now - data->last_pair_time_ms);
        int32_t true_speed = roba_pointer_vector_speed_cps(raw_x, raw_y, dt_ms);
        if (first_report || !data->speed_ema_valid) {
            data->speed_ema_cps = true_speed;
            data->speed_ema_valid = true;
        } else {
            data->speed_ema_cps = roba_pointer_speed_ema(data->speed_ema_cps, true_speed);
        }
    }

    data->last_raw_x = raw_x;
    data->last_raw_y = raw_y;
    data->have_prev_pair = true;
    data->last_pair_time_ms = now;
    data->last_event_time_ms = now;
    data->report_open = false;
}

static int32_t roba_pointer_emit_axis(struct roba_pointer_data *data, bool is_x,
                                      int64_t rot_q15) {
    const struct roba_pointer_config *cfg = &data->active_cfg;
    int32_t scale = is_x ? cfg->scale_x : cfg->scale_y;
    int64_t target = roba_pointer_axis_milli(rot_q15, scale, data->gain_current);
    int64_t smoothed;

    if (cfg->smooth > 0) {
        int64_t *ema = is_x ? &data->ema_x_milli : &data->ema_y_milli;
        bool *valid = is_x ? &data->ema_x_valid : &data->ema_y_valid;
        if (!*valid) {
            *ema = target;
            *valid = true;
        } else {
            *ema = roba_pointer_smooth_milli(*ema, target, cfg->smooth);
        }
        smoothed = *ema;
    } else {
        smoothed = target;
        if (is_x) {
            data->ema_x_milli = target;
        } else {
            data->ema_y_milli = target;
        }
    }

    int64_t *rem = is_x ? &data->rem_x_milli : &data->rem_y_milli;
    int64_t total = smoothed + *rem;
    int64_t out = total / ROBA_POINTER_PERMILLE;
    int64_t new_rem = total - out * ROBA_POINTER_PERMILLE;
    if (out > INT16_MAX) {
        out = INT16_MAX;
        new_rem = 0;
    } else if (out < INT16_MIN) {
        out = INT16_MIN;
        new_rem = 0;
    }
    *rem = new_rem;
    return (int32_t)out;
}

static int roba_pointer_handle_event(const struct device *dev, struct input_event *event,
                                     uint32_t param1, uint32_t param2,
                                     struct zmk_input_processor_state *state) {
    (void)param1;
    (void)param2;
    (void)state;

    if (event->type != INPUT_EV_REL ||
        (event->code != INPUT_REL_X && event->code != INPUT_REL_Y)) {
        return ZMK_INPUT_PROC_CONTINUE;
    }

    struct roba_pointer_data *data = dev->data;
    const struct roba_pointer_config *cfg = &data->active_cfg;
    int32_t cos_q15;
    int32_t sin_q15;

    k_mutex_lock(&data->runtime_lock, K_FOREVER);
    int64_t now = k_uptime_get();
    roba_pointer_sin_cos_q15(cfg->rotation_deg, &sin_q15, &cos_q15);

    if (event->code == INPUT_REL_X) {
        int32_t raw_x = roba_pointer_clamp_raw(event->value);
        if (!data->report_open) {
            roba_pointer_begin_report(data, raw_x, 0, now);
        }
        data->cur_raw_x = raw_x;
        data->last_event_time_ms = now;
        int64_t rot_x = roba_pointer_rot_x_q15(raw_x, data->last_raw_y, cos_q15, sin_q15);
        event->value = roba_pointer_emit_axis(data, true, rot_x);
        if (event->sync) {
            roba_pointer_finish_report(data, raw_x, 0, now);
        }
    } else {
        int32_t raw_y = roba_pointer_clamp_raw(event->value);
        if (!data->report_open) {
            roba_pointer_begin_report(data, 0, raw_y, now);
            data->cur_raw_x = 0;
        }
        data->cur_raw_y = raw_y;
        data->last_event_time_ms = now;
        int64_t rot_y =
            roba_pointer_rot_y_q15(data->cur_raw_x, raw_y, cos_q15, sin_q15);
        event->value = roba_pointer_emit_axis(data, false, rot_y);
        if (event->sync) {
            roba_pointer_finish_report(data, data->cur_raw_x, raw_y, now);
        }
    }

    k_mutex_unlock(&data->runtime_lock);
    return ZMK_INPUT_PROC_CONTINUE;
}

/* ------------------------------------------------------------------ */
/* Runtime configuration API and NVS persistence                       */
/* ------------------------------------------------------------------ */

#define ROBA_POINTER_SETTINGS_KEY "roba/pointer"

#if IS_ENABLED(CONFIG_SETTINGS)
/* Serialises NVS flash operations against each other without holding a
 * processor's runtime_lock across the potentially long, BLE-synced flash
 * flush.  runtime_lock is only taken briefly to snapshot/commit. */
static struct k_mutex roba_pointer_io_lock = Z_MUTEX_INITIALIZER(roba_pointer_io_lock);
static uint8_t roba_pointer_save_blob[ROBA_POINTER_SETTINGS_BLOB_SIZE];
#endif

struct roba_pointer_field_desc {
    uint8_t id;
    int32_t min_val;
    int32_t max_val;
    uint32_t offset;
};

#define ROBA_PTR_CFG_OFFSET(member) ((uint32_t)offsetof(struct roba_pointer_config, member))

static const struct roba_pointer_field_desc
    roba_pointer_fields[ROBA_POINTER_FIELD_COUNT] = {
        [ROBA_POINTER_FIELD_SCALE_X - ROBA_POINTER_FIELD_FIRST] = {
            ROBA_POINTER_FIELD_SCALE_X, 10, 400, ROBA_PTR_CFG_OFFSET(scale_x)},
        [ROBA_POINTER_FIELD_SCALE_Y - ROBA_POINTER_FIELD_FIRST] = {
            ROBA_POINTER_FIELD_SCALE_Y, 10, 400, ROBA_PTR_CFG_OFFSET(scale_y)},
        [ROBA_POINTER_FIELD_ROTATION_DEG - ROBA_POINTER_FIELD_FIRST] = {
            ROBA_POINTER_FIELD_ROTATION_DEG, -180, 180,
            ROBA_PTR_CFG_OFFSET(rotation_deg)},
        [ROBA_POINTER_FIELD_MIN_FACTOR - ROBA_POINTER_FIELD_FIRST] = {
            ROBA_POINTER_FIELD_MIN_FACTOR, 200, 2000,
            ROBA_PTR_CFG_OFFSET(min_factor)},
        [ROBA_POINTER_FIELD_MAX_FACTOR - ROBA_POINTER_FIELD_FIRST] = {
            ROBA_POINTER_FIELD_MAX_FACTOR, 1000, 8000,
            ROBA_PTR_CFG_OFFSET(max_factor)},
        [ROBA_POINTER_FIELD_SPEED_THRESHOLD - ROBA_POINTER_FIELD_FIRST] = {
            ROBA_POINTER_FIELD_SPEED_THRESHOLD, 50, 3000,
            ROBA_PTR_CFG_OFFSET(speed_threshold)},
        [ROBA_POINTER_FIELD_SPEED_MAX - ROBA_POINTER_FIELD_FIRST] = {
            ROBA_POINTER_FIELD_SPEED_MAX, 200, 10000,
            ROBA_PTR_CFG_OFFSET(speed_max)},
        [ROBA_POINTER_FIELD_ACCEL_EXP - ROBA_POINTER_FIELD_FIRST] = {
            ROBA_POINTER_FIELD_ACCEL_EXP, 1, 3,
            ROBA_PTR_CFG_OFFSET(accel_exp)},
        [ROBA_POINTER_FIELD_SMOOTH - ROBA_POINTER_FIELD_FIRST] = {
            ROBA_POINTER_FIELD_SMOOTH, 0, 900,
            ROBA_PTR_CFG_OFFSET(smooth)},
};

static const struct roba_pointer_field_desc *
roba_pointer_field_desc_of(uint8_t field_id) {
    if (field_id < ROBA_POINTER_FIELD_FIRST || field_id > ROBA_POINTER_FIELD_LAST) {
        return NULL;
    }
    return &roba_pointer_fields[field_id - ROBA_POINTER_FIELD_FIRST];
}

static int32_t roba_pointer_cfg_get(const struct roba_pointer_config *cfg,
                                    const struct roba_pointer_field_desc *desc) {
    int32_t value;
    memcpy(&value, (const char *)cfg + desc->offset, sizeof value);
    return value;
}

static void roba_pointer_cfg_set(struct roba_pointer_config *cfg,
                                 const struct roba_pointer_field_desc *desc, int32_t value) {
    memcpy((char *)cfg + desc->offset, &value, sizeof value);
}

static bool roba_pointer_cfg_equal(const struct roba_pointer_config *a,
                                   const struct roba_pointer_config *b) {
    return memcmp(a, b, sizeof(*a)) == 0;
}

#if IS_ENABLED(CONFIG_SETTINGS)
static void roba_pointer_put_u32_le(uint8_t *dst, uint32_t value) {
    dst[0] = (uint8_t)(value & 0xFFu);
    dst[1] = (uint8_t)((value >> 8) & 0xFFu);
    dst[2] = (uint8_t)((value >> 16) & 0xFFu);
    dst[3] = (uint8_t)((value >> 24) & 0xFFu);
}

static uint32_t roba_pointer_get_u32_le(const uint8_t *src) {
    return (uint32_t)src[0] | ((uint32_t)src[1] << 8) | ((uint32_t)src[2] << 16) |
           ((uint32_t)src[3] << 24);
}

static void roba_pointer_serialize(const struct roba_pointer_config *cfg, uint8_t *blob) {
    blob[0] = (uint8_t)ROBA_POINTER_SETTINGS_VERSION;
    blob[1] = (uint8_t)ROBA_POINTER_FIELD_COUNT;
    blob[2] = 0;
    blob[3] = 0;
    for (uint8_t i = 0; i < ROBA_POINTER_FIELD_COUNT; i++) {
        roba_pointer_put_u32_le(blob + 4 + (size_t)i * 4,
                                (uint32_t)roba_pointer_cfg_get(cfg, &roba_pointer_fields[i]));
    }
}

static bool roba_pointer_deserialize(const uint8_t *blob,
                                     const struct roba_pointer_config *base,
                                     struct roba_pointer_config *out) {
    if (blob[0] != ROBA_POINTER_SETTINGS_VERSION ||
        blob[1] != ROBA_POINTER_FIELD_COUNT || blob[2] != 0 || blob[3] != 0) {
        return false;
    }
    struct roba_pointer_config next = *base;
    for (uint8_t i = 0; i < ROBA_POINTER_FIELD_COUNT; i++) {
        const struct roba_pointer_field_desc *desc = &roba_pointer_fields[i];
        int32_t value = (int32_t)roba_pointer_get_u32_le(blob + 4 + (size_t)i * 4);
        if (value < desc->min_val || value > desc->max_val) return false;
        roba_pointer_cfg_set(&next, desc, value);
    }
    *out = next;
    return true;
}

static int roba_pointer_settings_set(const char *key, size_t len, settings_read_cb read_cb,
                                     void *cb_arg) {
    /* The static handler covers exactly "roba/pointer"; any subkey is not
     * ours. */
    if (key != NULL && key[0] != '\0') return -ENOENT;

    struct roba_pointer_data *data = roba_pointer_runtime_target;
    if (data == NULL || roba_pointer_runtime_defaults == NULL) {
        LOG_WRN("roba/pointer: no runtime target, ignoring stored config");
        return 0;
    }
    if (len != ROBA_POINTER_SETTINGS_BLOB_SIZE) {
        LOG_WRN("roba/pointer: size %u != %u, using DT defaults", (unsigned)len,
                (unsigned)ROBA_POINTER_SETTINGS_BLOB_SIZE);
        return 0;
    }
    uint8_t blob[ROBA_POINTER_SETTINGS_BLOB_SIZE];
    ssize_t read = read_cb(cb_arg, blob, sizeof blob);
    if (read != (ssize_t)sizeof blob) {
        LOG_WRN("roba/pointer: short read (%d), using DT defaults", (int)read);
        return 0;
    }
    struct roba_pointer_config next;
    if (!roba_pointer_deserialize(blob, roba_pointer_runtime_defaults, &next)) {
        LOG_WRN("roba/pointer: invalid blob, using DT defaults");
        return 0;
    }

    k_mutex_lock(&data->runtime_lock, K_FOREVER);
    data->active_cfg = next;
    data->saved_cfg = next;
    data->has_saved = true;
    data->dirty = false;
    roba_pointer_reset_state(data);
    k_mutex_unlock(&data->runtime_lock);
    return 0;
}

SETTINGS_STATIC_HANDLER_DEFINE(roba_pointer, "roba/pointer", NULL, roba_pointer_settings_set, NULL,
                               NULL);
#endif /* IS_ENABLED(CONFIG_SETTINGS) */

int roba_pointer_runtime_get_status(struct roba_pointer_runtime_status *out) {
    if (out == NULL) return -EINVAL;
    struct roba_pointer_data *data = roba_pointer_runtime_target;
    if (data == NULL) return -ENODEV;
    k_mutex_lock(&data->runtime_lock, K_FOREVER);
    out->abi_version = ROBA_POINTER_RUNTIME_ABI_VERSION;
    out->field_count = ROBA_POINTER_FIELD_COUNT;
    out->has_saved = data->has_saved;
    out->dirty = data->dirty;
    out->settings_supported = IS_ENABLED(CONFIG_SETTINGS) ? true : false;
    k_mutex_unlock(&data->runtime_lock);
    return 0;
}

int roba_pointer_runtime_get_field(uint8_t field_id, struct roba_pointer_field_info *out) {
    if (out == NULL) return -EINVAL;
    const struct roba_pointer_field_desc *desc = roba_pointer_field_desc_of(field_id);
    if (desc == NULL) return -EINVAL;
    struct roba_pointer_data *data = roba_pointer_runtime_target;
    if (data == NULL || roba_pointer_runtime_defaults == NULL) return -ENODEV;
    k_mutex_lock(&data->runtime_lock, K_FOREVER);
    out->id = desc->id;
    out->min_val = desc->min_val;
    out->max_val = desc->max_val;
    out->current = roba_pointer_cfg_get(&data->active_cfg, desc);
    out->default_val = roba_pointer_cfg_get(roba_pointer_runtime_defaults, desc);
    out->saved_val = roba_pointer_cfg_get(&data->saved_cfg, desc);
    k_mutex_unlock(&data->runtime_lock);
    return 0;
}

int roba_pointer_runtime_set_fields(const struct roba_pointer_field_kv *pairs, size_t count) {
    if (count > 0 && pairs == NULL) return -EINVAL;
    struct roba_pointer_data *data = roba_pointer_runtime_target;
    if (data == NULL || roba_pointer_runtime_defaults == NULL) return -ENODEV;

    for (size_t i = 0; i < count; i++) {
        const struct roba_pointer_field_desc *desc = roba_pointer_field_desc_of(pairs[i].id);
        if (desc == NULL) return -EINVAL;
        if (pairs[i].value < desc->min_val || pairs[i].value > desc->max_val) {
            return -EINVAL;
        }
    }
    if (count == 0) return 0;

    k_mutex_lock(&data->runtime_lock, K_FOREVER);
    struct roba_pointer_config next = data->active_cfg;
    for (size_t i = 0; i < count; i++) {
        const struct roba_pointer_field_desc *desc = roba_pointer_field_desc_of(pairs[i].id);
        roba_pointer_cfg_set(&next, desc, pairs[i].value);
    }
    data->active_cfg = next;
    data->dirty = !roba_pointer_cfg_equal(&data->active_cfg, &data->saved_cfg);
    roba_pointer_reset_state(data);
    k_mutex_unlock(&data->runtime_lock);
    return 0;
}

int roba_pointer_runtime_save(void) {
    struct roba_pointer_data *data = roba_pointer_runtime_target;
    if (data == NULL || roba_pointer_runtime_defaults == NULL) return -ENODEV;
#if !IS_ENABLED(CONFIG_SETTINGS)
    return -ENOTSUP;
#else
    struct roba_pointer_config snapshot;
    bool delete_only;
    k_mutex_lock(&data->runtime_lock, K_FOREVER);
    snapshot = data->active_cfg;
    delete_only = roba_pointer_cfg_equal(&snapshot, roba_pointer_runtime_defaults);
    k_mutex_unlock(&data->runtime_lock);

    int rc;
    k_mutex_lock(&roba_pointer_io_lock, K_FOREVER);
    if (delete_only) {
        rc = settings_delete(ROBA_POINTER_SETTINGS_KEY);
        if (rc == -ENOENT) rc = 0;
    } else {
        roba_pointer_serialize(&snapshot, roba_pointer_save_blob);
        rc = settings_save_one(ROBA_POINTER_SETTINGS_KEY, roba_pointer_save_blob,
                               sizeof roba_pointer_save_blob);
    }
    if (rc == 0) {
        k_mutex_lock(&data->runtime_lock, K_FOREVER);
        if (delete_only) {
            data->saved_cfg = *roba_pointer_runtime_defaults;
            data->has_saved = false;
        } else {
            data->saved_cfg = snapshot;
            data->has_saved = true;
        }
        data->dirty = !roba_pointer_cfg_equal(&data->active_cfg, &data->saved_cfg);
        k_mutex_unlock(&data->runtime_lock);
    } else {
        LOG_WRN("roba/pointer: save failed (%d)", rc);
    }
    k_mutex_unlock(&roba_pointer_io_lock);
    return rc;
#endif
}

int roba_pointer_runtime_revert(void) {
    struct roba_pointer_data *data = roba_pointer_runtime_target;
    if (data == NULL || roba_pointer_runtime_defaults == NULL) return -ENODEV;
    k_mutex_lock(&data->runtime_lock, K_FOREVER);
    const struct roba_pointer_config *source =
        data->has_saved ? &data->saved_cfg : roba_pointer_runtime_defaults;
    struct roba_pointer_config next = *source;
    if (!data->has_saved) data->saved_cfg = next;
    data->active_cfg = next;
    data->dirty = !roba_pointer_cfg_equal(&data->active_cfg, &data->saved_cfg);
    roba_pointer_reset_state(data);
    k_mutex_unlock(&data->runtime_lock);
    return 0;
}

int roba_pointer_runtime_reset(void) {
    struct roba_pointer_data *data = roba_pointer_runtime_target;
    if (data == NULL || roba_pointer_runtime_defaults == NULL) return -ENODEV;
#if IS_ENABLED(CONFIG_SETTINGS)
    k_mutex_lock(&roba_pointer_io_lock, K_FOREVER);
    int rc = settings_delete(ROBA_POINTER_SETTINGS_KEY);
    if (rc == -ENOENT) rc = 0;
    if (rc != 0) {
        LOG_WRN("roba/pointer: reset delete failed (%d)", rc);
        k_mutex_unlock(&roba_pointer_io_lock);
        return rc;
    }
    struct roba_pointer_config next = *roba_pointer_runtime_defaults;
    k_mutex_lock(&data->runtime_lock, K_FOREVER);
    data->active_cfg = next;
    data->saved_cfg = next;
    data->has_saved = false;
    data->dirty = false;
    roba_pointer_reset_state(data);
    k_mutex_unlock(&data->runtime_lock);
    k_mutex_unlock(&roba_pointer_io_lock);
    return rc;
#else
    int rc = -ENOTSUP;
    struct roba_pointer_config next = *roba_pointer_runtime_defaults;
    k_mutex_lock(&data->runtime_lock, K_FOREVER);
    data->active_cfg = next;
    data->saved_cfg = next;
    data->has_saved = false;
    data->dirty = false;
    roba_pointer_reset_state(data);
    k_mutex_unlock(&data->runtime_lock);
    return rc;
#endif
}

/* ------------------------------------------------------------------ */
/* Device boilerplate                                                  */
/* ------------------------------------------------------------------ */

static int roba_pointer_init(const struct device *dev) {
    struct roba_pointer_data *data = dev->data;
    const struct roba_pointer_config *cfg = dev->config;
    k_mutex_init(&data->runtime_lock);
    data->dev = dev;
    data->active_cfg = *cfg;
    data->saved_cfg = *cfg;
    data->has_saved = false;
    data->dirty = false;
    roba_pointer_reset_state(data);
    if (roba_pointer_runtime_target == NULL) {
        roba_pointer_runtime_target = data;
        roba_pointer_runtime_defaults = cfg;
    }
    return 0;
}

static const struct zmk_input_processor_driver_api roba_pointer_driver_api = {
    .handle_event = roba_pointer_handle_event,
};

#define ROBA_POINTER_INST(n)                                                      \
    static struct roba_pointer_data roba_pointer_data_##n = {0};                  \
    static const struct roba_pointer_config roba_pointer_config_##n = {           \
        .scale_x = DT_INST_PROP(n, scale_x),                                      \
        .scale_y = DT_INST_PROP(n, scale_y),                                      \
        .rotation_deg = DT_INST_PROP(n, rotation_deg),                            \
        .min_factor = DT_INST_PROP(n, min_factor),                                \
        .max_factor = DT_INST_PROP(n, max_factor),                                \
        .speed_threshold = DT_INST_PROP(n, speed_threshold),                      \
        .speed_max = DT_INST_PROP(n, speed_max),                                  \
        .accel_exp = DT_INST_PROP(n, accel_exp),                                  \
        .smooth = DT_INST_PROP(n, smooth),                                        \
    };                                                                            \
    DEVICE_DT_INST_DEFINE(n, roba_pointer_init, NULL, &roba_pointer_data_##n,     \
                          &roba_pointer_config_##n, POST_KERNEL,                  \
                          CONFIG_KERNEL_INIT_PRIORITY_DEFAULT,                    \
                          &roba_pointer_driver_api);

DT_INST_FOREACH_STATUS_OKAY(ROBA_POINTER_INST)
