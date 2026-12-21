/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "host_test.h"
#include "stack_usage.h"
#include <cassert>
#include <cstdint>
#include <cstdio>

namespace {
constexpr uint32_t untouched_value = UINT32_C(0x13579BDF);
constexpr uint32_t watermark_value = UINT32_C(0xA55AC33C);
constexpr uint32_t maximum_stack_bytes = 16U * 1024U;
constexpr uint32_t maximum_stack_words = maximum_stack_bytes / sizeof(uint32_t);
constexpr uint32_t full_scan_slices = maximum_stack_words / SLATE_STACK_USAGE_SCAN_WORDS_PER_STEP;
volatile uint32_t maximum_stack[maximum_stack_words];

void mark_maximum_stack() {
    assert(slate_stack_usage_mark_words(maximum_stack, maximum_stack_words) == maximum_stack_words);
}
const bool stack_setup = slate::test::set_host_test_setup(mark_maximum_stack);
}

SLATE_TEST(marking_counts_only_marked_words) {
    constexpr uint32_t word_count = 12;
    constexpr uint32_t mark_count = 8;
    volatile uint32_t memory[word_count];
    for (uint32_t word = 0; word < word_count; ++word) memory[word] = untouched_value;

    assert(slate_stack_usage_mark_words(memory, mark_count) == mark_count);
    assert(slate_stack_usage_marked_words(memory, word_count) == mark_count);
    for (uint32_t word = mark_count; word < word_count; ++word) assert(memory[word] == untouched_value);
    uint32_t usage = (word_count - slate_stack_usage_marked_words(memory, word_count)) * sizeof(uint32_t);
    assert(usage == (word_count - mark_count) * sizeof(uint32_t));

    for (uint32_t word = mark_count; word > 4; --word) memory[word - 1] = 0;
    const uint32_t deeper_usage = (word_count - slate_stack_usage_marked_words(memory, word_count)) * sizeof(uint32_t);
    assert(deeper_usage >= usage);
    assert(deeper_usage == (word_count - 4) * sizeof(uint32_t));
    for (uint32_t word = mark_count; word < word_count; ++word) assert(memory[word] == untouched_value);
    assert(slate_stack_usage_mark_words(nullptr, mark_count) == 0);
    assert(slate_stack_usage_marked_words(nullptr, word_count) == 0);
}

SLATE_TEST(full_pass_and_slice_boundary) {
    slate_stack_usage_scan scan{};
    for (uint32_t slice = 0; slice < full_scan_slices; ++slice) {
        assert(slate_stack_usage_scan_step(&scan, maximum_stack, maximum_stack_words) == 0);
        const uint32_t expected_cursor = (slice + 1U) * SLATE_STACK_USAGE_SCAN_WORDS_PER_STEP;
        assert(scan.cursor_words == (expected_cursor == maximum_stack_words ? 0 : expected_cursor));
    }
    assert(scan.cursor_words == 0);

    /* The first nonmarker on a slice boundary is counted exactly once. */
    maximum_stack[SLATE_STACK_USAGE_SCAN_WORDS_PER_STEP - 1U] = untouched_value;
    assert(slate_stack_usage_scan_step(&scan, maximum_stack, maximum_stack_words)
            == maximum_stack_bytes
                    - (SLATE_STACK_USAGE_SCAN_WORDS_PER_STEP - 1U) * sizeof(uint32_t));
    assert(scan.cursor_words == 0);
    const uint32_t boundary_usage = scan.high_water_words * sizeof(uint32_t);
    maximum_stack[SLATE_STACK_USAGE_SCAN_WORDS_PER_STEP - 1U] = watermark_value;
    maximum_stack[SLATE_STACK_USAGE_SCAN_WORDS_PER_STEP] = untouched_value;
    assert(slate_stack_usage_scan_step(&scan, maximum_stack, maximum_stack_words)
            == boundary_usage);
    assert(scan.cursor_words == SLATE_STACK_USAGE_SCAN_WORDS_PER_STEP);
    assert(slate_stack_usage_scan_step(&scan, maximum_stack, maximum_stack_words) == boundary_usage);
    assert(scan.cursor_words == 0);
    maximum_stack[SLATE_STACK_USAGE_SCAN_WORDS_PER_STEP] = watermark_value;
}

