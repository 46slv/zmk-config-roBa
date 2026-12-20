/*
 * Pure C11 math helpers for the roba_pointer input processor.
 *
 * No Zephyr or ZMK dependencies so every numeric invariant can be unit
 * tested on the host with the exact same code paths used in firmware.
 * All calculations are integer/fixed-point (Q15 trigonometry, int64
 * intermediates) and saturate explicitly at the int16 HID boundary.
 *
 * Rotation convention (screen coordinates, X right and Y down):
 *   x' = cos(deg) * x - sin(deg) * y
 *   y' = sin(deg) * x + cos(deg) * y
 * A positive angle therefore rotates X toward +Y.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef ROBA_POINTER_MATH_H
#define ROBA_POINTER_MATH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define ROBA_POINTER_Q15 32768
#define ROBA_POINTER_PERMILLE 1000
/* ptr-scale-x / ptr-scale-y are expressed in hundredths (100 = 1.00x). */
#define ROBA_POINTER_SCALE_UNIT 100
#define ROBA_POINTER_MIN_DT_MS 6
#define ROBA_POINTER_MAX_DT_MS 40
#define ROBA_POINTER_NOMINAL_DT_MS 8
#define ROBA_POINTER_IDLE_MS 100
#define ROBA_POINTER_MAX_RAW 32767
/* 2D vector speed EMA weights (permille): rise quickly toward a faster
 * frame, decay slowly so a single poll-gap wobble cannot collapse the
 * acceleration gain. */
#define ROBA_POINTER_SPEED_EMA_RISE_NEW 650
#define ROBA_POINTER_SPEED_EMA_FALL_NEW 450

struct roba_pointer_config {
    int32_t scale_x;
    int32_t scale_y;
    int32_t rotation_deg;
    int32_t min_factor;
    int32_t max_factor;
    int32_t speed_threshold;
    int32_t speed_max;
    int32_t accel_exp;
    int32_t smooth;
};

static inline int32_t roba_pointer_abs32(int32_t v) {
    return v < 0 ? -v : v;
}

static inline int32_t roba_pointer_clamp_raw(int32_t v) {
    if (v > ROBA_POINTER_MAX_RAW) return ROBA_POINTER_MAX_RAW;
    if (v < -ROBA_POINTER_MAX_RAW) return -ROBA_POINTER_MAX_RAW;
    return v;
}

static inline int16_t roba_pointer_clamp_i16(int64_t v) {
    if (v > INT16_MAX) return INT16_MAX;
    if (v < INT16_MIN) return INT16_MIN;
    return (int16_t)v;
}

/* Integer floor square root for unsigned 64-bit values (bit-by-bit). */
static inline uint64_t roba_pointer_isqrt_u64(uint64_t value) {
    uint64_t res = 0;
    uint64_t bit = (uint64_t)1 << 62;
    while (bit > value) {
        bit >>= 2;
    }
    while (bit != 0) {
        if (value >= res + bit) {
            value -= res + bit;
            res = (res >> 1) + bit;
        } else {
            res >>= 1;
        }
        bit >>= 2;
    }
    return res;
}

/* 2D vector magnitude in counts/second for one completed report.  dt is
 * clamped to [6, 100] ms so a burst of events (or a missing sync) can
 * never explode the acceleration factor. */
static inline int32_t roba_pointer_vector_speed_cps(int32_t raw_x, int32_t raw_y,
                                                    int32_t dt_ms) {
    if (dt_ms < ROBA_POINTER_MIN_DT_MS) dt_ms = ROBA_POINTER_MIN_DT_MS;
    if (dt_ms > ROBA_POINTER_IDLE_MS) dt_ms = ROBA_POINTER_IDLE_MS;
    int64_t x = roba_pointer_clamp_raw(raw_x);
    int64_t y = roba_pointer_clamp_raw(raw_y);
    uint64_t mag = roba_pointer_isqrt_u64((uint64_t)(x * x + y * y));
    int64_t speed = ((int64_t)mag * ROBA_POINTER_PERMILLE + dt_ms / 2) / dt_ms;
    if (speed > INT32_MAX) return INT32_MAX;
    return (int32_t)speed;
}

/* Smooth one 2D vector speed sample in counts/second.  Acceleration
 * (inst >= prev) follows quickly with 650/350 weights; deceleration uses
 * 450/550 so a single dt wobble does not brake the cursor. */
static inline int32_t roba_pointer_speed_ema(int32_t prev_cps, int32_t inst_cps) {
    int64_t new_w;
    int64_t old_w;
    if (inst_cps >= prev_cps) {
        new_w = ROBA_POINTER_SPEED_EMA_RISE_NEW;
        old_w = ROBA_POINTER_PERMILLE - ROBA_POINTER_SPEED_EMA_RISE_NEW;
    } else {
        new_w = ROBA_POINTER_SPEED_EMA_FALL_NEW;
        old_w = ROBA_POINTER_PERMILLE - ROBA_POINTER_SPEED_EMA_FALL_NEW;
    }
    int64_t mixed =
        ((int64_t)inst_cps * new_w + (int64_t)prev_cps * old_w) / ROBA_POINTER_PERMILLE;
    if (mixed > INT32_MAX) return INT32_MAX;
    if (mixed < 0) return 0;
    return (int32_t)mixed;
}

