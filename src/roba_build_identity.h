/* SPDX-License-Identifier: MIT */
#pragma once

#include <stdint.h>

#define ROBA_BUILD_ID_SIZE 8
#define ROBA_BUILD_STATUS_SIZE 18

/* USB Feature report 2 and the sidecar BLE characteristic use these same bytes. */
void roba_build_status(uint8_t out[ROBA_BUILD_STATUS_SIZE]);
