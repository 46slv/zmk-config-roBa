/*
 * roBa USB Raw HID runtime scroll tuning transport (HID_2).
 *
 * Self-contained MIT implementation for the Zephyr legacy usb_hid API used
 * by ZMK v0.3.  HID_0 remains keyboard/mouse, HID_1 remains the read-only
 * RoBaStatus transport, and HID_2 carries the 32-byte tuning protocol on
 * usage page 0xFF60 / usage 0x61.  Requests received in the USB control
 * callback are only queued; ordinary commands run on the system workqueue
 * so they are serialized with roba_scroll/roba_pointer input processing and
 * never block EP0.  SAVE and RESET (which touch NVS/flash) are handed to a
 * dedicated low-priority 4 KiB worker thread so the system workqueue
 * (trackball/scroll/timers) is never stalled.
 *
 * SPDX-License-Identifier: MIT
 */

#include <errno.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/util.h>
#include <zephyr/usb/usb_device.h>
#include <zephyr/usb/class/usb_hid.h>

#include <zmk/usb.h>

#include "roba_tune_protocol.h"

LOG_MODULE_REGISTER(roba_tune_hid, CONFIG_ZMK_LOG_LEVEL);

#define ROBA_TUNE_HID_DEVICE_NAME "HID_2"
#define ROBA_TUNE_HID_REPORT_COUNT 4
#define ROBA_TUNE_HID_REPORT_ALIGN 4
#define ROBA_TUNE_HID_TX_TIMEOUT_MS 100
/* Dedicated low-priority worker for NVS/flash operations (SAVE, RESET).
 * Keeping it off the system workqueue means trackball/scroll/timer work is
 * never stalled by a BLE-synced flash write, while ordinary tuning commands
 * still answer immediately on the system workqueue. */
#define ROBA_TUNE_IO_STACK_SIZE 4096

#define HID_GET_REPORT_TYPE_MASK 0xff00
#define HID_SET_REPORT_TYPE_OUTPUT 0x200
#define HID_SET_REPORT_TYPE_FEATURE 0x300

/* QMK Raw HID / Toucan compatible report descriptor: no Report ID,
 * Usage Page 0xFF60, Usage 0x61, 32-byte Input and 32-byte Output. */
static const uint8_t roba_tune_hid_report_desc[] = {
    0x06, 0x60, 0xFF, /* Usage Page (Vendor Defined 0xFF60) */
    0x09, 0x61,       /* Usage (0x61) */
    0xA1, 0x01,       /* Collection (Application) */
    0x09, 0x62,       /* Usage (0x62) */
    0x15, 0x00,       /* Logical Minimum (0) */
    0x26, 0xFF, 0x00, /* Logical Maximum (255) */
    0x75, 0x08,       /* Report Size (8 bits) */
    0x95, 0x20,       /* Report Count (32 bytes) */
    0x81, 0x02,       /* Input (Data, Variable, Absolute) */
    0x09, 0x63,       /* Usage (0x63) */
    0x15, 0x00,       /* Logical Minimum (0) */
    0x26, 0xFF, 0x00, /* Logical Maximum (255) */
    0x75, 0x08,       /* Report Size (8 bits) */
    0x95, 0x20,       /* Report Count (32 bytes) */
    0x91, 0x02,       /* Output (Data, Variable, Absolute) */
    0xC0,             /* End Collection */
};

static const struct device *tune_hid_dev;
K_MSGQ_DEFINE(tune_req_msgq, ROBA_TUNE_REPORT_SIZE, ROBA_TUNE_HID_REPORT_COUNT,
              ROBA_TUNE_HID_REPORT_ALIGN);
K_MSGQ_DEFINE(tune_io_msgq, ROBA_TUNE_REPORT_SIZE, ROBA_TUNE_HID_REPORT_COUNT,
              ROBA_TUNE_HID_REPORT_ALIGN);
static K_SEM_DEFINE(tune_tx_sem, 1, 1);
static struct k_work tune_work;
/* Static buffer kept outside the stack because hid_int_ep_write hands it to
 * the USB controller DMA path. */
static uint8_t tune_tx_buf[ROBA_TUNE_REPORT_SIZE];

static void tune_hid_in_ready(const struct device *dev) {
    ARG_UNUSED(dev);
    k_sem_give(&tune_tx_sem);
}

static void tune_hid_set_report_frame(const uint8_t *frame) {
    if (k_msgq_put(&tune_req_msgq, frame, K_NO_WAIT) != 0) {
        LOG_WRN("roBa tune request queue full; dropping frame");
        return;
    }
    k_work_submit(&tune_work);
}

