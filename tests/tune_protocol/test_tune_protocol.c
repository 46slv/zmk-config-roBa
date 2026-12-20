/*
 * Host tests for the roBa runtime tuning protocol ABI v2 (MIT).
 *
 * Covers the 35-field table (scroll 1..26, pointer 27..35), boundary ids,
 * combined status flags, mixed scroll+pointer SET_FIELDS validation and
 * SAVE/REVERT/RESET on both subsystems, plus the existing frame/version/
 * errno/padding invariants.
 *
 * Compile with -I../../src -I../../include -I$(ROBA_MODULE)/include and a
 * mock implementation of both runtime APIs (provided below).
 *
 * SPDX-License-Identifier: MIT
 */

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "roba_tune_protocol.h"

/* ------------------------------------------------------------------------- */
/* Mock runtimes                                                             */
/* ------------------------------------------------------------------------- */

struct mock_field {
    int32_t min_val;
    int32_t max_val;
    int32_t default_val;
    int32_t current;
    int32_t saved;
};

static struct mock_field mock_fields[36];

static bool mock_scroll_has_saved;
static bool mock_pointer_has_saved;
static bool mock_scroll_settings_supported;
static bool mock_pointer_settings_supported;

static int mock_scroll_get_status_err;
static int mock_pointer_get_status_err;
static int mock_scroll_get_field_err;
static int mock_pointer_get_field_err;
static int mock_scroll_set_err;
static int mock_pointer_set_err;
static int mock_scroll_save_err;
static int mock_pointer_save_err;
static int mock_scroll_revert_err;
static int mock_pointer_revert_err;
static int mock_scroll_reset_err;
static int mock_pointer_reset_err;

static int mock_calls_scroll_status;
static int mock_calls_pointer_status;
static int mock_calls_scroll_get_field;
static int mock_calls_pointer_get_field;
static int mock_calls_scroll_set;
static int mock_calls_pointer_set;
static int mock_calls_scroll_save;
static int mock_calls_pointer_save;
static int mock_calls_scroll_revert;
static int mock_calls_pointer_revert;
static int mock_calls_scroll_reset;
static int mock_calls_pointer_reset;

static void mock_set_field_defaults(uint8_t id, int32_t min_val, int32_t max_val,
                                    int32_t default_val) {
    mock_fields[id].min_val = min_val;
    mock_fields[id].max_val = max_val;
    mock_fields[id].default_val = default_val;
    mock_fields[id].current = default_val;
    mock_fields[id].saved = default_val;
}

static void mock_reset(void) {
    memset(mock_fields, 0, sizeof(mock_fields));
    /* roba_scroll golden defaults (ids 1..26). */
    mock_set_field_defaults(1, 1, 1000, 22);
    mock_set_field_defaults(2, 1, 1000, 60);
    mock_set_field_defaults(3, 0, 500, 20);
    mock_set_field_defaults(4, 0, 1000, 0);
    mock_set_field_defaults(5, 0, 1000, 500);
    mock_set_field_defaults(6, 0, 1000, 800);
    mock_set_field_defaults(7, 0, 1000, 200);
    mock_set_field_defaults(8, 1, 500, 6);
    mock_set_field_defaults(9, 0, 1000, 6);
    mock_set_field_defaults(10, 1, 20, 3);
    mock_set_field_defaults(11, 0, 20, 3);
    mock_set_field_defaults(12, 100, 999, 820);
    mock_set_field_defaults(13, 4, 500, 16);
    mock_set_field_defaults(14, 0, 500, 0);
    mock_set_field_defaults(15, 0, 500, 0);
    mock_set_field_defaults(16, 1, 999, 992);
    mock_set_field_defaults(17, 1, 999, 992);
    mock_set_field_defaults(18, 1, 999, 992);
    mock_set_field_defaults(19, 0, 5000, 55);
    mock_set_field_defaults(20, 0, 200, 1);
    mock_set_field_defaults(21, 1, 1000, 990);
    mock_set_field_defaults(22, 0, 1, 0);
    mock_set_field_defaults(23, 1, 179, 120);
    mock_set_field_defaults(24, -180, 180, 30);
    mock_set_field_defaults(25, 0, 2000, 175);
    mock_set_field_defaults(26, 0, 2000, 175);
    /* roba_pointer defaults (ids 27..35). */
    mock_set_field_defaults(27, 10, 400, 100);
    mock_set_field_defaults(28, 10, 400, 100);
    mock_set_field_defaults(29, -180, 180, 0);
    mock_set_field_defaults(30, 200, 2000, 1000);
    mock_set_field_defaults(31, 1000, 8000, 3500);
    mock_set_field_defaults(32, 50, 3000, 350);
    mock_set_field_defaults(33, 200, 10000, 2800);
    mock_set_field_defaults(34, 1, 3, 2);
    mock_set_field_defaults(35, 0, 900, 0);

    mock_scroll_has_saved = false;
    mock_pointer_has_saved = false;
    mock_scroll_settings_supported = true;
    mock_pointer_settings_supported = true;

    mock_scroll_get_status_err = 0;
    mock_pointer_get_status_err = 0;
    mock_scroll_get_field_err = 0;
    mock_pointer_get_field_err = 0;
    mock_scroll_set_err = 0;
    mock_pointer_set_err = 0;
    mock_scroll_save_err = 0;
    mock_pointer_save_err = 0;
    mock_scroll_revert_err = 0;
    mock_pointer_revert_err = 0;
    mock_scroll_reset_err = 0;
    mock_pointer_reset_err = 0;

    mock_calls_scroll_status = 0;
    mock_calls_pointer_status = 0;
    mock_calls_scroll_get_field = 0;
    mock_calls_pointer_get_field = 0;
    mock_calls_scroll_set = 0;
    mock_calls_pointer_set = 0;
    mock_calls_scroll_save = 0;
    mock_calls_pointer_save = 0;
    mock_calls_scroll_revert = 0;
    mock_calls_pointer_revert = 0;
    mock_calls_scroll_reset = 0;
    mock_calls_pointer_reset = 0;
}

static bool mock_dirty_range(int lo, int hi, bool has_saved) {
    for (int id = lo; id <= hi; id++) {
        int32_t baseline = has_saved ? mock_fields[id].saved : mock_fields[id].default_val;
        if (mock_fields[id].current != baseline) return true;
    }
    return false;
}

static int mock_set_range(const struct roba_scroll_field_kv *pairs, size_t count, int lo, int hi,
                          int *calls, int injected_err) {
    (*calls)++;
    if (injected_err != 0) return injected_err;
    if (count > 0 && pairs == NULL) return -EINVAL;
    for (size_t i = 0; i < count; i++) {
        uint8_t id = pairs[i].id;
        if (id < lo || id > hi) return -EINVAL;
        if (pairs[i].value < mock_fields[id].min_val ||
            pairs[i].value > mock_fields[id].max_val) {
            return -EINVAL;
        }
    }
    for (size_t i = 0; i < count; i++) {
        mock_fields[pairs[i].id].current = pairs[i].value;
    }
    return 0;
}

