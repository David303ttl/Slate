/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_OPERATOR_ENVELOPE_H
#define SLATE_OPERATOR_ENVELOPE_H

#include <cstdint>
#include "audio_cadence.h"
#include "envelope_shapes.h"

namespace slate {
enum OperatorEnvelopeSegment : uint8_t {
    operator_envelope_attack,
    operator_envelope_decay,
    operator_envelope_sustain,
    operator_envelope_release,
    operator_envelope_segment_count,
};
constexpr float operator_envelope_maximum_seconds = 16.0f;
constexpr float operator_envelope_quick_release_seconds = 0.0015f;
constexpr float operator_envelope_rounding = 0.5f;

constexpr uint32_t operator_envelope_samples(float seconds) {
    return seconds <= 0 ? 0 : static_cast<uint32_t>(
        (seconds < operator_envelope_maximum_seconds ? seconds : operator_envelope_maximum_seconds) *
        audio_native_rate_hz + operator_envelope_rounding);
}
constexpr uint32_t operator_envelope_quick_release_samples =
    operator_envelope_samples(operator_envelope_quick_release_seconds);

/* Time/level breakpoints: each segment moves from the level at its entry to its
 * own level over its own duration along its catalog shape. Sustain then holds
 * its level until release; release ends at the release level. */
struct OperatorEnvelopeControls {
    uint32_t samples[operator_envelope_segment_count];
    float levels[operator_envelope_segment_count];
    uint8_t shapes[operator_envelope_segment_count];
};

inline float envelope_shape_value(uint8_t shape, float progress) {
    const float* table = envelope_shape_tables[shape < envelope_shape_count ? shape : 0];
    const float position = progress * static_cast<float>(envelope_shape_segments);
    if (!(position < static_cast<float>(envelope_shape_segments))) return table[envelope_shape_segments];
    if (!(position > 0)) return table[0];
    const auto index = static_cast<uint32_t>(position);
    const float fraction = position - static_cast<float>(index);
    return table[index] + (table[index + 1] - table[index]) * fraction;
}

class OperatorEnvelope {
public:
    enum class Stage : uint8_t { idle, quick_release, attack, decay, sustain, hold, release };

    void reset() { *this = {}; }
    void trigger();
    void release();
    float advance(const OperatorEnvelopeControls& controls, uint32_t frames);
    float value() const { return value_; }
    Stage stage() const { return stage_; }

private:
    void enter(Stage stage);
    float from_;
    float value_;
    uint32_t elapsed_;
    Stage stage_;
};
}
#endif
