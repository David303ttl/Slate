/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_PLATFORM_DIN_H
#define SLATE_PLATFORM_DIN_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
void slate_platform_din_init(void);
int slate_platform_din_tx_byte(uint8_t byte);
int slate_platform_din_tx_complete(void);
#ifdef __cplusplus
}
#endif
#endif