static int mock_save_range(int lo, int hi, bool *has_saved, bool supported, int *calls,
                           int injected_err) {
    (*calls)++;
    if (injected_err != 0) return injected_err;
    if (!supported) return -ENOTSUP;
    bool differs = false;
    for (int id = lo; id <= hi; id++) {
        if (mock_fields[id].current != mock_fields[id].default_val) differs = true;
        mock_fields[id].saved = mock_fields[id].current;
    }
    if (differs) {
        *has_saved = true;
    } else {
        *has_saved = false;
        for (int id = lo; id <= hi; id++) {
            mock_fields[id].saved = mock_fields[id].default_val;
        }
    }
    return 0;
}

static int mock_revert_range(int lo, int hi, bool has_saved, int *calls, int injected_err) {
    (*calls)++;
    if (injected_err != 0) return injected_err;
    for (int id = lo; id <= hi; id++) {
        mock_fields[id].current = has_saved ? mock_fields[id].saved : mock_fields[id].default_val;
    }
    return 0;
}

static int mock_reset_range(int lo, int hi, bool *has_saved, bool supported, int *calls,
                            int injected_err) {
    (*calls)++;
    if (injected_err != 0) return injected_err;
    for (int id = lo; id <= hi; id++) {
        mock_fields[id].current = mock_fields[id].default_val;
        mock_fields[id].saved = mock_fields[id].default_val;
    }
    *has_saved = false;
    return supported ? 0 : -ENOTSUP;
}

int roba_scroll_runtime_get_status(struct roba_scroll_runtime_status *out) {
    mock_calls_scroll_status++;
    if (mock_scroll_get_status_err != 0) return mock_scroll_get_status_err;
    if (out == NULL) return -EINVAL;
    out->abi_version = ROBA_SCROLL_RUNTIME_ABI_VERSION;
    out->field_count = ROBA_SCROLL_FIELD_COUNT;
    out->has_saved = mock_scroll_has_saved;
    out->dirty = mock_dirty_range(1, 26, mock_scroll_has_saved);
    out->settings_supported = mock_scroll_settings_supported;
    return 0;
}

int roba_scroll_runtime_get_field(uint8_t field_id, struct roba_scroll_field_info *out) {
    mock_calls_scroll_get_field++;
    if (mock_scroll_get_field_err != 0) return mock_scroll_get_field_err;
    if (out == NULL || field_id == 0 || field_id > 26) return -EINVAL;
    out->id = field_id;
    out->min_val = mock_fields[field_id].min_val;
    out->max_val = mock_fields[field_id].max_val;
    out->current = mock_fields[field_id].current;
    out->default_val = mock_fields[field_id].default_val;
    out->saved_val = mock_scroll_has_saved ? mock_fields[field_id].saved
                                           : mock_fields[field_id].default_val;
    return 0;
}

int roba_scroll_runtime_set_fields(const struct roba_scroll_field_kv *pairs, size_t count) {
    return mock_set_range(pairs, count, 1, 26, &mock_calls_scroll_set, mock_scroll_set_err);
}

int roba_scroll_runtime_save(void) {
    return mock_save_range(1, 26, &mock_scroll_has_saved, mock_scroll_settings_supported,
                           &mock_calls_scroll_save, mock_scroll_save_err);
}

int roba_scroll_runtime_revert(void) {
    return mock_revert_range(1, 26, mock_scroll_has_saved, &mock_calls_scroll_revert,
                             mock_scroll_revert_err);
}

int roba_scroll_runtime_reset(void) {
    return mock_reset_range(1, 26, &mock_scroll_has_saved, mock_scroll_settings_supported,
                            &mock_calls_scroll_reset, mock_scroll_reset_err);
}

int roba_pointer_runtime_get_status(struct roba_pointer_runtime_status *out) {
    mock_calls_pointer_status++;
    if (mock_pointer_get_status_err != 0) return mock_pointer_get_status_err;
    if (out == NULL) return -EINVAL;
    out->abi_version = ROBA_POINTER_RUNTIME_ABI_VERSION;
    out->field_count = ROBA_POINTER_FIELD_COUNT;
    out->has_saved = mock_pointer_has_saved;
    out->dirty = mock_dirty_range(27, 35, mock_pointer_has_saved);
    out->settings_supported = mock_pointer_settings_supported;
    return 0;
}

int roba_pointer_runtime_get_field(uint8_t field_id, struct roba_pointer_field_info *out) {
    mock_calls_pointer_get_field++;
    if (mock_pointer_get_field_err != 0) return mock_pointer_get_field_err;
    if (out == NULL || field_id < 27 || field_id > 35) return -EINVAL;
    out->id = field_id;
    out->min_val = mock_fields[field_id].min_val;
    out->max_val = mock_fields[field_id].max_val;
    out->current = mock_fields[field_id].current;
    out->default_val = mock_fields[field_id].default_val;
    out->saved_val = mock_pointer_has_saved ? mock_fields[field_id].saved
                                            : mock_fields[field_id].default_val;
    return 0;
}

int roba_pointer_runtime_set_fields(const struct roba_pointer_field_kv *pairs, size_t count) {
    struct roba_scroll_field_kv converted[ROBA_TUNE_SET_FIELDS_MAX];
    if (count > ROBA_TUNE_SET_FIELDS_MAX) {
        (mock_calls_pointer_set)++;
        return -EINVAL;
    }
    for (size_t i = 0; i < count; i++) {
        converted[i].id = pairs[i].id;
        converted[i].value = pairs[i].value;
    }
    return mock_set_range(converted, count, 27, 35, &mock_calls_pointer_set,
                          mock_pointer_set_err);
}

int roba_pointer_runtime_save(void) {
    return mock_save_range(27, 35, &mock_pointer_has_saved, mock_pointer_settings_supported,
                           &mock_calls_pointer_save, mock_pointer_save_err);
}

int roba_pointer_runtime_revert(void) {
    return mock_revert_range(27, 35, mock_pointer_has_saved, &mock_calls_pointer_revert,
                             mock_pointer_revert_err);
}

int roba_pointer_runtime_reset(void) {
    return mock_reset_range(27, 35, &mock_pointer_has_saved, mock_pointer_settings_supported,
                            &mock_calls_pointer_reset, mock_pointer_reset_err);
}

/* ------------------------------------------------------------------------- */
/* Test helpers                                                              */
/* ------------------------------------------------------------------------- */

static int checks_run;
static int failures;

#define CHECK(cond)                                                                             \
    do {                                                                                        \
        checks_run++;                                                                           \
        if (!(cond)) {                                                                          \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                     \
            failures++;                                                                         \
        }                                                                                       \
    } while (0)

static void make_request(uint8_t req[ROBA_TUNE_REPORT_SIZE], uint8_t version, uint8_t seq,
                         uint8_t cmd, const uint8_t *payload, size_t payload_len) {
    memset(req, 0xFF, ROBA_TUNE_REPORT_SIZE);
    req[0] = version;
    req[1] = seq;
    req[2] = cmd;
    if (payload != NULL && payload_len > 0) {
        memcpy(&req[ROBA_TUNE_HEADER_SIZE], payload, payload_len);
    }
}

static void handle(uint8_t req[ROBA_TUNE_REPORT_SIZE], uint8_t resp[ROBA_TUNE_REPORT_SIZE]) {
    memset(resp, 0xAA, ROBA_TUNE_REPORT_SIZE);
    roba_tune_protocol_handle(req, resp);
}

