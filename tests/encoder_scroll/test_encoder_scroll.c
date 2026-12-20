/* SPDX-License-Identifier: MIT */

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "roba_encoder_scroll_math.h"

static const struct roba_encoder_scroll_config config = {
    .two_x_ms = 240,
    .four_x_ms = 140,
    .six_x_ms = 80,
    .reset_ms = 320,
    .fast_streak = 1,
    .inertia_streak = 2,
};

static struct roba_encoder_scroll_state fresh_state(void) {
    struct roba_encoder_scroll_state state;
    roba_encoder_scroll_state_reset(&state);
    return state;
}

static void test_threshold_boundaries(void) {
    assert(roba_encoder_scroll_requested_multiplier(&config, 79) == 6);
    assert(roba_encoder_scroll_requested_multiplier(&config, 80) == 4);
    assert(roba_encoder_scroll_requested_multiplier(&config, 139) == 4);
    assert(roba_encoder_scroll_requested_multiplier(&config, 140) == 2);
    assert(roba_encoder_scroll_requested_multiplier(&config, 239) == 2);
    assert(roba_encoder_scroll_requested_multiplier(&config, 240) == 1);
}

static void test_first_and_slow_detents_stay_precise(void) {
    struct roba_encoder_scroll_state state = fresh_state();
    assert(roba_encoder_scroll_feed(&state, &config, 1, 1000).multiplier == 1);
    assert(roba_encoder_scroll_feed(&state, &config, 1, 1250).multiplier == 1);
    assert(roba_encoder_scroll_feed(&state, &config, 1, 1500).multiplier == 1);
    assert(!state.inertia_armed);
}

static void test_fast_guard_and_max_arm(void) {
    struct roba_encoder_scroll_state state = fresh_state();
    const int64_t times[] = {1000, 1060, 1120, 1180, 1240};
    const uint8_t expected[] = {1, 2, 4, 6, 6};

    for (size_t i = 0; i < sizeof(times) / sizeof(times[0]); i++) {
        struct roba_encoder_scroll_result result =
            roba_encoder_scroll_feed(&state, &config, 1, times[i]);
        assert(result.multiplier == expected[i]);
        assert(result.inertia_armed == (i == 4));
    }
}

static void test_four_x_ramps_after_two_matching_intervals(void) {
    struct roba_encoder_scroll_state state = fresh_state();
    assert(roba_encoder_scroll_feed(&state, &config, 1, 1000).multiplier == 1);
    assert(roba_encoder_scroll_feed(&state, &config, 1, 1120).multiplier == 2);
    assert(roba_encoder_scroll_feed(&state, &config, 1, 1240).multiplier == 4);
}

static void test_fast_streak_controls_each_ramp_stage(void) {
    const struct roba_encoder_scroll_config guarded_config = {
        .two_x_ms = 240,
        .four_x_ms = 140,
        .six_x_ms = 80,
        .reset_ms = 320,
        .fast_streak = 2,
        .inertia_streak = 2,
    };
    struct roba_encoder_scroll_state state = fresh_state();
    const int64_t times[] = {1000, 1060, 1120, 1180, 1240, 1300};
    const uint8_t expected[] = {1, 2, 2, 4, 4, 6};

    for (size_t i = 0; i < sizeof(times) / sizeof(times[0]); i++) {
        struct roba_encoder_scroll_result result =
            roba_encoder_scroll_feed(&state, &guarded_config, 1, times[i]);
        assert(result.multiplier == expected[i]);
    }
}

static void test_direction_change_resets_to_one(void) {
    struct roba_encoder_scroll_state state = fresh_state();
    const int64_t times[] = {1000, 1060, 1120};
    for (size_t i = 0; i < sizeof(times) / sizeof(times[0]); i++) {
        roba_encoder_scroll_feed(&state, &config, 1, times[i]);
    }

    struct roba_encoder_scroll_result reversed =
        roba_encoder_scroll_feed(&state, &config, -1, 1180);
    assert(reversed.multiplier == 1);
    assert(!reversed.inertia_armed);
}

static void test_idle_gap_resets_to_one(void) {
    struct roba_encoder_scroll_state state = fresh_state();
    roba_encoder_scroll_feed(&state, &config, 1, 1000);
    roba_encoder_scroll_feed(&state, &config, 1, 1060);
    roba_encoder_scroll_feed(&state, &config, 1, 1120);

    struct roba_encoder_scroll_result after_gap =
        roba_encoder_scroll_feed(&state, &config, 1, 1440);
    assert(after_gap.multiplier == 1);
    assert(!after_gap.inertia_armed);
}

static void test_medium_speed_disarms_inertia(void) {
    struct roba_encoder_scroll_state state = fresh_state();
    const int64_t times[] = {1000, 1060, 1120, 1180, 1240};
    for (size_t i = 0; i < sizeof(times) / sizeof(times[0]); i++) {
        roba_encoder_scroll_feed(&state, &config, 1, times[i]);
    }
    assert(state.inertia_armed);

    struct roba_encoder_scroll_result medium =
        roba_encoder_scroll_feed(&state, &config, 1, 1400);
    assert(medium.multiplier == 2);
    assert(!medium.inertia_armed);
}

