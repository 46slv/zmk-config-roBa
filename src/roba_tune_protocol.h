/*
 * roBa USB Raw HID runtime tuning protocol.
 *
 * Self-contained MIT implementation shared by the Zephyr transport and the
 * host-side protocol tests.  Frames are fixed 32-byte reports without a HID
 * Report ID and use little-endian integer encoding with zero-filled unused
 * bytes.
 *
 * Request:  [version u8, seq u8, cmd u8, payload[29]]
 * Response: [version u8, seq u8, status u8, payload[29]]
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef ROBA_TUNE_PROTOCOL_H
#define ROBA_TUNE_PROTOCOL_H

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <zmk/roba_scroll_runtime.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ROBA_TUNE_PROTOCOL_VERSION 1
#define ROBA_TUNE_REPORT_SIZE 32
#define ROBA_TUNE_HEADER_SIZE 3
#define ROBA_TUNE_PAYLOAD_SIZE (ROBA_TUNE_REPORT_SIZE - ROBA_TUNE_HEADER_SIZE)
#define ROBA_TUNE_SET_FIELDS_MAX 5
#define ROBA_TUNE_GET_FIELD_PAYLOAD_SIZE 21

/* Response status byte values. */
enum roba_tune_status {
    ROBA_TUNE_STATUS_OK = 0,
    ROBA_TUNE_STATUS_BAD_VERSION = 1,
    ROBA_TUNE_STATUS_UNKNOWN_CMD = 2,
    ROBA_TUNE_STATUS_INVALID_ARG = 3,
    ROBA_TUNE_STATUS_NO_DEVICE = 4,
    ROBA_TUNE_STATUS_NOT_SUPPORTED = 5,
    ROBA_TUNE_STATUS_IO_ERROR = 6,
};

/* Request command byte values. */
enum roba_tune_command {
    ROBA_TUNE_CMD_GET_STATUS = 0x01,
    ROBA_TUNE_CMD_GET_FIELD = 0x02,
    ROBA_TUNE_CMD_SET_FIELDS = 0x03,
    ROBA_TUNE_CMD_SAVE = 0x04,
    ROBA_TUNE_CMD_REVERT = 0x05,
    ROBA_TUNE_CMD_RESET = 0x06,
};

/* GET_STATUS payload flags. */
#define ROBA_TUNE_FLAG_HAS_SAVED 0x01u
#define ROBA_TUNE_FLAG_DIRTY 0x02u
#define ROBA_TUNE_FLAG_SETTINGS_SUPPORTED 0x04u

static inline void roba_tune_put_u32le(uint8_t *dst, uint32_t value) {
    dst[0] = (uint8_t)(value & 0xFFu);
    dst[1] = (uint8_t)((value >> 8) & 0xFFu);
    dst[2] = (uint8_t)((value >> 16) & 0xFFu);
    dst[3] = (uint8_t)((value >> 24) & 0xFFu);
}

static inline void roba_tune_put_i32le(uint8_t *dst, int32_t value) {
    roba_tune_put_u32le(dst, (uint32_t)value);
}

static inline int32_t roba_tune_get_i32le(const uint8_t *src) {
    uint32_t value = (uint32_t)src[0] | ((uint32_t)src[1] << 8) |
                     ((uint32_t)src[2] << 16) | ((uint32_t)src[3] << 24);
    return (int32_t)value;
}

static inline uint8_t roba_tune_flags_from_status(const struct roba_scroll_runtime_status *status) {
    uint8_t flags = 0;
    if (status->has_saved) {
        flags |= ROBA_TUNE_FLAG_HAS_SAVED;
    }
    if (status->dirty) {
        flags |= ROBA_TUNE_FLAG_DIRTY;
    }
    if (status->settings_supported) {
        flags |= ROBA_TUNE_FLAG_SETTINGS_SUPPORTED;
    }
    return flags;
}

static inline uint8_t roba_tune_status_from_errno(int err) {
    if (err >= 0) {
        return ROBA_TUNE_STATUS_OK;
    }
    switch (err) {
    case -EINVAL:
        return ROBA_TUNE_STATUS_INVALID_ARG;
    case -ENODEV:
        return ROBA_TUNE_STATUS_NO_DEVICE;
    case -ENOTSUP:
        return ROBA_TUNE_STATUS_NOT_SUPPORTED;
#if defined(EOPNOTSUPP) && (EOPNOTSUPP != ENOTSUP)
    case -EOPNOTSUPP:
        return ROBA_TUNE_STATUS_NOT_SUPPORTED;
#endif
    default:
        return ROBA_TUNE_STATUS_IO_ERROR;
    }
}