static void check_zero_padding(const uint8_t resp[ROBA_TUNE_REPORT_SIZE], size_t used, int line) {
    for (size_t i = used; i < ROBA_TUNE_REPORT_SIZE; i++) {
        checks_run++;
        if (resp[i] != 0) {
            fprintf(stderr, "FAIL line %d: padding byte %zu is 0x%02x, expected 0x00\n", line,
                    i, resp[i]);
            failures++;
        }
    }
}

#define CHECK_RESP_HEADER(resp, expected_seq, expected_status)                                  \
    do {                                                                                        \
        CHECK((resp)[0] == ROBA_TUNE_PROTOCOL_VERSION);                                         \
        CHECK((resp)[1] == (expected_seq));                                                     \
        CHECK((resp)[2] == (expected_status));                                                  \
    } while (0)

static void send_set_pairs(uint8_t seq, const uint8_t *pair_bytes, uint8_t count,
                           uint8_t resp[ROBA_TUNE_REPORT_SIZE]) {
    uint8_t payload[1 + 5 * ROBA_TUNE_SET_FIELDS_MAX];
    uint8_t req[ROBA_TUNE_REPORT_SIZE];
    payload[0] = count;
    memcpy(&payload[1], pair_bytes, (size_t)count * 5u);
    make_request(req, ROBA_TUNE_PROTOCOL_VERSION, seq, ROBA_TUNE_CMD_SET_FIELDS, payload,
                 (size_t)(1 + 5 * count));
    handle(req, resp);
}

static void pack_pair(uint8_t *dst, uint8_t id, int32_t value) {
    dst[0] = id;
    roba_tune_put_i32le(&dst[1], value);
}

static void send_set_one(uint8_t seq, uint8_t field_id, int32_t value,
                         uint8_t resp[ROBA_TUNE_REPORT_SIZE]) {
    uint8_t pair[5];
    pack_pair(pair, field_id, value);
    send_set_pairs(seq, pair, 1, resp);
}

static void make_cmd(uint8_t seq, uint8_t cmd, uint8_t resp[ROBA_TUNE_REPORT_SIZE]) {
    uint8_t req[ROBA_TUNE_REPORT_SIZE];
    make_request(req, ROBA_TUNE_PROTOCOL_VERSION, seq, cmd, NULL, 0);
    handle(req, resp);
}

static int32_t decode_field_current(uint8_t field_id, uint8_t seq) {
    uint8_t req[ROBA_TUNE_REPORT_SIZE];
    uint8_t reply[ROBA_TUNE_REPORT_SIZE];
    uint8_t payload[1] = {field_id};
    make_request(req, ROBA_TUNE_PROTOCOL_VERSION, seq, ROBA_TUNE_CMD_GET_FIELD, payload, 1);
    handle(req, reply);
    CHECK(reply[2] == ROBA_TUNE_STATUS_OK);
    return roba_tune_get_i32le(&reply[ROBA_TUNE_HEADER_SIZE + 9]);
}

/* ------------------------------------------------------------------------- */
/* Tests                                                                     */
/* ------------------------------------------------------------------------- */

static void test_helpers(void) {
    CHECK(ROBA_TUNE_PROTOCOL_VERSION == 1);
    CHECK(ROBA_TUNE_ABI_VERSION == 2);
    CHECK(ROBA_TUNE_FIELD_COUNT == 35);
    CHECK(ROBA_TUNE_FLAG_HAS_SAVED == 0x01u);
    CHECK(ROBA_TUNE_FLAG_DIRTY == 0x02u);
    CHECK(ROBA_TUNE_FLAG_SETTINGS_SUPPORTED == 0x04u);

    CHECK(!roba_tune_is_scroll_field(0));
    CHECK(roba_tune_is_scroll_field(1));
    CHECK(roba_tune_is_scroll_field(26));
    CHECK(!roba_tune_is_scroll_field(27));
    CHECK(!roba_tune_is_pointer_field(26));
    CHECK(roba_tune_is_pointer_field(27));
    CHECK(roba_tune_is_pointer_field(35));
    CHECK(!roba_tune_is_pointer_field(36));

    struct roba_scroll_runtime_status ss = {0};
    struct roba_pointer_runtime_status ps = {0};
    ss.has_saved = false;
    ps.has_saved = true;
    ss.dirty = true;
    ps.dirty = false;
    ss.settings_supported = true;
    ps.settings_supported = false;
    CHECK(roba_tune_combine_flags(&ss, &ps) ==
          (ROBA_TUNE_FLAG_HAS_SAVED | ROBA_TUNE_FLAG_DIRTY));

    CHECK(roba_tune_status_from_errno(0) == ROBA_TUNE_STATUS_OK);
    CHECK(roba_tune_status_from_errno(5) == ROBA_TUNE_STATUS_OK);
    CHECK(roba_tune_status_from_errno(-EINVAL) == ROBA_TUNE_STATUS_INVALID_ARG);
    CHECK(roba_tune_status_from_errno(-ENODEV) == ROBA_TUNE_STATUS_NO_DEVICE);
    CHECK(roba_tune_status_from_errno(-ENOTSUP) == ROBA_TUNE_STATUS_NOT_SUPPORTED);
    CHECK(roba_tune_status_from_errno(-EIO) == ROBA_TUNE_STATUS_IO_ERROR);
    CHECK(roba_tune_status_from_errno(-ENOMEM) == ROBA_TUNE_STATUS_IO_ERROR);
}

