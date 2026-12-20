/*
 * Host-side tests for the roba_pointer input processor (MIT).
 *
 * Exercises the pure C11 math, the real processor event path with a
 * simulated ZMK input_listener chain (auto-mouse-layer override containing
 * roba_pointer + zip_temp_layer, then base zip_mouse_gesture), the runtime
 * configuration API, and NVS persistence.  Built with CONFIG_SETTINGS=1 and
 * CONFIG_SETTINGS=0 (see Makefile).
 *
 * SPDX-License-Identifier: MIT
 */

#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "roba_test_dt.h"

#include "../../src/input_processor_roba_pointer.c"

/* ------------------------------------------------------------------ */
/* Deterministic host platform + listener/gesture/temp-layer harness    */
/* ------------------------------------------------------------------ */

static int64_t test_now;

int64_t k_uptime_get(void) {
    return test_now;
}

static struct device trackball_dev;

struct listener_state {
    int32_t acc_x;
    int32_t acc_y;
    int32_t out_x;
    int32_t out_y;
    int reports;
    int16_t hist_x[64];
    int16_t hist_y[64];
};

static struct listener_state lst;

static int pointer_events;
static int temp_layer_events;
static int gesture_x_events;
static int gesture_y_events;
static int32_t gesture_sum_x;
static int32_t gesture_sum_y;
static int32_t gesture_last_x;
static int32_t gesture_last_y;

static int test_checks;
static int test_failures;

#define CHECK(cond)                                                                 \
    do {                                                                            \
        test_checks++;                                                              \
        if (!(cond)) {                                                              \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);         \
            test_failures++;                                                        \
        }                                                                           \
    } while (0)

#define CHECK_EQ(label, actual, expected)                                           \
    do {                                                                            \
        long long _a = (long long)(actual);                                         \
        long long _e = (long long)(expected);                                       \
        test_checks++;                                                              \
        if (_a != _e) {                                                             \
            fprintf(stderr, "FAIL %s: got %lld expected %lld (%s:%d)\n", (label),   \
                    _a, _e, __FILE__, __LINE__);                                    \
            test_failures++;                                                        \
        }                                                                           \
    } while (0)

static void harness_reset(void) {
    roba_pointer_runtime_target = NULL;
    roba_pointer_runtime_defaults = NULL;
    roba_test_init_0();
    memset(&lst, 0, sizeof(lst));
    pointer_events = 0;
    temp_layer_events = 0;
    gesture_x_events = 0;
    gesture_y_events = 0;
    gesture_sum_x = 0;
    gesture_sum_y = 0;
    gesture_last_x = 0;
    gesture_last_y = 0;
    test_now = 1000;
}

/* Mirrors input_listener.c input_handler() plus the downstream processor
 * chain for the trackball listener:
 *   auto-mouse-layer override (layers = <DEFAULT>): roba_pointer, zip_temp_layer
 *   base: zip_mouse_gesture
 *   listener accumulate + sync -> HID report emit
 */
static void harness_event(struct input_event *evt) {
    pointer_events++;
    int rc = roba_pointer_handle_event(&roba_test_device_0, evt, 0, 0, NULL);
    if (rc == ZMK_INPUT_PROC_STOP) {
        return;
    }
    if (evt->type == INPUT_EV_REL &&
        (evt->code == INPUT_REL_X || evt->code == INPUT_REL_Y)) {
        temp_layer_events++;
    }
    /* zip_mouse_gesture is in the listener base, downstream of the
     * override; it observes the transformed values. */
    if (evt->type == INPUT_EV_REL && evt->code == INPUT_REL_X) {
        gesture_x_events++;
        gesture_sum_x += evt->value;
        gesture_last_x = evt->value;
    } else if (evt->type == INPUT_EV_REL && evt->code == INPUT_REL_Y) {
        gesture_y_events++;
        gesture_sum_y += evt->value;
        gesture_last_y = evt->value;
    }
    if (evt->type == INPUT_EV_REL && evt->code == INPUT_REL_X) {
        lst.acc_x += evt->value;
    } else if (evt->type == INPUT_EV_REL && evt->code == INPUT_REL_Y) {
        lst.acc_y += evt->value;
    }
    if (evt->sync) {
        lst.out_x = lst.acc_x;
        lst.out_y = lst.acc_y;
        if (lst.reports < 64) {
            lst.hist_x[lst.reports] = (int16_t)lst.out_x;
            lst.hist_y[lst.reports] = (int16_t)lst.out_y;
        }
        lst.reports++;
        lst.acc_x = 0;
        lst.acc_y = 0;
    }
}

static void send_pair(int32_t raw_x, int32_t raw_y) {
    struct input_event x = {
        .dev = &trackball_dev,
        .sync = 0,
        .type = INPUT_EV_REL,
        .code = INPUT_REL_X,
        .value = raw_x,
    };
    struct input_event y = {
        .dev = &trackball_dev,
        .sync = 1,
        .type = INPUT_EV_REL,
        .code = INPUT_REL_Y,
        .value = raw_y,
    };
    harness_event(&x);
    harness_event(&y);
}

static int16_t last_x(void) {
    return lst.reports > 0 ? lst.hist_x[lst.reports - 1] : 0;
}

static int16_t last_y(void) {
    return lst.reports > 0 ? lst.hist_y[lst.reports - 1] : 0;
}

static void set_config(int32_t scale_x, int32_t scale_y, int32_t rotation_deg,
                       int32_t min_factor, int32_t max_factor, int32_t speed_threshold,
                       int32_t speed_max, int32_t accel_exp, int32_t smooth) {
    struct roba_pointer_field_kv pairs[9] = {
        {ROBA_POINTER_FIELD_SCALE_X, scale_x},
        {ROBA_POINTER_FIELD_SCALE_Y, scale_y},
        {ROBA_POINTER_FIELD_ROTATION_DEG, rotation_deg},
        {ROBA_POINTER_FIELD_MIN_FACTOR, min_factor},
        {ROBA_POINTER_FIELD_MAX_FACTOR, max_factor},
        {ROBA_POINTER_FIELD_SPEED_THRESHOLD, speed_threshold},
        {ROBA_POINTER_FIELD_SPEED_MAX, speed_max},
        {ROBA_POINTER_FIELD_ACCEL_EXP, accel_exp},
        {ROBA_POINTER_FIELD_SMOOTH, smooth},
    };
    int rc = roba_pointer_runtime_set_fields(pairs, 9);
    CHECK_EQ("set_config rc", rc, 0);
}

/* Return true when the angle between output (ox, oy) and raw (rx, ry) is
 * below 1 degree, using tan(theta) = |cross| / dot. */
static bool angle_within_1deg(int32_t ox, int32_t oy, int32_t rx, int32_t ry) {
    int64_t dot = (int64_t)ox * rx + (int64_t)oy * ry;
    int64_t cross = (int64_t)ox * ry - (int64_t)oy * rx;
    if (cross < 0) cross = -cross;
    if (dot <= 0) return false;
    /* tan(1 degree) = 0.017455; use 18/1000 margin. */
    return cross * 1000 < dot * 18;
}

/* ------------------------------------------------------------------ */
/* Pure math tests                                                     */
/* ------------------------------------------------------------------ */