/*
 * Handle one fixed 32-byte request frame and fill the 32-byte response frame.
 * Unused request bytes are ignored and all unused response bytes are zero.
 */
static inline void roba_tune_protocol_handle(const uint8_t req[ROBA_TUNE_REPORT_SIZE],
                                             uint8_t resp[ROBA_TUNE_REPORT_SIZE]) {
    const uint8_t *in = &req[ROBA_TUNE_HEADER_SIZE];
    uint8_t *out = &resp[ROBA_TUNE_HEADER_SIZE];
    struct roba_scroll_runtime_status status;
    int rc = 0;

    memset(resp, 0, ROBA_TUNE_REPORT_SIZE);
    resp[0] = ROBA_TUNE_PROTOCOL_VERSION;
    resp[1] = req[1];

    if (req[0] != ROBA_TUNE_PROTOCOL_VERSION) {
        resp[2] = ROBA_TUNE_STATUS_BAD_VERSION;
        return;
    }

    memset(&status, 0, sizeof(status));

    switch (req[2]) {
    case ROBA_TUNE_CMD_GET_STATUS:
        rc = roba_scroll_runtime_get_status(&status);
        if (rc == 0) {
            out[0] = status.abi_version;
            out[1] = status.field_count;
            out[2] = roba_tune_flags_from_status(&status);
        }
        break;

    case ROBA_TUNE_CMD_GET_FIELD: {
        uint8_t field_id = in[0];
        struct roba_scroll_field_info info;
        memset(&info, 0, sizeof(info));
        rc = roba_scroll_runtime_get_field(field_id, &info);
        if (rc == 0) {
            out[0] = field_id;
            roba_tune_put_i32le(&out[1], info.min_val);
            roba_tune_put_i32le(&out[5], info.max_val);
            roba_tune_put_i32le(&out[9], info.current);
            roba_tune_put_i32le(&out[13], info.default_val);
            roba_tune_put_i32le(&out[17], info.saved_val);
        }
        break;
    }

    case ROBA_TUNE_CMD_SET_FIELDS: {
        uint8_t count = in[0];
        struct roba_scroll_field_kv pairs[ROBA_TUNE_SET_FIELDS_MAX];
        if (count == 0 || count > ROBA_TUNE_SET_FIELDS_MAX) {
            resp[2] = ROBA_TUNE_STATUS_INVALID_ARG;
            return;
        }
        for (uint8_t i = 0; i < count; i++) {
            const uint8_t *pair = &in[1 + (size_t)i * 5u];
            pairs[i].id = pair[0];
            pairs[i].value = roba_tune_get_i32le(&pair[1]);
        }
        rc = roba_scroll_runtime_set_fields(pairs, count);
        if (rc == 0) {
            rc = roba_scroll_runtime_get_status(&status);
            if (rc == 0) {
                out[0] = count;
                out[1] = roba_tune_flags_from_status(&status);
            }
        }
        break;
    }

    case ROBA_TUNE_CMD_SAVE:
        rc = roba_scroll_runtime_save();
        if (rc == 0) {
            rc = roba_scroll_runtime_get_status(&status);
            if (rc == 0) {
                out[0] = roba_tune_flags_from_status(&status);
            }
        }
        break;

    case ROBA_TUNE_CMD_REVERT:
        rc = roba_scroll_runtime_revert();
        if (rc == 0) {
            rc = roba_scroll_runtime_get_status(&status);
            if (rc == 0) {
                out[0] = roba_tune_flags_from_status(&status);
            }
        }
        break;

    case ROBA_TUNE_CMD_RESET:
        rc = roba_scroll_runtime_reset();
        if (rc == 0) {
            rc = roba_scroll_runtime_get_status(&status);
            if (rc == 0) {
                out[0] = roba_tune_flags_from_status(&status);
            }
        }
        break;

    default:
        resp[2] = ROBA_TUNE_STATUS_UNKNOWN_CMD;
        return;
    }

    resp[2] = roba_tune_status_from_errno(rc);
}

#ifdef __cplusplus
}
#endif

#endif /* ROBA_TUNE_PROTOCOL_H */