static void test_get_status(void) {
    mock_reset();
    uint8_t resp[ROBA_TUNE_REPORT_SIZE];

    make_cmd(0x2A, ROBA_TUNE_CMD_GET_STATUS, resp);
    CHECK_RESP_HEADER(resp, 0x2A, ROBA_TUNE_STATUS_OK);
    CHECK(resp[3] == 2);  /* ABI version 2 */
    CHECK(resp[4] == 35); /* 26 scroll + 9 pointer fields */
    CHECK(resp[5] == ROBA_TUNE_FLAG_SETTINGS_SUPPORTED);
    check_zero_padding(resp, 6, __LINE__);
    CHECK(mock_calls_scroll_status == 1);
    CHECK(mock_calls_pointer_status == 1);

    /* Scroll-only dirty. */
    send_set_one(0x2B, 16, 990, resp);
    CHECK_RESP_HEADER(resp, 0x2B, ROBA_TUNE_STATUS_OK);
    CHECK(resp[3] == 1);
    CHECK(resp[4] == (ROBA_TUNE_FLAG_DIRTY | ROBA_TUNE_FLAG_SETTINGS_SUPPORTED));
    check_zero_padding(resp, 5, __LINE__);
    make_cmd(0x2C, ROBA_TUNE_CMD_GET_STATUS, resp);
    CHECK(resp[5] == (ROBA_TUNE_FLAG_DIRTY | ROBA_TUNE_FLAG_SETTINGS_SUPPORTED));

    /* Pointer-only dirty. */
    mock_reset();
    send_set_one(0x2D, 29, -30, resp);
    CHECK_RESP_HEADER(resp, 0x2D, ROBA_TUNE_STATUS_OK);
    CHECK(resp[4] == (ROBA_TUNE_FLAG_DIRTY | ROBA_TUNE_FLAG_SETTINGS_SUPPORTED));
    make_cmd(0x2E, ROBA_TUNE_CMD_GET_STATUS, resp);
    CHECK(resp[5] == (ROBA_TUNE_FLAG_DIRTY | ROBA_TUNE_FLAG_SETTINGS_SUPPORTED));

    /* Pointer save sets has_saved even with scroll idle. */
    make_cmd(0x2F, ROBA_TUNE_CMD_SAVE, resp);
    CHECK_RESP_HEADER(resp, 0x2F, ROBA_TUNE_STATUS_OK);
    CHECK(resp[3] == (ROBA_TUNE_FLAG_HAS_SAVED | ROBA_TUNE_FLAG_SETTINGS_SUPPORTED));
    CHECK(mock_pointer_has_saved);
    CHECK(!mock_scroll_has_saved);
    make_cmd(0x30, ROBA_TUNE_CMD_GET_STATUS, resp);
    CHECK(resp[5] == (ROBA_TUNE_FLAG_HAS_SAVED | ROBA_TUNE_FLAG_SETTINGS_SUPPORTED));

    /* both saved plus one dirty sets all three flags. */
    send_set_one(0x31, 16, 990, resp);
    make_cmd(0x32, ROBA_TUNE_CMD_SAVE, resp);
    send_set_one(0x33, 27, 120, resp);
    make_cmd(0x34, ROBA_TUNE_CMD_GET_STATUS, resp);
    CHECK(resp[5] ==
          (ROBA_TUNE_FLAG_HAS_SAVED | ROBA_TUNE_FLAG_DIRTY | ROBA_TUNE_FLAG_SETTINGS_SUPPORTED));

    /* settings_supported is ANDed across both subsystems. */
    mock_pointer_settings_supported = false;
    make_cmd(0x35, ROBA_TUNE_CMD_GET_STATUS, resp);
    CHECK(resp[5] == (ROBA_TUNE_FLAG_HAS_SAVED | ROBA_TUNE_FLAG_DIRTY));
    mock_pointer_settings_supported = true;
    mock_scroll_settings_supported = false;
    make_cmd(0x36, ROBA_TUNE_CMD_GET_STATUS, resp);
    CHECK(resp[5] == (ROBA_TUNE_FLAG_HAS_SAVED | ROBA_TUNE_FLAG_DIRTY));

    /* errors from either status call propagate. */
    mock_reset();
    mock_scroll_get_status_err = -EIO;
    make_cmd(0x37, ROBA_TUNE_CMD_GET_STATUS, resp);
    CHECK_RESP_HEADER(resp, 0x37, ROBA_TUNE_STATUS_IO_ERROR);
    check_zero_padding(resp, 3, __LINE__);
    mock_reset();
    mock_pointer_get_status_err = -ENODEV;
    make_cmd(0x38, ROBA_TUNE_CMD_GET_STATUS, resp);
    CHECK_RESP_HEADER(resp, 0x38, ROBA_TUNE_STATUS_NO_DEVICE);
    check_zero_padding(resp, 3, __LINE__);
}

static void test_get_field(void) {
    mock_reset();
    uint8_t req[ROBA_TUNE_REPORT_SIZE];
    uint8_t resp[ROBA_TUNE_REPORT_SIZE];
    uint8_t payload[1];

    /* ID 26 boundary: scroll snap-idle-ms. */
    payload[0] = 26;
    make_request(req, ROBA_TUNE_PROTOCOL_VERSION, 0x10, ROBA_TUNE_CMD_GET_FIELD, payload, 1);
    handle(req, resp);
    CHECK_RESP_HEADER(resp, 0x10, ROBA_TUNE_STATUS_OK);
    CHECK(resp[3] == 26);
    CHECK(roba_tune_get_i32le(&resp[4]) == 0);
    CHECK(roba_tune_get_i32le(&resp[8]) == 2000);
    CHECK(roba_tune_get_i32le(&resp[12]) == 175);
    CHECK(roba_tune_get_i32le(&resp[16]) == 175);
    CHECK(roba_tune_get_i32le(&resp[20]) == 175);
    check_zero_padding(resp, 24, __LINE__);

    /* ID 27 boundary: pointer scale-x. */
    payload[0] = 27;
    make_request(req, ROBA_TUNE_PROTOCOL_VERSION, 0x11, ROBA_TUNE_CMD_GET_FIELD, payload, 1);
    handle(req, resp);
    CHECK_RESP_HEADER(resp, 0x11, ROBA_TUNE_STATUS_OK);
    CHECK(resp[3] == 27);
    CHECK(roba_tune_get_i32le(&resp[4]) == 10);
    CHECK(roba_tune_get_i32le(&resp[8]) == 400);
    CHECK(roba_tune_get_i32le(&resp[12]) == 100);
    CHECK(roba_tune_get_i32le(&resp[16]) == 100);
    CHECK(roba_tune_get_i32le(&resp[20]) == 100);
    check_zero_padding(resp, 24, __LINE__);

    /* ID 35 boundary: pointer smooth. */
    payload[0] = 35;
    make_request(req, ROBA_TUNE_PROTOCOL_VERSION, 0x12, ROBA_TUNE_CMD_GET_FIELD, payload, 1);
    handle(req, resp);
    CHECK_RESP_HEADER(resp, 0x12, ROBA_TUNE_STATUS_OK);
    CHECK(resp[3] == 35);
    CHECK(roba_tune_get_i32le(&resp[4]) == 0);
    CHECK(roba_tune_get_i32le(&resp[8]) == 900);
    CHECK(roba_tune_get_i32le(&resp[12]) == 0);

    /* Pointer current update without save keeps saved at default. */
    send_set_one(0x13, 29, -30, resp);
    CHECK_RESP_HEADER(resp, 0x13, ROBA_TUNE_STATUS_OK);
    CHECK(resp[4] == (ROBA_TUNE_FLAG_DIRTY | ROBA_TUNE_FLAG_SETTINGS_SUPPORTED));
    payload[0] = 29;
    make_request(req, ROBA_TUNE_PROTOCOL_VERSION, 0x14, ROBA_TUNE_CMD_GET_FIELD, payload, 1);
    handle(req, resp);
    CHECK_RESP_HEADER(resp, 0x14, ROBA_TUNE_STATUS_OK);
    CHECK(roba_tune_get_i32le(&resp[4]) == -180);
    CHECK(roba_tune_get_i32le(&resp[8]) == 180);
    CHECK(roba_tune_get_i32le(&resp[12]) == -30);
    CHECK(resp[12] == 0xE2 && resp[13] == 0xFF && resp[14] == 0xFF && resp[15] == 0xFF);
    CHECK(roba_tune_get_i32le(&resp[16]) == 0);
    CHECK(roba_tune_get_i32le(&resp[20]) == 0);

    /* Scroll save only updates scroll saved values when pointer is at its
     * DT defaults (SAVE always acts on both subsystems). */
    send_set_one(0x1B, 29, 0, resp);
    send_set_one(0x15, 16, 985, resp);
    make_cmd(0x16, ROBA_TUNE_CMD_SAVE, resp);
    CHECK_RESP_HEADER(resp, 0x16, ROBA_TUNE_STATUS_OK);
    CHECK(mock_scroll_has_saved);
    CHECK(!mock_pointer_has_saved);
    payload[0] = 16;
    make_request(req, ROBA_TUNE_PROTOCOL_VERSION, 0x17, ROBA_TUNE_CMD_GET_FIELD, payload, 1);
    handle(req, resp);
    CHECK(roba_tune_get_i32le(&resp[12]) == 985);
    CHECK(roba_tune_get_i32le(&resp[20]) == 985);
    payload[0] = 29;
    make_request(req, ROBA_TUNE_PROTOCOL_VERSION, 0x18, ROBA_TUNE_CMD_GET_FIELD, payload, 1);
    handle(req, resp);
    CHECK(roba_tune_get_i32le(&resp[20]) == 0); /* pointer not saved yet */

    /* Pointer save updates pointer saved only. */
    send_set_one(0x1C, 29, -30, resp);
    make_cmd(0x19, ROBA_TUNE_CMD_SAVE, resp);
    CHECK_RESP_HEADER(resp, 0x19, ROBA_TUNE_STATUS_OK);
    CHECK(mock_pointer_has_saved);
    payload[0] = 29;
    make_request(req, ROBA_TUNE_PROTOCOL_VERSION, 0x1A, ROBA_TUNE_CMD_GET_FIELD, payload, 1);
    handle(req, resp);
    CHECK(roba_tune_get_i32le(&resp[20]) == -30);

    /* Invalid ids around the boundary and out of range. */
    const uint8_t bad_ids[] = {0, 36, 100, 255};
    for (size_t i = 0; i < sizeof(bad_ids); i++) {
        payload[0] = bad_ids[i];
        make_request(req, ROBA_TUNE_PROTOCOL_VERSION, (uint8_t)(0x20 + i),
                     ROBA_TUNE_CMD_GET_FIELD, payload, 1);
        handle(req, resp);
        CHECK_RESP_HEADER(resp, (uint8_t)(0x20 + i), ROBA_TUNE_STATUS_INVALID_ARG);
        check_zero_padding(resp, 3, __LINE__);
    }

    /* Errors from either subsystem propagate. */
    mock_reset();
    mock_scroll_get_field_err = -ENOTSUP;
    payload[0] = 1;
    make_request(req, ROBA_TUNE_PROTOCOL_VERSION, 0x28, ROBA_TUNE_CMD_GET_FIELD, payload, 1);
    handle(req, resp);
    CHECK_RESP_HEADER(resp, 0x28, ROBA_TUNE_STATUS_NOT_SUPPORTED);
    mock_reset();
    mock_pointer_get_field_err = -EINVAL;
    payload[0] = 27;
    make_request(req, ROBA_TUNE_PROTOCOL_VERSION, 0x29, ROBA_TUNE_CMD_GET_FIELD, payload, 1);
    handle(req, resp);
    CHECK_RESP_HEADER(resp, 0x29, ROBA_TUNE_STATUS_INVALID_ARG);
}

