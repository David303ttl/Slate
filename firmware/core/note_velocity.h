/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_NOTE_VELOCITY_H
#define SLATE_NOTE_VELOCITY_H

#include <cstdint>
#include "midi_wire.h"
#include "octave_ratio.h"

namespace slate {
inline float velocity_curve_exponent(float curve) {
    constexpr float exponent_octaves_per_curve = 2.0f;
    return octave_ratio(curve * exponent_octaves_per_curve);
}

class NoteVelocity {
public:
    constexpr NoteVelocity(uint8_t raw = 0) : raw_(raw) {}
    constexpr uint8_t raw() const { return raw_; }
    constexpr bool valid_note_on() const { return raw_ >= minimum && raw_ <= SLATE_MIDI_DATA_MASK; }

    constexpr bool accents() const { return raw_ >= accent_minimum; }

    float shaped(float exponent) const {
        const float linear = normalized();
        return exponent == 1 || !(linear > 0) ? linear : octave_ratio(exponent * octave_count(linear));
    }
private:
    constexpr float normalized() const {
        constexpr float inverse_span = 1.0f / (SLATE_MIDI_DATA_MASK - minimum);
        return static_cast<float>(raw_ - minimum) * inverse_span;
    }

    static constexpr uint8_t minimum = 1;
    static constexpr uint8_t accent_minimum = 101;
    uint8_t raw_;
};

// Depth is a generated bipolar unit value. Both polarities retain the same gain endpoints.
inline float velocity_gain(float velocity, float depth) {
    constexpr float minimum_gain = 1.0f / SLATE_MIDI_DATA_MASK;
    const float attenuation = depth >= 0 ? depth * (1 - velocity) : -depth * velocity;
    return 1 - (1 - minimum_gain) * attenuation;
}

inline float velocity_centered_offset(float velocity, float depth) {
    constexpr float midpoint = 0.5f;
    return depth * (velocity - midpoint);
}
}
#endif
