/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_KICK_HIGHPASS_H
#define SLATE_KICK_HIGHPASS_H

#include "block_ramp.h"
#include "state_variable_filter.h"

namespace slate::kick {
struct LayerHighpass {
    FilterHistory high;
    float hp_g, hp_wet;
    uint16_t hp_left;

    void reset(float g) {
        high = {};
        hp_g = g;
        hp_wet = g > 0 ? unity_limit : 0;
        hp_left = 0;
    }

    void retarget_highpass(float next_g, float current_g) {
        if (next_g != current_g) {
            if (hp_wet == 0) hp_g = next_g;
            hp_left = SLATE_AUDIO_BLOCK_FRAMES;
        }
    }

    void render(float* output, uint16_t frames, const FilterCoefficients& coefficients) {
        const float g = coefficients.g;
        const float wet = g > 0 ? unity_limit : 0;
        const auto changing = std::min(frames, hp_left);
        if (changing) {
            const auto target = wet > 0 ? coefficients : prepare_filter(hp_g, filter_butterworth_damping);
            auto filter = prepare_filter(hp_g, filter_butterworth_damping);
            auto state = high;
            for (uint16_t i = 0; i < changing; ++i) {
                const float step = block_reciprocal(hp_left--);
                hp_wet += (wet - hp_wet) * step;
                filter.a1 += (target.a1 - filter.a1) * step;
                filter.a2 += (target.a2 - filter.a2) * step;
                filter.a3 += (target.a3 - filter.a3) * step;
                filter.g += (target.g - filter.g) * step;
                output[i] += hp_wet * (state.advance<true>(output[i], filter) - output[i]);
            }
            high = state;
            hp_g = filter.g;
            if (!hp_left && wet == 0) high = {};
        }
        if (frames > changing && g > 0) {
            hp_g = g;
            auto state = high;
            for (uint16_t i = changing; i < frames; ++i)
                output[i] = state.advance<true>(output[i], coefficients);
            high = state;
        }
    }
};
}
#endif