static void test_set_fields(void) {
    uint8_t resp[ROBA_TUNE_REPORT_SIZE];

    /* Mixed scroll+pointer batch of 5 pairs updates both subsystems. */
    mock_reset();
    uint8_t mixed[25];
    pack_pair(&mixed[0], 16, 990);
    pack_pair(&mixed[5], 29, -30);
    pack_pair(&mixed[10], 35, 200);
    pack_pair(&mixed[15], 27, 250);
    pack_pair(&mixed[20], 31, 4000);
    send_set_pairs(0x40, mixed, 5, resp);
    CHECK_RESP_HEADER(resp, 0x40, ROBA_TUNE_STATUS_OK);
    CHECK(resp[3] == 5);
    CHECK(resp[4] == (ROBA_TUNE_FLAG_DIRTY | ROBA_TUNE_FLAG_SETTINGS_SUPPORTED));
    check_zero_padding(resp, 5, __LINE__);
    CHECK(mock_fields[16].current == 990);
    CHECK(mock_fields[29].current == -30);
    CHECK(mock_fields[35].current == 200);
    CHECK(mock_fields[27].current == 250);
    CHECK(mock_fields[31].current == 4000);
    CHECK(mock_fields[16].saved == 992);
    CHECK(mock_fields[29].saved == 0);
    CHECK(mock_calls_scroll_set == 1);
    CHECK(mock_calls_pointer_set == 1);

    /* Counts 1..5 succeed; single scroll and single pointer. */
    for (uint8_t count = 1; count <= 5; count++) {
        mock_reset();
        uint8_t pairs[25];
        for (uint8_t i = 0; i < count; i++) {
            uint8_t id = (i % 2 == 0) ? (uint8_t)(27 + i) : (uint8_t)(1 + i);
            int32_t value = id == 29 ? -10 : mock_fields[id].default_val;
            if (id == 27 || id == 28) value = 150;
            if (id == 30) value = 900;
            if (id == 31) value = 4000;
            if (id == 32) value = 500;
            if (id == 33) value = 3000;
            if (id == 34) value = 1;
            if (id == 35) value = 100;
            if (id >= 1 && id <= 26) value = mock_fields[id].max_val > 1000 ? 990 : 5;
            pack_pair(&pairs[i * 5], id, value);
        }
        send_set_pairs((uint8_t)(0x41 + count), pairs, count, resp);
        CHECK_RESP_HEADER(resp, (uint8_t)(0x41 + count), ROBA_TUNE_STATUS_OK);
        CHECK(resp[3] == count);
        for (uint8_t i = 0; i < count; i++) {
            uint8_t id = pairs[i * 5];
            int32_t value = roba_tune_get_i32le(&pairs[i * 5 + 1]);
            CHECK(mock_fields[id].current == value);
        }
    }

    /* count 0 and count 6 are rejected without calling either runtime. */
    mock_reset();
    uint8_t pairs[1 + 5 * 6];
    memset(pairs, 0, sizeof(pairs));
    pairs[0] = 0;
    {
        uint8_t req[ROBA_TUNE_REPORT_SIZE];
        make_request(req, ROBA_TUNE_PROTOCOL_VERSION, 0x50, ROBA_TUNE_CMD_SET_FIELDS, pairs, 1);
        handle(req, resp);
        CHECK_RESP_HEADER(resp, 0x50, ROBA_TUNE_STATUS_INVALID_ARG);
        check_zero_padding(resp, 3, __LINE__);
    }
    CHECK(mock_calls_scroll_set == 0);
    CHECK(mock_calls_pointer_set == 0);
    pairs[0] = 6;
    for (uint8_t i = 0; i < 6; i++) pack_pair(&pairs[1 + i * 5], (uint8_t)(i + 1), 1);
    {
        uint8_t req[ROBA_TUNE_REPORT_SIZE];
        make_request(req, ROBA_TUNE_PROTOCOL_VERSION, 0x51, ROBA_TUNE_CMD_SET_FIELDS, pairs,
                     1 + 5 * 6);
        handle(req, resp);
        CHECK_RESP_HEADER(resp, 0x51, ROBA_TUNE_STATUS_INVALID_ARG);
        check_zero_padding(resp, 3, __LINE__);
    }
    CHECK(mock_calls_scroll_set == 0);
    CHECK(mock_calls_pointer_set == 0);

    /* Atomic validation: invalid id in a mixed batch changes nothing. */
    mock_reset();
    uint8_t bad_id[10];
    pack_pair(&bad_id[0], 16, 990);
    pack_pair(&bad_id[5], 36, 1);
    send_set_pairs(0x52, bad_id, 2, resp);
    CHECK_RESP_HEADER(resp, 0x52, ROBA_TUNE_STATUS_INVALID_ARG);
    check_zero_padding(resp, 3, __LINE__);
    CHECK(mock_fields[16].current == 992);
    CHECK(mock_calls_scroll_set == 0);
    CHECK(mock_calls_pointer_set == 0);

    /* Atomic validation: out-of-range scroll or pointer value. */
    uint8_t bad_range[10];
    pack_pair(&bad_range[0], 16, 990);
    pack_pair(&bad_range[5], 19, 6000);
    send_set_pairs(0x53, bad_range, 2, resp);
    CHECK_RESP_HEADER(resp, 0x53, ROBA_TUNE_STATUS_INVALID_ARG);
    CHECK(mock_fields[16].current == 992);
    CHECK(mock_fields[19].current == 55);
    CHECK(mock_calls_scroll_set == 0);
    CHECK(mock_calls_pointer_set == 0);

    pack_pair(&bad_range[0], 16, 990);
    pack_pair(&bad_range[5], 27, 9); /* pointer below min 10 */
    send_set_pairs(0x54, bad_range, 2, resp);
    CHECK_RESP_HEADER(resp, 0x54, ROBA_TUNE_STATUS_INVALID_ARG);
    CHECK(mock_fields[16].current == 992);
    CHECK(mock_fields[27].current == 100);
    CHECK(mock_calls_scroll_set == 0);
    CHECK(mock_calls_pointer_set == 0);

    pack_pair(&bad_range[0], 16, 990);
    pack_pair(&bad_range[5], 29, 181);
    send_set_pairs(0x55, bad_range, 2, resp);
    CHECK_RESP_HEADER(resp, 0x55, ROBA_TUNE_STATUS_INVALID_ARG);
    CHECK(mock_fields[29].current == 0);

    /* Valid batch after failures works. */
    uint8_t good[10];
    pack_pair(&good[0], 16, 985);
    pack_pair(&good[5], 29, -45);
    send_set_pairs(0x56, good, 2, resp);
    CHECK_RESP_HEADER(resp, 0x56, ROBA_TUNE_STATUS_OK);
    CHECK(resp[3] == 2);
    CHECK(mock_fields[16].current == 985);
    CHECK(mock_fields[29].current == -45);
    CHECK(decode_field_current(16, 0x57) == 985);
    CHECK(decode_field_current(29, 0x58) == -45);

    /* Injected runtime set errors propagate (pointer and scroll). */
    mock_reset();
    mock_pointer_set_err = -EIO;
    send_set_one(0x59, 27, 150, resp);
    CHECK_RESP_HEADER(resp, 0x59, ROBA_TUNE_STATUS_IO_ERROR);
    check_zero_padding(resp, 3, __LINE__);
    mock_reset();
    mock_scroll_set_err = -ENODEV;
    send_set_one(0x5A, 16, 990, resp);
    CHECK_RESP_HEADER(resp, 0x5A, ROBA_TUNE_STATUS_NO_DEVICE);
    mock_reset();
    mock_scroll_set_err = -ENOTSUP;
    send_set_one(0x5B, 16, 990, resp);
    CHECK_RESP_HEADER(resp, 0x5B, ROBA_TUNE_STATUS_NOT_SUPPORTED);
}

