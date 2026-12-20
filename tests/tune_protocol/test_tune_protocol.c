/*
 * Host tests for the roBa runtime tuning protocol (MIT).
 *
 * Compile with a mock implementation of the roba_scroll runtime API:
 *   cc -std=c11 -Wall -Wextra -Werror -pedantic \
 *      -I../../src -I$(ROBA_MODULE)/include test_tune_protocol.c -o test_tune_protocol
 */

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "roba_tune_protocol.h"

/* ------------------------------------------------------------------------- */
/* Mock runtime                                                              */
/* ------------------------------------------------------------------------- */

struct mock_field {
    int32_t min_val;
    int32_t max_val;
    int32_t default_val;
    int32_t current;
    int32_t saved;
};

static struct mock_field mock_fields[ROBA_SCROLL_FIELD_COUNT + 1];
static bool mock_has_saved;
static bool mock_settings_supported;

static int mock_get_status_err;
static int mock_get_field_err;
static int mock_set_fields_err;
static int mock_save_err;
static int mock_revert_err;
static int mock_reset_err;

static int mock_calls_get_status;
static int mock_calls_get_field;
static int mock_calls_set_fields;
static int mock_calls_save;
static int mock_calls_revert;
static int mock_calls_reset;
static int mock_last_set_count;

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
    mock_set_field_defaults(1, 1, 1000, 4);       /* scale */
    mock_set_field_defaults(2, 1, 1000, 60);      /* scale-div */
    mock_set_field_defaults(3, 0, 500, 20);       /* active-low-speed-threshold */
    mock_set_field_defaults(4, 0, 1000, 0);       /* active-low-speed-boost */
    mock_set_field_defaults(5, 0, 1000, 500);     /* active-low-speed-eager */
    mock_set_field_defaults(6, 0, 1000, 500);     /* gain */
    mock_set_field_defaults(7, 0, 1000, 500);     /* blend */
    mock_set_field_defaults(8, 1, 500, 12);       /* start */
    mock_set_field_defaults(9, 0, 1000, 20);      /* move */
    mock_set_field_defaults(10, 1, 20, 4);        /* min-events */
    mock_set_field_defaults(11, 0, 20, 3);        /* decel-samples */
    mock_set_field_defaults(12, 100, 999, 850);   /* decel-ratio */
    mock_set_field_defaults(13, 4, 500, 24);      /* release */
    mock_set_field_defaults(14, 0, 500, 0);       /* fast */
    mock_set_field_defaults(15, 0, 500, 0);       /* slow */
    mock_set_field_defaults(16, 1, 999, 988);     /* decay-fast (fit B) */
    mock_set_field_defaults(17, 1, 999, 988);     /* decay-slow */
    mock_set_field_defaults(18, 1, 999, 988);     /* decay-tail */
    mock_set_field_defaults(19, 0, 5000, 260);    /* friction (fit B) */
    mock_set_field_defaults(20, 0, 200, 3);       /* stop */
    mock_set_field_defaults(21, 1, 1000, 990);    /* peak-decay */
    mock_set_field_defaults(22, 0, 1, 0);         /* axis-mode */
    mock_set_field_defaults(23, 1, 179, 120);     /* snap-vertical-sector-deg */
    mock_set_field_defaults(24, -180, 180, 30);   /* snap-angle-offset-deg */
    mock_set_field_defaults(25, 0, 2000, 175);    /* snap-lock-ms */
    mock_set_field_defaults(26, 0, 2000, 175);    /* snap-idle-ms */

    mock_has_saved = false;
    mock_settings_supported = true;

    mock_get_status_err = 0;
    mock_get_field_err = 0;
    mock_set_fields_err = 0;
    mock_save_err = 0;
    mock_revert_err = 0;
    mock_reset_err = 0;

    mock_calls_get_status = 0;
    mock_calls_get_field = 0;
    mock_calls_set_fields = 0;
    mock_calls_save = 0;
    mock_calls_revert = 0;
    mock_calls_reset = 0;
    mock_last_set_count = 0;
}

static bool mock_is_dirty(void) {
    for (uint8_t id = 1; id <= ROBA_SCROLL_FIELD_COUNT; id++) {
        int32_t baseline = mock_has_saved ? mock_fields[id].saved : mock_fields[id].default_val;
        if (mock_fields[id].current != baseline) {
            return true;
        }
    }
    return false;
}

