/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_PLATFORM_DIAGNOSTICS_H
#define SLATE_PLATFORM_DIAGNOSTICS_H
#include <stdint.h>
enum slate_boot_application_route {
 SLATE_BOOT_APPLICATION_ROUTE_UNSET = 0,
 SLATE_BOOT_APPLICATION_ROUTE_AUTOMATIC = 1,
 SLATE_BOOT_APPLICATION_ROUTE_MAINTENANCE_MENU = 2
};
#ifdef __cplusplus
extern "C" {
#endif
struct slate_diagnostics {
 uint32_t application_entered;
 uint32_t foreground_ticks;
 uint32_t platform_error;
 uint32_t boot_reset_flags;
 uint32_t boot_panel_sample_us;
 uint32_t boot_application_admission_us;
 uint32_t stack_high_water_bytes;
 uint32_t boot_application_route;
};
extern volatile struct slate_diagnostics slate_diagnostics;
#ifdef __cplusplus
}
#endif
#endif
