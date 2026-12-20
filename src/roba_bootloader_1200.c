// SPDX-License-Identifier: MIT
//
// Based on tadakado/zmk-bootloader-1200 (MIT), src/bootloader_1200.c
//   https://github.com/tadakado/zmk-bootloader-1200
// Adapted for roBa on ZMK v0.3 / Zephyr v3.5.0+zmk-fixes:
//   - ZMK v0.3 does not ship ZMK's retention-boot-mode magic mapper.
//     Zephyr 3.5's NRF_STORE_REBOOT_TYPE_GPREGRET depends on
//     !RETENTION_BOOT_MODE, so this module must never enable
//     CONFIG_RETENTION_BOOT_MODE. It uses the same path as ZMK v0.3's
//     &bootloader: sys_reboot(RST_UF2) (GPREGRET = 0x57).
//   - The watched CDC ACM node is chosen in this order:
//       1. chosen zmk,bootloader-1200-uart (explicit override)
//       2. chosen zmk,studio-rpc-uart (set by the studio-rpc-usb-uart
//          snippet, avoiding any DTS overlay ordering dependency)
//       3. node label board_cdc_acm_uart (fallback for boards that have it)

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/reboot.h>
#include <zephyr/sys/util.h>

#if !IS_ENABLED(CONFIG_ZMK_USB)
#include <zephyr/usb/usb_device.h>
#endif

#include <dt-bindings/zmk/reset.h> /* RST_UF2 = 0x57 */

LOG_MODULE_REGISTER(roba_bootloader_1200, LOG_LEVEL_INF);

#define ROBA_BOOTLOADER_1200_MAGIC_BAUD 1200U
#define ROBA_BOOTLOADER_1200_POLL_MS 250
#define ROBA_BOOTLOADER_1200_CONFIRM_MS 250
#define ROBA_BOOTLOADER_1200_FLUSH_MS 50
#define ROBA_BOOTLOADER_1200_READY_POLL_MS 200

#if DT_HAS_CHOSEN(zmk_bootloader_1200_uart)
#define ROBA_BOOTLOADER_1200_CDC_NODE DT_CHOSEN(zmk_bootloader_1200_uart)
#elif DT_HAS_CHOSEN(zmk_studio_rpc_uart)
#define ROBA_BOOTLOADER_1200_CDC_NODE DT_CHOSEN(zmk_studio_rpc_uart)
#else
#define ROBA_BOOTLOADER_1200_CDC_NODE DT_NODELABEL(board_cdc_acm_uart)
#endif

/* True only when the host selected 1200 baud and deasserted DTR. A failed
 * DTR read is treated as dtr=1 ("open") so a read error never triggers a
 * spurious reboot into the bootloader. */
static bool roba_bootloader_1200_closed_at_magic_baud(const struct device *cdc) {
    uint32_t baud = 0U;
    uint32_t dtr = 1U;

    if (uart_line_ctrl_get(cdc, UART_LINE_CTRL_BAUD_RATE, &baud) != 0 ||
        baud != ROBA_BOOTLOADER_1200_MAGIC_BAUD) {
        return false;
    }
    if (uart_line_ctrl_get(cdc, UART_LINE_CTRL_DTR, &dtr) != 0) {
        return false;
    }
    return dtr == 0U;
}

static void roba_bootloader_1200_thread(void *p1, void *p2, void *p3) {
    ARG_UNUSED(p1);
    ARG_UNUSED(p2);
    ARG_UNUSED(p3);

    const struct device *cdc = DEVICE_DT_GET(ROBA_BOOTLOADER_1200_CDC_NODE);

#if !IS_ENABLED(CONFIG_ZMK_USB)
    /* Only relevant if this module is enabled where ZMK does not bring USB
     * up itself. On roBa_R (CONFIG_ZMK_USB=y) this is compiled out. */
    (void)usb_enable(NULL);
#endif

    while (!device_is_ready(cdc)) {
        k_sleep(K_MSEC(ROBA_BOOTLOADER_1200_READY_POLL_MS));
    }

    for (;;) {
        if (roba_bootloader_1200_closed_at_magic_baud(cdc)) {
            /* Confirm after 250 ms so a transient line state does not trigger. */
            k_sleep(K_MSEC(ROBA_BOOTLOADER_1200_CONFIRM_MS));
            if (roba_bootloader_1200_closed_at_magic_baud(cdc)) {
                LOG_INF("1200bps touch (port closed at 1200) -> UF2 bootloader");
                k_sleep(K_MSEC(ROBA_BOOTLOADER_1200_FLUSH_MS));
                sys_reboot(RST_UF2);
            }
        }
        k_sleep(K_MSEC(ROBA_BOOTLOADER_1200_POLL_MS));
    }
}

K_THREAD_DEFINE(roba_bootloader_1200_tid, 1024, roba_bootloader_1200_thread, NULL, NULL,
                NULL, K_LOWEST_APPLICATION_THREAD_PRIO, 0, 1000);