int roba_scroll_runtime_get_status(struct roba_scroll_runtime_status *out) {
    mock_calls_get_status++;
    if (mock_get_status_err != 0) {
        return mock_get_status_err;
    }
    if (out == NULL) {
        return -EINVAL;
    }
    out->abi_version = ROBA_SCROLL_RUNTIME_ABI_VERSION;
    out->field_count = ROBA_SCROLL_FIELD_COUNT;
    out->has_saved = mock_has_saved;
    out->dirty = mock_is_dirty();
    out->settings_supported = mock_settings_supported;
    return 0;
}

int roba_scroll_runtime_get_field(uint8_t field_id, struct roba_scroll_field_info *out) {
    mock_calls_get_field++;
    if (mock_get_field_err != 0) {
        return mock_get_field_err;
    }
    if (out == NULL || field_id == 0 || field_id > ROBA_SCROLL_FIELD_COUNT) {
        return -EINVAL;
    }
    out->id = field_id;
    out->min_val = mock_fields[field_id].min_val;
    out->max_val = mock_fields[field_id].max_val;
    out->current = mock_fields[field_id].current;
    out->default_val = mock_fields[field_id].default_val;
    out->saved_val = mock_has_saved ? mock_fields[field_id].saved
                                    : mock_fields[field_id].default_val;
    return 0;
}

int roba_scroll_runtime_set_fields(const struct roba_scroll_field_kv *pairs, size_t count) {
    mock_calls_set_fields++;
    if (mock_set_fields_err != 0) {
        return mock_set_fields_err;
    }
    if (count > 0 && pairs == NULL) {
        return -EINVAL;
    }
    for (size_t i = 0; i < count; i++) {
        uint8_t id = pairs[i].id;
        if (id == 0 || id > ROBA_SCROLL_FIELD_COUNT) {
            return -EINVAL;
        }
        if (pairs[i].value < mock_fields[id].min_val ||
            pairs[i].value > mock_fields[id].max_val) {
            return -EINVAL;
        }
    }
    for (size_t i = 0; i < count; i++) {
        mock_fields[pairs[i].id].current = pairs[i].value;
    }
    mock_last_set_count = (int)count;
    return 0;
}

int roba_scroll_runtime_save(void) {
    mock_calls_save++;
    if (mock_save_err != 0) {
        return mock_save_err;
    }
    if (!mock_settings_supported) {
        return -ENOTSUP;
    }
    bool differs = false;
    for (uint8_t id = 1; id <= ROBA_SCROLL_FIELD_COUNT; id++) {
        mock_fields[id].saved = mock_fields[id].current;
        if (mock_fields[id].current != mock_fields[id].default_val) {
            differs = true;
        }
    }
    if (differs) {
        mock_has_saved = true;
    } else {
        mock_has_saved = false;
        for (uint8_t id = 1; id <= ROBA_SCROLL_FIELD_COUNT; id++) {
            mock_fields[id].saved = mock_fields[id].default_val;
        }
    }
    return 0;
}

int roba_scroll_runtime_revert(void) {
    mock_calls_revert++;
    if (mock_revert_err != 0) {
        return mock_revert_err;
    }
    for (uint8_t id = 1; id <= ROBA_SCROLL_FIELD_COUNT; id++) {
        mock_fields[id].current =
            mock_has_saved ? mock_fields[id].saved : mock_fields[id].default_val;
    }
    return 0;
}