static void test_math(void) {
    CHECK_EQ("speed 3-4-5 dt10", roba_pointer_vector_speed_cps(3, 4, 10), 500);
    CHECK_EQ("speed dt clamp low", roba_pointer_vector_speed_cps(3, 4, 1),
             roba_pointer_vector_speed_cps(3, 4, 6));
    CHECK_EQ("speed dt=1 equals dt=6", roba_pointer_vector_speed_cps(8, 8, 1), 1833);
    CHECK_EQ("speed dt clamp high", roba_pointer_vector_speed_cps(3, 4, 1000),
             roba_pointer_vector_speed_cps(3, 4, 100));

    CHECK_EQ("factor below threshold",
             roba_pointer_accel_factor(100, 1000, 3500, 350, 2800, 2), 1000);
    CHECK_EQ("factor at threshold",
             roba_pointer_accel_factor(350, 1000, 3500, 350, 2800, 2), 1000);
    CHECK_EQ("factor at max",
             roba_pointer_accel_factor(2800, 1000, 3500, 350, 2800, 2), 3500);
    CHECK_EQ("factor above max",
             roba_pointer_accel_factor(9999, 1000, 3500, 350, 2800, 2), 3500);
    /* midpoint speed 1575: t=0.5 -> linear 2250, quadratic 1625, cubic 1312 */
    CHECK_EQ("factor exp1 mid",
             roba_pointer_accel_factor(1575, 1000, 3500, 350, 2800, 1), 2250);
    CHECK_EQ("factor exp2 mid",
             roba_pointer_accel_factor(1575, 1000, 3500, 350, 2800, 2), 1625);
    CHECK_EQ("factor exp3 mid",
             roba_pointer_accel_factor(1575, 1000, 3500, 350, 2800, 3), 1312);
    CHECK_EQ("factor inverted bounds low",
             roba_pointer_accel_factor(400, 1000, 3000, 800, 500, 2), 1000);
    CHECK_EQ("factor inverted bounds high",
             roba_pointer_accel_factor(900, 1000, 3000, 800, 500, 2), 3000);

    int32_t s, c;
    roba_pointer_sin_cos_q15(0, &s, &c);
    CHECK_EQ("sin0", s, 0);
    CHECK_EQ("cos0", c, 32768);
    roba_pointer_sin_cos_q15(90, &s, &c);
    CHECK_EQ("sin90", s, 32768);
    CHECK_EQ("cos90", c, 0);
    roba_pointer_sin_cos_q15(180, &s, &c);
    CHECK_EQ("sin180", s, 0);
    CHECK_EQ("cos180", c, -32768);
    roba_pointer_sin_cos_q15(270, &s, &c);
    CHECK_EQ("sin270", s, -32768);
    CHECK_EQ("cos270", c, 0);
    roba_pointer_sin_cos_q15(-30, &s, &c);
    CHECK_EQ("sin-30", s, -16384);
    CHECK_EQ("cos-30", c, 28378);
    roba_pointer_sin_cos_q15(360, &s, &c);
    CHECK_EQ("sin360", s, 0);
    CHECK_EQ("cos360", c, 32768);
    roba_pointer_sin_cos_q15(45, &s, &c);
    CHECK_EQ("sin45", s, 23170);
    CHECK_EQ("cos45", c, 23170);

    CHECK_EQ("isqrt 25", (long long)roba_pointer_isqrt_u64(25), 5);
    CHECK_EQ("isqrt 0", (long long)roba_pointer_isqrt_u64(0), 0);
    CHECK_EQ("isqrt 2", (long long)roba_pointer_isqrt_u64(2), 1);
    CHECK_EQ("isqrt 1000000000000", (long long)roba_pointer_isqrt_u64(1000000000000ULL), 1000000);
    CHECK_EQ("axis milli identity",
             (long long)roba_pointer_axis_milli((int64_t)32768 * 100, 100, 1000), 100000);
    CHECK_EQ("smooth disabled", (long long)roba_pointer_smooth_milli(900, 100, 0), 100);
    CHECK_EQ("smooth half", (long long)roba_pointer_smooth_milli(40, 0, 500), 20);
    CHECK_EQ("clamp i16 positive", roba_pointer_clamp_i16(100000), INT16_MAX);
    CHECK_EQ("clamp i16 negative", roba_pointer_clamp_i16(-100000), INT16_MIN);

    /* Vector speed EMA: fast rise 650/350, slow fall 450/550. */
    CHECK_EQ("speed ema equal", roba_pointer_speed_ema(1000, 1000), 1000);
    CHECK_EQ("speed ema rising", roba_pointer_speed_ema(1000, 2000), 1650);
    CHECK_EQ("speed ema falling", roba_pointer_speed_ema(2000, 1000), 1550);
    CHECK_EQ("speed ema clamps negative", roba_pointer_speed_ema(0, 0), 0);
}

/* ------------------------------------------------------------------ */
/* Processor behaviour tests                                           */
/* ------------------------------------------------------------------ */

static void test_first_report_immediate(void) {
    harness_reset();
    /* New DT defaults: scale 140, min=1000, max=6100, threshold=180,
     * speed_max=950, exp=1.  First report already uses this frame's
     * 2D speed at the nominal 8ms period (no two-frame lag). */
    test_now += 8;
    send_pair(50, 50);
    CHECK_EQ("first report x at max factor", last_x(), 427);
    CHECK_EQ("first report y at max factor", last_y(), 427);
    CHECK_EQ("first report gain", roba_pointer_data_0.gain_current, 6100);
    CHECK_EQ("first report speed ema", roba_pointer_data_0.speed_ema_cps, 8750);
    test_now += 8;
    send_pair(50, 50);
    CHECK_EQ("second report gain max", roba_pointer_data_0.gain_current, 6100);
    CHECK_EQ("second report x", last_x(), 427);
    CHECK_EQ("second report y", last_y(), 427);

    /* Small motion below speed-threshold stays at min-factor. */
    harness_reset();
    test_now += 8;
    send_pair(1, 0);
    CHECK_EQ("slow first report gain", roba_pointer_data_0.gain_current, 1000);
    CHECK_EQ("slow first report x", last_x(), 1);
}

static void test_dt_clamp_and_idle(void) {
    /* dt lower clamp: a 1ms burst is evaluated as 6ms. */
    harness_reset();
    set_config(100, 100, 0, 1000, 8000, 180, 10000, 1, 0);
    test_now += 8;
    send_pair(8, 0);
    CHECK_EQ("dt clamp setup ema", roba_pointer_data_0.speed_ema_cps, 1000);
    test_now += 1;
    send_pair(8, 0);
    int32_t low_eff =
        roba_pointer_speed_ema(1000, roba_pointer_vector_speed_cps(8, 0, 6));
    int32_t low_gain =
        roba_pointer_accel_factor(low_eff, 1000, 8000, 180, 10000, 1);
    CHECK_EQ("dt low clamp gain", roba_pointer_data_0.gain_current, low_gain);
    CHECK(roba_pointer_clamp_dt_ms(1) == 6);

    /* dt upper clamp: a 80ms gap (below idle 100ms) is evaluated as 40ms. */
    harness_reset();
    set_config(100, 100, 0, 1000, 8000, 180, 10000, 1, 0);
    test_now += 8;
    send_pair(8, 0);
    test_now += 80;
    send_pair(8, 0);
    int32_t high_eff =
        roba_pointer_speed_ema(1000, roba_pointer_vector_speed_cps(8, 0, 40));
    int32_t high_gain =
        roba_pointer_accel_factor(high_eff, 1000, 8000, 180, 10000, 1);
    CHECK_EQ("dt high clamp gain", roba_pointer_data_0.gain_current, high_gain);
    CHECK_EQ("dt high clamp ema", roba_pointer_data_0.speed_ema_cps, high_eff);
    CHECK(roba_pointer_clamp_dt_ms(80) == 40);
    int32_t unclamped_eff =
        roba_pointer_speed_ema(1000, roba_pointer_vector_speed_cps(8, 0, 80));
    int32_t unclamped_gain =
        roba_pointer_accel_factor(unclamped_eff, 1000, 8000, 180, 10000, 1);
    CHECK(high_gain != unclamped_gain);

    /* Idle > 100 ms clears speed EMA, remainders and prev pair; the next
     * report restarts from its own current speed instead of carrying the
     * previous high-speed EMA. */
    harness_reset();
    for (int i = 0; i < 6; i++) {
        test_now += 8;
        send_pair(50, 50);
    }
    CHECK_EQ("pre-idle steady", last_x(), 427);
    CHECK_EQ("pre-idle ema high", roba_pointer_data_0.speed_ema_cps, 8750);
    test_now += 150;
    send_pair(1, 0);
    CHECK_EQ("idle clears speed ema", roba_pointer_data_0.speed_ema_cps, 125);
    CHECK_EQ("idle clears pair", roba_pointer_data_0.have_prev_pair, 1);
    CHECK_EQ("idle recovery x", last_x(), 1);
    CHECK_EQ("idle recovery y", last_y(), 0);
    CHECK_EQ("idle recovery gain", roba_pointer_data_0.gain_current, 1000);
    CHECK_EQ("idle remainder", roba_pointer_data_0.rem_x_milli, 400);
    /* A fresh start after idle accelerates immediately from 8ms nominal. */
    harness_reset();
    test_now += 8;
    send_pair(8, 0);
    CHECK_EQ("first report from idle accelerated", last_x(), 68);
    CHECK_EQ("first report from idle gain", roba_pointer_data_0.gain_current, 6100);
}

