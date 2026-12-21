/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "block_handoff/support.h"

extern "C" uint32_t slate_platform_interrupt_save(void) { return 0; }
extern "C" void slate_platform_interrupt_restore(uint32_t) {}
extern "C" uint32_t slate_platform_time_us(void) { return 0; }
extern "C" uint32_t slate_platform_cycles_now(void) { return 0; }
extern "C" int slate_platform_audio_init(void) { return 0; }
extern "C" int slate_platform_audio_start(void) { return 0; }