/* Acceleration curve: min_factor below speed_threshold, max_factor at or
 * above speed_max, and t^accel_exp in between (t in 0..1). */
static inline int32_t roba_pointer_accel_factor(int32_t speed_cps, int32_t min_factor,
                                                int32_t max_factor, int32_t speed_threshold,
                                                int32_t speed_max, int32_t accel_exp) {
    if (accel_exp < 1) accel_exp = 1;
    if (accel_exp > 3) accel_exp = 3;
    if (speed_max <= speed_threshold) {
        return speed_cps >= speed_threshold ? max_factor : min_factor;
    }
    if (speed_cps <= speed_threshold) return min_factor;
    if (speed_cps >= speed_max) return max_factor;

    uint64_t den = (uint64_t)(speed_max - speed_threshold);
    uint64_t num = (uint64_t)(speed_cps - speed_threshold);
    const uint64_t one = (uint64_t)1 << 30;
    uint64_t t_q30 = (num << 30) / den;
    uint64_t shape_q30 = t_q30;
    for (int32_t i = 1; i < accel_exp; i++) {
        shape_q30 = (shape_q30 * t_q30) >> 30;
    }
    int64_t range = (int64_t)max_factor - (int64_t)min_factor;
    int64_t delta = (range * (int64_t)shape_q30) / (int64_t)one;
    return (int32_t)((int64_t)min_factor + delta);
}

/* Q15 cosine table for 0..90 degrees, rounded to nearest integer. */
static const int32_t roba_pointer_cos_q15[91] = {
    32768, 32763, 32748, 32723, 32688, 32643, 32588, 32524, 32449, 32365, 32270,
    32166, 32052, 31928, 31795, 31651, 31499, 31336, 31164, 30983, 30792, 30592,
    30382, 30163, 29935, 29698, 29452, 29197, 28932, 28660, 28378, 28088, 27789,
    27482, 27166, 26842, 26510, 26170, 25822, 25466, 25102, 24730, 24351, 23965,
    23571, 23170, 22763, 22348, 21926, 21498, 21063, 20622, 20174, 19720, 19261,
    18795, 18324, 17847, 17364, 16877, 16384, 15886, 15384, 14876, 14365, 13848,
    13328, 12803, 12275, 11743, 11207, 10668, 10126, 9580, 9032, 8481, 7927,
    7371, 6813, 6252, 5690, 5126, 4560, 3993, 3425, 2856, 2286, 1715, 1144,
    572, 0,
};

static inline void roba_pointer_sin_cos_q15(int32_t deg, int32_t *sin_q15, int32_t *cos_q15) {
    int32_t d = deg % 360;
    if (d < 0) d += 360;
    int32_t s;
    int32_t c;
    if (d <= 90) {
        c = roba_pointer_cos_q15[d];
        s = roba_pointer_cos_q15[90 - d];
    } else if (d <= 180) {
        c = -roba_pointer_cos_q15[180 - d];
        s = roba_pointer_cos_q15[d - 90];
    } else if (d <= 270) {
        c = -roba_pointer_cos_q15[d - 180];
        s = -roba_pointer_cos_q15[270 - d];
    } else {
        c = roba_pointer_cos_q15[360 - d];
        s = -roba_pointer_cos_q15[d - 270];
    }
    if (cos_q15 != NULL) *cos_q15 = c;
    if (sin_q15 != NULL) *sin_q15 = s;
}

static inline int64_t roba_pointer_rot_x_q15(int32_t raw_x, int32_t raw_y,
                                             int32_t cos_q15, int32_t sin_q15) {
    return (int64_t)cos_q15 * raw_x - (int64_t)sin_q15 * raw_y;
}

static inline int64_t roba_pointer_rot_y_q15(int32_t raw_x, int32_t raw_y,
                                             int32_t cos_q15, int32_t sin_q15) {
    return (int64_t)sin_q15 * raw_x + (int64_t)cos_q15 * raw_y;
}

/* Convert a Q15 rotated component into milli-counts with per-axis scale
 * (hundredths) and the shared acceleration factor (permille):
 *   counts = (rot_q15 / 32768) * (scale / 100) * (factor / 1000)
 *   milli  = rot_q15 * scale * factor / (32768 * 100)
 */
static inline int64_t roba_pointer_axis_milli(int64_t rot_q15, int32_t scale_hundredths,
                                              int32_t factor_permille) {
    int64_t num = rot_q15 * (int64_t)scale_hundredths * (int64_t)factor_permille;
    return num / ((int64_t)ROBA_POINTER_Q15 * ROBA_POINTER_SCALE_UNIT);
}

/* Optional output EMA.  smooth is the historical weight (0..900 permille);
 * 0 disables smoothing (caller should bypass or pass prev == target). */
static inline int64_t roba_pointer_smooth_milli(int64_t prev_milli, int64_t target_milli,
                                                int32_t smooth_permille) {
    if (smooth_permille <= 0) return target_milli;
    if (smooth_permille > 900) smooth_permille = 900;
    return (smooth_permille * prev_milli +
            (ROBA_POINTER_PERMILLE - smooth_permille) * target_milli) /
           ROBA_POINTER_PERMILLE;
}

#endif /* ROBA_POINTER_MATH_H */