static void test_save_revert_reset(void) {
    uint8_t resp[ROBA_TUNE_REPORT_SIZE];

    /* Both subsystems are saved together. */
    mock_reset();
    send_set_one(0x60, 16, 990, resp);
    send_set_one(0x61, 29, -30, resp);
    make_cmd(0x62, ROBA_TUNE_CMD_SAVE, resp);
    CHECK_RESP_HEADER(resp, 0x62, ROBA_TUNE_STATUS_OK);
    CHECK(resp[3] == (ROBA_TUNE_FLAG_HAS_SAVED | ROBA_TUNE_FLAG_SETTINGS_SUPPORTED));
    check_zero_padding(resp, 4, __LINE__);
    CHECK(mock_scroll_has_saved);
    CHECK(mock_pointer_has_saved);
    CHECK(mock_fields[16].saved == 990);
    CHECK(mock_fields[29].saved == -30);
    CHECK(mock_calls_scroll_save == 1);
    CHECK(mock_calls_pointer_save == 1);

    /* Change both, revert restores both saved baselines. */
    send_set_one(0x63, 16, 985, resp);
    send_set_one(0x64, 27, 250, resp);
    make_cmd(0x65, ROBA_TUNE_CMD_GET_STATUS, resp);
    CHECK(resp[5] ==
          (ROBA_TUNE_FLAG_HAS_SAVED | ROBA_TUNE_FLAG_DIRTY | ROBA_TUNE_FLAG_SETTINGS_SUPPORTED));
    make_cmd(0x66, ROBA_TUNE_CMD_REVERT, resp);
    CHECK_RESP_HEADER(resp, 0x66, ROBA_TUNE_STATUS_OK);
    CHECK(resp[3] == (ROBA_TUNE_FLAG_HAS_SAVED | ROBA_TUNE_FLAG_SETTINGS_SUPPORTED));
    check_zero_padding(resp, 4, __LINE__);
    CHECK(mock_fields[16].current == 990);
    CHECK(mock_fields[27].current == 100);
    CHECK(mock_calls_scroll_revert == 1);
    CHECK(mock_calls_pointer_revert == 1);

    /* Reset clears both and restores defaults. */
    make_cmd(0x67, ROBA_TUNE_CMD_RESET, resp);
    CHECK_RESP_HEADER(resp, 0x67, ROBA_TUNE_STATUS_OK);
    CHECK(resp[3] == ROBA_TUNE_FLAG_SETTINGS_SUPPORTED);
    check_zero_padding(resp, 4, __LINE__);
    CHECK(!mock_scroll_has_saved);
    CHECK(!mock_pointer_has_saved);
    CHECK(mock_fields[16].current == 992);
    CHECK(mock_fields[29].current == 0);
    CHECK(mock_calls_scroll_reset == 1);
    CHECK(mock_calls_pointer_reset == 1);

    /* Scroll-only save still calls pointer save (which keeps has_saved false). */
    mock_reset();
    send_set_one(0x68, 16, 990, resp);
    make_cmd(0x69, ROBA_TUNE_CMD_SAVE, resp);
    CHECK_RESP_HEADER(resp, 0x69, ROBA_TUNE_STATUS_OK);
    CHECK(resp[3] == (ROBA_TUNE_FLAG_HAS_SAVED | ROBA_TUNE_FLAG_SETTINGS_SUPPORTED));
    CHECK(mock_scroll_has_saved);
    CHECK(!mock_pointer_has_saved);
    CHECK(mock_calls_pointer_save == 1);

    /* Revert without saved baseline restores defaults in both. */
    mock_reset();
    send_set_one(0x6A, 16, 980, resp);
    send_set_one(0x6B, 27, 150, resp);
    make_cmd(0x6C, ROBA_TUNE_CMD_REVERT, resp);
    CHECK_RESP_HEADER(resp, 0x6C, ROBA_TUNE_STATUS_OK);
    CHECK(resp[3] == ROBA_TUNE_FLAG_SETTINGS_SUPPORTED);
    CHECK(mock_fields[16].current == 992);
    CHECK(mock_fields[27].current == 100);

    /* Settings unsupported on both: SAVE fails, RESET resets RAM then fails. */
    mock_reset();
    mock_scroll_settings_supported = false;
    mock_pointer_settings_supported = false;
    send_set_one(0x6D, 16, 990, resp);
    send_set_one(0x6E, 29, 30, resp);
    make_cmd(0x6F, ROBA_TUNE_CMD_SAVE, resp);
    CHECK_RESP_HEADER(resp, 0x6F, ROBA_TUNE_STATUS_NOT_SUPPORTED);
    check_zero_padding(resp, 3, __LINE__);
    CHECK(!mock_scroll_has_saved);
    CHECK(!mock_pointer_has_saved);
    CHECK(mock_calls_scroll_save == 1);
    CHECK(mock_calls_pointer_save == 1);
    make_cmd(0x70, ROBA_TUNE_CMD_RESET, resp);
    CHECK_RESP_HEADER(resp, 0x70, ROBA_TUNE_STATUS_NOT_SUPPORTED);
    check_zero_padding(resp, 3, __LINE__);
    CHECK(mock_fields[16].current == 992);
    CHECK(mock_fields[29].current == 0);
    CHECK(mock_calls_scroll_reset == 1);
    CHECK(mock_calls_pointer_reset == 1);
    make_cmd(0x71, ROBA_TUNE_CMD_GET_STATUS, resp);
    CHECK_RESP_HEADER(resp, 0x71, ROBA_TUNE_STATUS_OK);
    CHECK(resp[5] == 0);

    /* One subsystem unsupported: SAVE/RESET report NOT_SUPPORTED. */
    mock_reset();
    mock_scroll_settings_supported = false;
    send_set_one(0x72, 16, 990, resp);
    make_cmd(0x73, ROBA_TUNE_CMD_SAVE, resp);
    CHECK_RESP_HEADER(resp, 0x73, ROBA_TUNE_STATUS_NOT_SUPPORTED);
    CHECK(mock_calls_pointer_save == 1);

    /* Error injection from either subsystem for SAVE / REVERT / RESET. */
    mock_reset();
    mock_scroll_save_err = -EIO;
    make_cmd(0x74, ROBA_TUNE_CMD_SAVE, resp);
    CHECK_RESP_HEADER(resp, 0x74, ROBA_TUNE_STATUS_IO_ERROR);
    check_zero_padding(resp, 3, __LINE__);
    CHECK(mock_calls_pointer_save == 1);

    mock_reset();
    mock_pointer_save_err = -EIO;
    make_cmd(0x75, ROBA_TUNE_CMD_SAVE, resp);
    CHECK_RESP_HEADER(resp, 0x75, ROBA_TUNE_STATUS_IO_ERROR);
    check_zero_padding(resp, 3, __LINE__);

    mock_reset();
    mock_scroll_revert_err = -EINVAL;
    make_cmd(0x76, ROBA_TUNE_CMD_REVERT, resp);
    CHECK_RESP_HEADER(resp, 0x76, ROBA_TUNE_STATUS_INVALID_ARG);
    CHECK(mock_calls_pointer_revert == 1);

    mock_reset();
    mock_pointer_revert_err = -ENODEV;
    make_cmd(0x77, ROBA_TUNE_CMD_REVERT, resp);
    CHECK_RESP_HEADER(resp, 0x77, ROBA_TUNE_STATUS_NO_DEVICE);

    mock_reset();
    mock_scroll_reset_err = -EIO;
    make_cmd(0x78, ROBA_TUNE_CMD_RESET, resp);
    CHECK_RESP_HEADER(resp, 0x78, ROBA_TUNE_STATUS_IO_ERROR);
    CHECK(mock_calls_pointer_reset == 1);

    mock_reset();
    mock_pointer_reset_err = -ENOTSUP;
    make_cmd(0x79, ROBA_TUNE_CMD_RESET, resp);
    CHECK_RESP_HEADER(resp, 0x79, ROBA_TUNE_STATUS_NOT_SUPPORTED);
}