static void test_remainder_retention(void) {
    harness_reset();
    set_config(70, 70, 0, 1000, 1000, 350, 2800, 2, 0);
    /* raw 2 * 0.70 = 1.4 counts/report; 6 reports sum to exactly 8. */
    const int16_t expect[6] = {1, 1, 2, 1, 2, 1};
    int32_t cumulative = 0;
    int32_t expected_cumulative[6] = {1, 2, 4, 5, 7, 8};
    for (int i = 0; i < 6; i++) {
        test_now += 8;
        send_pair(2, 0);
        CHECK_EQ("remainder sequence", last_x(), expect[i]);
        cumulative += last_x();
        CHECK_EQ("remainder cumulative", cumulative, expected_cumulative[i]);
        CHECK_EQ("remainder y stays zero", last_y(), 0);
    }
    CHECK_EQ("remainder stored", roba_pointer_data_0.rem_x_milli, 400);
    /* Idle clears the remainder (fresh start gives 1, not 2). */
    test_now += 150;
    send_pair(2, 0);
    CHECK_EQ("idle clears remainder", last_x(), 1);
    CHECK_EQ("remainder restarted", roba_pointer_data_0.rem_x_milli, 400);
}

static void test_angle_preservation(void) {
    harness_reset();
    /* Equal-velocity diagonal raw (100, 58) ~= 30.1 degrees. */
    for (int i = 0; i < 6; i++) {
        test_now += 8;
        send_pair(100, 58);
    }
    CHECK(last_x() > 0 && last_y() > 0);
    CHECK(angle_within_1deg(last_x(), last_y(), 100, 58));
    /* Stronger acceleration: both axes still share one gain. */
    CHECK(roba_pointer_data_0.gain_current > 1000);

    /* 45 degrees stays exact: both axes share the same gain/remainder. */
    harness_reset();
    for (int i = 0; i < 4; i++) {
        test_now += 8;
        send_pair(40, 40);
    }
    CHECK(last_x() > 40 && last_x() <= INT16_MAX);
    CHECK(last_x() == last_y());
    CHECK(angle_within_1deg(last_x(), last_y(), 40, 40));

    /* Low-speed diagonal (8, 8) stays at 45 degrees under partial accel. */
    harness_reset();
    for (int i = 0; i < 6; i++) {
        test_now += 8;
        send_pair(8, 8);
    }
    CHECK(angle_within_1deg(last_x(), last_y(), 8, 8));

    /* 30 degrees in the opposite quadrant. */
    harness_reset();
    for (int i = 0; i < 6; i++) {
        test_now += 8;
        send_pair(-100, 58);
    }
    CHECK(angle_within_1deg(last_x(), last_y(), -100, 58));
}

static void test_rotation(void) {
    /* Disable acceleration so expected rotated values are exact. */
    harness_reset();
    set_config(100, 100, 90, 1000, 1000, 350, 2800, 2, 0);
    test_now += 8;
    send_pair(100, 0);
    CHECK_EQ("rot90 x-only out_x", last_x(), 0);
    CHECK_EQ("rot90 x-only out_y", last_y(), 100);

    harness_reset();
    set_config(100, 100, -90, 1000, 1000, 350, 2800, 2, 0);
    test_now += 8;
    send_pair(100, 0);
    CHECK_EQ("rot-90 x-only out_x", last_x(), 0);
    CHECK_EQ("rot-90 x-only out_y", last_y(), -100);

    harness_reset();
    set_config(100, 100, 180, 1000, 1000, 350, 2800, 2, 0);
    test_now += 8;
    send_pair(100, 0);
    CHECK_EQ("rot180 x-only out_x", last_x(), -100);
    CHECK_EQ("rot180 x-only out_y", last_y(), 0);

    harness_reset();
    set_config(100, 100, 30, 1000, 1000, 350, 2800, 2, 0);
    test_now += 8;
    send_pair(100, 0);
    CHECK(last_x() >= 85 && last_x() <= 88);
    CHECK(last_y() >= 49 && last_y() <= 51);

    harness_reset();
    set_config(100, 100, -30, 1000, 1000, 350, 2800, 2, 0);
    test_now += 8;
    send_pair(100, 0);
    CHECK(last_x() >= 85 && last_x() <= 88);
    CHECK(last_y() >= -51 && last_y() <= -49);

    /* Rotated Y-only: out_y is exact on the first report; the in-place X
     * cross term uses the previous report's Y, so it converges on report 2. */
    harness_reset();
    set_config(100, 100, 30, 1000, 1000, 350, 2800, 2, 0);
    for (int i = 0; i < 3; i++) {
        test_now += 8;
        send_pair(0, 100);
    }
    CHECK_EQ("rot30 y-only first out_x", lst.hist_x[0], 0);
    CHECK(lst.hist_y[0] >= 85 && lst.hist_y[0] <= 88);
    CHECK(lst.hist_x[2] >= -51 && lst.hist_x[2] <= -49);
    CHECK(lst.hist_y[2] >= 85 && lst.hist_y[2] <= 88);
    /* Magnitude along the rotated direction is preserved (30 degrees). */
    int64_t mag_in = 100 * 100;
    int64_t mag_out = (int64_t)lst.hist_x[2] * lst.hist_x[2] +
                      (int64_t)lst.hist_y[2] * lst.hist_y[2];
    CHECK(mag_out > mag_in * 96 / 100 && mag_out < mag_in * 104 / 100);
}

static void test_single_axis(void) {
    harness_reset();
    set_config(100, 100, 0, 1000, 1000, 350, 2800, 2, 0);
    test_now += 8;
    send_pair(20, 0);
    CHECK_EQ("x-only out_x", last_x(), 20);
    CHECK_EQ("x-only out_y", last_y(), 0);
    test_now += 8;
    send_pair(0, 20);
    CHECK_EQ("y-only out_x", last_x(), 0);
    CHECK_EQ("y-only out_y", last_y(), 20);

    /* Default acceleration: Y-only uses the same 2D speed, X stays zero. */
    harness_reset();
    for (int i = 0; i < 4; i++) {
        test_now += 8;
        send_pair(0, 20);
    }
    CHECK_EQ("accel y-only out_x", last_x(), 0);
    CHECK(last_y() > 20);
}

