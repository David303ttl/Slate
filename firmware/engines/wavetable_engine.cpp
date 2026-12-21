/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "wavetable_engine.h"
#include <algorithm>
#include <cmath>
#include "octave_ratio.h"
#include "parameter_controls.h"
#include "engine_modulation.h"
#if defined(SLATE_TIMING)
#include "timing_profile.h"
#endif

namespace slate::wavetable_engine {
namespace {
constexpr float cents_per_semitone = 100.0f;
constexpr float unit_pitch_ratio = 1.0f;
constexpr float round_to_nearest = 0.5f;

struct OscillatorFields {
    uint16_t position, level, tuning, fine_tuning, start_phase, phase_warp, warp_mode;
    uint16_t position_parameter, level_parameter, start_phase_parameter, warp_parameter, pitch_parameter;
};
constexpr OscillatorFields oscillator_fields[wavetable_oscillator_count]{
    {SLATE_ENGINE_PARAMETER_WAVETABLE_ENGINE_WT_OSC1_POSITION, SLATE_ENGINE_PARAMETER_WAVETABLE_ENGINE_WT_OSC1_LEVEL,
     SLATE_ENGINE_PARAMETER_WAVETABLE_ENGINE_WT_OSC1_TUNING, SLATE_ENGINE_PARAMETER_WAVETABLE_ENGINE_WT_OSC1_FINE_TUNING,
     SLATE_ENGINE_PARAMETER_WAVETABLE_ENGINE_WT_OSC1_START_PHASE, SLATE_ENGINE_PARAMETER_WAVETABLE_ENGINE_WT_OSC1_PHASE_WARP,
     SLATE_ENGINE_PARAMETER_WAVETABLE_ENGINE_WT_OSC1_WARP_MODE,
     SLATE_PARAMETER_ENGINE_WT_OSC1_POSITION, SLATE_PARAMETER_ENGINE_WT_OSC1_LEVEL,
     SLATE_PARAMETER_ENGINE_WT_OSC1_START_PHASE, SLATE_PARAMETER_ENGINE_WT_OSC1_PHASE_WARP,
     SLATE_PARAMETER_ENGINE_WT_OSC1_PITCH_OFFSET},
    {SLATE_ENGINE_PARAMETER_WAVETABLE_ENGINE_WT_OSC2_POSITION, SLATE_ENGINE_PARAMETER_WAVETABLE_ENGINE_WT_OSC2_LEVEL,
     SLATE_ENGINE_PARAMETER_WAVETABLE_ENGINE_WT_OSC2_TUNING, SLATE_ENGINE_PARAMETER_WAVETABLE_ENGINE_WT_OSC2_FINE_TUNING,
     SLATE_ENGINE_PARAMETER_WAVETABLE_ENGINE_WT_OSC2_START_PHASE, SLATE_ENGINE_PARAMETER_WAVETABLE_ENGINE_WT_OSC2_PHASE_WARP,
     SLATE_ENGINE_PARAMETER_WAVETABLE_ENGINE_WT_OSC2_WARP_MODE,
     SLATE_PARAMETER_ENGINE_WT_OSC2_POSITION, SLATE_PARAMETER_ENGINE_WT_OSC2_LEVEL,
     SLATE_PARAMETER_ENGINE_WT_OSC2_START_PHASE, SLATE_PARAMETER_ENGINE_WT_OSC2_PHASE_WARP,
     SLATE_PARAMETER_ENGINE_WT_OSC2_PITCH_OFFSET},
};
static_assert(SLATE_PARAMETER_ENGINE_WT_OSC1_WARP_MODE_QUANT == SLATE_PARAMETER_ENGINE_WT_OSC2_WARP_MODE_QUANT);
constexpr ArticulatedPitchFields wavetable_pitch_fields{
    SLATE_ENGINE_PARAMETER_WAVETABLE_ENGINE_WT_PITCH_BEND_RANGE,
    SLATE_ENGINE_PARAMETER_WAVETABLE_ENGINE_WT_ARTICULATION_TRANSITION,
    SLATE_ENGINE_PARAMETER_WAVETABLE_ENGINE_WT_ARTICULATION_PORTAMENTO_MODE,
    SLATE_ENGINE_PARAMETER_WAVETABLE_ENGINE_WT_ARTICULATION_PORTAMENTO_TIME,
    no_register_parameter,
    SLATE_PARAMETER_ENGINE_WT_ARTICULATION_TRANSITION_LEGATO,
    SLATE_PARAMETER_ENGINE_WT_ARTICULATION_PORTAMENTO_MODE_ON,
    SLATE_PARAMETER_ENGINE_WT_ARTICULATION_PORTAMENTO_MODE_AUTO};
constexpr float fm_ratio_one_quarter = 0.25f;
constexpr float fm_ratio_one_half = 0.5f;
constexpr float fm_ratio_three_halves = 1.5f;
constexpr float fm_ratio_two = 2.0f;
constexpr float fm_ratio_three = 3.0f;
constexpr float fm_ratio_four = 4.0f;
constexpr float fm_ratio_eight = 8.0f;
constexpr float fm_ratio_value(uint8_t mode) {
    switch (mode) {
    case SLATE_PARAMETER_ENGINE_WT_FM_RATIO_RATIO_1_4: return fm_ratio_one_quarter;
    case SLATE_PARAMETER_ENGINE_WT_FM_RATIO_RATIO_1_2: return fm_ratio_one_half;
    case SLATE_PARAMETER_ENGINE_WT_FM_RATIO_RATIO_1_1: return unit_pitch_ratio;
    case SLATE_PARAMETER_ENGINE_WT_FM_RATIO_RATIO_3_2: return fm_ratio_three_halves;
    case SLATE_PARAMETER_ENGINE_WT_FM_RATIO_RATIO_2_1: return fm_ratio_two;
    case SLATE_PARAMETER_ENGINE_WT_FM_RATIO_RATIO_3_1: return fm_ratio_three;
    case SLATE_PARAMETER_ENGINE_WT_FM_RATIO_RATIO_4_1: return fm_ratio_four;
    case SLATE_PARAMETER_ENGINE_WT_FM_RATIO_RATIO_8_1: return fm_ratio_eight;
    case SLATE_PARAMETER_ENGINE_WT_FM_RATIO_FREE:
    default: return unit_pitch_ratio;
    }
}

constexpr uint8_t sub_unison_octave_shift = 0u;
constexpr uint8_t sub_one_octave_down_shift = 1u;
constexpr uint8_t sub_two_octaves_down_shift = 2u;

constexpr uint8_t sub_octave_shift(int32_t choice) {
    switch (choice) {
    case SLATE_PARAMETER_ENGINE_WT_SUB_OCTAVE_OCT_MINUS_2: return sub_two_octaves_down_shift;
    case SLATE_PARAMETER_ENGINE_WT_SUB_OCTAVE_OCT_MINUS_1: return sub_one_octave_down_shift;
    case SLATE_PARAMETER_ENGINE_WT_SUB_OCTAVE_OCT_0:
    default: return sub_unison_octave_shift;
    }
}

uint32_t tuned_increment(uint32_t common, float tuning) {
    const float increment = static_cast<float>(common) * tuning;
    return increment >= static_cast<float>(oscillator_maximum_signed_increment)
        ? oscillator_maximum_signed_increment : static_cast<uint32_t>(increment);
}

struct LaneTunings { float carrier, modulator, sub; };

LaneTunings lane_tunings(const WavetableTimbre& timbre) {
    const auto& sound = wavetable_prepared(*timbre.sound);
    LaneTunings tunings;
    tunings.carrier = sound.tuning[0] * timbre.oscillator_pitch_ratio[0];
    tunings.modulator = sound.tuning[1] * timbre.oscillator_pitch_ratio[1];
    if (timbre.fm_ratio_mode != SLATE_PARAMETER_ENGINE_WT_FM_RATIO_FREE)
        tunings.modulator = tunings.carrier * fm_ratio_value(timbre.fm_ratio_mode) * tunings.modulator *
            wavetable_pitch_scale;
    tunings.sub = unit_pitch_ratio / (wavetable_pitch_scale * static_cast<float>(1u << sound.source.sub.octave_shift));
    return tunings;
}

WavetableRowHint row_hint(const WavetableTimbre& timbre) {
    const auto tunings = lane_tunings(timbre);
    const uint32_t peak = timbre.pitch.block_peak_increment();
    const float index = std::max(std::fabs(wavetable_prepared(*timbre.sound).source.fm_depth),
                                 std::fabs(timbre.modulated_source_values.fm_depth));
    const uint32_t modulator = tuned_increment(peak, tunings.modulator);
    return {{fm_peak_increment(tuned_increment(peak, tunings.carrier), modulator, index), modulator},
            tuned_increment(peak, tunings.sub), false};
}

WavetableSourceActivity source_activity(const ModulationProgram* program) {
    WavetableSourceActivity activity{};
    if (program == nullptr) return activity;
    for (uint8_t index = 0; index < program->destination_count; ++index) {
        switch (program->destinations[index].parameter) {
        case SLATE_PARAMETER_ENGINE_WT_OSC1_LEVEL:
            activity.oscillator_level[wavetable_oscillator_1] = true;
            break;
        case SLATE_PARAMETER_ENGINE_WT_OSC2_LEVEL:
            activity.oscillator_level[wavetable_oscillator_2] = true;
            break;
        case SLATE_PARAMETER_ENGINE_WT_FM_DEPTH:
            activity.fm_depth = true;
            break;
        case SLATE_PARAMETER_ENGINE_WT_RING_MOD:
            activity.ring_mod = true;
            break;
        default:
            break;
        }
    }
    return activity;
}
}

bool prepare_controls(const PreparedControls& input, const PreparedControls* cached,
                     const ParameterDelta* delta, PreparedSoundControls& output) {
    if (!input.compatible_with(EngineId::wavetable) ||
        (engine_inputs_changed(input, delta) &&
         (!prepare_articulated_pitch_configuration(input, wavetable_pitch_fields, output.pitch, cached) ||
          !output.utility.prepare_controls(input) ||
          !output.neutral_lowpass.prepare_controls(input, output.synthesis)))) return false;
    if (cached != nullptr && !engine_source_changed(input, delta)) {
        if (output.engine_generation != cached->sound->engine_generation)
            wavetable_prepared(output) = wavetable_prepared(*cached->sound);
        return true;
    }
    for (uint8_t oscillator = 0; oscillator < wavetable_oscillator_count; ++oscillator) {
        const auto& fields = oscillator_fields[oscillator];
        const auto* values = input.values;
        wavetable_prepared(output).source.oscillators[oscillator] = {{}, values[fields.position].continuous,
            values[fields.level].continuous, values[fields.start_phase].continuous,
            values[fields.phase_warp].continuous, static_cast<uint8_t>(values[fields.warp_mode].discrete)};
        const bool same_tuning = cached != nullptr &&
            values[fields.tuning].discrete == cached->values[fields.tuning].discrete &&
            values[fields.fine_tuning].discrete == cached->values[fields.fine_tuning].discrete;
        if (same_tuning) {
            wavetable_prepared(output).tuning[oscillator] = wavetable_prepared(*cached->sound).tuning[oscillator];
        } else {
            const float semitones = values[fields.tuning].discrete +
                values[fields.fine_tuning].discrete / cents_per_semitone;
            wavetable_prepared(output).tuning[oscillator] =
                octave_ratio(semitones / static_cast<float>(midi_keys_per_octave)) / wavetable_pitch_scale;
        }
        const auto* pitch_offset = control_parameter(input, fields.pitch_parameter);
        if (pitch_offset == nullptr ||
            !slate_parameter_validate(fields.pitch_parameter, *pitch_offset)) return false;
        wavetable_prepared(output).pitch_offset[oscillator] = pitch_offset->continuous;
    }
    const auto* fm_depth = control_parameter(input, SLATE_PARAMETER_ENGINE_WT_FM_DEPTH);
    const auto* fm_ratio = control_parameter(input, SLATE_PARAMETER_ENGINE_WT_FM_RATIO);
    const auto* ring_mod = control_parameter(input, SLATE_PARAMETER_ENGINE_WT_RING_MOD);
    if (fm_depth == nullptr || fm_ratio == nullptr || ring_mod == nullptr ||
        !slate_parameter_validate(SLATE_PARAMETER_ENGINE_WT_FM_RATIO, *fm_ratio)) return false;
    const auto* sub_level = control_parameter(input, SLATE_PARAMETER_ENGINE_WT_SUB_LEVEL);
    const auto* sub_shape = control_parameter(input, SLATE_PARAMETER_ENGINE_WT_SUB_SHAPE);
    const auto* sub_octave = control_parameter(input, SLATE_PARAMETER_ENGINE_WT_SUB_OCTAVE);
    const auto* sub_direct = control_parameter(input, SLATE_PARAMETER_ENGINE_WT_SUB_DIRECT);
    if (sub_level == nullptr || sub_shape == nullptr || sub_octave == nullptr || sub_direct == nullptr ||
        !slate_parameter_validate(SLATE_PARAMETER_ENGINE_WT_SUB_LEVEL, *sub_level) ||
        !slate_parameter_validate(SLATE_PARAMETER_ENGINE_WT_SUB_SHAPE, *sub_shape) ||
        !slate_parameter_validate(SLATE_PARAMETER_ENGINE_WT_SUB_OCTAVE, *sub_octave) ||
        !slate_parameter_validate(SLATE_PARAMETER_ENGINE_WT_SUB_DIRECT, *sub_direct)) return false;
    wavetable_prepared(output).source.fm_depth = fm_depth->continuous;
    wavetable_prepared(output).source.ring_mod = ring_mod->continuous;
    wavetable_prepared(output).source.sub = {sub_level->continuous, static_cast<uint8_t>(sub_shape->discrete),
        sub_octave_shift(sub_octave->discrete),
        sub_direct->discrete == SLATE_PARAMETER_ENGINE_WT_SUB_DIRECT_ON};
    wavetable_prepared(output).fm_ratio_mode = static_cast<uint8_t>(fm_ratio->discrete);
    return true;
}

bool bank_transition_active(const void* memory, uint8_t oscillator) {
    return static_cast<const WavetableTimbre*>(memory)->source.bank_transitioning(oscillator);
}
}

