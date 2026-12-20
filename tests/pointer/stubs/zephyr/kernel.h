/* Minimal Zephyr kernel/mutex shim for host-side pointer tests. */
#ifndef ROBA_TEST_ZEPHYR_KERNEL_H
#define ROBA_TEST_ZEPHYR_KERNEL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct k_mutex {
    int locked;
};

#define K_FOREVER (-1)
#define K_NO_WAIT 0
#define Z_MUTEX_INITIALIZER(name) { 0 }

int64_t k_uptime_get(void);

static inline int k_mutex_init(struct k_mutex *mutex) {
    mutex->locked = 0;
    return 0;
}

static inline int k_mutex_lock(struct k_mutex *mutex, int timeout) {
    (void)timeout;
    mutex->locked = 1;
    return 0;
}

static inline int k_mutex_unlock(struct k_mutex *mutex) {
    mutex->locked = 0;
    return 0;
}

#endif
