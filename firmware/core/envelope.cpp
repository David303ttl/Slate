/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "envelope.h"
#include "binary32_integer.h"
#include <algorithm>
#include <cmath>
#include <initializer_list>

namespace slate {
namespace {
constexpr float amplifier_saturation_curve_scale =
    1.0f / (amplifier_saturation_input_range + amplifier_saturation_input_range);

/* A role the engine does not expose is held fully open and fades out over this many audio blocks once
 * released. */
constexpr uint32_t open_role_release_blocks = 2;
constexpr uint32_t open_role_release_samples = open_role_release_blocks * SLATE_AUDIO_BLOCK_FRAMES;
constexpr float open_role_level = 1.0f;
constexpr EnvelopeControls open_role{
    {}, {}, {open_role_release_samples, 1 / static_cast<float>(open_role_release_samples)}, open_role_level};

bool bound(const slate_engine_envelope_binding& binding) {
    return binding.attack_index != SLATE_ENVELOPE_BINDING_ABSENT;
}

[[gnu::always_inline]] inline float saturate_amplifier(float sample) {
    const float magnitude = std::fabs(sample);
    if (!(magnitude > amplifier_saturation_knee) || !std::isfinite(magnitude)) return sample;

    const float excess = magnitude - amplifier_saturation_knee;
    const float curved_excess = excess < amplifier_saturation_input_range
        ? excess : amplifier_saturation_input_range;
    const float output = amplifier_saturation_knee + curved_excess -
        curved_excess * curved_excess * amplifier_saturation_curve_scale;
    return sample < 0 ? -output : output;
}

template<DirectLaneLaw law>
[[gnu::always_inline]] inline float amplify_direct(float sample) {
    if constexpr (law == DirectLaneLaw::saturated) return saturate_amplifier(sample);
    return sample;
}

template<DirectLaneLaw law>
[[gnu::always_inline]] inline float amplify(float sample, const float* direct, uint16_t frame, float envelope, float gain) {
    const float main = saturate_amplifier((sample * envelope) * gain);
    return direct == nullptr ? main : main + amplify_direct<law>((direct[frame] * envelope) * gain);
}

EnvelopeTiming timing(float seconds, float rate, const EnvelopeTiming* cached,
                      const slate_parameter_value* previous, uint16_t index) {
    if (cached != nullptr && previous[index].continuous == seconds) return *cached;
#if defined(SLATE_ENVELOPE_TESTING)
    observe_envelope_timing_preparation();
#endif
    return prepare_envelope_timing(seconds, rate);
}

void enter(EnvelopeState& state, EnvelopeStage stage, EnvelopeTiming time, float target) {
    state.stage = stage;
    state.start = state.value;
    state.target = target;
    state.timing = time;
    state.elapsed = 0;
}

bool moving(EnvelopeStage stage) {
    return stage == EnvelopeStage::attack || stage == EnvelopeStage::decay ||
           stage == EnvelopeStage::release || stage == EnvelopeStage::sustain_slew;
}

void finish_stages(EnvelopeState& state, const EnvelopeControls& controls,
                   EnvelopeDecayCapture capture = {}, uint16_t frames_elapsed = 0) {
    while (moving(state.stage) && state.elapsed == state.timing.samples) {
        state.value = state.target;
        switch (state.stage) {
        case EnvelopeStage::attack: {
            auto decay = controls.decay;
            auto sustain = controls.sustain;
            if (capture.resolve != nullptr) capture.resolve(capture.context, frames_elapsed, decay, sustain);
            enter(state, EnvelopeStage::decay, decay, sustain);
            break;
        }
        case EnvelopeStage::decay: state.stage = EnvelopeStage::sustain_hold; break;
        case EnvelopeStage::sustain_slew: state.stage = EnvelopeStage::sustain_hold; break;
        case EnvelopeStage::release: state = {}; break;
        default: break;
        }
    }
}

void advance_span(EnvelopeState& state, const EnvelopeControls& controls, uint16_t count,
                  EnvelopeDecayCapture capture, uint16_t frames_elapsed) {
    state.elapsed += count;
    if (state.elapsed == state.timing.samples) {
        finish_stages(state, controls, capture, frames_elapsed);
        return;
    }
    const float phase = static_cast<float>(state.elapsed) * state.timing.reciprocal;
    const bool linear = state.stage == EnvelopeStage::attack || state.stage == EnvelopeStage::sustain_slew;
    state.value = linear ? envelope_stage_value<true>(state.start, state.target, phase)
                         : envelope_stage_value<false>(state.start, state.target, phase);
}
}

bool envelope_parameter(const slate_engine_parameter_layout* layout, uint32_t parameter) {
    if (layout == nullptr || parameter >= SLATE_PARAMETER_COUNT) return false;
    uint8_t engine = 0;
    while (engine < SLATE_ENGINE_PARAMETER_ENGINE_COUNT && layout != &slate_engine_parameter_layouts[engine])
        ++engine;
    if (engine == SLATE_ENGINE_PARAMETER_ENGINE_COUNT) return false;
    const uint16_t index = layout->local_indices[parameter];
    for (const auto& binding : slate_engine_envelope_bindings[engine])
        if (bound(binding) && (index == binding.attack_index || index == binding.decay_index ||
            index == binding.sustain_index || index == binding.release_index)) return true;
    return false;
}

EnvelopeTiming prepare_envelope_timing(float seconds, float sample_rate_hz) {
    const uint32_t samples = ceil_binary32_product(seconds, sample_rate_hz);
    return {samples, samples == 0 ? 0 : 1 / static_cast<float>(samples)};
}

bool prepare_envelope_controls(const slate_engine_parameter_layout* layout,
    const slate_parameter_value* values, uint16_t value_count, uint64_t generation,
    PreparedEnvelopeControls* output, float sample_rate_hz, const PreparedEnvelopeControls* cached,
    const slate_parameter_value* cached_values) {
    if (layout == nullptr || values == nullptr || output == nullptr || value_count != layout->count ||
        generation == 0 || !(sample_rate_hz > 0 && sample_rate_hz <= audio_native_rate_hz)) return false;
    uint8_t engine = 0;
    while (engine < SLATE_ENGINE_PARAMETER_ENGINE_COUNT && layout != &slate_engine_parameter_layouts[engine])
        ++engine;
    if (engine == SLATE_ENGINE_PARAMETER_ENGINE_COUNT) return false;
    if (cached_values == nullptr || (cached != nullptr && cached->sample_rate_hz != sample_rate_hz))
        cached = nullptr;
    PreparedEnvelopeControls candidate{};
    candidate.generation = generation;
    candidate.sample_rate_hz = sample_rate_hz;
    for (uint8_t role = 0; role < SLATE_ENVELOPE_ROLE_COUNT; ++role) {
        const auto& binding = slate_engine_envelope_bindings[engine][role];
        if (!bound(binding)) {
            candidate.roles[role] = open_role;
            continue;
        }
        bool changed = cached == nullptr;
        for (const auto index : {binding.attack_index, binding.decay_index, binding.sustain_index,
                                 binding.release_index}) {
            if (cached != nullptr && values[index].continuous == cached_values[index].continuous) continue;
            changed = true;
            const auto parameter = static_cast<uint32_t>(layout->parameters[index] - slate_parameters);
            if (!slate_parameter_validate(parameter, values[index])) return false;
        }
        if (!changed) {
            candidate.roles[role] = cached->roles[role];
            continue;
        }
        const auto* old = cached == nullptr ? nullptr : &cached->roles[role];
        candidate.roles[role] = {
            timing(values[binding.attack_index].continuous, sample_rate_hz,
                   old == nullptr ? nullptr : &old->attack, cached_values, binding.attack_index),
            timing(values[binding.decay_index].continuous, sample_rate_hz,
                   old == nullptr ? nullptr : &old->decay, cached_values, binding.decay_index),
            timing(values[binding.release_index].continuous, sample_rate_hz,
                   old == nullptr ? nullptr : &old->release, cached_values, binding.release_index),
            values[binding.sustain_index].continuous};
    }
    *output = candidate;
    return true;
}

void apply_envelope_action(EnvelopeState& state, const EnvelopeControls& controls, EnvelopeActionKind action) {
    if (action == EnvelopeActionKind::trigger) {
        state.value = 0;
        enter(state, EnvelopeStage::attack, controls.attack, 1);
    } else if (action == EnvelopeActionKind::release && state.stage != EnvelopeStage::inactive) {
        enter(state, EnvelopeStage::release, controls.release, 0);
    }
    finish_stages(state, controls);
}

void refresh_envelope_sustain(EnvelopeState& state, const EnvelopeControls& controls) {
    if (state.stage == EnvelopeStage::sustain_hold && state.value != controls.sustain) {
        constexpr EnvelopeTiming slew{SLATE_AUDIO_BLOCK_FRAMES, 1 / static_cast<float>(SLATE_AUDIO_BLOCK_FRAMES)};
        enter(state, EnvelopeStage::sustain_slew, slew, controls.sustain);
    }
}

void restart_envelope_stage(EnvelopeState& state) {
    if (!moving(state.stage)) return;
    state.start = state.value;
    state.elapsed = 0;
}

void advance_filter_envelope(EnvelopeState& state, const EnvelopeControls& controls, uint16_t frames,
                             EnvelopeDecayCapture decay) {
    uint16_t elapsed = 0;
    while (elapsed != frames && moving(state.stage)) {
        const auto count = static_cast<uint16_t>(
            std::min<uint32_t>(state.timing.samples - state.elapsed, frames - elapsed));
        elapsed += count;
        advance_span(state, controls, count, decay, elapsed);
    }
}

namespace {
template<DirectLaneLaw law, bool linear, bool ramping>
void amplify_span(const EnvelopeState& state, const AmplifierGain& gain, float* mono, const float* direct,
                  uint16_t count) {
    const float start = state.start;
    const float target = state.target;
    const float reciprocal = state.timing.reciprocal;
    const auto ramp = gain.ramp;
    const uint16_t position = SLATE_AUDIO_BLOCK_FRAMES - gain.remaining;
    for (uint16_t frame = 0; frame < count; ++frame) {
        const float phase = static_cast<float>(state.elapsed + frame) * reciprocal;
        const float envelope = envelope_stage_value<linear>(start, target, phase);
        if constexpr (ramping) {
            mono[frame] = amplify<law>(mono[frame], direct, frame, envelope,
                                       ramp.value(position + frame, SLATE_AUDIO_BLOCK_FRAMES));
        } else {
            mono[frame] = amplify<law>(mono[frame], direct, frame, envelope, ramp.target);
        }
    }
}

template<DirectLaneLaw law>
void amplify_block(EnvelopeState& state, const EnvelopeControls& controls, float* mono, uint16_t frames,
                   AmplifierGain& gain, EnvelopeDecayCapture decay, const float* direct) {
    const auto total_frames = frames;
    while (frames != 0) {
        const bool dynamic = moving(state.stage);
        const bool ramping = gain.remaining != 0;
        if (!dynamic && !ramping) {
            const float scale = state.value * gain.ramp.target;
            for (uint16_t frame = 0; frame < frames; ++frame) {
                const float main = saturate_amplifier(mono[frame] * scale);
                mono[frame] = direct == nullptr ? main : main + amplify_direct<law>(direct[frame] * scale);
            }
            return;
        }

        uint16_t count = ramping ? std::min(frames, gain.remaining) : frames;
        if (dynamic)
            count = static_cast<uint16_t>(std::min<uint32_t>(state.timing.samples - state.elapsed, count));

        if (!dynamic) {
            const uint16_t position = SLATE_AUDIO_BLOCK_FRAMES - gain.remaining;
            const float envelope = state.value;
            const auto ramp = gain.ramp;
            for (uint16_t frame = 0; frame < count; ++frame)
                mono[frame] = amplify<law>(mono[frame], direct, frame, envelope,
                                           ramp.value(position + frame, SLATE_AUDIO_BLOCK_FRAMES));
        } else {
            const bool linear = state.stage == EnvelopeStage::attack || state.stage == EnvelopeStage::sustain_slew;
            if (ramping) {
                if (linear) amplify_span<law, true, true>(state, gain, mono, direct, count);
                else amplify_span<law, false, true>(state, gain, mono, direct, count);
            } else {
                if (linear) amplify_span<law, true, false>(state, gain, mono, direct, count);
                else amplify_span<law, false, false>(state, gain, mono, direct, count);
            }
            advance_span(state, controls, count, decay, static_cast<uint16_t>(total_frames - frames + count));
        }
        if (ramping) gain.remaining -= count;
        mono += count;
        if (direct != nullptr) direct += count;
        frames -= count;
    }
}
}

void apply_amplifier_block(EnvelopeState& state, const EnvelopeControls& controls,
                           float* mono, uint16_t frames, AmplifierGain& gain, EnvelopeDecayCapture decay,
                           const float* direct, DirectLaneLaw law) {
    if (law == DirectLaneLaw::saturated)
        amplify_block<DirectLaneLaw::saturated>(state, controls, mono, frames, gain, decay, direct);
    else amplify_block<DirectLaneLaw::linear>(state, controls, mono, frames, gain, decay, direct);
}
}