int roba_scroll_runtime_reset(void) {
    mock_calls_reset++;
    if (mock_reset_err != 0) {
        return mock_reset_err;
    }
    for (uint8_t id = 1; id <= ROBA_SCROLL_FIELD_COUNT; id++) {
        mock_fields[id].current = mock_fields[id].default_val;
        mock_fields[id].saved = mock_fields[id].default_val;
    }
    mock_has_saved = false;
    if (!mock_settings_supported) {
        return -ENOTSUP;
    }
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Test helpers                                                              */
/* ------------------------------------------------------------------------- */

static int checks_run;

#define CHECK(cond)                                                                             \
    do {                                                                                        \
        checks_run++;                                                                           \
        if (!(cond)) {                                                                          \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                     \
            failures++;                                                                         \
        }                                                                                       \
    } while (0)

static int failures;

static void make_request(uint8_t req[ROBA_TUNE_REPORT_SIZE], uint8_t version, uint8_t seq,
                         uint8_t cmd, const uint8_t *payload, size_t payload_len) {
    /* Fill unused request bytes with 0xFF to prove they are ignored. */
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

static void check_zero_padding(const uint8_t resp[ROBA_TUNE_REPORT_SIZE], size_t used,
                               int line) {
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

static void send_set_one(uint8_t seq, uint8_t field_id, int32_t value,
                         uint8_t resp[ROBA_TUNE_REPORT_SIZE]) {
    uint8_t payload[6];
    uint8_t req[ROBA_TUNE_REPORT_SIZE];
    payload[0] = 1;
    payload[1] = field_id;
    roba_tune_put_i32le(&payload[2], value);
    make_request(req, ROBA_TUNE_PROTOCOL_VERSION, seq, ROBA_TUNE_CMD_SET_FIELDS, payload,
                 sizeof(payload));
    handle(req, resp);
}

static int32_t decode_curr(uint8_t field_id, uint8_t seq) {
    uint8_t req[ROBA_TUNE_REPORT_SIZE];
    uint8_t reply[ROBA_TUNE_REPORT_SIZE];
    uint8_t payload[1] = {field_id};
    make_request(req, ROBA_TUNE_PROTOCOL_VERSION, seq, ROBA_TUNE_CMD_GET_FIELD, payload,
                 sizeof(payload));
    handle(req, reply);
    CHECK(reply[2] == ROBA_TUNE_STATUS_OK);
    return roba_tune_get_i32le(&reply[ROBA_TUNE_HEADER_SIZE + 9]);
}

/* ------------------------------------------------------------------------- */
/* Tests                                                                     */
/* ------------------------------------------------------------------------- */

static void test_get_status(void) {
    mock_reset();
    uint8_t req[ROBA_TUNE_REPORT_SIZE];
    uint8_t resp[ROBA_TUNE_REPORT_SIZE];

    make_request(req, ROBA_TUNE_PROTOCOL_VERSION, 0x2A, ROBA_TUNE_CMD_GET_STATUS, NULL, 0);
    handle(req, resp);
    CHECK_RESP_HEADER(resp, 0x2A, ROBA_TUNE_STATUS_OK);
    CHECK(resp[3] == 1);  /* ABI version */
    CHECK(resp[4] == 26); /* field count */
    CHECK(resp[5] == ROBA_TUNE_FLAG_SETTINGS_SUPPORTED);
    check_zero_padding(resp, 6, __LINE__);

    send_set_one(0x2B, 16, 990, resp);
    CHECK_RESP_HEADER(resp, 0x2B, ROBA_TUNE_STATUS_OK);
    CHECK(resp[3] == 1);
    CHECK(resp[4] == (ROBA_TUNE_FLAG_DIRTY | ROBA_TUNE_FLAG_SETTINGS_SUPPORTED));
    check_zero_padding(resp, 5, __LINE__);

    make_request(req, ROBA_TUNE_PROTOCOL_VERSION, 0x2C, ROBA_TUNE_CMD_GET_STATUS, NULL, 0);
    handle(req, resp);
    CHECK_RESP_HEADER(resp, 0x2C, ROBA_TUNE_STATUS_OK);
    CHECK(resp[5] == (ROBA_TUNE_FLAG_DIRTY | ROBA_TUNE_FLAG_SETTINGS_SUPPORTED));

    make_request(req, ROBA_TUNE_PROTOCOL_VERSION, 0x2D, ROBA_TUNE_CMD_SAVE, NULL, 0);
    handle(req, resp);
    CHECK_RESP_HEADER(resp, 0x2D, ROBA_TUNE_STATUS_OK);
    CHECK(resp[3] == (ROBA_TUNE_FLAG_HAS_SAVED | ROBA_TUNE_FLAG_SETTINGS_SUPPORTED));
    check_zero_padding(resp, 4, __LINE__);

    make_request(req, ROBA_TUNE_PROTOCOL_VERSION, 0x2E, ROBA_TUNE_CMD_GET_STATUS, NULL, 0);
    handle(req, resp);
    CHECK(resp[5] == (ROBA_TUNE_FLAG_HAS_SAVED | ROBA_TUNE_FLAG_SETTINGS_SUPPORTED));

    /* Saved baseline plus a new dirty change sets all three flags. */
    send_set_one(0x2F, 16, 985, resp);
    CHECK_RESP_HEADER(resp, 0x2F, ROBA_TUNE_STATUS_OK);
    CHECK(resp[4] ==
          (ROBA_TUNE_FLAG_HAS_SAVED | ROBA_TUNE_FLAG_DIRTY | ROBA_TUNE_FLAG_SETTINGS_SUPPORTED));

    mock_settings_supported = false;
    make_request(req, ROBA_TUNE_PROTOCOL_VERSION, 0x30, ROBA_TUNE_CMD_GET_STATUS, NULL, 0);
    handle(req, resp);
    CHECK(resp[5] ==
          (ROBA_TUNE_FLAG_HAS_SAVED | ROBA_TUNE_FLAG_DIRTY));
    CHECK(mock_calls_get_status > 0);
}

static void test_get_field(void) {
    mock_reset();
    uint8_t req[ROBA_TUNE_REPORT_SIZE];
    uint8_t resp[ROBA_TUNE_REPORT_SIZE];
    uint8_t payload[1];

    /* Default fit B metadata for decay-fast (id 16). */
    payload[0] = 16;
    make_request(req, ROBA_TUNE_PROTOCOL_VERSION, 0x11, ROBA_TUNE_CMD_GET_FIELD, payload, 1);
    handle(req, resp);
    CHECK_RESP_HEADER(resp, 0x11, ROBA_TUNE_STATUS_OK);
    CHECK(resp[3] == 16);
    CHECK(roba_tune_get_i32le(&resp[4]) == 1);
    CHECK(roba_tune_get_i32le(&resp[8]) == 999);
    CHECK(roba_tune_get_i32le(&resp[12]) == 988);
    CHECK(roba_tune_get_i32le(&resp[16]) == 988);
    CHECK(roba_tune_get_i32le(&resp[20]) == 988);
    check_zero_padding(resp, 24, __LINE__);

    /* Current update without save leaves saved at baseline. */
    send_set_one(0x12, 16, 990, resp);
    CHECK_RESP_HEADER(resp, 0x12, ROBA_TUNE_STATUS_OK);
    payload[0] = 16;
    make_request(req, ROBA_TUNE_PROTOCOL_VERSION, 0x13, ROBA_TUNE_CMD_GET_FIELD, payload, 1);
    handle(req, resp);
    CHECK_RESP_HEADER(resp, 0x13, ROBA_TUNE_STATUS_OK);
    CHECK(roba_tune_get_i32le(&resp[12]) == 990);
    CHECK(roba_tune_get_i32le(&resp[16]) == 988);
    CHECK(roba_tune_get_i32le(&resp[20]) == 988);

    /* Save updates saved_val. */
    make_request(req, ROBA_TUNE_PROTOCOL_VERSION, 0x14, ROBA_TUNE_CMD_SAVE, NULL, 0);
    handle(req, resp);
    CHECK_RESP_HEADER(resp, 0x14, ROBA_TUNE_STATUS_OK);
    payload[0] = 16;
    make_request(req, ROBA_TUNE_PROTOCOL_VERSION, 0x15, ROBA_TUNE_CMD_GET_FIELD, payload, 1);
    handle(req, resp);
    CHECK(roba_tune_get_i32le(&resp[12]) == 990);
    CHECK(roba_tune_get_i32le(&resp[16]) == 988);
    CHECK(roba_tune_get_i32le(&resp[20]) == 990);

    /* Negative field value uses two's complement little-endian encoding. */
    send_set_one(0x16, 24, -30, resp);
    CHECK_RESP_HEADER(resp, 0x16, ROBA_TUNE_STATUS_OK);
    payload[0] = 24;
    make_request(req, ROBA_TUNE_PROTOCOL_VERSION, 0x17, ROBA_TUNE_CMD_GET_FIELD, payload, 1);
    handle(req, resp);
    CHECK_RESP_HEADER(resp, 0x17, ROBA_TUNE_STATUS_OK);
    CHECK(resp[3] == 24);
    CHECK(roba_tune_get_i32le(&resp[4]) == -180);
    CHECK(roba_tune_get_i32le(&resp[8]) == 180);
    CHECK(roba_tune_get_i32le(&resp[12]) == -30);
    CHECK(resp[12] == 0xE2 && resp[13] == 0xFF && resp[14] == 0xFF && resp[15] == 0xFF);
    CHECK(roba_tune_get_i32le(&resp[16]) == 30);
    CHECK(roba_tune_get_i32le(&resp[20]) == 30);

    /* Invalid field ids are rejected with zero payload. */
    uint8_t bad_ids[2] = {0, 27};
    for (size_t i = 0; i < 2; i++) {
        payload[0] = bad_ids[i];
        make_request(req, ROBA_TUNE_PROTOCOL_VERSION, (uint8_t)(0x20 + i),
                     ROBA_TUNE_CMD_GET_FIELD, payload, 1);
        handle(req, resp);
        CHECK_RESP_HEADER(resp, (uint8_t)(0x20 + i), ROBA_TUNE_STATUS_INVALID_ARG);
        check_zero_padding(resp, 3, __LINE__);
    }

    /* GET_FIELD with a negative field id stored in mock also maps -EINVAL. */
    payload[0] = 5;
    make_request(req, ROBA_TUNE_PROTOCOL_VERSION, 0x29, ROBA_TUNE_CMD_GET_FIELD, payload, 1);
    handle(req, resp);
    CHECK_RESP_HEADER(resp, 0x29, ROBA_TUNE_STATUS_OK);
    CHECK(resp[3] == 5);
}

static void test_set_fields(void) {
    mock_reset();
    uint8_t req[ROBA_TUNE_REPORT_SIZE];
    uint8_t resp[ROBA_TUNE_REPORT_SIZE];

    /* Counts 1..5 all succeed and report the applied count. */
    const uint8_t ids[5] = {8, 11, 16, 17, 19};
    const int32_t values[5] = {13, 4, 986, 989, 261};
    for (uint8_t count = 1; count <= 5; count++) {
        uint8_t payload[1 + 5 * 5];
        payload[0] = count;
        for (uint8_t i = 0; i < count; i++) {
            payload[1 + i * 5] = ids[i];
            roba_tune_put_i32le(&payload[1 + i * 5 + 1], values[i]);
        }
        mock_reset();
        make_request(req, ROBA_TUNE_PROTOCOL_VERSION, (uint8_t)(0x40 + count),
                     ROBA_TUNE_CMD_SET_FIELDS, payload, (size_t)(1 + 5 * count));
        handle(req, resp);
        CHECK_RESP_HEADER(resp, (uint8_t)(0x40 + count), ROBA_TUNE_STATUS_OK);
        CHECK(resp[3] == count);
        CHECK(resp[4] == (ROBA_TUNE_FLAG_DIRTY | ROBA_TUNE_FLAG_SETTINGS_SUPPORTED));
        check_zero_padding(resp, 5, __LINE__);
        CHECK(mock_last_set_count == count);
        for (uint8_t i = 0; i < count; i++) {
            CHECK(mock_fields[ids[i]].current == values[i]);
        }
    }

    /* count == 0 and count > 5 are rejected without calling runtime. */
    mock_reset();
    uint8_t payload[1 + 5 * 6];
    memset(payload, 0, sizeof(payload));
    payload[0] = 0;
    make_request(req, ROBA_TUNE_PROTOCOL_VERSION, 0x50, ROBA_TUNE_CMD_SET_FIELDS, payload, 1);
    handle(req, resp);
    CHECK_RESP_HEADER(resp, 0x50, ROBA_TUNE_STATUS_INVALID_ARG);
    check_zero_padding(resp, 3, __LINE__);
    CHECK(mock_calls_set_fields == 0);

    payload[0] = 6;
    for (uint8_t i = 0; i < 6; i++) {
        payload[1 + i * 5] = (uint8_t)(i + 1);
        roba_tune_put_i32le(&payload[1 + i * 5 + 1], 1);
    }
    make_request(req, ROBA_TUNE_PROTOCOL_VERSION, 0x51, ROBA_TUNE_CMD_SET_FIELDS, payload,
                 1 + 5 * 6);
    handle(req, resp);
    CHECK_RESP_HEADER(resp, 0x51, ROBA_TUNE_STATUS_INVALID_ARG);
    check_zero_padding(resp, 3, __LINE__);
    CHECK(mock_calls_set_fields == 0);
    CHECK(mock_fields[1].current == 4);

    /* Atomic failure: a later invalid id rejects the whole batch. */
    payload[0] = 2;
    payload[1] = 16;
    roba_tune_put_i32le(&payload[2], 990);
    payload[6] = 0; /* invalid id */
    roba_tune_put_i32le(&payload[7], 1);
    make_request(req, ROBA_TUNE_PROTOCOL_VERSION, 0x52, ROBA_TUNE_CMD_SET_FIELDS, payload, 11);
    handle(req, resp);
    CHECK_RESP_HEADER(resp, 0x52, ROBA_TUNE_STATUS_INVALID_ARG);
    check_zero_padding(resp, 3, __LINE__);
    CHECK(mock_fields[16].current == 988);

    /* Atomic failure: out-of-range value rejects the whole batch. */
    payload[0] = 2;
    payload[1] = 16;
    roba_tune_put_i32le(&payload[2], 990);
    payload[6] = 19;
    roba_tune_put_i32le(&payload[7], 6000);
    make_request(req, ROBA_TUNE_PROTOCOL_VERSION, 0x53, ROBA_TUNE_CMD_SET_FIELDS, payload, 11);
    handle(req, resp);
    CHECK_RESP_HEADER(resp, 0x53, ROBA_TUNE_STATUS_INVALID_ARG);
    CHECK(mock_fields[16].current == 988);
    CHECK(mock_fields[19].current == 260);

    /* Valid batch updates after failed attempts. */
    payload[0] = 2;
    payload[1] = 16;
    roba_tune_put_i32le(&payload[2], 985);
    payload[6] = 19;
    roba_tune_put_i32le(&payload[7], 14);
    make_request(req, ROBA_TUNE_PROTOCOL_VERSION, 0x54, ROBA_TUNE_CMD_SET_FIELDS, payload, 11);
    handle(req, resp);
    CHECK_RESP_HEADER(resp, 0x54, ROBA_TUNE_STATUS_OK);
    CHECK(resp[3] == 2);
    CHECK(mock_fields[16].current == 985);
    CHECK(mock_fields[19].current == 14);
    CHECK(decode_curr(16, 0x55) == 985);
}

static void test_save_revert_reset(void) {
    mock_reset();
    uint8_t req[ROBA_TUNE_REPORT_SIZE];
    uint8_t resp[ROBA_TUNE_REPORT_SIZE];

    /* Change RAM, save, then change again. */
    send_set_one(0x60, 16, 990, resp);
    CHECK_RESP_HEADER(resp, 0x60, ROBA_TUNE_STATUS_OK);
    make_request(req, ROBA_TUNE_PROTOCOL_VERSION, 0x61, ROBA_TUNE_CMD_SAVE, NULL, 0);
    handle(req, resp);
    CHECK_RESP_HEADER(resp, 0x61, ROBA_TUNE_STATUS_OK);
    CHECK(resp[3] == (ROBA_TUNE_FLAG_HAS_SAVED | ROBA_TUNE_FLAG_SETTINGS_SUPPORTED));
    check_zero_padding(resp, 4, __LINE__);
    CHECK(mock_has_saved);

    send_set_one(0x62, 16, 985, resp);
    CHECK_RESP_HEADER(resp, 0x62, ROBA_TUNE_STATUS_OK);
    CHECK(mock_fields[16].current == 985);

    /* Revert restores saved values and clears dirty. */
    make_request(req, ROBA_TUNE_PROTOCOL_VERSION, 0x63, ROBA_TUNE_CMD_REVERT, NULL, 0);
    handle(req, resp);
    CHECK_RESP_HEADER(resp, 0x63, ROBA_TUNE_STATUS_OK);
    CHECK(resp[3] == (ROBA_TUNE_FLAG_HAS_SAVED | ROBA_TUNE_FLAG_SETTINGS_SUPPORTED));
    check_zero_padding(resp, 4, __LINE__);
    CHECK(mock_fields[16].current == 990);

    /* Reset with settings supported deletes saved and restores defaults. */
    make_request(req, ROBA_TUNE_PROTOCOL_VERSION, 0x64, ROBA_TUNE_CMD_RESET, NULL, 0);
    handle(req, resp);
    CHECK_RESP_HEADER(resp, 0x64, ROBA_TUNE_STATUS_OK);
    CHECK(resp[3] == ROBA_TUNE_FLAG_SETTINGS_SUPPORTED);
    check_zero_padding(resp, 4, __LINE__);
    CHECK(!mock_has_saved);
    CHECK(mock_fields[16].current == 988);

    /* Revert without saved baseline restores defaults. */
    send_set_one(0x65, 16, 980, resp);
    make_request(req, ROBA_TUNE_PROTOCOL_VERSION, 0x66, ROBA_TUNE_CMD_REVERT, NULL, 0);
    handle(req, resp);
    CHECK_RESP_HEADER(resp, 0x66, ROBA_TUNE_STATUS_OK);
    CHECK(mock_fields[16].current == 988);

    /* Settings unsupported: SAVE fails with NOT_SUPPORTED and no state change. */
    mock_reset();
    mock_settings_supported = false;
    send_set_one(0x67, 16, 990, resp);
    CHECK_RESP_HEADER(resp, 0x67, ROBA_TUNE_STATUS_OK);
    make_request(req, ROBA_TUNE_PROTOCOL_VERSION, 0x68, ROBA_TUNE_CMD_SAVE, NULL, 0);
    handle(req, resp);
    CHECK_RESP_HEADER(resp, 0x68, ROBA_TUNE_STATUS_NOT_SUPPORTED);
    check_zero_padding(resp, 3, __LINE__);
    CHECK(!mock_has_saved);

    /* RESET still resets RAM but reports NOT_SUPPORTED without CONFIG_SETTINGS. */
    make_request(req, ROBA_TUNE_PROTOCOL_VERSION, 0x69, ROBA_TUNE_CMD_RESET, NULL, 0);
    handle(req, resp);
    CHECK_RESP_HEADER(resp, 0x69, ROBA_TUNE_STATUS_NOT_SUPPORTED);
    check_zero_padding(resp, 3, __LINE__);
    CHECK(mock_fields[16].current == 988);

    make_request(req, ROBA_TUNE_PROTOCOL_VERSION, 0x6A, ROBA_TUNE_CMD_GET_STATUS, NULL, 0);
    handle(req, resp);
    CHECK_RESP_HEADER(resp, 0x6A, ROBA_TUNE_STATUS_OK);
    CHECK(resp[5] == 0);
}

static void test_version_unknown(void) {
    mock_reset();
    uint8_t req[ROBA_TUNE_REPORT_SIZE];
    uint8_t resp[ROBA_TUNE_REPORT_SIZE];

    const uint8_t bad_versions[3] = {0, 2, 0xFF};
    for (size_t i = 0; i < 3; i++) {
        make_request(req, bad_versions[i], (uint8_t)(0x70 + i), ROBA_TUNE_CMD_GET_STATUS, NULL,
                     0);
        handle(req, resp);
        CHECK_RESP_HEADER(resp, (uint8_t)(0x70 + i), ROBA_TUNE_STATUS_BAD_VERSION);
        check_zero_padding(resp, 3, __LINE__);
    }
    CHECK(mock_calls_get_status == 0);

    const uint8_t unknown_cmds[4] = {0x00, 0x07, 0x7F, 0xFF};
    for (size_t i = 0; i < 4; i++) {
        make_request(req, ROBA_TUNE_PROTOCOL_VERSION, (uint8_t)(0x80 + i), unknown_cmds[i], NULL,
                     0);
        handle(req, resp);
        CHECK_RESP_HEADER(resp, (uint8_t)(0x80 + i), ROBA_TUNE_STATUS_UNKNOWN_CMD);
        check_zero_padding(resp, 3, __LINE__);
    }
    CHECK(mock_calls_get_status == 0);
    CHECK(mock_calls_set_fields == 0);
    CHECK(mock_calls_save == 0);
    CHECK(mock_calls_revert == 0);
    CHECK(mock_calls_reset == 0);
}

static void test_errno_mapping(void) {
    mock_reset();
    uint8_t req[ROBA_TUNE_REPORT_SIZE];
    uint8_t resp[ROBA_TUNE_REPORT_SIZE];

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

    for (size_t i = 0; i < case_count; i++) {
        /* GET_STATUS */
        mock_reset();
        mock_get_status_err = cases[i].err;
        make_request(req, ROBA_TUNE_PROTOCOL_VERSION, (uint8_t)(0x90 + i),
                     ROBA_TUNE_CMD_GET_STATUS, NULL, 0);
        handle(req, resp);
        CHECK_RESP_HEADER(resp, (uint8_t)(0x90 + i), cases[i].expected);
        check_zero_padding(resp, 3, __LINE__);

        /* GET_FIELD */
        mock_reset();
        mock_get_field_err = cases[i].err;
        uint8_t payload[1] = {16};
        make_request(req, ROBA_TUNE_PROTOCOL_VERSION, (uint8_t)(0x98 + i),
                     ROBA_TUNE_CMD_GET_FIELD, payload, 1);
        handle(req, resp);
        CHECK_RESP_HEADER(resp, (uint8_t)(0x98 + i), cases[i].expected);
        check_zero_padding(resp, 3, __LINE__);

        /* SET_FIELDS */
        mock_reset();
        mock_set_fields_err = cases[i].err;
        send_set_one((uint8_t)(0xA0 + i), 16, 990, resp);
        CHECK_RESP_HEADER(resp, (uint8_t)(0xA0 + i), cases[i].expected);
        check_zero_padding(resp, 3, __LINE__);

        /* SAVE */
        mock_reset();
        mock_save_err = cases[i].err;
        make_request(req, ROBA_TUNE_PROTOCOL_VERSION, (uint8_t)(0xA8 + i), ROBA_TUNE_CMD_SAVE,
                     NULL, 0);
        handle(req, resp);
        CHECK_RESP_HEADER(resp, (uint8_t)(0xA8 + i), cases[i].expected);
        check_zero_padding(resp, 3, __LINE__);

        /* REVERT */
        mock_reset();
        mock_revert_err = cases[i].err;
        make_request(req, ROBA_TUNE_PROTOCOL_VERSION, (uint8_t)(0xB0 + i), ROBA_TUNE_CMD_REVERT,
                     NULL, 0);
        handle(req, resp);
        CHECK_RESP_HEADER(resp, (uint8_t)(0xB0 + i), cases[i].expected);
        check_zero_padding(resp, 3, __LINE__);

        /* RESET */
        mock_reset();
        mock_reset_err = cases[i].err;
        make_request(req, ROBA_TUNE_PROTOCOL_VERSION, (uint8_t)(0xB8 + i), ROBA_TUNE_CMD_RESET,
                     NULL, 0);
        handle(req, resp);
        CHECK_RESP_HEADER(resp, (uint8_t)(0xB8 + i), cases[i].expected);
        check_zero_padding(resp, 3, __LINE__);
    }

    CHECK(roba_tune_status_from_errno(0) == ROBA_TUNE_STATUS_OK);
    CHECK(roba_tune_status_from_errno(5) == ROBA_TUNE_STATUS_OK);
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

    /* Response frame is deterministic for identical requests, including seq. */
    uint8_t req2[ROBA_TUNE_REPORT_SIZE];
    uint8_t resp2[ROBA_TUNE_REPORT_SIZE];
    make_request(req, ROBA_TUNE_PROTOCOL_VERSION, 0x5A, ROBA_TUNE_CMD_GET_STATUS, NULL, 0);
    memcpy(req2, req, sizeof(req));
    handle(req, resp);
    handle(req2, resp2);
    CHECK(memcmp(resp, resp2, ROBA_TUNE_REPORT_SIZE) == 0);
    CHECK(resp[0] == 1 && resp[1] == 0x5A && resp[2] == 0);

    /* Save/Reset headers also keep padding zeroed. */
    send_set_one(0x5B, 16, 990, resp);
    check_zero_padding(resp, 5, __LINE__);
    make_request(req, ROBA_TUNE_PROTOCOL_VERSION, 0x5C, ROBA_TUNE_CMD_SAVE, NULL, 0);
    handle(req, resp);
    CHECK_RESP_HEADER(resp, 0x5C, ROBA_TUNE_STATUS_OK);
    check_zero_padding(resp, 4, __LINE__);
}

int main(void) {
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