static void test_flick_saturation(void) {
    const int32_t raws[] = {80, 200, 1000, 32767};
    for (size_t i = 0; i < sizeof(raws) / sizeof(raws[0]); i++) {
        harness_reset();
        set_config(400, 400, 0, 2000, 8000, 50, 200, 2, 0);
        for (int r = 0; r < 2; r++) {
            test_now += 8;
            send_pair(raws[i], raws[i]);
        }
        CHECK(last_x() > 0);
        CHECK(last_y() > 0);
        CHECK(last_x() <= INT16_MAX);
        CHECK(last_y() <= INT16_MAX);
        /* Negative mirror never flips positive. */
        harness_reset();
        set_config(400, 400, 0, 2000, 8000, 50, 200, 2, 0);
        for (int r = 0; r < 2; r++) {
            test_now += 8;
            send_pair(-raws[i], -raws[i]);
        }
        CHECK(last_x() < 0);
        CHECK(last_y() < 0);
        CHECK(last_x() >= INT16_MIN);
        CHECK(last_y() >= INT16_MIN);
    }

    /* Explicit saturation boundary. */
    harness_reset();
    set_config(400, 400, 0, 2000, 8000, 50, 200, 2, 0);
    test_now += 8;
    send_pair(32767, 32767);
    test_now += 8;
    send_pair(32767, 32767);
    CHECK_EQ("saturated int16 max", last_x(), INT16_MAX);
    CHECK_EQ("saturated int16 max y", last_y(), INT16_MAX);
    CHECK_EQ("saturation clears remainder", roba_pointer_data_0.rem_x_milli, 0);

    /* Default preset strong flicks: no sign reversal. */
    const int32_t defaults_raw[] = {80, 200, 1000};
    for (size_t i = 0; i < sizeof(defaults_raw) / sizeof(defaults_raw[0]); i++) {
        harness_reset();
        for (int r = 0; r < 3; r++) {
            test_now += 8;
            send_pair(defaults_raw[i], defaults_raw[i]);
        }
        CHECK(last_x() > 0 && last_y() > 0);
        CHECK(last_x() <= INT16_MAX && last_y() <= INT16_MAX);
    }
}

static void test_reversal_reset(void) {
    /* Reversing both axes keeps the shared gain on the reversal report and
     * on the next report (no forced min-factor brake); only remainders are
     * cleared. */
    harness_reset();
    for (int i = 0; i < 4; i++) {
        test_now += 8;
        send_pair(50, 50);
    }
    CHECK_EQ("pre-reversal", last_x(), 427);
    test_now += 8;
    send_pair(-50, -50);
    CHECK_EQ("reversal report x", last_x(), -427);
    CHECK_EQ("reversal report y", last_y(), -427);
    CHECK_EQ("reversal keeps gain", roba_pointer_data_0.gain_current, 6100);
    CHECK_EQ("reversal rem_x", roba_pointer_data_0.rem_x_milli, 0);
    CHECK_EQ("reversal rem_y", roba_pointer_data_0.rem_y_milli, 0);
    test_now += 8;
    send_pair(-50, -50);
    CHECK_EQ("post-reversal x", last_x(), -427);
    CHECK_EQ("post-reversal y", last_y(), -427);
    CHECK_EQ("post-reversal gain stays high", roba_pointer_data_0.gain_current, 6100);

    /* A one-axis reversal clears only the reversing axis's remainder. */
    harness_reset();
    set_config(70, 70, 0, 1000, 1000, 350, 2800, 2, 0);
    test_now += 8;
    send_pair(2, 2);
    CHECK_EQ("axis-rev setup x", last_x(), 1);
    CHECK_EQ("axis-rev setup y", last_y(), 1);
    CHECK_EQ("axis-rev setup rem_x", roba_pointer_data_0.rem_x_milli, 400);
    CHECK_EQ("axis-rev setup rem_y", roba_pointer_data_0.rem_y_milli, 400);
    test_now += 8;
    send_pair(-2, 2);
    CHECK_EQ("axis-rev report x", last_x(), -1);
    CHECK_EQ("axis-rev report y", last_y(), 1);
    CHECK_EQ("axis-rev clears x remainder", roba_pointer_data_0.rem_x_milli, 0);
    CHECK_EQ("axis-rev keeps y remainder", roba_pointer_data_0.rem_y_milli, 800);
}

static void test_secondary_axis_wobble(void) {
    /* Reproduces the captured bug: fast horizontal motion (-15) while Y
     * flips -1 -> +1 must never force the next frame's X gain to
     * min-factor (<85% drop).  New DT defaults are used. */
    harness_reset();
    test_now += 8;
    send_pair(-15, -1);
    int32_t x1 = last_x();
    CHECK(x1 < 0);
    test_now += 8;
    send_pair(-15, 1);
    int32_t x2 = last_x();
    CHECK(x2 < 0);
    test_now += 8;
    send_pair(-15, 1);
    int32_t x3 = last_x();
    CHECK(x3 < 0);
    int32_t ax1 = x1 < 0 ? -x1 : x1;
    int32_t ax2 = x2 < 0 ? -x2 : x2;
    int32_t ax3 = x3 < 0 ? -x3 : x3;
    CHECK(ax2 * 100 >= ax1 * 85);
    CHECK(ax3 * 100 >= ax2 * 85);
    CHECK(roba_pointer_data_0.gain_current > 1000);
    CHECK_EQ("wobble keeps shared gain max", roba_pointer_data_0.gain_current, 6100);

    /* The transient Y axis itself must not gain a plug-in remainder from
     * the reversal frame, while X remainder is untouched. */
    harness_reset();
    set_config(70, 70, 0, 1000, 1000, 350, 2800, 2, 0);
    test_now += 8;
    send_pair(2, 1);
    test_now += 8;
    send_pair(2, -1);
    CHECK_EQ("wobble keeps x remainder", roba_pointer_data_0.rem_x_milli, 800);
    CHECK_EQ("wobble clears y remainder", roba_pointer_data_0.rem_y_milli, 0);
}

static void test_dt_wobble(void) {
    /* 8ms steady motion with one single 16ms dt wobble: the output must
     * not collapse to half, and it must recover smoothly on the next 8ms
     * report (no lag, no jump). */
    harness_reset();
    int32_t prev = 0;
    for (int i = 0; i < 4; i++) {
        test_now += 8;
        send_pair(8, 0);
        prev = last_x();
    }
    CHECK(prev > 0);
    CHECK_EQ("dt wobble pre ema", roba_pointer_data_0.speed_ema_cps, 1000);
    test_now += 16;
    send_pair(8, 0);
    int32_t wobble = last_x();
    CHECK(wobble * 100 >= prev * 65);
    CHECK(roba_pointer_data_0.gain_current > 4000);
    test_now += 8;
    send_pair(8, 0);
    int32_t recover = last_x();
    CHECK(recover >= wobble);
    CHECK(recover * 100 >= prev * 90);
}

static void test_motion_start_tracking(void) {
    /* From rest, continuous raw=8 motion: the first frame is already
     * boosted (>1.0x raw), and no frame-to-frame jump exceeds 4x within
     * 8ms spacing (old lag caused 4..11.7x jumps). */
    harness_reset();
    int32_t out[6];
    for (int i = 0; i < 6; i++) {
        test_now += 8;
        send_pair(8, 0);
        out[i] = last_x();
    }
    CHECK(out[0] > 8);                 /* > 1.0x raw counts */
    CHECK(out[0] > 8 * 140 / 100);     /* also > scale*raw (min-factor) */
    CHECK_EQ("startup gain already boosted", roba_pointer_data_0.gain_current, 6100);
    for (int i = 1; i < 6; i++) {
        CHECK(out[i] > 0);
        CHECK(out[i] <= out[i - 1] * 4);
        CHECK(out[i] * 4 >= out[i - 1]);
    }
}

static void test_zero_event_keeps_speed(void) {
    /* A zero report must not crush the smoothed speed EMA to zero. */
    harness_reset();
    for (int i = 0; i < 4; i++) {
        test_now += 8;
        send_pair(8, 0);
    }
    CHECK(roba_pointer_data_0.speed_ema_cps > 0);
    int32_t ema_before = roba_pointer_data_0.speed_ema_cps;
    int32_t gain_before = roba_pointer_data_0.gain_current;
    test_now += 8;
    send_pair(0, 0);
    CHECK_EQ("zero report keeps speed ema", roba_pointer_data_0.speed_ema_cps, ema_before);
    CHECK_EQ("zero report keeps gain", roba_pointer_data_0.gain_current, gain_before);
    CHECK_EQ("zero report output x", last_x(), 0);
    CHECK_EQ("zero report output y", last_y(), 0);
}

