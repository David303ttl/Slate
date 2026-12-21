/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_PLATFORM_RECOVERY_H
#define SLATE_PLATFORM_RECOVERY_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
uint32_t slate_platform_boot_capture(void);
uint32_t slate_platform_saved_reset_flags(void);
int slate_platform_request_reset(uint32_t command);
__attribute__((noreturn)) void slate_platform_reset(void);
#ifdef __cplusplus
}
#endif
#endif
