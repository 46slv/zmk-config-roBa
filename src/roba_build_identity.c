/* SPDX-License-Identifier: MIT */
#include "roba_build_identity.h"

#include <string.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/util.h>

#define ROBA_LEFT_SERVICE_UUID                                                        \
    BT_UUID_128_ENCODE(0x5a0e1010, 0x7c7f, 0x4b52, 0xa8a8, 0x3f5c726f4261)
#define ROBA_LEFT_ID_UUID                                                             \
    BT_UUID_128_ENCODE(0x5a0e1011, 0x7c7f, 0x4b52, 0xa8a8, 0x3f5c726f4261)

#ifdef ROBA_BUILD_ID
#define MARKER_PREFIX "ROBA-BUILD1:" ROBA_BUILD_SIDE ":"
/* Volatile reads make the exact marker available to the post-build UF2 check. */
static const volatile char marker[] = MARKER_PREFIX ROBA_BUILD_ID ":" ROBA_BUILD_COMMIT ";";

static uint8_t nibble(char c) {
    return c <= '9' ? c - '0' : c - 'a' + 10;
}

static bool local_id(uint8_t out[ROBA_BUILD_ID_SIZE]) {
    const size_t offset = sizeof(MARKER_PREFIX) - 1;
    for (size_t i = 0; i < ROBA_BUILD_ID_SIZE; i++) {
        out[i] = (nibble(marker[offset + 2 * i]) << 4) | nibble(marker[offset + 2 * i + 1]);
    }
    return true;
}
#elif IS_ENABLED(CONFIG_SHIELD_ROBA_R)
static bool local_id(uint8_t *out) {
    ARG_UNUSED(out);
    return false;
}
#endif

#if IS_ENABLED(CONFIG_SHIELD_ROBA_L) && defined(ROBA_BUILD_ID)
static struct bt_uuid_128 left_service_uuid = BT_UUID_INIT_128(ROBA_LEFT_SERVICE_UUID);
static struct bt_uuid_128 left_id_uuid = BT_UUID_INIT_128(ROBA_LEFT_ID_UUID);
static ssize_t read_left_id(struct bt_conn *conn, const struct bt_gatt_attr *attr, void *buf,
                            uint16_t len, uint16_t offset) {
    uint8_t id[ROBA_BUILD_ID_SIZE];
    local_id(id);
    return bt_gatt_attr_read(conn, attr, buf, len, offset, id, sizeof(id));
}

BT_GATT_SERVICE_DEFINE(roba_left_build_identity,
    BT_GATT_PRIMARY_SERVICE(&left_service_uuid),
    BT_GATT_CHARACTERISTIC(&left_id_uuid.uuid, BT_GATT_CHRC_READ,
                           BT_GATT_PERM_READ_ENCRYPT, read_left_id, NULL, NULL));
#endif

/* A roBa_R with more than one split peripheral cannot safely identify which is left. */
#if IS_ENABLED(CONFIG_ROBA_STATUS) && IS_ENABLED(CONFIG_ZMK_SPLIT_BLE) && \
    CONFIG_ZMK_SPLIT_BLE_CENTRAL_PERIPHERALS == 1
#define ROBA_READ_LEFT 1
static struct bt_uuid_128 left_id_uuid = BT_UUID_INIT_128(ROBA_LEFT_ID_UUID);
static struct bt_gatt_read_params left_query;
static atomic_t left_query_active;
static struct k_spinlock left_lock;
static struct bt_conn *left_observed_conn;
static uint8_t left_id[ROBA_BUILD_ID_SIZE];
static int64_t left_observed_at;
static bool left_valid;

static bool is_split_conn(struct bt_conn *conn) {
    struct bt_conn_info info;
    return bt_conn_get_info(conn, &info) == 0 && info.type == BT_CONN_TYPE_LE &&
           info.role == BT_CONN_ROLE_CENTRAL && info.state == BT_CONN_STATE_CONNECTED &&
           bt_conn_get_security(conn) >= BT_SECURITY_L2;
}

static uint8_t left_reply(struct bt_conn *conn, uint8_t err,
                           struct bt_gatt_read_params *params, const void *data, uint16_t len) {
    ARG_UNUSED(params);
    bool valid = !err && data != NULL && len == ROBA_BUILD_ID_SIZE && is_split_conn(conn);
    k_spinlock_key_t lock = k_spin_lock(&left_lock);
    left_valid = valid;
    if (valid) {
        memcpy(left_id, data, sizeof(left_id));
        left_observed_conn = conn;
        left_observed_at = k_uptime_get();
    }
    k_spin_unlock(&left_lock, lock);
    atomic_clear(&left_query_active);
    return BT_GATT_ITER_STOP;
}

static void query_split_conn(struct bt_conn *conn, void *found) {
    if (!is_split_conn(conn)) {
        return;
    }
    *(bool *)found = true;
    if (!atomic_cas(&left_query_active, 0, 1)) {
        return;
    }
    left_query = (struct bt_gatt_read_params){
        .func = left_reply, .handle_count = 0,
        .by_uuid = {.start_handle = 1, .end_handle = UINT16_MAX, .uuid = &left_id_uuid.uuid}};
    if (bt_gatt_read(conn, &left_query) != 0) {
        atomic_clear(&left_query_active);
    }
}

static void query_left(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(left_work, query_left);
static void query_left(struct k_work *work) {
    ARG_UNUSED(work);
    bool found = false;
    bt_conn_foreach(BT_CONN_TYPE_LE, query_split_conn, &found);
    if (found) {
        k_work_schedule(&left_work, K_SECONDS(10));
    }
}

static void on_security(struct bt_conn *conn, bt_security_t level, enum bt_security_err err) {
    ARG_UNUSED(level);
    if (!err && is_split_conn(conn)) {
        /* Do not change security or pairing, or open a connection. */
        k_work_reschedule(&left_work, K_SECONDS(1));
    }
}

static void on_disconnected(struct bt_conn *conn, uint8_t reason) {
    ARG_UNUSED(reason);
    k_spinlock_key_t lock = k_spin_lock(&left_lock);
    if (left_observed_conn == conn) {
        left_observed_conn = NULL;
        left_valid = false;
    }
    k_spin_unlock(&left_lock, lock);
}

BT_CONN_CB_DEFINE(roba_build_split_conn) = {
    .security_changed = on_security, .disconnected = on_disconnected
};

static bool read_fresh_left(uint8_t *out) {
    k_spinlock_key_t lock = k_spin_lock(&left_lock);
    bool fresh = left_valid && k_uptime_get() - left_observed_at <= 25000;
    if (fresh) {
        memcpy(out, left_id, sizeof(left_id));
    }
    k_spin_unlock(&left_lock, lock);
    return fresh;
}
#endif

void roba_build_status(uint8_t out[ROBA_BUILD_STATUS_SIZE]) {
    memset(out, 0, ROBA_BUILD_STATUS_SIZE);
    out[0] = 1;
#if IS_ENABLED(CONFIG_SHIELD_ROBA_R)
    if (local_id(&out[2])) {
        out[1] |= BIT(0);
    }
#ifdef ROBA_READ_LEFT
    if (read_fresh_left(&out[10])) {
        out[1] |= BIT(1);
    }
#endif
#endif
}
