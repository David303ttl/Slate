/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_PLATFORM_IMAGE_H
#define SLATE_PLATFORM_IMAGE_H
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Enter after section/FPU initialization with IRQs masked. The image owns
 * interrupt enable after its handlers/peripherals are ready; return halts. */
void slate_image_main(uint32_t boot_action);
__attribute__((noreturn)) void slate_platform_halt(void);

#ifdef __cplusplus
}
#endif
#endif
