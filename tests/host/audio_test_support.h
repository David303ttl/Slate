/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_AUDIO_TEST_SUPPORT_H
#define SLATE_AUDIO_TEST_SUPPORT_H
#include "audio_output.h"

/* Decodes one stereo frame from its four DAC words. */
inline slate_audio_frame test_audio_decode(const uint16_t* words) {
    constexpr uint16_t high_mask = 0x0FFF;
    const auto sample = [&](uint32_t high, uint32_t low) {
        return (static_cast<uint32_t>(words[high] & high_mask) << SLATE_AUDIO_LOW_BITS) |
            (words[low] & SLATE_AUDIO_LOW_MASK);
    };
    return {sample(1, 3), sample(0, 2)};
}

/* Consumes published output one frame at a time through the block consumer: a block is
 * taken at its first frame and released after its last. */
inline int test_audio_consume(slate_audio_frame* frame) {
    static const uint16_t* block = nullptr;
    static uint32_t index = 0;
    if (block == nullptr) {
        block = slate_audio_take_block();
        index = 0;
        if (block == nullptr) {
            *frame = slate_audio_silence_frame();
            return 0;
        }
    }
    *frame = test_audio_decode(block + index * SLATE_AUDIO_PHASES);
    if (++index == SLATE_AUDIO_BLOCK_FRAMES) {
        slate_audio_release_block();
        block = nullptr;
    }
    return 1;
}
#endif
