/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_BLOCK_RAMP_H
#define SLATE_BLOCK_RAMP_H

#include <cstdint>
#include "audio_cadence.h"

namespace slate {
constexpr float block_reciprocal_numerator = 1.0f;

/* Reciprocals of the frame counts 0 through SLATE_AUDIO_BLOCK_FRAMES, constant-initialized
 * in Flash so block ramps scale by a multiply instead of dividing. Entry 0 is zero. */
struct BlockReciprocals {
    float value[SLATE_AUDIO_BLOCK_FRAMES + 1];

    constexpr BlockReciprocals() : value{} {
        for (uint32_t frames = 1; frames <= SLATE_AUDIO_BLOCK_FRAMES; ++frames)
            value[frames] = block_reciprocal_numerator / static_cast<float>(frames);
    }
};

inline constexpr BlockReciprocals block_reciprocals{};

inline float block_reciprocal(uint16_t frames) {
    return block_reciprocals.value[frames < SLATE_AUDIO_BLOCK_FRAMES ? frames : SLATE_AUDIO_BLOCK_FRAMES];
}

/* Prepared in the destination's composition domain. Absolute nominal position
 * makes admission and render-span partitioning independent of ramp ownership. */
struct BlockRamp {
    float previous;
    float target;

    float value(uint16_t frame, uint16_t frames) const {
        if (frame + 1 >= frames) return target;
        const float fraction = static_cast<float>(frame + 1) * block_reciprocal(frames);
        return previous + (target - previous) * fraction;
    }
};
}
#endif