static void test_version_unknown(void) {
    mock_reset();
    uint8_t req[ROBA_TUNE_REPORT_SIZE];
    uint8_t resp[ROBA_TUNE_REPORT_SIZE];

    const uint8_t bad_versions[3] = {0, 2, 0xFF};
    for (size_t i = 0; i < 3; i++) {
        make_request(req, bad_versions[i], (uint8_t)(0x80 + i), ROBA_TUNE_CMD_GET_STATUS, NULL,
                     0);
        handle(req, resp);
        CHECK_RESP_HEADER(resp, (uint8_t)(0x80 + i), ROBA_TUNE_STATUS_BAD_VERSION);
        check_zero_padding(resp, 3, __LINE__);
    }
    CHECK(mock_calls_scroll_status == 0);
    CHECK(mock_calls_pointer_status == 0);

    const uint8_t unknown_cmds[4] = {0x00, 0x07, 0x7F, 0xFF};
    for (size_t i = 0; i < 4; i++) {
        make_request(req, ROBA_TUNE_PROTOCOL_VERSION, (uint8_t)(0x90 + i), unknown_cmds[i], NULL,
                     0);
        handle(req, resp);
        CHECK_RESP_HEADER(resp, (uint8_t)(0x90 + i), ROBA_TUNE_STATUS_UNKNOWN_CMD);
        check_zero_padding(resp, 3, __LINE__);
    }
    CHECK(mock_calls_scroll_status == 0);
    CHECK(mock_calls_pointer_status == 0);
    CHECK(mock_calls_scroll_set == 0);
    CHECK(mock_calls_pointer_set == 0);
    CHECK(mock_calls_scroll_save == 0);
    CHECK(mock_calls_pointer_save == 0);
    CHECK(mock_calls_scroll_revert == 0);
    CHECK(mock_calls_pointer_revert == 0);
    CHECK(mock_calls_scroll_reset == 0);
    CHECK(mock_calls_pointer_reset == 0);
}