static void test_smoothing(void) {
    harness_reset();
    set_config(100, 100, 0, 1000, 1000, 350, 2800, 2, 500);
    test_now += 8;
    send_pair(40, 0);
    CHECK_EQ("smooth first x", last_x(), 40);
    test_now += 8;
    send_pair(0, 0);
    CHECK_EQ("smooth half x", last_x(), 20);
    test_now += 8;
    send_pair(0, 0);
    CHECK_EQ("smooth quarter x", last_x(), 10);

    /* Steady diagonal keeps its angle with smoothing enabled. */
    harness_reset();
    set_config(100, 100, 0, 1000, 1000, 350, 2800, 2, 500);
    for (int i = 0; i < 8; i++) {
        test_now += 8;
        send_pair(40, 20);
    }
    CHECK(angle_within_1deg(last_x(), last_y(), 40, 20));

    harness_reset();
    set_config(100, 100, 0, 1000, 1000, 350, 2800, 2, 0);
    test_now += 8;
    send_pair(40, 0);
    test_now += 8;
    send_pair(0, 0);
    CHECK_EQ("smooth disabled immediate", last_x(), 0);
}

static void test_integration_chain(void) {
    harness_reset();
    set_config(50, 50, 0, 1000, 1000, 350, 2800, 2, 0);
    test_now += 8;
    send_pair(20, 0);
    CHECK_EQ("chain scale once", last_x(), 10);
    CHECK_EQ("chain scale once y", last_y(), 0);
    CHECK_EQ("chain pointer once per axis", pointer_events, 2);
    CHECK_EQ("chain temp layer sees x/y", temp_layer_events, 2);
    CHECK_EQ("chain gesture x events", gesture_x_events, 1);
    CHECK_EQ("chain gesture y events", gesture_y_events, 1);
    CHECK_EQ("chain gesture sees transformed x", gesture_last_x, 10);
    CHECK_EQ("chain gesture sees transformed y", gesture_last_y, 0);

    /* Rotation 90: X-only raw becomes Y-only output, gesture sees it too. */
    harness_reset();
    set_config(100, 100, 90, 1000, 1000, 350, 2800, 2, 0);
    test_now += 8;
    send_pair(20, 0);
    CHECK_EQ("chain rot90 out_x", last_x(), 0);
    CHECK_EQ("chain rot90 out_y", last_y(), 20);
    CHECK_EQ("chain rot90 gesture x", gesture_last_x, 0);
    CHECK_EQ("chain rot90 gesture y", gesture_last_y, 20);

    /* Non-X/Y events pass through untouched and return CONTINUE. */
    struct input_event wheel = {
        .dev = &trackball_dev,
        .sync = 1,
        .type = INPUT_EV_REL,
        .code = INPUT_REL_WHEEL,
        .value = 7,
    };
    struct input_event hwheel = {
        .dev = &trackball_dev,
        .sync = 1,
        .type = INPUT_EV_REL,
        .code = INPUT_REL_HWHEEL,
        .value = -3,
    };
    struct input_event key = {
        .dev = &trackball_dev,
        .sync = 0,
        .type = INPUT_EV_KEY,
        .code = 0x100,
        .value = 1,
    };
    CHECK_EQ("wheel rc", roba_pointer_handle_event(&roba_test_device_0, &wheel, 0, 0, NULL),
             ZMK_INPUT_PROC_CONTINUE);
    CHECK_EQ("wheel value untouched", wheel.value, 7);
    CHECK_EQ("wheel code untouched", wheel.code, INPUT_REL_WHEEL);
    CHECK_EQ("hwheel rc",
             roba_pointer_handle_event(&roba_test_device_0, &hwheel, 0, 0, NULL),
             ZMK_INPUT_PROC_CONTINUE);
    CHECK_EQ("hwheel value untouched", hwheel.value, -3);
    CHECK_EQ("key rc", roba_pointer_handle_event(&roba_test_device_0, &key, 0, 0, NULL),
             ZMK_INPUT_PROC_CONTINUE);
    CHECK_EQ("key value untouched", key.value, 1);
    CHECK_EQ("non-xy does not open report", roba_pointer_data_0.report_open, 0);
}

/* ------------------------------------------------------------------ */
/* Runtime API + NVS tests                                             */
/* ------------------------------------------------------------------ */

#if IS_ENABLED(CONFIG_SETTINGS)
static uint8_t mock_blob[ROBA_POINTER_SETTINGS_BLOB_SIZE];
static size_t mock_blob_len;
static int mock_has_key;
static int mock_save_calls;
static int mock_delete_calls;
static int mock_save_rc;
static int mock_delete_rc;
static char mock_last_name[32];
static void (*mock_save_hook)(void);
static void (*mock_delete_hook)(void);

static void mock_settings_reset(void) {
    memset(mock_blob, 0, sizeof(mock_blob));
    mock_blob_len = 0;
    mock_has_key = 0;
    mock_save_calls = 0;
    mock_delete_calls = 0;
    mock_save_rc = 0;
    mock_delete_rc = 0;
    mock_last_name[0] = '\0';
    mock_save_hook = NULL;
    mock_delete_hook = NULL;
}

int settings_save_one(const char *name, const void *value, size_t val_len) {
    mock_save_calls++;
    snprintf(mock_last_name, sizeof(mock_last_name), "%s", name ? name : "");
    if (mock_save_hook != NULL) mock_save_hook();
    if (mock_save_rc != 0) return mock_save_rc;
    if (name == NULL || strcmp(name, ROBA_POINTER_SETTINGS_KEY) != 0) return -EINVAL;
    if (val_len > sizeof(mock_blob)) return -EINVAL;
    memcpy(mock_blob, value, val_len);
    mock_blob_len = val_len;
    mock_has_key = 1;
    return 0;
}

int settings_delete(const char *name) {
    mock_delete_calls++;
    snprintf(mock_last_name, sizeof(mock_last_name), "%s", name ? name : "");
    if (mock_delete_hook != NULL) mock_delete_hook();
    if (mock_delete_rc != 0) return mock_delete_rc;
    if (name == NULL || strcmp(name, ROBA_POINTER_SETTINGS_KEY) != 0) return -EINVAL;
    if (!mock_has_key) return -ENOENT;
    mock_has_key = 0;
    mock_blob_len = 0;
    return 0;
}

struct mock_read_ctx {
    const uint8_t *data;
    size_t len;
};

static ssize_t mock_read_cb(void *arg, void *data, size_t len) {
    struct mock_read_ctx *ctx = arg;
    size_t n = ctx->len < len ? ctx->len : len;
    memcpy(data, ctx->data, n);
    return (ssize_t)n;
}

static int call_settings_handler(const char *key, const uint8_t *blob, size_t len) {
    struct mock_read_ctx ctx = {.data = blob, .len = len};
    return roba_test_settings_handler_roba_pointer.set(key, len, mock_read_cb, &ctx);
}
#endif /* IS_ENABLED(CONFIG_SETTINGS) */

struct runtime_meta {
    int32_t min_val;
    int32_t max_val;
    int32_t default_val;
};

static const struct runtime_meta expected_meta[ROBA_POINTER_FIELD_COUNT] = {
    {10, 400, 140},   /* 27 scale-x */
    {10, 400, 140},   /* 28 scale-y */
    {-180, 180, 0},   /* 29 rotation-deg */
    {200, 2000, 1000},/* 30 min-factor */
    {1000, 8000, 6100},/* 31 max-factor */
    {50, 3000, 180},  /* 32 speed-threshold */
    {200, 10000, 950},/* 33 speed-max */
    {1, 3, 1},        /* 34 accel-exp */
    {0, 900, 0},      /* 35 smooth */
};