/* A new write behind the cursor is reported on the next complete pass. */
SLATE_TEST(write_behind_cursor_is_reported_next_pass) {
    slate_stack_usage_scan before_cursor{};
    assert(slate_stack_usage_scan_step(&before_cursor, maximum_stack, maximum_stack_words) == 0);
    assert(before_cursor.cursor_words == SLATE_STACK_USAGE_SCAN_WORDS_PER_STEP);
    maximum_stack[SLATE_STACK_USAGE_SCAN_WORDS_PER_STEP / 2U] = untouched_value;
    for (uint32_t slice = 1; slice < full_scan_slices; ++slice) {
        assert(slate_stack_usage_scan_step(&before_cursor, maximum_stack, maximum_stack_words)
                == 0);
    }
    assert(before_cursor.cursor_words == 0);
    assert(slate_stack_usage_scan_step(&before_cursor, maximum_stack, maximum_stack_words)
            == maximum_stack_bytes
                    - (SLATE_STACK_USAGE_SCAN_WORDS_PER_STEP / 2U) * sizeof(uint32_t));
    maximum_stack[SLATE_STACK_USAGE_SCAN_WORDS_PER_STEP / 2U] = watermark_value;
}

/* A new write ahead of the cursor is observed in its current pass. */
SLATE_TEST(write_ahead_of_cursor_is_reported_this_pass) {
    slate_stack_usage_scan after_cursor{};
    assert(slate_stack_usage_scan_step(&after_cursor, maximum_stack, maximum_stack_words) == 0);
    maximum_stack[SLATE_STACK_USAGE_SCAN_WORDS_PER_STEP * 2U] = untouched_value;
    assert(slate_stack_usage_scan_step(&after_cursor, maximum_stack, maximum_stack_words) == 0);
    assert(slate_stack_usage_scan_step(&after_cursor, maximum_stack, maximum_stack_words)
            == maximum_stack_bytes
                    - SLATE_STACK_USAGE_SCAN_WORDS_PER_STEP * 2U * sizeof(uint32_t));
    const uint32_t deepest_usage = after_cursor.high_water_words * sizeof(uint32_t);
    maximum_stack[SLATE_STACK_USAGE_SCAN_WORDS_PER_STEP * 2U] = watermark_value;
    assert(slate_stack_usage_scan_step(&after_cursor, maximum_stack, maximum_stack_words)
            == deepest_usage);
    assert(slate_platform_stack_usage_step(nullptr) == 0);
}

SLATE_TEST(invalid_state_cannot_scan_unbounded) {
    slate_stack_usage_scan scan{};
    /* Null, empty, oversized and corrupt state cannot cause an unbounded scan. */
    assert(slate_stack_usage_scan_step(nullptr, maximum_stack, maximum_stack_words) == 0);
    assert(slate_stack_usage_scan_step(&scan, nullptr, maximum_stack_words) == 0);
    assert(slate_stack_usage_scan_step(&scan, maximum_stack, 0) == 0);
    assert(slate_stack_usage_scan_step(&scan, maximum_stack, UINT32_MAX) == 0);
    slate_stack_usage_scan corrupted{UINT32_MAX, UINT32_MAX};
    assert(slate_stack_usage_scan_step(&corrupted, maximum_stack, maximum_stack_words)
            == maximum_stack_bytes);
    assert(corrupted.cursor_words == SLATE_STACK_USAGE_SCAN_WORDS_PER_STEP);
    assert(corrupted.high_water_words == maximum_stack_words);
}

SLATE_TEST(tail_slice_and_wraparound) {
    constexpr uint32_t tail_word_count = SLATE_STACK_USAGE_SCAN_WORDS_PER_STEP + 3U;
    static volatile uint32_t tail_memory[tail_word_count];
    assert(slate_stack_usage_mark_words(tail_memory, tail_word_count) == tail_word_count);
    slate_stack_usage_scan tail_scan{};
    assert(slate_stack_usage_scan_step(&tail_scan, tail_memory, tail_word_count) == 0);
    assert(tail_scan.cursor_words == SLATE_STACK_USAGE_SCAN_WORDS_PER_STEP);
    assert(slate_stack_usage_scan_step(&tail_scan, tail_memory, tail_word_count) == 0);
    assert(tail_scan.cursor_words == 0);

    tail_memory[tail_word_count - 1U] = untouched_value;
    assert(slate_stack_usage_scan_step(&tail_scan, tail_memory, tail_word_count) == 0);
    assert(tail_scan.cursor_words == SLATE_STACK_USAGE_SCAN_WORDS_PER_STEP);
    assert(slate_stack_usage_scan_step(&tail_scan, tail_memory, tail_word_count)
            == sizeof(uint32_t));
    tail_memory[tail_word_count - 1U] = watermark_value;
    tail_memory[0] = untouched_value;
    assert(slate_stack_usage_scan_step(&tail_scan, tail_memory, tail_word_count)
            == tail_word_count * sizeof(uint32_t));
    tail_memory[0] = watermark_value;
    assert(slate_stack_usage_scan_step(&tail_scan, tail_memory, tail_word_count)
            == tail_word_count * sizeof(uint32_t));
}
