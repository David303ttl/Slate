/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_OUTPUT_CONTINUITY_H
#define SLATE_OUTPUT_CONTINUITY_H

#include <cstdint>

namespace slate {
constexpr uint16_t voice_handoff_frames = 32;
constexpr uint16_t binding_fade_frames = 64;
constexpr float unity_output_gain = 1.0f;
constexpr float muted_output_gain = 0.0f;

class OutputContinuity {
public:
    void initialize() { endpoint_ = {}; remaining_ = 0; duration_ = 0; interval_reciprocal_ = 0; }
    void begin(float endpoint, uint16_t duration) {
        endpoint_ = endpoint;
        duration_ = duration;
        remaining_ = duration;
        interval_reciprocal_ = duration > 1 ? unity_output_gain / static_cast<float>(duration - 1) : 0;
    }
    bool active() const { return remaining_ != 0; }
    float apply(float current) {
        if (remaining_ == 0) return current;
        const uint16_t elapsed = static_cast<uint16_t>(duration_ - remaining_);
        const float progress = remaining_ == 1 ? unity_output_gain
            : static_cast<float>(elapsed) * interval_reciprocal_;
        --remaining_;
        return endpoint_ + (current - endpoint_) * progress;
    }
private:
    float endpoint_;
    uint16_t remaining_;
    uint16_t duration_;
    float interval_reciprocal_;
};

class OutputFade {
public:
    void initialize() { remaining_ = 0; }
    void begin() { remaining_ = binding_fade_frames; }
    bool active() const { return remaining_ != 0; }
    float apply(float current) {
        if (remaining_ == 0) return current;
        constexpr float interval_reciprocal = unity_output_gain / static_cast<float>(binding_fade_frames - 1);
        const float gain = remaining_ == binding_fade_frames ? unity_output_gain
            : static_cast<float>(remaining_ - 1) * interval_reciprocal;
        --remaining_;
        return current * gain;
    }
private:
    uint16_t remaining_;
};
}
#endif