static void test_runtime_api(void) {
    harness_reset();
    struct roba_pointer_runtime_status st;
    memset(&st, 0, sizeof(st));
    CHECK_EQ("status rc", roba_pointer_runtime_get_status(&st), 0);
    CHECK_EQ("status abi", st.abi_version, ROBA_POINTER_RUNTIME_ABI_VERSION);
    CHECK_EQ("status fields", st.field_count, ROBA_POINTER_FIELD_COUNT);
    CHECK_EQ("status has_saved init", st.has_saved, 0);
    CHECK_EQ("status dirty init", st.dirty, 0);
    CHECK_EQ("status settings_supported", st.settings_supported,
             IS_ENABLED(CONFIG_SETTINGS) ? 1 : 0);
    CHECK_EQ("status null", roba_pointer_runtime_get_status(NULL), -EINVAL);

    for (uint8_t id = ROBA_POINTER_FIELD_FIRST; id <= ROBA_POINTER_FIELD_LAST; id++) {
        struct roba_pointer_field_info info;
        memset(&info, 0, sizeof(info));
        CHECK_EQ("field rc", roba_pointer_runtime_get_field(id, &info), 0);
        CHECK_EQ("field id", info.id, id);
        CHECK_EQ("field min", info.min_val, expected_meta[id - 27].min_val);
        CHECK_EQ("field max", info.max_val, expected_meta[id - 27].max_val);
        CHECK_EQ("field default", info.default_val, expected_meta[id - 27].default_val);
        CHECK_EQ("field current default", info.current, expected_meta[id - 27].default_val);
        CHECK_EQ("field saved default", info.saved_val, expected_meta[id - 27].default_val);
    }
    struct roba_pointer_field_info info;
    CHECK_EQ("field id 0", roba_pointer_runtime_get_field(0, &info), -EINVAL);
    CHECK_EQ("field id 26", roba_pointer_runtime_get_field(26, &info), -EINVAL);
    CHECK_EQ("field id 36", roba_pointer_runtime_get_field(36, &info), -EINVAL);
    CHECK_EQ("field id 255", roba_pointer_runtime_get_field(255, &info), -EINVAL);
    CHECK_EQ("field null", roba_pointer_runtime_get_field(27, NULL), -EINVAL);

    struct roba_pointer_field_kv one[] = {{ROBA_POINTER_FIELD_SCALE_X, 250}};
    CHECK_EQ("set one rc", roba_pointer_runtime_set_fields(one, 1), 0);
    CHECK_EQ("get updated", roba_pointer_runtime_get_field(27, &info), 0);
    CHECK_EQ("updated current", info.current, 250);
    CHECK_EQ("updated default", info.default_val, 140);
    CHECK_EQ("updated saved", info.saved_val, 140);
    CHECK_EQ("status dirty after set", roba_pointer_runtime_get_status(&st), 0);
    CHECK_EQ("dirty true", st.dirty, 1);

    /* Range validation for every field. */
    const struct {
        uint8_t id;
        int32_t bad;
    } bad_values[] = {
        {27, 9},   {27, 401},  {28, 9},   {28, 401},  {29, -181}, {29, 181},
        {30, 199}, {30, 2001}, {31, 999}, {31, 8001}, {32, 49},  {32, 3001},
        {33, 199}, {33, 10001},{34, 0},   {34, 4},    {35, -1},  {35, 901},
        {0, 0},    {26, 0},    {36, 0},   {255, 0},
    };
    for (size_t i = 0; i < sizeof(bad_values) / sizeof(bad_values[0]); i++) {
        struct roba_pointer_field_kv bad[] = {{bad_values[i].id, bad_values[i].bad}};
        CHECK_EQ("bad field rejected", roba_pointer_runtime_set_fields(bad, 1), -EINVAL);
    }
    /* Atomic failure: valid first pair + invalid second pair changes nothing. */
    struct roba_pointer_field_kv atomic_bad[] = {
        {27, 150}, {28, 9999},
    };
    CHECK_EQ("atomic bad rc", roba_pointer_runtime_set_fields(atomic_bad, 2), -EINVAL);
    CHECK_EQ("atomic no change", roba_pointer_runtime_get_field(27, &info), 0);
    CHECK_EQ("atomic kept current", info.current, 250);
    struct roba_pointer_field_kv bad_id[] = {{27, 150}, {36, 1}};
    CHECK_EQ("bad id batch rc", roba_pointer_runtime_set_fields(bad_id, 2), -EINVAL);
    CHECK_EQ("bad id kept current",
             (roba_pointer_runtime_get_field(27, &info), info.current), 250);
    CHECK_EQ("count zero rc", roba_pointer_runtime_set_fields(NULL, 0), 0);
    CHECK_EQ("null pairs rc", roba_pointer_runtime_set_fields(NULL, 1), -EINVAL);

    /* Valid multi-field batch. */
    set_config(150, 80, -30, 900, 4000, 500, 3500, 3, 200);
    const int32_t expected_current[9] = {150, 80, -30, 900, 4000, 500, 3500, 3, 200};
    for (uint8_t i = 0; i < 9; i++) {
        CHECK_EQ("batch set current", roba_pointer_runtime_get_field((uint8_t)(27 + i), &info), 0);
        CHECK_EQ("batch value", info.current, expected_current[i]);
        CHECK_EQ("batch saved still default", info.saved_val,
                 expected_meta[i].default_val);
    }

    /* set_fields resets processing state (remainder, speed, timing). */
    harness_reset();
    set_config(70, 70, 0, 1000, 1000, 350, 2800, 2, 0);
    test_now += 8;
    send_pair(2, 0);
    CHECK_EQ("pre-reset remainder", roba_pointer_data_0.rem_x_milli, 400);
    CHECK_EQ("pre-reset prev pair", roba_pointer_data_0.have_prev_pair, 1);
    struct roba_pointer_field_kv tweak[] = {{ROBA_POINTER_FIELD_SCALE_X, 70}};
    CHECK_EQ("set to reset", roba_pointer_runtime_set_fields(tweak, 1), 0);
    CHECK_EQ("reset remainder", roba_pointer_data_0.rem_x_milli, 0);
    CHECK_EQ("reset rem_y", roba_pointer_data_0.rem_y_milli, 0);
    CHECK_EQ("reset prev pair", roba_pointer_data_0.have_prev_pair, 0);
    CHECK_EQ("reset timing", roba_pointer_data_0.timing_valid, 0);
    CHECK_EQ("reset gain", roba_pointer_data_0.gain_current, 1000);
    test_now += 8;
    send_pair(2, 0);
    CHECK_EQ("after reset fresh remainder", last_x(), 1);
}

