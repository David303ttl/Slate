/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_FM_CONTROL_VALUES_H
#define SLATE_FM_CONTROL_VALUES_H

#include <cstdint>
#include "fm_algorithms.h"
#include "operator_envelope.h"
#include "wavetable_assets.h"

namespace slate {
/* Order matches the `engine.fm.opN.waveform` choice catalog. */
enum class FmWaveform : uint8_t { sine, half_sine, abs_sine, quant_sine, saw, pulse, acid_square, wavetable, noise };
constexpr uint8_t fm_waveform_count = 9;
/* Signed route depth and self-feedback bound, in multiples of the modulating
 * frequency (route depth) or played root frequency (feedback). */
constexpr float fm_maximum_index = SLATE_FM_ROUTE_MAXIMUM;
constexpr float fm_minimum_ratio = 0.0f;
constexpr float fm_maximum_ratio = 64.0f;

struct FmOperatorValues {
    float ratio;
    float level;
    float pulse_width;
    uint8_t waveform;
};
struct FmSourceValues {
    FmOperatorValues operators[fm_operator_count];
    float routes[fm_operator_count][fm_operator_count];
    float feedback;
    uint8_t algorithm;
    uint8_t feedback_operator;
};
struct FmOperatorResponse {
    /* Level scale toward velocity: +1 follows velocity, -1 inverts it, 0 ignores it. */
    float velocity;
    /* Level change per octave from the key reference, in dB. */
    float key_level_db;
    /* Envelope rate change per octave from the key reference: +1 doubles the rate per octave. */
    float key_rate;
    /* Normalized key at which key level and key rate apply no change. */
    float key_reference_norm;
    float pitch_semitones;
    uint32_t pitch_samples;
    uint8_t pitch_shape;
    /* Restart this operator's phase at zero and its noise stream at its seed on each triggered note;
     * otherwise both run free. */
    bool retrigger;
    bool fixed;
    float fixed_increment;
};
struct FmSoundControls {
    FmSourceValues source;
    FmOperatorResponse response[fm_operator_count];
    OperatorEnvelopeControls envelopes[fm_operator_count];
    WavetableBank banks[fm_operator_count];
};
}
#endif