namespace slate {
using namespace wavetable_engine;

bool WavetableArticulation::apply_source(WavetableTimbre& timbre, const EngineBlockContext&) {
    const auto& sound = *timbre.sound;
    const auto& effective = timbre.modulation.values;
    timbre.modulated_source_values = wavetable_prepared(sound).source;
    for (uint8_t oscillator = 0; oscillator < wavetable_oscillator_count; ++oscillator) {
        const auto& fields = oscillator_fields[oscillator];
        auto& values = timbre.modulated_source_values.oscillators[oscillator];
        values.position = modulation_value(effective, fields.position_parameter, values.position);
        values.level = modulation_value(effective, fields.level_parameter, values.level);
        values.phase_warp = modulation_value(effective, fields.warp_parameter, values.phase_warp);
        timbre.oscillator_pitch_ratio[oscillator] = pitch_ratio_for_semitones(modulation_value(
            effective, fields.pitch_parameter, wavetable_prepared(sound).pitch_offset[oscillator]));
    }
    timbre.fm_ratio_mode = static_cast<uint8_t>(modulation_value(effective, SLATE_PARAMETER_ENGINE_WT_FM_RATIO,
        static_cast<float>(wavetable_prepared(sound).fm_ratio_mode)) + round_to_nearest);
    timbre.modulated_source_values.fm_depth = modulation_value(effective,
        SLATE_PARAMETER_ENGINE_WT_FM_DEPTH, wavetable_prepared(sound).source.fm_depth);
    timbre.modulated_source_values.ring_mod = modulation_value(effective,
        SLATE_PARAMETER_ENGINE_WT_RING_MOD, wavetable_prepared(sound).source.ring_mod);
    timbre.modulated_source_values.sub.level = modulation_value(effective,
        SLATE_PARAMETER_ENGINE_WT_SUB_LEVEL, wavetable_prepared(sound).source.sub.level);
    return true;
}

void WavetableArticulation::trigger(WavetableTimbre& timbre, EnvelopeActionKind kind,
                                    const ModulationValues& entry) {
    if (kind != EnvelopeActionKind::trigger) return;
    auto values = wavetable_prepared(*timbre.sound).source;
    for (uint8_t oscillator = 0; oscillator < wavetable_oscillator_count; ++oscillator) {
        auto& start_phase = values.oscillators[oscillator].start_phase;
        start_phase = modulation_value(entry, oscillator_fields[oscillator].start_phase_parameter, start_phase);
    }
    timbre.source.restart_phase(values);
}

bool WavetableArticulation::admit(const PreparedControls& input) {
    return input.sound != nullptr &&
        wavetable_prepared(*input.sound).source.oscillators[0].bank.pcm != nullptr &&
        wavetable_prepared(*input.sound).source.oscillators[1].bank.pcm != nullptr;
}

void WavetableArticulation::sound_changed(WavetableTimbre& timbre, const PreparedControls& input) {
    timbre.source_activity = source_activity(input.modulation);
}

bool WavetableArticulation::begin_block(WavetableTimbre& timbre, const PreparedControls& input) {
    return timbre.source.begin_block(wavetable_prepared(*input.sound).source, timbre.voice != nullptr,
                                     timbre.source_activity, row_hint(timbre));
}

bool WavetableArticulation::render_source(WavetableTimbre& timbre, WavetableVoice&, WavetableScratch& scratch,
                                          uint16_t frames, const EngineBlockContext& block) {
    PhaseIncrementSpan pitch_span{};
    bool constant_pitch = false;
    WavetableRowHint hint = row_hint(timbre);
    const uint32_t target = timbre.pitch.target_increment();
    hint.decide = block.frame_offset == 0 || target != timbre.row_target;
    timbre.row_target = target;
    {
#if defined(SLATE_TIMING)
        ProfileProbe probe(ProfileDspOperation::pitch_span, frames);
#endif
        if (!timbre.pitch.prepare_span(pitch_span, frames, block)) return false;
        constant_pitch = !pitch_span.moving();
        const uint16_t tuned_frames = constant_pitch ? 1 : frames;
        auto cursor = pitch_span.cursor();
        const auto tunings = lane_tunings(timbre);
        const float carrier_tuning = tunings.carrier;
        const float modulator_tuning = tunings.modulator;
        const float sub_tuning = tunings.sub;
        for (uint16_t frame = 0; frame < tuned_frames; ++frame) {
            const uint32_t increment = constant_pitch ? pitch_span.target() : pitch_span.next(frame, cursor);
            scratch.tuned[frame].increments[0] = tuned_increment(increment, carrier_tuning);
            scratch.tuned[frame].increments[1] = tuned_increment(increment, modulator_tuning);
            scratch.tuned[frame].increments[wavetable_sub_lane] = tuned_increment(increment, sub_tuning);
        }
    }
#if defined(SLATE_TIMING)
    ProfileProbe probe(ProfileDspOperation::source, frames);
    const bool finishing_fade = block.frame_offset + frames == SLATE_AUDIO_BLOCK_FRAMES &&
        (timbre.source.bank_transitioning(0) || timbre.source.bank_transitioning(1));
    const bool dual_bank_fade = timbre.source.bank_transitioning(0) && timbre.source.bank_transitioning(1);
#endif
    if (!timbre.source.render(scratch.tuned, scratch.mono, frames, block.frame_offset,
                              constant_pitch, scratch.source, &scratch.direct, hint)) return false;
#if defined(SLATE_TIMING)
    if (finishing_fade) timing_block_flags(profile_wavetable_fade);
    if (dual_bank_fade) timing_block_flags(profile_wavetable_dual_fade);
#endif
    return true;
}

template struct ArticulatedEngine<WavetableArticulation>;
}
