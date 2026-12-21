/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_ENVELOPE_H
#define SLATE_ENVELOPE_H

#include <cstdint>
#include "parameters.h"
#include "audio_cadence.h"
#include "block_ramp.h"

namespace slate {
/* Per-timbre VCA soft knee: strictly linear up to amplifier_saturation_knee, then quadratic
 * rounding into amplifier_saturation_ceiling. Direct SUB sums linearly after this stage. */
constexpr float amplifier_saturation_knee = 0.60f;
constexpr float amplifier_saturation_ceiling = 0.90f;
constexpr float amplifier_saturation_input_range =
    (amplifier_saturation_ceiling - amplifier_saturation_knee) +
    (amplifier_saturation_ceiling - amplifier_saturation_knee);

enum class EnvelopeStage : uint8_t { inactive, attack, decay, sustain_hold, sustain_slew, release };
enum class EnvelopeActionKind : uint8_t { trigger, release, connected_note, tie, slide, legato, unchanged };

struct EnvelopeTiming {
    uint32_t samples;
    float reciprocal;
};
template<bool attack> inline float envelope_stage_value(float start, float target, float phase) {
    if constexpr (attack) return start + (target - start) * phase;
    const float remaining = 1 - phase;
    return target + (start - target) * (remaining * remaining);
}

struct EnvelopeControls {
    EnvelopeTiming attack, decay, release;
    float sustain;
};
struct PreparedEnvelopeControls {
    uint64_t generation;
    EnvelopeControls roles[SLATE_ENVELOPE_ROLE_COUNT];
    float sample_rate_hz;
};
struct EnvelopeState {
    float value;
    float start;
    float target;
    EnvelopeTiming timing;
    uint32_t elapsed;
    EnvelopeStage stage;
};

struct EnvelopeDecayCapture {
    const void* context{};
    void (*resolve)(const void*, uint16_t frames_elapsed, EnvelopeTiming&, float& sustain){};
};

struct AmplifierGain {
    BlockRamp ramp;
    uint16_t remaining;

    void reset(float gain) {
        ramp = {gain, gain};
        remaining = 0;
    }

    void retarget(float target) {
        if (target == ramp.target) return;
        const float attained = remaining == SLATE_AUDIO_BLOCK_FRAMES ? ramp.previous :
            ramp.value(SLATE_AUDIO_BLOCK_FRAMES - remaining - 1, SLATE_AUDIO_BLOCK_FRAMES);
        ramp = {attained, target};
        remaining = attained == target ? 0 : SLATE_AUDIO_BLOCK_FRAMES;
    }
};

bool prepare_envelope_controls(const slate_engine_parameter_layout* layout,
                               const slate_parameter_value* values, uint16_t value_count,
                               uint64_t generation, PreparedEnvelopeControls* output,
                               float sample_rate_hz = static_cast<float>(audio_native_rate_hz),
                               const PreparedEnvelopeControls* cached = nullptr,
                               const slate_parameter_value* cached_values = nullptr);
bool envelope_parameter(const slate_engine_parameter_layout* layout, uint32_t parameter);
EnvelopeTiming prepare_envelope_timing(float seconds, float sample_rate_hz = audio_native_rate_hz);
#if defined(SLATE_ENVELOPE_TESTING)
void observe_envelope_timing_preparation();
#endif

void apply_envelope_action(EnvelopeState&, const EnvelopeControls&, EnvelopeActionKind);
void refresh_envelope_sustain(EnvelopeState&, const EnvelopeControls&);
void restart_envelope_stage(EnvelopeState&);
void advance_filter_envelope(EnvelopeState&, const EnvelopeControls&, uint16_t frames,
                             EnvelopeDecayCapture decay = {});
enum class DirectLaneLaw : uint8_t { linear, saturated };
void apply_amplifier_block(EnvelopeState&, const EnvelopeControls&, float* mono, uint16_t frames,
                           AmplifierGain&, EnvelopeDecayCapture decay = {}, const float* direct = nullptr,
                           DirectLaneLaw law = DirectLaneLaw::linear);
}
#endif