#if IS_ENABLED(CONFIG_SETTINGS)
static void test_runtime_settings_load(void) {
    harness_reset();
    mock_settings_reset();

    /* Load a valid blob with non-default values. */
    uint8_t blob[ROBA_POINTER_SETTINGS_BLOB_SIZE];
    blob[0] = ROBA_POINTER_SETTINGS_VERSION;
    blob[1] = ROBA_POINTER_FIELD_COUNT;
    blob[2] = 0;
    blob[3] = 0;
    const int32_t loaded[9] = {150, 80, -30, 900, 4000, 500, 3500, 3, 200};
    for (uint8_t i = 0; i < 9; i++) {
        roba_pointer_put_u32_le(&blob[4 + i * 4], (uint32_t)loaded[i]);
    }
    CHECK_EQ("settings handler valid", call_settings_handler("", blob, sizeof(blob)), 0);
    struct roba_pointer_runtime_status st = {0};
    CHECK_EQ("loaded status", roba_pointer_runtime_get_status(&st), 0);
    CHECK_EQ("loaded has_saved", st.has_saved, 1);
    CHECK_EQ("loaded dirty", st.dirty, 0);
    for (uint8_t i = 0; i < 9; i++) {
        struct roba_pointer_field_info info;
        CHECK_EQ("loaded field", roba_pointer_runtime_get_field((uint8_t)(27 + i), &info), 0);
        CHECK_EQ("loaded current", info.current, loaded[i]);
        CHECK_EQ("loaded saved", info.saved_val, loaded[i]);
        CHECK_EQ("loaded default stays DT", info.default_val, expected_meta[i].default_val);
    }
    CHECK_EQ("load resets state", roba_pointer_data_0.have_prev_pair, 0);
    CHECK_EQ("load resets timing", roba_pointer_data_0.timing_valid, 0);

    /* Invalid blobs are ignored without disturbing loaded state. */
    uint8_t bad[ROBA_POINTER_SETTINGS_BLOB_SIZE];
    memcpy(bad, blob, sizeof(bad));
    bad[0] = 2;
    CHECK_EQ("bad version ignored", call_settings_handler("", bad, sizeof(bad)), 0);
    memcpy(bad, blob, sizeof(bad));
    bad[1] = ROBA_POINTER_FIELD_COUNT + 1;
    CHECK_EQ("bad count ignored", call_settings_handler("", bad, sizeof(bad)), 0);
    memcpy(bad, blob, sizeof(bad));
    bad[2] = 1;
    CHECK_EQ("bad reserved ignored", call_settings_handler("", bad, sizeof(bad)), 0);
    memcpy(bad, blob, sizeof(bad));
    roba_pointer_put_u32_le(&bad[4 + 2 * 4], (uint32_t)181); /* rotation out of range */
    CHECK_EQ("bad range ignored", call_settings_handler("", bad, sizeof(bad)), 0);
    CHECK_EQ("still loaded value", roba_pointer_runtime_get_field(27, &(struct roba_pointer_field_info){0}), 0);
    struct roba_pointer_field_info after;
    CHECK_EQ("state kept after bad blobs",
             (roba_pointer_runtime_get_field(29, &after), after.current), -30);

    /* Wrong size, short read, and non-empty subkey are handled safely. */
    CHECK_EQ("wrong size ignored", call_settings_handler("", blob, sizeof(blob) - 1), 0);
    CHECK_EQ("short read ignored", call_settings_handler("", blob, 8), 0);
    CHECK_EQ("subkey enoent", call_settings_handler("extra", blob, sizeof(blob)), -ENOENT);

    /* Fresh load of valid blob after reset works, then settings match save. */
    harness_reset();
    CHECK_EQ("valid load again", call_settings_handler("", blob, sizeof(blob)), 0);
    CHECK_EQ("save after load", roba_pointer_runtime_save(), 0);
    CHECK_EQ("save blob size", (long long)mock_blob_len, ROBA_POINTER_SETTINGS_BLOB_SIZE);
    CHECK_EQ("save key name", strcmp(mock_last_name, "roba/pointer"), 0);
    CHECK_EQ("blob version", mock_blob[0], ROBA_POINTER_SETTINGS_VERSION);
    CHECK_EQ("blob count", mock_blob[1], ROBA_POINTER_FIELD_COUNT);
    int32_t blob_rotation = (int32_t)((uint32_t)mock_blob[4 + 2 * 4] |
                                      ((uint32_t)mock_blob[5 + 2 * 4] << 8) |
                                      ((uint32_t)mock_blob[6 + 2 * 4] << 16) |
                                      ((uint32_t)mock_blob[7 + 2 * 4] << 24));
    CHECK_EQ("blob rotation", blob_rotation, -30);
    CHECK_EQ("load resets state", roba_pointer_data_0.have_prev_pair, 0);
}

static struct {
    int save_hook_lock_held;
    int save_hook_io_lock_held;
    int get_status_rc;
    int get_field_rc;
    int set_fields_rc;
    bool has_saved;
    int32_t field_current;
    int32_t field_saved;
} mock_io;

static void mock_io_observe_save(void) {
    mock_io.save_hook_lock_held = roba_pointer_data_0.runtime_lock.locked;
    mock_io.save_hook_io_lock_held = roba_pointer_io_lock.locked;
    struct roba_pointer_runtime_status st;
    memset(&st, 0, sizeof(st));
    mock_io.get_status_rc = roba_pointer_runtime_get_status(&st);
    mock_io.has_saved = st.has_saved;
    struct roba_pointer_field_info info;
    memset(&info, 0, sizeof(info));
    mock_io.get_field_rc = roba_pointer_runtime_get_field(27, &info);
    mock_io.field_current = info.current;
    mock_io.field_saved = info.saved_val;
}

static void mock_io_edit_save_hook(void) {
    mock_io_observe_save();
    struct roba_pointer_field_kv edit[] = {{ROBA_POINTER_FIELD_MAX_FACTOR, 4500}};
    mock_io.set_fields_rc = roba_pointer_runtime_set_fields(edit, 1);
}

static void mock_io_delete_hook_fn(void) {
    mock_io.save_hook_lock_held = roba_pointer_data_0.runtime_lock.locked;
    mock_io.save_hook_io_lock_held = roba_pointer_io_lock.locked;
    struct roba_pointer_runtime_status st;
    memset(&st, 0, sizeof(st));
    mock_io.get_status_rc = roba_pointer_runtime_get_status(&st);
    mock_io.has_saved = st.has_saved;
}

static void test_runtime_save_revert_reset(void) {
    harness_reset();
    mock_settings_reset();
    memset(&mock_io, 0, sizeof(mock_io));

    struct roba_pointer_field_kv set1[] = {
        {ROBA_POINTER_FIELD_ROTATION_DEG, 30},
        {ROBA_POINTER_FIELD_MAX_FACTOR, 4000},
    };
    CHECK_EQ("save setup set", roba_pointer_runtime_set_fields(set1, 2), 0);
    CHECK_EQ("save rc", roba_pointer_runtime_save(), 0);
    CHECK_EQ("save one call", mock_save_calls, 1);
    CHECK_EQ("save key", strcmp(mock_last_name, "roba/pointer"), 0);
    CHECK_EQ("save blob size", (long long)mock_blob_len, ROBA_POINTER_SETTINGS_BLOB_SIZE);
    CHECK_EQ("save blob version", mock_blob[0], ROBA_POINTER_SETTINGS_VERSION);
    CHECK_EQ("save blob count", mock_blob[1], ROBA_POINTER_FIELD_COUNT);
    CHECK_EQ("save blob rotation", (int32_t)((uint32_t)mock_blob[4 + 2 * 4] |
                                             ((uint32_t)mock_blob[5 + 2 * 4] << 8) |
                                             ((uint32_t)mock_blob[6 + 2 * 4] << 16) |
                                             ((uint32_t)mock_blob[7 + 2 * 4] << 24)),
             30);
    struct roba_pointer_runtime_status st = {0};
    CHECK_EQ("saved status", roba_pointer_runtime_get_status(&st), 0);
    CHECK_EQ("saved flag", st.has_saved, 1);
    CHECK_EQ("dirty cleared", st.dirty, 0);
    struct roba_pointer_field_info info;
    CHECK_EQ("saved value", roba_pointer_runtime_get_field(29, &info), 0);
    CHECK_EQ("saved val rotation", info.saved_val, 30);

    /* Change RAM then revert to saved baseline. */
    struct roba_pointer_field_kv set2[] = {{ROBA_POINTER_FIELD_ROTATION_DEG, -30}};
    CHECK_EQ("dirty set", roba_pointer_runtime_set_fields(set2, 1), 0);
    CHECK_EQ("dirty status", (roba_pointer_runtime_get_status(&st), st.dirty), 1);
    CHECK_EQ("revert rc", roba_pointer_runtime_revert(), 0);
    CHECK_EQ("reverted val", (roba_pointer_runtime_get_field(29, &info), info.current), 30);
    CHECK_EQ("revert clean", (roba_pointer_runtime_get_status(&st), st.dirty), 0);

    /* Save failure keeps state. */
    mock_save_rc = -EIO;
    CHECK_EQ("save fail rc", roba_pointer_runtime_save(), -EIO);
    CHECK_EQ("save fail status", (roba_pointer_runtime_get_status(&st), st.has_saved), 1);
    mock_save_rc = 0;

    /* Reset deletes key and restores defaults. */
    mock_delete_calls = 0;
    CHECK_EQ("reset rc", roba_pointer_runtime_reset(), 0);
    CHECK_EQ("reset delete call", mock_delete_calls, 1);
    CHECK_EQ("reset key", strcmp(mock_last_name, "roba/pointer"), 0);
    CHECK_EQ("reset has_saved", (roba_pointer_runtime_get_status(&st), st.has_saved), 0);
    CHECK_EQ("reset dirty", st.dirty, 0);
    CHECK_EQ("reset rotation default",
             (roba_pointer_runtime_get_field(29, &info), info.current), 0);
    CHECK_EQ("reset max default",
             (roba_pointer_runtime_get_field(31, &info), info.current), 6100);

    /* Reset failure leaves state untouched. */
    struct roba_pointer_field_kv set3[] = {{ROBA_POINTER_FIELD_ROTATION_DEG, 45}};
    CHECK_EQ("pre-fail set", roba_pointer_runtime_set_fields(set3, 1), 0);
    CHECK_EQ("pre-fail save", roba_pointer_runtime_save(), 0);
    mock_delete_rc = -EIO;
    CHECK_EQ("reset delete fail", roba_pointer_runtime_reset(), -EIO);
    CHECK_EQ("state kept on reset fail",
             (roba_pointer_runtime_get_field(29, &info), info.current), 45);
    mock_delete_rc = 0;

    /* Revert without saved baseline restores defaults. */
    harness_reset();
    mock_settings_reset();
    CHECK_EQ("no-save set", roba_pointer_runtime_set_fields(set3, 1), 0);
    CHECK_EQ("no-save revert", roba_pointer_runtime_revert(), 0);
    CHECK_EQ("no-save default", (roba_pointer_runtime_get_field(29, &info), info.current), 0);

    /* Save when active equals defaults uses delete path, not write. */
    harness_reset();
    mock_settings_reset();
    CHECK_EQ("default delete rc", roba_pointer_runtime_save(), 0);
    CHECK_EQ("default no write", mock_save_calls, 0);
    CHECK_EQ("default delete called", mock_delete_calls, 1);
    CHECK_EQ("default has_saved false",
             (roba_pointer_runtime_get_status(&st), st.has_saved), 0);
}

