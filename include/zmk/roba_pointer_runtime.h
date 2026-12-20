/*
 * Runtime configuration API for the roba_pointer input processor.
 *
 * Allows pointer scale, vector rotation, acceleration curve and smoothing
 * settings to be changed without rebuilding firmware, and explicitly
 * persisted to Zephyr settings (NVS).  SET updates RAM only; SAVE is the
 * only operation that writes flash.  MIT licensed, self-contained
 * implementation.
 *
 * Field identifiers are numbered continuously after the roba_scroll runtime
 * fields (1..26): pointer fields occupy ids 27..35 so the Raw HID tuning
 * protocol can route every id to exactly one subsystem.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef ZMK_ROBA_POINTER_RUNTIME_H
#define ZMK_ROBA_POINTER_RUNTIME_H

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef ENOTSUP
#ifdef EOPNOTSUPP
#define ENOTSUP EOPNOTSUPP
#else
#define ENOTSUP 95
#endif
#endif

#define ROBA_POINTER_RUNTIME_ABI_VERSION 1

/* Persisted blob: [version u8][field_count u8][reserved u16 LE=0]
 * followed by ROBA_POINTER_FIELD_COUNT little-endian int32 values in
 * ascending field-id order (id 27 first).  Fixed size, no struct
 * padding dependence. */
#define ROBA_POINTER_SETTINGS_VERSION 1
#define ROBA_POINTER_FIELD_COUNT 9
#define ROBA_POINTER_SETTINGS_BLOB_SIZE (4 + 4 * ROBA_POINTER_FIELD_COUNT)

/* Field identifiers are explicit and stable across releases.  Ids 1..26
 * belong to roba_scroll; pointer fields start at 27. */
enum roba_pointer_field_id {
    ROBA_POINTER_FIELD_INVALID = 0,

    ROBA_POINTER_FIELD_SCALE_X = 27,         /* 10..400 (100 = 1.00x) */
    ROBA_POINTER_FIELD_SCALE_Y = 28,         /* 10..400 (100 = 1.00x) */
    ROBA_POINTER_FIELD_ROTATION_DEG = 29,    /* -180..180 degrees */
    ROBA_POINTER_FIELD_MIN_FACTOR = 30,      /* 200..2000 (1000 = 1.00x) */
    ROBA_POINTER_FIELD_MAX_FACTOR = 31,      /* 1000..8000 (1000 = 1.00x) */
    ROBA_POINTER_FIELD_SPEED_THRESHOLD = 32, /* 50..3000 cps */
    ROBA_POINTER_FIELD_SPEED_MAX = 33,       /* 200..10000 cps */
    ROBA_POINTER_FIELD_ACCEL_EXP = 34,       /* 1..3 */
    ROBA_POINTER_FIELD_SMOOTH = 35,          /* 0..900 permille */
};

#define ROBA_POINTER_FIELD_FIRST ROBA_POINTER_FIELD_SCALE_X
#define ROBA_POINTER_FIELD_LAST ROBA_POINTER_FIELD_SMOOTH

struct roba_pointer_field_kv {
    uint8_t id;
    int32_t value;
};

struct roba_pointer_field_info {
    uint8_t id;
    int32_t min_val;
    int32_t max_val;
    int32_t current;     /* value active in RAM now */
    int32_t default_val; /* compile-time DT default */
    int32_t saved_val;   /* persisted baseline (DT default if none) */
};

struct roba_pointer_runtime_status {
    uint8_t abi_version;
    uint8_t field_count;
    bool has_saved;
    bool dirty;               /* current differs from saved baseline */
    bool settings_supported;  /* CONFIG_SETTINGS enabled */
};

/*
 * Return 0 on success, or a negative errno value.
 * - -EINVAL: null pointer or invalid field id/range.
 * - -ENODEV: no roba_pointer processor instance initialised.
 * - -ENOTSUP: capability unavailable (e.g. save without CONFIG_SETTINGS).
 */
int roba_pointer_runtime_get_status(struct roba_pointer_runtime_status *out);
int roba_pointer_runtime_get_field(uint8_t field_id,
                                   struct roba_pointer_field_info *out);

/* Validate every pair first, then apply atomically to RAM.  Any invalid
 * id or out-of-range value rejects the whole batch with -EINVAL and
 * changes nothing.  Never writes flash. */
int roba_pointer_runtime_set_fields(const struct roba_pointer_field_kv *pairs,
                                    size_t count);

/* Explicit SAVE.  Writes "roba/pointer" to settings only when the current
 * RAM configuration differs from the DT default; otherwise deletes the
 * stored key so the device keeps following DT defaults. */
int roba_pointer_runtime_save(void);

/* Restore saved values if present, otherwise DT defaults.  RAM only. */
int roba_pointer_runtime_revert(void);

/* Delete the stored key and restore DT defaults.  With CONFIG_SETTINGS
 * disabled the RAM reset is still applied and -ENOTSUP is returned. */
int roba_pointer_runtime_reset(void);

#ifdef __cplusplus
}
#endif

#endif /* ZMK_ROBA_POINTER_RUNTIME_H */
