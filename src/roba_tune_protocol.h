/*
 * roBa USB Raw HID runtime tuning protocol (ABI v2).
 *
 * Self-contained MIT implementation shared by the Zephyr transport and the
 * host-side protocol tests.  Frames are fixed 32-byte reports without a HID
 * Report ID and use little-endian integer encoding with zero-filled unused
 * bytes.
 *
 * Request:  [version u8, seq u8, cmd u8, payload[29]]
 * Response: [version u8, seq u8, status u8, payload[29]]
 *
 * The wire frame version stays 1 for full backwards compatibility.  The
 * status payload reports abi_version = 2 and field_count = 35: ids 1..26
 * dispatch to the roba_scroll runtime and ids 27..35 to the roba_pointer
 * runtime.  SAVE / REVERT / RESET act on both subsystems and combined flags
 * are the OR of has_saved/dirty and the AND of settings_supported.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef ROBA_TUNE_PROTOCOL_H
#define ROBA_TUNE_PROTOCOL_H

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <zmk/roba_scroll_runtime.h>
#include <zmk/roba_pointer_runtime.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ROBA_TUNE_PROTOCOL_VERSION 1
#define ROBA_TUNE_ABI_VERSION 2
#define ROBA_TUNE_REPORT_SIZE 32
#define ROBA_TUNE_HEADER_SIZE 3
#define ROBA_TUNE_PAYLOAD_SIZE (ROBA_TUNE_REPORT_SIZE - ROBA_TUNE_HEADER_SIZE)
#define ROBA_TUNE_SET_FIELDS_MAX 5
#define ROBA_TUNE_GET_FIELD_PAYLOAD_SIZE 21
#define ROBA_TUNE_FIELD_COUNT (ROBA_SCROLL_FIELD_COUNT + ROBA_POINTER_FIELD_COUNT)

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

static inline bool roba_tune_is_scroll_field(uint8_t field_id) {
    return field_id >= 1 && field_id <= ROBA_SCROLL_FIELD_COUNT;
}

static inline bool roba_tune_is_pointer_field(uint8_t field_id) {
    return field_id >= ROBA_POINTER_FIELD_FIRST && field_id <= ROBA_POINTER_FIELD_LAST;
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

static inline uint8_t roba_tune_flags_from_pointer_status(
    const struct roba_pointer_runtime_status *status) {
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

static inline uint8_t roba_tune_combine_flags(const struct roba_scroll_runtime_status *scroll,
                                              const struct roba_pointer_runtime_status *pointer) {
    uint8_t flags = 0;
    if (scroll->has_saved || pointer->has_saved) {
        flags |= ROBA_TUNE_FLAG_HAS_SAVED;
    }
    if (scroll->dirty || pointer->dirty) {
        flags |= ROBA_TUNE_FLAG_DIRTY;
    }
    if (scroll->settings_supported && pointer->settings_supported) {
        flags |= ROBA_TUNE_FLAG_SETTINGS_SUPPORTED;
    }
    return flags;
}

static inline int roba_tune_read_status(uint8_t *flags_out) {
    struct roba_scroll_runtime_status scroll_status;
    struct roba_pointer_runtime_status pointer_status;
    memset(&scroll_status, 0, sizeof(scroll_status));
    memset(&pointer_status, 0, sizeof(pointer_status));
    int rc = roba_scroll_runtime_get_status(&scroll_status);
    if (rc != 0) return rc;
    rc = roba_pointer_runtime_get_status(&pointer_status);
    if (rc != 0) return rc;
    if (flags_out != NULL) {
        *flags_out = roba_tune_combine_flags(&scroll_status, &pointer_status);
    }
    return 0;
}

/* Read one field's metadata from whichever subsystem owns the id. */
static inline int roba_tune_read_field(uint8_t field_id, int32_t *min_val, int32_t *max_val,
                                       int32_t *current, int32_t *default_val, int32_t *saved_val) {
    if (roba_tune_is_scroll_field(field_id)) {
        struct roba_scroll_field_info info;
        memset(&info, 0, sizeof(info));
        int rc = roba_scroll_runtime_get_field(field_id, &info);
        if (rc != 0) return rc;
        *min_val = info.min_val;
        *max_val = info.max_val;
        *current = info.current;
        *default_val = info.default_val;
        *saved_val = info.saved_val;
        return 0;
    }
    if (roba_tune_is_pointer_field(field_id)) {
        struct roba_pointer_field_info info;
        memset(&info, 0, sizeof(info));
        int rc = roba_pointer_runtime_get_field(field_id, &info);
        if (rc != 0) return rc;
        *min_val = info.min_val;
        *max_val = info.max_val;
        *current = info.current;
        *default_val = info.default_val;
        *saved_val = info.saved_val;
        return 0;
    }
    return -EINVAL;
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
    uint8_t flags = 0;
    int rc = 0;

    memset(resp, 0, ROBA_TUNE_REPORT_SIZE);
    resp[0] = ROBA_TUNE_PROTOCOL_VERSION;
    resp[1] = req[1];

    if (req[0] != ROBA_TUNE_PROTOCOL_VERSION) {
        resp[2] = ROBA_TUNE_STATUS_BAD_VERSION;
        return;
    }

    switch (req[2]) {
    case ROBA_TUNE_CMD_GET_STATUS:
        rc = roba_tune_read_status(&flags);
        if (rc == 0) {
            out[0] = ROBA_TUNE_ABI_VERSION;
            out[1] = (uint8_t)ROBA_TUNE_FIELD_COUNT;
            out[2] = flags;
        }
        break;

    case ROBA_TUNE_CMD_GET_FIELD: {
        uint8_t field_id = in[0];
        int32_t min_val = 0, max_val = 0, current = 0, default_val = 0, saved_val = 0;
        rc = roba_tune_read_field(field_id, &min_val, &max_val, &current, &default_val,
                                  &saved_val);
        if (rc == 0) {
            out[0] = field_id;
            roba_tune_put_i32le(&out[1], min_val);
            roba_tune_put_i32le(&out[5], max_val);
            roba_tune_put_i32le(&out[9], current);
            roba_tune_put_i32le(&out[13], default_val);
            roba_tune_put_i32le(&out[17], saved_val);
        }
        break;
    }

    case ROBA_TUNE_CMD_SET_FIELDS: {
        uint8_t count = in[0];
        struct roba_scroll_field_kv scroll_pairs[ROBA_TUNE_SET_FIELDS_MAX];
        struct roba_pointer_field_kv pointer_pairs[ROBA_TUNE_SET_FIELDS_MAX];
        size_t scroll_count = 0;
        size_t pointer_count = 0;

        if (count == 0 || count > ROBA_TUNE_SET_FIELDS_MAX) {
            resp[2] = ROBA_TUNE_STATUS_INVALID_ARG;
            return;
        }
        /* Validate every pair (id, range) before touching either subsystem
         * so mixed scroll+pointer batches are atomic on bad input. */
        for (uint8_t i = 0; i < count; i++) {
            const uint8_t *pair = &in[1 + (size_t)i * 5u];
            uint8_t id = pair[0];
            int32_t value = roba_tune_get_i32le(&pair[1]);
            int32_t min_val = 0, max_val = 0, current = 0, default_val = 0, saved_val = 0;
            rc = roba_tune_read_field(id, &min_val, &max_val, &current, &default_val,
                                      &saved_val);
            if (rc != 0) {
                break;
            }
            if (value < min_val || value > max_val) {
                rc = -EINVAL;
                break;
            }
            if (roba_tune_is_scroll_field(id)) {
                scroll_pairs[scroll_count].id = id;
                scroll_pairs[scroll_count].value = value;
                scroll_count++;
            } else {
                pointer_pairs[pointer_count].id = id;
                pointer_pairs[pointer_count].value = value;
                pointer_count++;
            }
        }
        if (rc == 0 && scroll_count > 0) {
            rc = roba_scroll_runtime_set_fields(scroll_pairs, scroll_count);
        }
        if (rc == 0 && pointer_count > 0) {
            rc = roba_pointer_runtime_set_fields(pointer_pairs, pointer_count);
        }
        if (rc == 0) {
            rc = roba_tune_read_status(&flags);
            if (rc == 0) {
                out[0] = count;
                out[1] = flags;
            }
        }
        break;
    }

    case ROBA_TUNE_CMD_SAVE: {
        int scroll_rc = roba_scroll_runtime_save();
        int pointer_rc = roba_pointer_runtime_save();
        rc = scroll_rc != 0 ? scroll_rc : pointer_rc;
        if (rc == 0) {
            rc = roba_tune_read_status(&flags);
            if (rc == 0) {
                out[0] = flags;
            }
        }
        break;
    }

    case ROBA_TUNE_CMD_REVERT: {
        int scroll_rc = roba_scroll_runtime_revert();
        int pointer_rc = roba_pointer_runtime_revert();
        rc = scroll_rc != 0 ? scroll_rc : pointer_rc;
        if (rc == 0) {
            rc = roba_tune_read_status(&flags);
            if (rc == 0) {
                out[0] = flags;
            }
        }
        break;
    }

    case ROBA_TUNE_CMD_RESET: {
        int scroll_rc = roba_scroll_runtime_reset();
        int pointer_rc = roba_pointer_runtime_reset();
        rc = scroll_rc != 0 ? scroll_rc : pointer_rc;
        if (rc == 0) {
            rc = roba_tune_read_status(&flags);
            if (rc == 0) {
                out[0] = flags;
            }
        }
        break;
    }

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
