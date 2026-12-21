/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_UTILITY_FILTER_H
#define SLATE_UTILITY_FILTER_H
#include "engine_controls.h"
#include "state_variable_filter.h"

namespace slate {
constexpr uint8_t utility_transition_frames = SLATE_AUDIO_BLOCK_FRAMES;
struct UtilityFilterRequest { float base; float width; };
bool valid_utility_window(const UtilityFilterRequest& request);

class UtilityFilterWindow;

class UtilityFilterPrepared {
public:
    bool constrain(UtilityFilterRequest&);
    bool prepare_modulated(const UtilityFilterRequest&);
    bool prepare(const UtilityFilterRequest&);
    bool prepare_controls(const PreparedControls&);
    bool matches(const UtilityFilterRequest& request) const {
        return ready_ && base_ == request.base && width_ == request.width;
    }
    bool ready() const { return ready_; }
    UtilityFilterRequest request() const { return {base_, width_}; }
    bool bypass() const { return bypass_; }
    const FilterCoefficients& highpass() const { return highpass_; }
    const FilterCoefficients& lowpass() const { return lowpass_; }
private:
    bool prepare(const UtilityFilterWindow&);
    bool prepare_window(const UtilityFilterRequest&, float base_hz, float width_hz);
    FilterCoefficients highpass_{}, lowpass_{};
    float base_ = 0;
    float width_ = 0;
    bool ready_ = false;
    bool bypass_ = true;
};

class UtilityFilter {
public:
    bool initialize(const UtilityFilterPrepared&);
    bool begin_block(const UtilityFilterPrepared&);
    bool render(const float* input, float* output, uint16_t frames);
    uint32_t faults() const { return faults_; }
    bool bypassed() const { return ready_ && bypass_ && mix_frames_ == 0; }
    bool quiet(float limit) const {
        return bypassed() || (highpass_.within_bounds(limit) && lowpass_.within_bounds(limit));
    }
    bool transitioning() const {
        return ready_ && mix_frames_ != (bypass_ ? 0 : utility_transition_frames);
    }
private:
    FilterCoefficients highpass_coefficients_{}, lowpass_coefficients_{};
    FilterHistory highpass_{}, lowpass_{};
    uint32_t faults_ = 0;
    uint8_t mix_frames_ = 0;
    bool bypass_ = true;
    bool ready_ = false;
};
}
#endif