static int tune_hid_set_report(const struct device *dev, struct usb_setup_packet *setup,
                               int32_t *len, uint8_t **data) {
    ARG_UNUSED(dev);

    uint16_t type = setup->wValue & HID_GET_REPORT_TYPE_MASK;
    if (type != HID_SET_REPORT_TYPE_OUTPUT && type != HID_SET_REPORT_TYPE_FEATURE) {
        return -ENOTSUP;
    }

    if (len == NULL || data == NULL || *data == NULL) {
        return -EINVAL;
    }

    const uint8_t *src = *data;
    int32_t src_len = *len;

    if (src_len == ROBA_TUNE_REPORT_SIZE + 1) {
        if (src[0] != 0x00u) {
            return -EINVAL;
        }
        src += 1;
        src_len -= 1;
    }

    if (src_len != ROBA_TUNE_REPORT_SIZE) {
        return -EINVAL;
    }

    uint8_t frame[ROBA_TUNE_REPORT_SIZE];
    memcpy(frame, src, sizeof(frame));
    /* Queue the frame and return immediately.  Applying settings or writing
     * NVS from the EP0 control callback could block USB enumeration. */
    tune_hid_set_report_frame(frame);
    return 0;
}

#ifdef CONFIG_ENABLE_HID_INT_OUT_EP
static void tune_hid_int_out_ready(const struct device *dev) {
    uint8_t frame[ROBA_TUNE_REPORT_SIZE];
    uint32_t ret_bytes = 0;

    if (hid_int_ep_read(dev, frame, sizeof(frame), &ret_bytes) != 0) {
        return;
    }
    if (ret_bytes != ROBA_TUNE_REPORT_SIZE) {
        return;
    }
    tune_hid_set_report_frame(frame);
}
#endif

static const struct hid_ops tune_hid_ops = {
    .int_in_ready = tune_hid_in_ready,
    .set_report = tune_hid_set_report,
#ifdef CONFIG_ENABLE_HID_INT_OUT_EP
    .int_out_ready = tune_hid_int_out_ready,
#endif
};

static void tune_send_response(const uint8_t resp[ROBA_TUNE_REPORT_SIZE]) {
    if (tune_hid_dev == NULL) {
        return;
    }

    if (k_sem_take(&tune_tx_sem, K_MSEC(ROBA_TUNE_HID_TX_TIMEOUT_MS)) != 0) {
        LOG_WRN("roBa tune HID transmit busy; dropping response");
        return;
    }

    memcpy(tune_tx_buf, resp, sizeof(tune_tx_buf));
    int ret = hid_int_ep_write(tune_hid_dev, tune_tx_buf, sizeof(tune_tx_buf), NULL);
    if (ret != 0) {
        k_sem_give(&tune_tx_sem);
        if (ret != -ENODEV && ret != -EAGAIN) {
            LOG_WRN("Failed to send roBa tune response: %d", ret);
        }
    }
}

static void tune_process_frame(const uint8_t *req) {
    uint8_t resp[ROBA_TUNE_REPORT_SIZE];
    roba_tune_protocol_handle(req, resp);
    tune_send_response(resp);
}

static bool tune_is_slow_command(uint8_t cmd) {
    return cmd == ROBA_TUNE_CMD_SAVE || cmd == ROBA_TUNE_CMD_RESET;
}

static void tune_io_thread_fn(void *p1, void *p2, void *p3) {
    ARG_UNUSED(p1);
    ARG_UNUSED(p2);
    ARG_UNUSED(p3);

    uint8_t req[ROBA_TUNE_REPORT_SIZE];
    while (true) {
        if (k_msgq_get(&tune_io_msgq, req, K_FOREVER) == 0) {
            tune_process_frame(req);
        }
    }
}

K_THREAD_DEFINE(tune_io_thread, ROBA_TUNE_IO_STACK_SIZE, tune_io_thread_fn, NULL, NULL, NULL,
                K_LOWEST_APPLICATION_THREAD_PRIO, 0, 0);

static void tune_work_handler(struct k_work *work) {
    ARG_UNUSED(work);

    uint8_t req[ROBA_TUNE_REPORT_SIZE];

    while (k_msgq_get(&tune_req_msgq, req, K_NO_WAIT) == 0) {
        if (tune_is_slow_command(req[2])) {
            if (k_msgq_put(&tune_io_msgq, req, K_NO_WAIT) != 0) {
                LOG_WRN("roBa tune slow queue full; dropping frame");
            }
            continue;
        }
        tune_process_frame(req);
    }
}

static int roba_tune_hid_init(void) {
    tune_hid_dev = device_get_binding(ROBA_TUNE_HID_DEVICE_NAME);
    if (tune_hid_dev == NULL) {
        LOG_ERR("Unable to locate roBa tune HID device");
        return -ENODEV;
    }

    k_work_init(&tune_work, tune_work_handler);
    usb_hid_register_device(tune_hid_dev, roba_tune_hid_report_desc,
                            sizeof(roba_tune_hid_report_desc), &tune_hid_ops);
    return usb_hid_init(tune_hid_dev);
}

SYS_INIT(roba_tune_hid_init, APPLICATION, CONFIG_ZMK_USB_HID_INIT_PRIORITY);
