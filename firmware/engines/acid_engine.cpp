/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "acid_engine.h"
#if defined(SLATE_GAIN_ANALYSIS)
#include "gain_observer.h"
#endif
#include <cmath>
#include <initializer_list>
#include <new>
#include "audio_cadence.h"
#include "acid_square_waveform.h"
#include "engine_modulation.h"
#include "modulation_envelope.h"
#include "oscillator_waveforms.h"
#if defined(SLATE_TIMING)
#include "timing_profile.h"
#endif

namespace slate::acid_engine {
namespace {
constexpr float acid_waveform_saw_weight = 0.0f;
constexpr float acid_waveform_square_weight = 1.0f;
constexpr float use_authored_slide_seconds = -1.0f;

void advance_phase_to(AcidTimbre& timbre, uint32_t frame) {
    if (!timbre.phase_initialized) {
        timbre.phase = acid_initial_phase_word;
        timbre.last_phase_frame = frame;
        timbre.phase_initialized = true;
        timbre.saw_rows = row_level_unheld;
        return;
    }
    const uint32_t elapsed = frame - timbre.last_phase_frame;
    if (elapsed != 0) timbre.saw_rows = row_level_unheld;
    timbre.phase += timbre.phase_increment * elapsed;
    timbre.last_phase_frame = frame;
}

float waveform_weight(uint8_t waveform) {
    if (waveform == SLATE_PARAMETER_ENGINE_ACID_OSC_WAVEFORM_SAW)
        return acid_waveform_saw_weight;
    return acid_waveform_square_weight;
}

constexpr uint16_t slide_time_parameter = SLATE_PARAMETER_ENGINE_ACID_SLIDE_TIME;

ModulationSourceInputs modulation_inputs(const AcidTimbre& timbre) {
    return {timbre.envelopes[SLATE_ENVELOPE_ROLE_AMP].value,
            timbre.envelopes[SLATE_ENVELOPE_ROLE_FILTER].value,
            timbre.note_velocity, timbre.pitch.note_key_norm(), timbre.pitch_bend,
            timbre.controllers};
}

void retarget_amp_gain(AcidTimbre& timbre) {
    const auto& sound = *timbre.sound;
    const auto& effective = timbre.modulation.values;
    const float gain = modulation_value(effective, SLATE_PARAMETER_VCA_GAIN, sound.vca_gain);
    const float target = accent_multiplier(timbre) * gain;
    timbre.amp_gain.retarget(target);
}

bool prepare_contour(AcidTimbre& timbre, AcidVoice& voice) {
    if (!prepare_frame_controls<false>(timbre)) return false;
    return voice.synthesis.begin_block(timbre.modulated_synthesis, timbre.sound->neutral_lowpass, timbre.lowpass,
        timbre.pitch.key_norm(), timbre.envelopes[SLATE_ENVELOPE_ROLE_FILTER].value,
        timbre.cutoff_modulation + accent_cutoff(timbre));
}

void apply_modulation(AcidTimbre& timbre, const EngineBlockContext& block) {
    const auto& sound = *timbre.sound;
    retarget_amp_gain(timbre);
    timbre.pitch.set_modulation_pitch(
        modulation_value(timbre.modulation.values, SLATE_PARAMETER_ENGINE_PITCH_OFFSET, sound.pitch_offset),
        block);
    const auto& program = *timbre.modulation_program;
    for (const auto role : {SLATE_ENVELOPE_ROLE_AMP, SLATE_ENVELOPE_ROLE_FILTER}) {
        const auto& base = sound.envelopes.roles[role];
        if (modulated_envelope_mask(program, timbre.modulation.values, role) != 0) {
            refresh_envelope_sustain(timbre.envelopes[role],
                modulated_envelope_controls(base, program, timbre.modulation.values, role));
        } else {
            refresh_envelope_sustain(timbre.envelopes[role], base);
        }
    }
}

float transition_seconds(AcidTimbre& timbre, const EngineNoteAction& note, const EngineBlockContext& block) {
    if (!timbre.pitch.gate()) return use_authored_slide_seconds;
    auto inputs = modulation_inputs(timbre);
    inputs.velocity = note.velocity.shaped(timbre.sound->velocity_exponent);
    inputs.key_tracking = note.pitch.key_norm;
    ModulationValues effective;
    if (!apply_modulation_action_parameters(timbre.modulation, *timbre.modulation_program,
            timbre.sound->modulation_sources, block.clock, inputs, EnvelopeActionKind::unchanged,
            timbre.modulation_program->entry_mask, effective))
        return use_authored_slide_seconds;
    return modulation_value(effective, slide_time_parameter, use_authored_slide_seconds);
}

template<bool constant_pitch>
float acid_square_sample(uint32_t phase, float saw, uint32_t increment,
                         const AcidSawSquareShape& constant_shape) {
    return acid_band_limited_square(phase, saw,
        constant_pitch ? constant_shape : acid_saw_square_shape_for_increment(increment));
}

/* The pitch moves monotonically from its current increment toward its target, which bound the rest of
 * the nominal block. Taken before the span is prepared. */
RowHint saw_row_hint(AcidTimbre& timbre, const EngineBlockContext& block) {
    const uint32_t current = timbre.pitch.increment();
    const uint32_t target = timbre.pitch.target_increment();
    const RowHint hint{current > target ? current : target,
                       block.frame_offset == 0 || target != timbre.row_target};
    timbre.row_target = target;
    return hint;
}

template<bool constant_pitch, bool square>
void render_waveform(AcidTimbre& timbre, const AcidScratch& scratch,
                     uint16_t frames, const RowHint& hint, float* output) {
    uint32_t phase = timbre.phase;
    const uint32_t constant_increment = scratch.increments[0];
    AcidSawSquareShape constant_shape{};
    if constexpr (square) constant_shape = acid_saw_square_shape_for_increment(constant_increment);
    const PackedRowBlend rows = builtin_saw_span(timbre.saw_rows, hint, frames);
    for (uint16_t frame = 0; frame < frames; ++frame) {
        const uint32_t increment = constant_pitch ? constant_increment : scratch.increments[frame];
        float sample = rows.sample(phase, static_cast<float>(frame));
        if constexpr (square) sample = acid_square_sample<constant_pitch>(phase, sample, increment, constant_shape);
        output[frame] = acid_source_calibration_gain * sample;
        phase += increment;
    }
    timbre.phase = phase;
}

template<bool constant_pitch>
void render_waveform_transition(AcidTimbre& timbre, const AcidScratch& scratch,
                                uint16_t frames, const EngineBlockContext& block, const RowHint& hint,
                                float* output) {
    uint32_t phase = timbre.phase;
    const uint32_t constant_increment = scratch.increments[0];
    const AcidSawSquareShape constant_shape =
        acid_saw_square_shape_for_increment(constant_increment);
    const PackedRowBlend rows = builtin_saw_span(timbre.saw_rows, hint, frames);
    for (uint16_t frame = 0; frame < frames; ++frame) {
        const uint32_t increment = constant_pitch ? constant_increment : scratch.increments[frame];
        const float saw = rows.sample(phase, static_cast<float>(frame));
        const float square = acid_square_sample<constant_pitch>(phase, saw, increment, constant_shape);
        const uint16_t position = static_cast<uint16_t>(block.frame_offset + frame);
        const float weight = timbre.waveform_blend.value(position, block.frames);
        output[frame] = acid_source_calibration_gain * (saw + (square - saw) * weight);
        phase += increment;
    }
    timbre.phase = phase;
}

void render_source(AcidTimbre& timbre, AcidScratch& scratch, uint16_t frames,
                   const EngineBlockContext& block, const RowHint& hint, bool constant_pitch) {
    if (timbre.waveform_transition) {
        if (constant_pitch) render_waveform_transition<true>(timbre, scratch, frames, block, hint, scratch.mono);
        else render_waveform_transition<false>(timbre, scratch, frames, block, hint, scratch.mono);
    } else if (timbre.waveform == SLATE_PARAMETER_ENGINE_ACID_OSC_WAVEFORM_SQUARE) {
        if (constant_pitch) render_waveform<true, true>(timbre, scratch, frames, hint, scratch.mono);
        else render_waveform<false, true>(timbre, scratch, frames, hint, scratch.mono);
    } else {
        if (constant_pitch) render_waveform<true, false>(timbre, scratch, frames, hint, scratch.mono);
        else render_waveform<false, false>(timbre, scratch, frames, hint, scratch.mono);
    }
}
}

void set_accent_latch(void* memory, bool accented) {
    auto& timbre = *static_cast<AcidTimbre*>(memory);
    if (timbre.accented == accented) return;
    timbre.accented = accented;
    if (timbre.sound != nullptr) retarget_amp_gain(timbre);
}

EngineOpStatus initialize_timbre(void* memory, const PreparedControls& controls, void*) {
    auto& timbre = *new (memory) AcidTimbre{};
    timbre.pitch.reset();
    timbre.phase_increment = timbre.pitch.increment();
    timbre.amp_gain.reset(acid_amp_unity_gain);
    initialize_modulation_runtime(timbre.modulation, EngineId::acid, controls.timbre_index);
    return EngineOpStatus::applied;
}

EngineOpStatus reset_timbre(void* memory, void*) {
    auto& timbre = *static_cast<AcidTimbre*>(memory);
    timbre = {};
    timbre.pitch.reset();
    timbre.phase_increment = timbre.pitch.increment();
    timbre.amp_gain.reset(acid_amp_unity_gain);
    return EngineOpStatus::applied;
}

EngineOpStatus initialize_voice(void* memory, void* owner, const VoiceInitializationContext&,
                                const EngineBlockContext& block, void*) {
    auto& timbre = *static_cast<AcidTimbre*>(owner);
    if (timbre.sound == nullptr || timbre.voice != nullptr) return EngineOpStatus::rejected;
    auto& voice = *new (memory) AcidVoice{};
    if (!voice.synthesis.initialize(timbre.sound->neutral_lowpass)) {
        voice = {};
        return EngineOpStatus::rejected;
    }
    advance_phase_to(timbre, block.block_frame_start + block.frame_offset);
    voice.owner = &timbre;
    timbre.voice = &voice;
    return EngineOpStatus::applied;
}

EngineOpStatus reset_voice(void* memory, void* owner, void*) {
    auto& timbre = *static_cast<AcidTimbre*>(owner);
    auto& voice = *static_cast<AcidVoice*>(memory);
    if (timbre.voice == &voice || voice.owner == &timbre) {
        timbre.voice = nullptr;
        timbre.pitch.retire_articulation();
        for (auto& envelope : timbre.envelopes) envelope = {};
        reset_modulation_envelopes(timbre.modulation);
        timbre.note_velocity = 0;
        set_accent_latch(&timbre, false);
        timbre.amp_gain.reset(acid_amp_unity_gain);
        timbre.phase_increment = timbre.pitch.increment();
    }
    voice = {};
    return EngineOpStatus::applied;
}

EngineOpStatus apply_note_action(void* memory, void* owner, const EngineNoteAction& action,
                                 const EngineBlockContext& block, void*) {
    auto& timbre = *static_cast<AcidTimbre*>(owner);
    auto& voice = *static_cast<AcidVoice*>(memory);
    if (timbre.sound == nullptr || timbre.modulation_program == nullptr ||
        timbre.voice != &voice || voice.faulted)
        return EngineOpStatus::invariant_fault;

    EnvelopeActionKind kind{};
    const bool has_note = action.kind == EngineActionKind::note_on ||
        (action.kind == EngineActionKind::step && action.step_kind == StepKind::note);
    const auto status = timbre.pitch.apply_action(action, block, kind,
        has_note ? transition_seconds(timbre, action, block) : use_authored_slide_seconds);
    if (status != EngineOpStatus::applied) return status;
    if (has_note) timbre.note_velocity = action.velocity.shaped(timbre.sound->velocity_exponent);
    apply_modulation_runtime_action(timbre.modulation, timbre.sound->modulation_sources, kind, block.clock);
#if defined(SLATE_TIMING)
    ProfileProbe probe(SLATE_TIMING_ENVELOPE_NOTE_ACTION);
#endif
    const auto& program = *timbre.modulation_program;
    ModulationValues stage_values;
    if (!modulation_envelope_action_values(timbre.modulation, program,
            timbre.sound->modulation_sources, block.clock, modulation_inputs(timbre), kind, stage_values))
        return EngineOpStatus::invariant_fault;
    for (const auto role : {SLATE_ENVELOPE_ROLE_AMP, SLATE_ENVELOPE_ROLE_FILTER}) {
        const auto& base = timbre.sound->envelopes.roles[role];
        if (modulated_envelope_mask(program, stage_values, role, kind) != 0) {
            apply_envelope_action(timbre.envelopes[role],
                modulated_envelope_controls(base, program, stage_values, role, kind), kind);
        } else {
            apply_envelope_action(timbre.envelopes[role], base, kind);
        }
    }
    if (note_entry_action(kind) &&
        !adopt_note_modulation(timbre.modulation, program, stage_values))
        return EngineOpStatus::invariant_fault;
    if (note_entry_action(kind) &&
        note_modulation_outputs(program, program.entry_mask) != 0)
        apply_modulation(timbre, block);
    else
        retarget_amp_gain(timbre);
    return EngineOpStatus::applied;
}

EngineOpStatus prepare_block(void* memory, const PreparedControls& input, uint16_t frames,
                             void*) {
    auto& timbre = *static_cast<AcidTimbre*>(memory);
    if ((timbre.voice != nullptr && timbre.voice->faulted) ||
        (input.block.frames != 0 && input.block.frames != frames)) return EngineOpStatus::rejected;

    if (timbre.pitch.prepare_block(input, frames) != EngineOpStatus::applied)
        return EngineOpStatus::rejected;

    const auto& sound = *input.sound;
    const bool new_controls = timbre.sound != &sound || timbre.modulation_program != input.modulation;
    timbre.waveform_transition = false;
    if (new_controls) {
        const float next_weight = waveform_weight(acid_prepared(sound).waveform);
        const float previous_weight = timbre.waveform_blend.target;
        timbre.waveform_transition = timbre.sound != nullptr && timbre.voice != nullptr &&
            previous_weight != next_weight;
        timbre.waveform_blend = {timbre.waveform_transition ? previous_weight : next_weight, next_weight};
        timbre.waveform = acid_prepared(sound).waveform;
        timbre.modulation.dirty = true;
    }
    timbre.sound = &sound;
    timbre.modulation_program = input.modulation;
    begin_modulation_block(timbre.modulation, sound.modulation_sources, input.timbre_index,
                           input.block.block_frame_start);
    timbre.pitch_bend = input.pitch_bend;
    timbre.controllers = input.controllers;
    if (new_controls && input.modulation->route_count == 0) {
        timbre.modulation.values = {};
        retarget_amp_gain(timbre);
    }

    if (input.block.frames != 0) {
        advance_phase_to(timbre, input.block.block_frame_start);
    }
    timbre.phase_increment = timbre.pitch.increment();
    return EngineOpStatus::applied;
}

const float* render_voice_block(void* memory, void* owner,
                                uint16_t frames, const EngineBlockContext& block, void* workspace) {
    auto& timbre = *static_cast<AcidTimbre*>(owner);
    auto& voice = *static_cast<AcidVoice*>(memory);
    auto& scratch = *new (workspace) AcidScratch;
    if (voice.faulted || timbre.voice != &voice || timbre.sound == nullptr || timbre.modulation_program == nullptr) {
        voice.faulted = true;
        return nullptr;
    }

    const auto& sound = *timbre.sound;
    const auto& program = *timbre.modulation_program;
    const auto inputs = modulation_inputs(timbre);
    const bool refresh = modulation_refresh_due(timbre.modulation, block);
    if (refresh || block.frame_offset == 0) {
#if defined(SLATE_TIMING)
        ProfileProbe probe(ProfileDspOperation::control_destinations, frames);
#endif
        if (refresh && !update_modulation_runtime(timbre.modulation, program, sound.modulation_sources,
                                                  block.clock, inputs)) {
            voice.faulted = true;
            return nullptr;
        }
        apply_modulation(timbre, block);
        if (block.frame_offset == 0 && !prepare_contour(timbre, voice)) {
            voice.faulted = true;
            return nullptr;
        }
    }

    advance_phase_to(timbre, block.block_frame_start + block.frame_offset);
    const RowHint row_hint = saw_row_hint(timbre, block);
    bool constant_pitch = false;
    {
#if defined(SLATE_TIMING)
        ProfileProbe probe(ProfileDspOperation::pitch_span, frames);
#endif
        if (!timbre.pitch.prepare_span(scratch.increments, frames, block, &constant_pitch)) {
            voice.faulted = true;
            return nullptr;
        }
    }
    {
#if defined(SLATE_TIMING)
        ProfileProbe probe(ProfileDspOperation::source, frames);
#endif
        render_source(timbre, scratch, frames, block, row_hint, constant_pitch);
#if defined(SLATE_GAIN_ANALYSIS)
        test::measure_gain(test::GainStage::source, scratch.mono, frames);
#endif
    }
    timbre.phase_increment = timbre.pitch.increment();
    timbre.last_phase_frame = block.block_frame_start + block.frame_offset + frames;

    {
#if defined(SLATE_TIMING)
        ProfileProbe probe(ProfileDspOperation::lowpass, frames);
#endif
        if (!voice.synthesis.render(scratch.mono, scratch.mono, frames)) {
            voice.faulted = true;
            return nullptr;
        }
    }
    {
#if defined(SLATE_TIMING)
        ProfileProbe probe(ProfileDspOperation::envelope_vca, frames);
#endif
#if defined(SLATE_GAIN_ANALYSIS)
        test::measure_gain(test::GainStage::filter, scratch.mono, frames);
#endif
        const auto& envelopes = timbre.sound->envelopes.roles;
        constexpr auto amp = SLATE_ENVELOPE_ROLE_AMP;
        constexpr auto filter = SLATE_ENVELOPE_ROLE_FILTER;
        const ModulatedEnvelopeDecay amp_capture{timbre.modulation, program, sound.modulation_sources,
                                                  block, inputs, amp};
        const ModulatedEnvelopeDecay filter_capture{timbre.modulation, program, sound.modulation_sources,
                                                     block, inputs, filter};
        apply_amplifier_block(timbre.envelopes[SLATE_ENVELOPE_ROLE_AMP],
                              envelopes[amp], scratch.mono, frames,
                              timbre.amp_gain, amp_capture.capture());
        advance_filter_envelope(timbre.envelopes[SLATE_ENVELOPE_ROLE_FILTER],
                                envelopes[filter], frames, filter_capture.capture());
    }
#if defined(SLATE_GAIN_ANALYSIS)
    test::measure_gain(test::GainStage::amplifier, scratch.mono, frames);
#endif
    advance_modulation_runtime(timbre.modulation, sound.modulation_sources, block.clock, frames);
    return scratch.mono;
}

VoiceLifecycle query_voice_lifecycle(const void* memory) {
    const auto& voice = *static_cast<const AcidVoice*>(memory);
    if (voice.faulted || voice.owner == nullptr) return VoiceLifecycle::faulted;
    const auto& timbre = *voice.owner;
    if (timbre.pitch.gate()) return VoiceLifecycle::active;
    const auto& amp = timbre.envelopes[SLATE_ENVELOPE_ROLE_AMP];
    return amp.stage == EnvelopeStage::inactive && amp.value == 0
        ? VoiceLifecycle::quiescent : VoiceLifecycle::release_tail;
}
}
