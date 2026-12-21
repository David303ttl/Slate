/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "utility_filter.h"
#include "saturating_counter.h"
#include "timing.h"

namespace slate {
bool UtilityFilter::initialize(const UtilityFilterPrepared& prepared) {
    if (!prepared.ready()) return false;
    *this = {};
    mix_frames_ = prepared.bypass() ? 0 : utility_transition_frames;
    return begin_block(prepared);
}
bool UtilityFilter::begin_block(const UtilityFilterPrepared& prepared) {
    if (!prepared.ready()) return false;
    bypass_ = prepared.bypass();
    if (!bypass_) {
        highpass_coefficients_ = prepared.highpass();
        lowpass_coefficients_ = prepared.lowpass();
    }
    ready_ = true;
    return true;
}
bool UtilityFilter::render(const float* input, float* output, uint16_t frames) {
    if (!ready_ || input == nullptr || output == nullptr || frames == 0 ||
        frames > SLATE_AUDIO_BLOCK_FRAMES) return false;
    const bool bypass = bypass_;
    if (bypassed()) {
        if (input != output)
            for (uint16_t frame = 0; frame < frames; ++frame) output[frame] = input[frame];
        return true;
    }

    constexpr float wet_step = 1 / static_cast<float>(utility_transition_frames);
    const auto highpass = highpass_coefficients_;
    const auto lowpass = lowpass_coefficients_;
    auto hp_state = highpass_;
    auto lp_state = lowpass_;
#if defined(SLATE_TIMING)
    uint32_t reset_count = 0;
#endif
    const auto filter_sample = [&](float dry) __attribute__((always_inline)) {
        const float high = hp_state.advance<true>(dry, highpass);
        const float wet = lp_state.advance(high, lowpass);
        if (!hp_state.within_bounds(utility_highpass_state_limit) ||
            !filter_within_limit(high, utility_highpass_output_limit) ||
            !lp_state.within_bounds(utility_lowpass_state_limit) ||
            !filter_within_limit(wet, utility_lowpass_state_limit)) {
            hp_state = {};
            lp_state = {};
            faults_ = slate_saturating_increment(faults_);
#if defined(SLATE_TIMING)
            ++reset_count;
#endif
            return float{};
        }
        return wet;
    };
    const uint8_t target = bypass ? 0 : utility_transition_frames;
    auto mix_frames = mix_frames_;
    uint16_t frame = 0;
    if (mix_frames != target) {
        const int mix_step = bypass ? -1 : 1;
        const uint16_t remaining = bypass ? mix_frames : target - mix_frames;
        const uint16_t transition_frames = frames < remaining ? frames : remaining;
        for (; frame < transition_frames; ++frame) {
            const float dry = input[frame];
            const float wet = filter_sample(dry);
            mix_frames += mix_step;
            if (!filter_within_limit(dry, filter_source_input_limit)) output[frame] = 0;
            else if (mix_frames == 0) output[frame] = dry;
            else if (mix_frames == utility_transition_frames) output[frame] = wet;
            else output[frame] = dry + (wet - dry) * (mix_frames * wet_step);
        }
        mix_frames_ = mix_frames;
    }
    if (bypass && mix_frames == 0) {
        hp_state = {};
        lp_state = {};
        if (input != output)
            for (; frame < frames; ++frame) output[frame] = input[frame];
    } else {
        if (frame < frames &&
            hp_state.within_bounds(filter_bounded_input_entry_fraction * utility_highpass_state_limit) &&
            lp_state.within_bounds(filter_bounded_input_entry_fraction * utility_lowpass_state_limit)) {
            frame += render_bounded_filter_prefix(input + frame, output + frame, frames - frame,
                filter_source_input_limit, [&](float dry) {
                    return lp_state.advance(hp_state.advance<true>(dry, highpass), lowpass);
                });
        }
        for (; frame < frames; ++frame) output[frame] = filter_sample(input[frame]);
    }
    highpass_ = hp_state;
    lowpass_ = lp_state;
#if defined(SLATE_TIMING)
    if (reset_count != 0) timing_record_filter_resets(reset_count);
#endif
    return true;
}
}
