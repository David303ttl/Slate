/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "stack_usage.h"

#include <stddef.h>

#define SLATE_STACK_WATERMARK_WORD UINT32_C(0xA55AC33C)
#define SLATE_STACK_ACTIVE_FRAME_GUARD_BYTES UINT32_C(512)
#define SLATE_STACK_WATERMARK_WORD_BYTES ((uint32_t)sizeof(uint32_t))
#define SLATE_STACK_USAGE_MAX_WORDS (UINT32_MAX / SLATE_STACK_WATERMARK_WORD_BYTES)

extern uint8_t __slate_stack_bottom__[];
extern uint8_t __slate_stack_top__[];

#if defined(__arm__) || defined(__thumb__)
static int slate_stack_usage_bounds(uintptr_t* bottom, uintptr_t* top)
{
    const uintptr_t first = (uintptr_t)__slate_stack_bottom__;
    const uintptr_t last = (uintptr_t)__slate_stack_top__;
    if (first >= last || ((last - first) % SLATE_STACK_WATERMARK_WORD_BYTES) != 0
            || ((first % SLATE_STACK_WATERMARK_WORD_BYTES) != 0)) return 0;
    const uintptr_t words = (last - first) / SLATE_STACK_WATERMARK_WORD_BYTES;
    if (words > SLATE_STACK_USAGE_MAX_WORDS) return 0;
    *bottom = first;
    *top = last;
    return 1;
}
#endif

uint32_t slate_stack_usage_mark_words(volatile uint32_t* memory, uint32_t word_count)
{
    if (memory == NULL) return 0;
    for (uint32_t word = 0; word < word_count; ++word) memory[word] = SLATE_STACK_WATERMARK_WORD;
    return word_count;
}

uint32_t slate_stack_usage_marked_words(const volatile uint32_t* memory, uint32_t word_count)
{
    if (memory == NULL) return 0;
    uint32_t marked = 0;
    while (marked < word_count && memory[marked] == SLATE_STACK_WATERMARK_WORD) ++marked;
    return marked;
}

uint32_t slate_stack_usage_scan_step(struct slate_stack_usage_scan* scan,
        const volatile uint32_t* memory, uint32_t word_count)
{
    if (scan == NULL || memory == NULL || word_count == 0
            || word_count > SLATE_STACK_USAGE_MAX_WORDS) return 0;

    if (scan->high_water_words > word_count) scan->high_water_words = word_count;
    if (scan->cursor_words >= word_count) scan->cursor_words = 0;

    const uint32_t remaining = word_count - scan->cursor_words;
    const uint32_t slice_words = remaining < SLATE_STACK_USAGE_SCAN_WORDS_PER_STEP
            ? remaining : SLATE_STACK_USAGE_SCAN_WORDS_PER_STEP;
    const uint32_t marked = slate_stack_usage_marked_words(memory + scan->cursor_words,
            slice_words);
    if (marked < slice_words) {
        const uint32_t used_words = word_count - (scan->cursor_words + marked);
        if (used_words > scan->high_water_words) scan->high_water_words = used_words;
        scan->cursor_words = 0;
    } else {
        scan->cursor_words += slice_words;
        if (scan->cursor_words == word_count) scan->cursor_words = 0;
    }
    return scan->high_water_words * SLATE_STACK_WATERMARK_WORD_BYTES;
}

void slate_platform_stack_usage_begin(void)
{
#if defined(__arm__) || defined(__thumb__)
    uintptr_t stack_pointer;
    __asm__ volatile ("mrs %0, msp" : "=r"(stack_pointer));
    uintptr_t bottom;
    uintptr_t top;
    if (!slate_stack_usage_bounds(&bottom, &top) || stack_pointer <= bottom
            || stack_pointer - bottom < SLATE_STACK_ACTIVE_FRAME_GUARD_BYTES
            || stack_pointer > top) return;
    const uintptr_t mark_end = (stack_pointer - SLATE_STACK_ACTIVE_FRAME_GUARD_BYTES)
            & ~(uintptr_t)(SLATE_STACK_WATERMARK_WORD_BYTES - 1U);
    if (mark_end <= bottom || mark_end > top) return;
    const uintptr_t words = (mark_end - bottom) / SLATE_STACK_WATERMARK_WORD_BYTES;
    if (words > SLATE_STACK_USAGE_MAX_WORDS) return;
    (void)slate_stack_usage_mark_words((volatile uint32_t*)bottom, (uint32_t)words);
#endif
}

uint32_t slate_platform_stack_usage_bytes(void)
{
#if defined(__arm__) || defined(__thumb__)
    uintptr_t bottom;
    uintptr_t top;
    if (!slate_stack_usage_bounds(&bottom, &top)) return 0;
    const uint32_t words = (uint32_t)((top - bottom) / SLATE_STACK_WATERMARK_WORD_BYTES);
    const uint32_t marked = slate_stack_usage_marked_words((const volatile uint32_t*)bottom, words);
    return (words - marked) * SLATE_STACK_WATERMARK_WORD_BYTES;
#else
    return 0;
#endif
}

uint32_t slate_platform_stack_usage_step(struct slate_stack_usage_scan* scan)
{
#if defined(__arm__) || defined(__thumb__)
    uintptr_t bottom;
    uintptr_t top;
    if (!slate_stack_usage_bounds(&bottom, &top)) return 0;
    const uint32_t words = (uint32_t)((top - bottom) / SLATE_STACK_WATERMARK_WORD_BYTES);
    return slate_stack_usage_scan_step(scan, (const volatile uint32_t*)bottom, words);
#else
    (void)scan;
    return 0;
#endif
}