static void test_tail_is_finite(void) {
    assert(roba_encoder_scroll_tail_multiplier(6, 6, 0) == 6);
    assert(roba_encoder_scroll_tail_multiplier(6, 6, 1) == 5);
    assert(roba_encoder_scroll_tail_multiplier(6, 6, 2) == 4);
    assert(roba_encoder_scroll_tail_multiplier(6, 6, 3) == 3);
    assert(roba_encoder_scroll_tail_multiplier(6, 6, 4) == 2);
    assert(roba_encoder_scroll_tail_multiplier(6, 6, 5) == 1);
    assert(roba_encoder_scroll_tail_multiplier(6, 6, 6) == 0);
    assert(roba_encoder_scroll_tail_multiplier(6, 4, 4) == 0);
}

static void test_config_validation(void) {
    assert(roba_encoder_scroll_config_valid(&config, 90, 1, 28, 6, 6));
    assert(!roba_encoder_scroll_config_valid(&config, 80, 1, 28, 6, 6));
    assert(!roba_encoder_scroll_config_valid(&config, 79, 1, 28, 6, 6));
    assert(!roba_encoder_scroll_config_valid(&config, 0, 1, 28, 6, 6));
    assert(roba_encoder_scroll_config_valid(&config, 81, 1, 28, 6, 6));

    struct roba_encoder_scroll_config bad = config;
    bad.six_x_ms = 141;
    assert(!roba_encoder_scroll_config_valid(&bad, 200, 1, 28, 6, 6));
    bad = config;
    bad.four_x_ms = 241;
    assert(!roba_encoder_scroll_config_valid(&bad, 300, 1, 28, 6, 6));
    bad = config;
    bad.two_x_ms = 320;
    assert(!roba_encoder_scroll_config_valid(&bad, 90, 1, 28, 6, 6));
    bad = config;
    bad.fast_streak = 0;
    assert(!roba_encoder_scroll_config_valid(&bad, 90, 1, 28, 6, 6));
    bad = config;
    bad.inertia_streak = 0;
    assert(!roba_encoder_scroll_config_valid(&bad, 90, 1, 28, 6, 6));

    assert(!roba_encoder_scroll_config_valid(&config, 90, 0, 28, 6, 6));
    assert(!roba_encoder_scroll_config_valid(&config, 90, -1, 28, 6, 6));
    assert(!roba_encoder_scroll_config_valid(&config, 90, 1, 0, 6, 6));
    assert(!roba_encoder_scroll_config_valid(&config, 90, 1, 28, 0, 6));
    assert(!roba_encoder_scroll_config_valid(&config, 90, 1, 28, 7, 6));
    assert(!roba_encoder_scroll_config_valid(&config, 90, 1, 28, 6, 0));
    assert(!roba_encoder_scroll_config_valid(&config, 90, 1, 28, 6, 7));

    const struct roba_encoder_scroll_config defaults = {
        .two_x_ms = 180,
        .four_x_ms = 100,
        .six_x_ms = 55,
        .reset_ms = 280,
        .fast_streak = 2,
        .inertia_streak = 3,
    };
    assert(roba_encoder_scroll_config_valid(&defaults, 80, 1, 24, 4, 4));
}

static void test_continuous_70_to_79ms_stays_locked(void) {
    const int intervals[] = {70, 75, 79};
    const uint8_t expected[] = {1, 2, 4, 6, 6, 6, 6, 6};
    const size_t count = sizeof(expected) / sizeof(expected[0]);

    for (size_t c = 0; c < sizeof(intervals) / sizeof(intervals[0]); c++) {
        struct roba_encoder_scroll_state state = fresh_state();
        int64_t now = 1000;
        for (size_t i = 0; i < count; i++) {
            if (i > 0) {
                now += intervals[c];
            }
            struct roba_encoder_scroll_result result =
                roba_encoder_scroll_feed(&state, &config, 1, now);
            assert(result.multiplier == expected[i]);
            assert(result.inertia_armed == (i >= 4));
        }
    }
}

static void test_reversal_after_65_and_70ms_gap(void) {
    const int gaps[] = {65, 70};
    for (size_t g = 0; g < sizeof(gaps) / sizeof(gaps[0]); g++) {
        struct roba_encoder_scroll_state state = fresh_state();
        int64_t last = 1000;
        for (int i = 0; i < 6; i++) {
            last = 1000 + 30 * i;
            roba_encoder_scroll_feed(&state, &config, 1, last);
        }
        assert(state.inertia_armed);

        struct roba_encoder_scroll_result reversed =
            roba_encoder_scroll_feed(&state, &config, -1, last + gaps[g]);
        assert(reversed.multiplier == 1);
        assert(!reversed.inertia_armed);
        assert(!state.inertia_armed);
        assert(state.quick_streak == 0);
        assert(state.max_streak == 0);

        struct roba_encoder_scroll_result next =
            roba_encoder_scroll_feed(&state, &config, -1, last + gaps[g] + 30);
        assert(next.multiplier == 2);
    }
}