static void test_errno_mapping(void) {
    struct {
        int err;
        uint8_t expected;
    } cases[] = {
        {-EINVAL, ROBA_TUNE_STATUS_INVALID_ARG},
        {-ENODEV, ROBA_TUNE_STATUS_NO_DEVICE},
        {-ENOTSUP, ROBA_TUNE_STATUS_NOT_SUPPORTED},
#if defined(EOPNOTSUPP) && (EOPNOTSUPP != ENOTSUP)
        {-EOPNOTSUPP, ROBA_TUNE_STATUS_NOT_SUPPORTED},
#endif
        {-EIO, ROBA_TUNE_STATUS_IO_ERROR},
        {-ENOMEM, ROBA_TUNE_STATUS_IO_ERROR},
    };
    const size_t case_count = sizeof(cases) / sizeof(cases[0]);
    uint8_t resp[ROBA_TUNE_REPORT_SIZE];

    for (size_t i = 0; i < case_count; i++) {
        /* GET_STATUS (scroll and pointer errors). */
        mock_reset();
        mock_scroll_get_status_err = cases[i].err;
        make_cmd((uint8_t)(0xA0 + i), ROBA_TUNE_CMD_GET_STATUS, resp);
        CHECK_RESP_HEADER(resp, (uint8_t)(0xA0 + i), cases[i].expected);
        check_zero_padding(resp, 3, __LINE__);

        mock_reset();
        mock_pointer_get_status_err = cases[i].err;
        make_cmd((uint8_t)(0xA8 + i), ROBA_TUNE_CMD_GET_STATUS, resp);
        CHECK_RESP_HEADER(resp, (uint8_t)(0xA8 + i), cases[i].expected);
        check_zero_padding(resp, 3, __LINE__);

        /* GET_FIELD (scroll id 16, pointer id 27). */
        mock_reset();
        mock_scroll_get_field_err = cases[i].err;
        {
            uint8_t req[ROBA_TUNE_REPORT_SIZE];
            uint8_t payload[1] = {16};
            make_request(req, ROBA_TUNE_PROTOCOL_VERSION, (uint8_t)(0xB0 + i),
                         ROBA_TUNE_CMD_GET_FIELD, payload, 1);
            handle(req, resp);
            CHECK_RESP_HEADER(resp, (uint8_t)(0xB0 + i), cases[i].expected);
            check_zero_padding(resp, 3, __LINE__);
        }
        mock_reset();
        mock_pointer_get_field_err = cases[i].err;
        {
            uint8_t req[ROBA_TUNE_REPORT_SIZE];
            uint8_t payload[1] = {27};
            make_request(req, ROBA_TUNE_PROTOCOL_VERSION, (uint8_t)(0xB8 + i),
                         ROBA_TUNE_CMD_GET_FIELD, payload, 1);
            handle(req, resp);
            CHECK_RESP_HEADER(resp, (uint8_t)(0xB8 + i), cases[i].expected);
            check_zero_padding(resp, 3, __LINE__);
        }

        /* SET_FIELDS (scroll and pointer runtime set errors). */
        mock_reset();
        mock_scroll_set_err = cases[i].err;
        send_set_one((uint8_t)(0xC0 + i), 16, 990, resp);
        CHECK_RESP_HEADER(resp, (uint8_t)(0xC0 + i), cases[i].expected);
        check_zero_padding(resp, 3, __LINE__);

        mock_reset();
        mock_pointer_set_err = cases[i].err;
        send_set_one((uint8_t)(0xC8 + i), 27, 150, resp);
        CHECK_RESP_HEADER(resp, (uint8_t)(0xC8 + i), cases[i].expected);
        check_zero_padding(resp, 3, __LINE__);

        /* SAVE / REVERT / RESET errors from both subsystems. */
        mock_reset();
        mock_scroll_save_err = cases[i].err;
        make_cmd((uint8_t)(0xD0 + i), ROBA_TUNE_CMD_SAVE, resp);
        CHECK_RESP_HEADER(resp, (uint8_t)(0xD0 + i), cases[i].expected);
        check_zero_padding(resp, 3, __LINE__);

        mock_reset();
        mock_pointer_save_err = cases[i].err;
        make_cmd((uint8_t)(0xD8 + i), ROBA_TUNE_CMD_SAVE, resp);
        CHECK_RESP_HEADER(resp, (uint8_t)(0xD8 + i), cases[i].expected);

        mock_reset();
        mock_scroll_revert_err = cases[i].err;
        make_cmd((uint8_t)(0xE0 + i), ROBA_TUNE_CMD_REVERT, resp);
        CHECK_RESP_HEADER(resp, (uint8_t)(0xE0 + i), cases[i].expected);
        check_zero_padding(resp, 3, __LINE__);

        mock_reset();
        mock_pointer_revert_err = cases[i].err;
        make_cmd((uint8_t)(0xE8 + i), ROBA_TUNE_CMD_REVERT, resp);
        CHECK_RESP_HEADER(resp, (uint8_t)(0xE8 + i), cases[i].expected);

        mock_reset();
        mock_scroll_reset_err = cases[i].err;
        make_cmd((uint8_t)(0xF0 + i), ROBA_TUNE_CMD_RESET, resp);
        CHECK_RESP_HEADER(resp, (uint8_t)(0xF0 + i), cases[i].expected);
        check_zero_padding(resp, 3, __LINE__);

        mock_reset();
        mock_pointer_reset_err = cases[i].err;
        make_cmd((uint8_t)(0xF8 + i), ROBA_TUNE_CMD_RESET, resp);
        CHECK_RESP_HEADER(resp, (uint8_t)(0xF8 + i), cases[i].expected);
    }
}

static void test_seq_and_padding(void) {
    mock_reset();
    uint8_t req[ROBA_TUNE_REPORT_SIZE];
    uint8_t resp[ROBA_TUNE_REPORT_SIZE];

    for (int seq = 0; seq < 256; seq++) {
        make_request(req, ROBA_TUNE_PROTOCOL_VERSION, (uint8_t)seq, ROBA_TUNE_CMD_GET_STATUS,
                     NULL, 0);
        handle(req, resp);
        CHECK_RESP_HEADER(resp, (uint8_t)seq, ROBA_TUNE_STATUS_OK);
        check_zero_padding(resp, 6, __LINE__);
    }

    /* Deterministic response for identical requests, including seq. */
    uint8_t req2[ROBA_TUNE_REPORT_SIZE];
    uint8_t resp2[ROBA_TUNE_REPORT_SIZE];
    make_request(req, ROBA_TUNE_PROTOCOL_VERSION, 0x5A, ROBA_TUNE_CMD_GET_STATUS, NULL, 0);
    memcpy(req2, req, sizeof(req));
    handle(req, resp);
    handle(req2, resp2);
    CHECK(memcmp(resp, resp2, ROBA_TUNE_REPORT_SIZE) == 0);
    CHECK(resp[0] == 1 && resp[1] == 0x5A && resp[2] == 0);

    send_set_one(0x5B, 35, 250, resp);
    CHECK_RESP_HEADER(resp, 0x5B, ROBA_TUNE_STATUS_OK);
    check_zero_padding(resp, 5, __LINE__);
    make_cmd(0x5C, ROBA_TUNE_CMD_SAVE, resp);
    CHECK_RESP_HEADER(resp, 0x5C, ROBA_TUNE_STATUS_OK);
    check_zero_padding(resp, 4, __LINE__);
    make_cmd(0x5D, ROBA_TUNE_CMD_REVERT, resp);
    CHECK_RESP_HEADER(resp, 0x5D, ROBA_TUNE_STATUS_OK);
    check_zero_padding(resp, 4, __LINE__);
    make_cmd(0x5E, ROBA_TUNE_CMD_RESET, resp);
    CHECK_RESP_HEADER(resp, 0x5E, ROBA_TUNE_STATUS_OK);
    check_zero_padding(resp, 4, __LINE__);
}

int main(void) {
    test_helpers();
    test_get_status();
    test_get_field();
    test_set_fields();
    test_save_revert_reset();
    test_version_unknown();
    test_errno_mapping();
    test_seq_and_padding();

    if (failures != 0) {
        fprintf(stderr, "%d/%d checks failed\n", failures, checks_run);
        return 1;
    }
    printf("roBa tune protocol tests passed (%d checks)\n", checks_run);
    return 0;
}
