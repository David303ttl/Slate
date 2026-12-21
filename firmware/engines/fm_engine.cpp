/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "fm_engine.h"
#include <cmath>
#include "engine_modulation.h"
#include "fm_ratios.h"
#include "octave_ratio.h"
#include "pitch_types.h"
#include "wavetable_control_values.h"
#include "oscillator_waveforms.h"
#if defined(SLATE_TIMING)
#include "timing_profile.h"
#endif

namespace slate {
namespace {
constexpr float cents_per_octave = 1200.0f;
constexpr float key_octaves_per_norm = static_cast<float>(midi_key_max) /
    ((pitch_key_norm_maximum - pitch_key_norm_minimum) * semitones_per_octave);
constexpr int32_t fixed_on = SLATE_PARAMETER_ENGINE_FM_OP1_FIXED_ON;
static_assert(fixed_on == SLATE_PARAMETER_ENGINE_FM_OP4_FIXED_ON, "Operators share one choice catalog");
constexpr int32_t phase_retrigger = SLATE_PARAMETER_ENGINE_FM_OP1_PHASE_MODE_RETRIGGER;
static_assert(phase_retrigger == SLATE_PARAMETER_ENGINE_FM_OP4_PHASE_MODE_RETRIGGER,
              "Operators share one choice catalog");
constexpr float root_increment_scale = 1.0f / wavetable_pitch_scale;

struct SegmentFields { uint16_t time, level, shape; };
struct OperatorFields {
    uint16_t waveform, ratio, fine_tuning, level, pulse_width, fixed, fixed_frequency, fixed_frequency_parameter,
        velocity, key_level, key_rate, key_reference, pitch_amount, pitch_time, pitch_shape, phase_mode;
    SegmentFields segments[operator_envelope_segment_count];
};
constexpr OperatorFields operator_fields[fm_operator_count]{
    {SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP1_WAVEFORM, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP1_RATIO, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP1_FINE_TUNING, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP1_LEVEL, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP1_PULSE_WIDTH, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP1_FIXED, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP1_FIXED_FREQUENCY, SLATE_PARAMETER_ENGINE_FM_OP1_FIXED_FREQUENCY, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP1_VELOCITY, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP1_KEY_LEVEL, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP1_KEY_RATE, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP1_KEY_REFERENCE, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP1_PITCH_ENV_AMOUNT, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP1_PITCH_ENV_TIME, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP1_PITCH_ENV_SHAPE, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP1_PHASE_MODE,
     {{SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP1_ENV_ATTACK_TIME, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP1_ENV_ATTACK_LEVEL, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP1_ENV_ATTACK_SHAPE},
      {SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP1_ENV_DECAY_TIME, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP1_ENV_DECAY_LEVEL, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP1_ENV_DECAY_SHAPE},
      {SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP1_ENV_SUSTAIN_TIME, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP1_ENV_SUSTAIN_LEVEL, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP1_ENV_SUSTAIN_SHAPE},
      {SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP1_ENV_RELEASE_TIME, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP1_ENV_RELEASE_LEVEL, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP1_ENV_RELEASE_SHAPE}}},
    {SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP2_WAVEFORM, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP2_RATIO, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP2_FINE_TUNING, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP2_LEVEL, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP2_PULSE_WIDTH, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP2_FIXED, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP2_FIXED_FREQUENCY, SLATE_PARAMETER_ENGINE_FM_OP2_FIXED_FREQUENCY, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP2_VELOCITY, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP2_KEY_LEVEL, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP2_KEY_RATE, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP2_KEY_REFERENCE, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP2_PITCH_ENV_AMOUNT, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP2_PITCH_ENV_TIME, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP2_PITCH_ENV_SHAPE, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP2_PHASE_MODE,
     {{SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP2_ENV_ATTACK_TIME, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP2_ENV_ATTACK_LEVEL, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP2_ENV_ATTACK_SHAPE},
      {SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP2_ENV_DECAY_TIME, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP2_ENV_DECAY_LEVEL, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP2_ENV_DECAY_SHAPE},
      {SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP2_ENV_SUSTAIN_TIME, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP2_ENV_SUSTAIN_LEVEL, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP2_ENV_SUSTAIN_SHAPE},
      {SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP2_ENV_RELEASE_TIME, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP2_ENV_RELEASE_LEVEL, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP2_ENV_RELEASE_SHAPE}}},
    {SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP3_WAVEFORM, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP3_RATIO, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP3_FINE_TUNING, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP3_LEVEL, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP3_PULSE_WIDTH, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP3_FIXED, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP3_FIXED_FREQUENCY, SLATE_PARAMETER_ENGINE_FM_OP3_FIXED_FREQUENCY, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP3_VELOCITY, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP3_KEY_LEVEL, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP3_KEY_RATE, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP3_KEY_REFERENCE, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP3_PITCH_ENV_AMOUNT, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP3_PITCH_ENV_TIME, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP3_PITCH_ENV_SHAPE, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP3_PHASE_MODE,
     {{SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP3_ENV_ATTACK_TIME, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP3_ENV_ATTACK_LEVEL, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP3_ENV_ATTACK_SHAPE},
      {SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP3_ENV_DECAY_TIME, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP3_ENV_DECAY_LEVEL, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP3_ENV_DECAY_SHAPE},
      {SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP3_ENV_SUSTAIN_TIME, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP3_ENV_SUSTAIN_LEVEL, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP3_ENV_SUSTAIN_SHAPE},
      {SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP3_ENV_RELEASE_TIME, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP3_ENV_RELEASE_LEVEL, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP3_ENV_RELEASE_SHAPE}}},
    {SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP4_WAVEFORM, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP4_RATIO, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP4_FINE_TUNING, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP4_LEVEL, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP4_PULSE_WIDTH, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP4_FIXED, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP4_FIXED_FREQUENCY, SLATE_PARAMETER_ENGINE_FM_OP4_FIXED_FREQUENCY, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP4_VELOCITY, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP4_KEY_LEVEL, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP4_KEY_RATE, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP4_KEY_REFERENCE, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP4_PITCH_ENV_AMOUNT, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP4_PITCH_ENV_TIME, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP4_PITCH_ENV_SHAPE, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP4_PHASE_MODE,
     {{SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP4_ENV_ATTACK_TIME, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP4_ENV_ATTACK_LEVEL, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP4_ENV_ATTACK_SHAPE},
      {SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP4_ENV_DECAY_TIME, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP4_ENV_DECAY_LEVEL, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP4_ENV_DECAY_SHAPE},
      {SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP4_ENV_SUSTAIN_TIME, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP4_ENV_SUSTAIN_LEVEL, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP4_ENV_SUSTAIN_SHAPE},
      {SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP4_ENV_RELEASE_TIME, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP4_ENV_RELEASE_LEVEL, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP4_ENV_RELEASE_SHAPE}}}};
constexpr ArticulatedPitchFields fm_pitch_fields{
    SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_PITCH_BEND_RANGE,
    SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_ARTICULATION_TRANSITION,
    SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_ARTICULATION_PORTAMENTO_MODE,
    SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_ARTICULATION_PORTAMENTO_TIME,
    no_register_parameter,
    SLATE_PARAMETER_ENGINE_FM_ARTICULATION_TRANSITION_LEGATO,
    SLATE_PARAMETER_ENGINE_FM_ARTICULATION_PORTAMENTO_MODE_ON,
    SLATE_PARAMETER_ENGINE_FM_ARTICULATION_PORTAMENTO_MODE_AUTO};

float bounded(float value, float minimum, float maximum) {
    return value < minimum ? minimum : value > maximum ? maximum : value;
}

float key_octaves(const FmTimbre& timbre, const FmOperatorResponse& response) {
    return (timbre.pitch.resolved_pitch().key_norm - response.key_reference_norm) * key_octaves_per_norm;
}

float sweep_semitones(const FmOperatorResponse& response, uint32_t elapsed) {
    if (response.pitch_samples == 0 || elapsed >= response.pitch_samples) return 0;
    const float progress = static_cast<float>(elapsed) / static_cast<float>(response.pitch_samples);
    return response.pitch_semitones * (oscillator_bipolar_positive - envelope_shape_value(response.pitch_shape, progress));
}

float velocity_scale(float sensitivity, float velocity) {
    return sensitivity >= 0 ? oscillator_bipolar_positive - sensitivity * (oscillator_bipolar_positive - velocity)
                            : oscillator_bipolar_positive + sensitivity * velocity;
}
}

namespace {
constexpr uint8_t fm_source_scope = 1u << fm_operator_count;
constexpr uint8_t fm_shared_scope = fm_source_scope << 1u;
constexpr uint8_t fm_every_scope = (fm_shared_scope << 1u) - 1u;
struct FieldScopes { uint8_t of[SLATE_ENGINE_PARAMETER_FM_COUNT]; };
constexpr FieldScopes field_scopes() {
    FieldScopes scopes{};
    for (auto& scope : scopes.of) scope = fm_shared_scope;
    for (uint8_t op = 0; op < fm_operator_count; ++op) {
        const auto& fields = operator_fields[op];
        for (const uint16_t field : {fields.waveform, fields.ratio, fields.fine_tuning, fields.level,
                 fields.pulse_width, fields.fixed, fields.fixed_frequency, fields.velocity, fields.key_level,
                 fields.key_rate, fields.key_reference, fields.pitch_amount, fields.pitch_time,
                 fields.pitch_shape, fields.phase_mode})
            scopes.of[field] = static_cast<uint8_t>(1u << op);
        for (const auto& segment : fields.segments)
            for (const uint16_t field : {segment.time, segment.level, segment.shape})
                scopes.of[field] = static_cast<uint8_t>(1u << op);
    }
    for (const uint16_t field : {uint16_t{SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_ALGORITHM},
             uint16_t{SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_FEEDBACK},
             uint16_t{SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_FEEDBACK_OPERATOR}})
        scopes.of[field] = fm_source_scope;
    for (const auto& route : fm_route_fields) scopes.of[route.value] = fm_source_scope;
    return scopes;
}
constexpr FieldScopes fm_field_scopes = field_scopes();

uint8_t changed_scopes(const slate_engine_parameter_layout& layout, const ParameterDelta& delta) {
    uint8_t scopes = 0;
    for (uint8_t index = 0; index < delta.count; ++index)
        scopes = static_cast<uint8_t>(scopes | fm_field_scopes.of[layout.local_indices[delta.parameters[index]]]);
    return scopes;
}
}

bool fm_engine::prepare_controls(const PreparedControls& input, const PreparedControls* cached,
                                 const ParameterDelta* delta, PreparedSoundControls& output) {
    if (!input.compatible_with(EngineId::fm)) return false;
    const bool reuse = cached != nullptr && delta != nullptr;
    const uint8_t scopes = reuse ? changed_scopes(*input.modulation->layout, *delta) : fm_every_scope;
    if ((scopes & fm_shared_scope) != 0 && engine_inputs_changed(input, delta) &&
        (!prepare_articulated_pitch_configuration(input, fm_pitch_fields, output.pitch, cached) ||
         !output.utility.prepare_controls(input) ||
         !output.neutral_lowpass.prepare_controls(input, output.synthesis))) return false;
    auto& fm = fm_prepared(output);
    if (reuse && output.engine_generation != cached->sound->engine_generation) fm = fm_prepared(*cached->sound);
    if ((scopes & ~fm_shared_scope) == 0) return true;
    const auto* values = input.values;
    if ((scopes & fm_source_scope) != 0) {
        fm.source.algorithm = static_cast<uint8_t>(values[SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_ALGORITHM].discrete);
        fm.source.feedback = values[SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_FEEDBACK].continuous;
        fm.source.feedback_operator =
            static_cast<uint8_t>(values[SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_FEEDBACK_OPERATOR].discrete);
        for (auto& depths : fm.source.routes)
            for (auto& depth : depths) depth = 0;
        for (const auto& route : fm_route_fields)
            fm.source.routes[route.source][route.destination] = values[route.value].continuous;
    }
    for (uint8_t op = 0; op < fm_operator_count; ++op) {
        if ((scopes & (1u << op)) == 0) continue;
        const auto& fields = operator_fields[op];
        auto& target = fm.source.operators[op];
        auto& response = fm.response[op];
        target.waveform = static_cast<uint8_t>(values[fields.waveform].discrete);
        const float fine = octave_ratio(static_cast<float>(values[fields.fine_tuning].discrete) / cents_per_octave);
        response.fixed = values[fields.fixed].discrete == fixed_on;
        response.retrigger = values[fields.phase_mode].discrete == phase_retrigger;
        response.fixed_increment = 0;
        if (response.fixed) {
            float hertz = 0;
            if (!slate_parameter_to_physical(fields.fixed_frequency_parameter,
                                             values[fields.fixed_frequency].continuous, &hertz)) return false;
            response.fixed_increment = hertz / hz_per_phase_increment;
            target.ratio = fine;
        } else {
            target.ratio = fm_ratio_values[values[fields.ratio].discrete] * fine;
        }
        target.level = values[fields.level].continuous;
        target.pulse_width = values[fields.pulse_width].continuous;
        response.velocity = values[fields.velocity].continuous;
        response.key_level_db = values[fields.key_level].continuous;
        response.key_rate = values[fields.key_rate].continuous;
        response.key_reference_norm = midi_key_norm(static_cast<uint8_t>(values[fields.key_reference].discrete));
        response.pitch_semitones = values[fields.pitch_amount].continuous;
        response.pitch_samples = operator_envelope_samples(values[fields.pitch_time].continuous);
        const auto pitch_shape = values[fields.pitch_shape].discrete;
        if (pitch_shape < 0 || pitch_shape >= envelope_shape_count) return false;
        response.pitch_shape = static_cast<uint8_t>(pitch_shape);
        auto& envelope = fm.envelopes[op];
        for (uint8_t segment = 0; segment < operator_envelope_segment_count; ++segment) {
            const auto& field = fields.segments[segment];
            envelope.samples[segment] = operator_envelope_samples(values[field.time].continuous);
            envelope.levels[segment] = values[field.level].continuous;
            const auto shape = values[field.shape].discrete;
            if (shape < 0 || shape >= envelope_shape_count) return false;
            envelope.shapes[segment] = static_cast<uint8_t>(shape);
        }
    }
    return valid_fm_source_values(fm.source);
}

void FmArticulation::reset_source(FmTimbre& timbre) {
    for (auto& envelope : timbre.operators) envelope.reset();
    for (uint8_t op = 0; op < fm_operator_count; ++op) {
        timbre.pitch_elapsed[op] = 0;
        timbre.rate_scale[op] = 1;
    }
    timbre.source.reset();
}

bool FmArticulation::apply_source(FmTimbre& timbre, const EngineBlockContext&) {
    const auto& base = fm_prepared(*timbre.sound).source;
    const auto& effective = timbre.modulation.values;
    timbre.modulated_source = base;
    if (effective.present == 0) return true;
    constexpr uint8_t op1 = 0;
    constexpr uint8_t op2 = 1;
    constexpr uint8_t op3 = 2;
    constexpr uint8_t op4 = 3;
    const auto set_level = [&](uint8_t op, float value) {
        timbre.modulated_source.operators[op].level = bounded(value, 0, oscillator_bipolar_positive);
    };
    const auto set_width = [&](uint8_t op, float value) {
        timbre.modulated_source.operators[op].pulse_width = value;
        return value >= 0 && value <= oscillator_bipolar_positive;
    };
    const auto set_pitch = [&](uint8_t op, float offset) {
        if (offset != 0) {
            auto& ratio = timbre.modulated_source.operators[op].ratio;
            ratio = bounded(ratio * octave_ratio(offset / semitones_per_octave), fm_minimum_ratio, fm_maximum_ratio);
        }
    };
    // Preparation validated the base. Only routed fields can leave its bounds.
    for (uint32_t pending = effective.present; pending != 0; pending &= pending - 1) {
        const uint32_t index = static_cast<uint32_t>(__builtin_ctz(pending));
        const float value = effective.native_values[index];
        if (!std::isfinite(value)) return false;
        switch (effective.parameters[index]) {
        case SLATE_PARAMETER_ENGINE_FM_OP1_LEVEL: set_level(op1, value); break;
        case SLATE_PARAMETER_ENGINE_FM_OP2_LEVEL: set_level(op2, value); break;
        case SLATE_PARAMETER_ENGINE_FM_OP3_LEVEL: set_level(op3, value); break;
        case SLATE_PARAMETER_ENGINE_FM_OP4_LEVEL: set_level(op4, value); break;
        case SLATE_PARAMETER_ENGINE_FM_OP1_PULSE_WIDTH: if (!set_width(op1, value)) return false; break;
        case SLATE_PARAMETER_ENGINE_FM_OP2_PULSE_WIDTH: if (!set_width(op2, value)) return false; break;
        case SLATE_PARAMETER_ENGINE_FM_OP3_PULSE_WIDTH: if (!set_width(op3, value)) return false; break;
        case SLATE_PARAMETER_ENGINE_FM_OP4_PULSE_WIDTH: if (!set_width(op4, value)) return false; break;
        case SLATE_PARAMETER_ENGINE_FM_OP1_PITCH_OFFSET: set_pitch(op1, value); break;
        case SLATE_PARAMETER_ENGINE_FM_OP2_PITCH_OFFSET: set_pitch(op2, value); break;
        case SLATE_PARAMETER_ENGINE_FM_OP3_PITCH_OFFSET: set_pitch(op3, value); break;
        case SLATE_PARAMETER_ENGINE_FM_OP4_PITCH_OFFSET: set_pitch(op4, value); break;
        case SLATE_PARAMETER_ENGINE_FM_FEEDBACK:
            timbre.modulated_source.feedback = bounded(value, -fm_maximum_index, fm_maximum_index);
            break;
        default:
            if (const auto* route = fm_route_field(effective.parameters[index]))
                timbre.modulated_source.routes[route->source][route->destination] =
                    bounded(value, -fm_maximum_index, fm_maximum_index);
            break;
        }
    }
    return true;
}

void FmArticulation::trigger(FmTimbre& timbre, EnvelopeActionKind kind, const ModulationValues&) {
    if (kind == EnvelopeActionKind::release) {
        for (auto& envelope : timbre.operators) envelope.release();
        return;
    }
    if (kind != EnvelopeActionKind::trigger) return;
    const auto& response = fm_prepared(*timbre.sound).response;
    uint8_t restarted = 0;
    for (uint8_t op = 0; op < fm_operator_count; ++op) {
        if (response[op].retrigger) restarted = static_cast<uint8_t>(restarted | (1u << op));
        timbre.operators[op].trigger();
        timbre.pitch_elapsed[op] = 0;
        timbre.rate_scale[op] = response[op].key_rate == 0 ? 1 : octave_ratio(-response[op].key_rate * key_octaves(timbre, response[op]));
    }
    timbre.source.restart_phase(restarted);
    timbre.source.restart_noise(restarted);
}

bool FmArticulation::sustains_amplifier(const FmTimbre& timbre) {
    // Audible means an authored level above 0 or a level route; a route swinging it to 0 only gates it.
    constexpr uint32_t level_parameters[fm_operator_count] = {
        SLATE_PARAMETER_ENGINE_FM_OP1_LEVEL, SLATE_PARAMETER_ENGINE_FM_OP2_LEVEL,
        SLATE_PARAMETER_ENGINE_FM_OP3_LEVEL, SLATE_PARAMETER_ENGINE_FM_OP4_LEVEL};
    const auto& base = fm_prepared(*timbre.sound).source;
    const auto& routed = timbre.modulation.values;
    for (uint8_t op = 0; op < fm_operator_count; ++op) {
        bool audible = base.operators[op].level > 0;
        for (uint32_t pending = routed.present; !audible && pending != 0; pending &= pending - 1)
            audible = routed.parameters[__builtin_ctz(pending)] == level_parameters[op];
        const auto& envelope = timbre.operators[op];
        if (audible &&
            (envelope.stage() != OperatorEnvelope::Stage::idle || envelope.value() != 0)) return true;
    }
    return false;
}

bool FmArticulation::render_source(FmTimbre& timbre, FmVoice&, FmScratch& scratch, uint16_t frames,
                                   const EngineBlockContext& block) {
    // Row decisions use the whole rest of the nominal block; a retarget opens a new decision interval.
    const float peak_root = static_cast<float>(timbre.pitch.block_peak_increment()) * root_increment_scale;
    const uint32_t target = timbre.pitch.target_increment();
    const bool decide = block.frame_offset == 0 || target != timbre.row_target;
    timbre.row_target = target;
    const uint32_t rest = static_cast<uint32_t>(block.frames - block.frame_offset);
    {
#if defined(SLATE_TIMING)
        ProfileProbe probe(ProfileDspOperation::pitch_span, frames);
#endif
        PhaseIncrementSpan pitch_span{};
        if (!timbre.pitch.prepare_span(pitch_span, frames, block)) return false;
        if (!pitch_span.moving()) {
            const float root = static_cast<float>(pitch_span.target()) * root_increment_scale;
            for (uint16_t frame = 0; frame < frames; ++frame) scratch.root[frame] = root;
        } else {
            auto cursor = pitch_span.cursor();
            for (uint16_t frame = 0; frame < frames; ++frame)
                scratch.root[frame] = static_cast<float>(pitch_span.next(frame, cursor)) * root_increment_scale;
        }
    }
#if defined(SLATE_TIMING)
    ProfileProbe probe(ProfileDspOperation::source, frames);
#endif
    FmOperatorSpan spans[fm_operator_count]{};
    const float* roots[fm_operator_count];
    OperatorEnvelopeControls timed[fm_operator_count];
    const OperatorEnvelopeControls* envelopes[fm_operator_count];
    FmSourceValues values = timbre.modulated_source;
    const auto& sound = fm_prepared(*timbre.sound);
    const float velocity = timbre.velocity.note;
    for (uint8_t op = 0; op < fm_operator_count; ++op) {
        if (sound.banks[op].pcm != nullptr) spans[op].bank = &sound.banks[op];
        const auto& response = sound.response[op];
        auto& level = values.operators[op].level;
        if (response.velocity != 0) level *= velocity_scale(response.velocity, velocity);
        if (response.key_level_db != 0)
            level *= octave_ratio(response.key_level_db * key_octaves(timbre, response) * octaves_per_decibel);
        level = bounded(level, 0, oscillator_bipolar_positive);

        const float scale = timbre.rate_scale[op];
        envelopes[op] = &sound.envelopes[op];
        if (scale != 1) {
            timed[op] = sound.envelopes[op];
            for (auto& samples : timed[op].samples)
                samples = static_cast<uint32_t>(static_cast<float>(samples) * scale + operator_envelope_rounding);
            envelopes[op] = &timed[op];
        }
        spans[op].envelope_from = timbre.operators[op].value();
        spans[op].envelope_to = timbre.operators[op].advance(*envelopes[op], frames);

        const uint32_t elapsed = timbre.pitch_elapsed[op];
        const bool swept = response.pitch_samples != 0 && elapsed < response.pitch_samples;
        const float start = swept ? sweep_semitones(response, elapsed) : 0;
        const float end = swept ? sweep_semitones(response, elapsed + frames) : 0;
        const float from = start == 0 ? oscillator_bipolar_positive : octave_ratio(start / semitones_per_octave);
        const auto wave = static_cast<FmWaveform>(values.operators[op].waveform);
        if (wave == FmWaveform::saw || wave == FmWaveform::pulse || wave == FmWaveform::wavetable) {
            const float rest_end = swept
                ? sweep_semitones(response, elapsed > UINT32_MAX - rest ? UINT32_MAX : elapsed + rest) : 0;
            const float peak_semitones = start > rest_end ? start : rest_end;
            const float sweep_peak = peak_semitones == start ? from
                : peak_semitones == 0 ? oscillator_bipolar_positive
                                      : octave_ratio(peak_semitones / semitones_per_octave);
            spans[op].row_increment = row_magnitude(
                (response.fixed ? response.fixed_increment : peak_root) * sweep_peak * values.operators[op].ratio);
        }
        timbre.pitch_elapsed[op] = elapsed > UINT32_MAX - frames ? UINT32_MAX : elapsed + frames;
        roots[op] = scratch.root;
        if (!response.fixed) {
            if (start != 0 || end != 0) {
                const float to = end == 0 ? oscillator_bipolar_positive : octave_ratio(end / semitones_per_octave);
                spans[op].sweep_from = from;
                spans[op].sweep_step = (to - from) / static_cast<float>(frames);
            }
            continue;
        }
        const float to = end == 0 ? oscillator_bipolar_positive : octave_ratio(end / semitones_per_octave);
        const float step = (to - from) / static_cast<float>(frames);
        auto* lane = scratch.operator_root[op];
        const float fixed_base = response.fixed_increment;
        float position = 0;
        for (uint16_t frame = 0; frame < frames; ++frame, position += 1)
            lane[frame] = fixed_base * (from + step * position);
        roots[op] = lane;
    }
    return timbre.source.render(values, spans, roots, decide, frames, scratch.mono, scratch.source);
}

template struct ArticulatedEngine<FmArticulation>;
}
