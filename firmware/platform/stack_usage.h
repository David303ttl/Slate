/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_PLATFORM_STACK_USAGE_H
#define SLATE_PLATFORM_STACK_USAGE_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* The reported high-water bound includes the unwritten active-frame guard. */
void slate_platform_stack_usage_begin(void);
uint32_t slate_platform_stack_usage_bytes(void);

#define SLATE_STACK_USAGE_SCAN_WORDS_PER_STEP UINT32_C(32)
struct slate_stack_usage_scan {
    uint32_t cursor_words;
    uint32_t high_water_words;
};

/*
 * Zero-initialize state before use. Both step functions return observed
 * high-water bytes; zero means pending or unavailable. Each scan reads at
 * most one slice, so discovery may lag by one cursor sweep. The monotonic
 * result is observed high-water use, not proof of every path.
 */
uint32_t slate_stack_usage_scan_step(struct slate_stack_usage_scan* scan,
        const volatile uint32_t* memory, uint32_t word_count);
uint32_t slate_platform_stack_usage_step(struct slate_stack_usage_scan* scan);

uint32_t slate_stack_usage_mark_words(volatile uint32_t* memory, uint32_t word_count);
uint32_t slate_stack_usage_marked_words(const volatile uint32_t* memory, uint32_t word_count);
#ifdef __cplusplus
}
#endif

#endif