static void test_runtime_io_lock(void) {
    harness_reset();
    mock_settings_reset();
    memset(&mock_io, 0, sizeof(mock_io));

    struct roba_pointer_field_kv setup[] = {
        {ROBA_POINTER_FIELD_SCALE_X, 150},
        {ROBA_POINTER_FIELD_MAX_FACTOR, 4000},
    };
    CHECK_EQ("io setup", roba_pointer_runtime_set_fields(setup, 2), 0);

    mock_save_hook = mock_io_edit_save_hook;
    CHECK_EQ("io save rc", roba_pointer_runtime_save(), 0);
    mock_save_hook = NULL;
    CHECK_EQ("io save runtime lock free", mock_io.save_hook_lock_held, 0);
    CHECK_EQ("io save io lock held", mock_io.save_hook_io_lock_held, 1);
    CHECK_EQ("io save get_status ok", mock_io.get_status_rc, 0);
    CHECK_EQ("io save get_field ok", mock_io.get_field_rc, 0);
    CHECK_EQ("io save set_fields ok", mock_io.set_fields_rc, 0);
    /* Snapshot committed (max 4000) while hook changed active to 4500. */
    struct roba_pointer_field_info info;
    CHECK_EQ("io save saved snapshot max",
             (roba_pointer_runtime_get_field(31, &info), info.saved_val), 4000);
    CHECK_EQ("io save active max",
             (roba_pointer_runtime_get_field(31, &info), info.current), 4500);
    struct roba_pointer_runtime_status st;
    CHECK_EQ("io save has_saved", (roba_pointer_runtime_get_status(&st), st.has_saved), 1);
    CHECK_EQ("io save dirty re-evaluated", st.dirty, 1);

    /* Delete-only save path also runs outside runtime_lock. */
    CHECK_EQ("io reset first", roba_pointer_runtime_reset(), 0);
    memset(&mock_io, 0, sizeof(mock_io));
    mock_delete_hook = mock_io_delete_hook_fn;
    CHECK_EQ("io default save", roba_pointer_runtime_save(), 0);
    mock_delete_hook = NULL;
    CHECK_EQ("io delete runtime lock free", mock_io.save_hook_lock_held, 0);
    CHECK_EQ("io delete io lock held", mock_io.save_hook_io_lock_held, 1);
    CHECK_EQ("io delete get_status ok", mock_io.get_status_rc, 0);

    /* Reset delete runs outside runtime_lock too. */
    CHECK_EQ("io re-set", roba_pointer_runtime_set_fields(setup, 2), 0);
    CHECK_EQ("io re-save", roba_pointer_runtime_save(), 0);
    memset(&mock_io, 0, sizeof(mock_io));
    mock_delete_hook = mock_io_delete_hook_fn;
    CHECK_EQ("io reset rc", roba_pointer_runtime_reset(), 0);
    mock_delete_hook = NULL;
    CHECK_EQ("io reset runtime lock free", mock_io.save_hook_lock_held, 0);
    CHECK_EQ("io reset io lock held", mock_io.save_hook_io_lock_held, 1);
    CHECK_EQ("io reset get_status ok", mock_io.get_status_rc, 0);
    CHECK_EQ("io reset defaults",
             (roba_pointer_runtime_get_field(27, &info), info.current), 140);
}
#else /* !CONFIG_SETTINGS */
static void test_runtime_unsupported(void) {
    harness_reset();
    struct roba_pointer_runtime_status st;
    CHECK_EQ("unsupported status rc", roba_pointer_runtime_get_status(&st), 0);
    CHECK_EQ("unsupported flag", st.settings_supported, 0);
    set_config(150, 80, -30, 900, 4000, 500, 3500, 3, 200);
    CHECK_EQ("unsupported save", roba_pointer_runtime_save(), -ENOTSUP);
    CHECK_EQ("unsupported reset", roba_pointer_runtime_reset(), -ENOTSUP);
    struct roba_pointer_field_info info;
    CHECK_EQ("unsupported reset ram restored",
             (roba_pointer_runtime_get_field(29, &info), info.current), 0);
    CHECK_EQ("unsupported reset has_saved",
             (roba_pointer_runtime_get_status(&st), st.has_saved), 0);
    CHECK_EQ("unsupported revert rc", roba_pointer_runtime_revert(), 0);
    CHECK_EQ("unsupported revert default",
             (roba_pointer_runtime_get_field(29, &info), info.current), 0);
}
#endif

int main(void) {
    test_math();
    test_first_report_immediate();
    test_dt_clamp_and_idle();
    test_remainder_retention();
    test_angle_preservation();
    test_rotation();
    test_single_axis();
    test_flick_saturation();
    test_reversal_reset();
    test_secondary_axis_wobble();
    test_dt_wobble();
    test_motion_start_tracking();
    test_zero_event_keeps_speed();
    test_smoothing();
    test_integration_chain();
    test_runtime_api();
#if IS_ENABLED(CONFIG_SETTINGS)
    test_runtime_settings_load();
    test_runtime_save_revert_reset();
    test_runtime_io_lock();
#else
    test_runtime_unsupported();
#endif

    if (test_failures == 0) {
        printf("roba_pointer tests passed: %d checks (CONFIG_SETTINGS=%d)\n", test_checks,
               IS_ENABLED(CONFIG_SETTINGS) ? 1 : 0);
        return 0;
    }
    fprintf(stderr, "roba_pointer tests FAILED: %d/%d checks failed (CONFIG_SETTINGS=%d)\n",
            test_failures, test_checks, IS_ENABLED(CONFIG_SETTINGS) ? 1 : 0);
    return 1;
}