static void test_now_ms_zero_first_and_second_event(void) {
    struct roba_encoder_scroll_state state = fresh_state();
    assert(!state.has_last_time);

    struct roba_encoder_scroll_result first = roba_encoder_scroll_feed(&state, &config, 1, 0);
    assert(first.multiplier == 1);
    assert(!first.inertia_armed);
    assert(state.has_last_time);

    struct roba_encoder_scroll_result second = roba_encoder_scroll_feed(&state, &config, 1, 60);
    assert(second.multiplier == 2);
    struct roba_encoder_scroll_result third = roba_encoder_scroll_feed(&state, &config, 1, 120);
    assert(third.multiplier == 4);

    /* Two events at t=0 must not both be treated as the first event. */
    struct roba_encoder_scroll_state same_ms = fresh_state();
    assert(roba_encoder_scroll_feed(&same_ms, &config, 1, 0).multiplier == 1);
    assert(roba_encoder_scroll_feed(&same_ms, &config, 1, 0).multiplier == 2);
    assert(roba_encoder_scroll_feed(&same_ms, &config, 1, 60).multiplier == 4);
}

static void test_clock_rollback_resets_safely(void) {
    struct roba_encoder_scroll_state state = fresh_state();
    assert(roba_encoder_scroll_feed(&state, &config, 1, 1000).multiplier == 1);
    assert(roba_encoder_scroll_feed(&state, &config, 1, 1060).multiplier == 2);
    assert(roba_encoder_scroll_feed(&state, &config, 1, 1120).multiplier == 4);

    struct roba_encoder_scroll_result rollback =
        roba_encoder_scroll_feed(&state, &config, 1, 1100);
    assert(rollback.multiplier == 1);
    assert(!rollback.inertia_armed);
    assert(state.quick_streak == 0);
    assert(state.max_streak == 0);

    assert(roba_encoder_scroll_feed(&state, &config, 1, 1160).multiplier == 2);
}

static void test_tail_decay_scales_to_one_for_any_tick_count(void) {
    for (uint8_t start = 1; start <= ROBA_ENCODER_SCROLL_MAX_MULTIPLIER; start++) {
        for (uint8_t ticks = 1; ticks <= start; ticks++) {
            assert(roba_encoder_scroll_tail_multiplier(start, ticks, 0) == start);
            assert(roba_encoder_scroll_tail_multiplier(start, ticks, ticks - 1) ==
                   (ticks == 1 ? start : 1));
            assert(roba_encoder_scroll_tail_multiplier(start, ticks, ticks) == 0);

            uint8_t previous = roba_encoder_scroll_tail_multiplier(start, ticks, 0);
            for (uint8_t index = 1; index < ticks; index++) {
                uint8_t current = roba_encoder_scroll_tail_multiplier(start, ticks, index);
                assert(current >= 1);
                assert(current <= previous);
                previous = current;
            }
        }
    }

    /* Shorter tails decay all the way to 1 instead of stopping mid-ramp. */
    assert(roba_encoder_scroll_tail_multiplier(6, 4, 0) == 6);
    assert(roba_encoder_scroll_tail_multiplier(6, 4, 1) == 4);
    assert(roba_encoder_scroll_tail_multiplier(6, 4, 2) == 3);
    assert(roba_encoder_scroll_tail_multiplier(6, 4, 3) == 1);
    assert(roba_encoder_scroll_tail_multiplier(6, 4, 4) == 0);
    assert(roba_encoder_scroll_tail_multiplier(6, 1, 0) == 6);
    assert(roba_encoder_scroll_tail_multiplier(6, 1, 1) == 0);
    assert(roba_encoder_scroll_tail_multiplier(6, 2, 0) == 6);
    assert(roba_encoder_scroll_tail_multiplier(6, 2, 1) == 1);

    assert(roba_encoder_scroll_tail_multiplier(0, 0, 0) == 0);
    assert(roba_encoder_scroll_tail_multiplier(6, 0, 0) == 0);
    assert(roba_encoder_scroll_tail_multiplier(0, 6, 0) == 0);
    assert(roba_encoder_scroll_tail_multiplier(6, 6, 6) == 0);
}

int main(void) {
    test_threshold_boundaries();
    test_first_and_slow_detents_stay_precise();
    test_fast_guard_and_max_arm();
    test_four_x_ramps_after_two_matching_intervals();
    test_fast_streak_controls_each_ramp_stage();
    test_direction_change_resets_to_one();
    test_idle_gap_resets_to_one();
    test_medium_speed_disarms_inertia();
    test_tail_is_finite();
    test_config_validation();
    test_continuous_70_to_79ms_stays_locked();
    test_reversal_after_65_and_70ms_gap();
    test_now_ms_zero_first_and_second_event();
    test_clock_rollback_resets_safely();
    test_tail_decay_scales_to_one_for_any_tick_count();
    puts("encoder scroll tests passed");
    return 0;
}
