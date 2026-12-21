/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_ARTICULATED_ENGINE_H
#define SLATE_ARTICULATED_ENGINE_H

#include <new>
#include "engine_modulation.h"
#include "modulation_envelope.h"
#include "synthesis_kernel.h"
#include "velocity_response.h"
#if defined(SLATE_GAIN_ANALYSIS)
#include "gain_observer.h"
#endif
#if defined(SLATE_TIMING)
#include "timing_profile.h"
#endif

namespace slate {
template<class Timbre>
struct ArticulatedVoice {
    UtilityFilter utility;
    SynthesisFilter synthesis;
    Timbre* owner;
    bool faulted;
};

template<class Voice>
struct ArticulatedTimbreBase {
    EnvelopeState envelopes[SLATE_ENVELOPE_ROLE_MOD1];
    SynthesisFilterPrepared lowpass;
    SynthesisFilterControls modulated_synthesis;
    UtilityFilterPrepared modulated_utility;
    VelocityResponse velocity;
    const PreparedSoundControls* sound;
    Voice* voice;
    ModulationRuntime modulation;
    const ModulationProgram* modulation_program;
    float pitch_bend;
    ModulationControllers controllers;
    float cutoff_modulation;
    bool accented;
};

template<class Timbre>
struct ArticulationDefaults {
    static constexpr DirectLaneLaw direct_law = DirectLaneLaw::linear;
    static bool sustains_amplifier(const Timbre& timbre) { return timbre.pitch.gate(); }
    static EnvelopeActionKind anticipate(const Timbre& timbre, const EngineNoteAction& action) {
        return anticipated_action(timbre, action);
    }
    static float filter_key(const Timbre& timbre) { return timbre.pitch.resolved_pitch().key_norm; }
};

/* Shared lifecycle, articulation, modulation and Utility -> low-pass -> AMP chain of an engine
 * whose timbre owns an ArticulatedPitch, VelocityResponse and the AMP/FILTER envelopes. The
 * Source type derives from ArticulationDefaults and supplies only the oscillator section. Utility, the low-pass and Drive process
 * scratch.mono; a Direct lane bypasses them and joins the AMP/VCA output linearly:
 *   using Timbre, Voice, Scratch;            Scratch has a float mono[] block
 *   static constexpr EngineId id;
 *   static constexpr uint16_t portamento_parameter;
 *   static bool initialize_voice(Timbre&, Voice&, const VoiceInitializationContext&);
 *   static void reset_source(Timbre&);     source state after an articulation reset
 *   static bool apply_source(Timbre&, const EngineBlockContext&);   source targets from modulation
 *   static bool retarget_source(Timbre&, const EngineBlockContext&); publishes the targets
 *   static void trigger(Timbre&, EnvelopeActionKind, const ModulationValues& entry);   entry holds the note-entry
 *                                          values of schema-captured destinations, empty without a pitch action
 *   static bool admit(const PreparedControls&);
 *   static void sound_changed(Timbre&, const PreparedControls&);
 *   static bool begin_block(Timbre&, const PreparedControls&);
 *   static bool render_source(Timbre&, Voice&, Scratch&, uint16_t, const EngineBlockContext&);
 *   static const float* direct_lane(const Scratch&);   rendered Direct lane, or nullptr
 *   static bool transitioning(const Timbre&, const Voice&);
 *   static bool sustains_amplifier(const Timbre&);   AMP role held open; by default it follows the note gate
 *   static EnvelopeActionKind anticipate(const Timbre&, const EngineNoteAction&);   action the pitch path reports
 *   static float filter_key(const Timbre&);          key position that low-pass tracking follows
 *   static constexpr DirectLaneLaw direct_law; */
template<class Source>
struct ArticulatedEngine {
    using Timbre = typename Source::Timbre;
    using Voice = typename Source::Voice;
    using Scratch = typename Source::Scratch;

    static void reset_articulation(Timbre& timbre) {
        timbre.pitch.reset_articulation();
        for (auto& envelope : timbre.envelopes) envelope = {};
        reset_modulation_envelopes(timbre.modulation);
        timbre.velocity = {};
        if (timbre.accented && timbre.sound != nullptr) {
            timbre.velocity.set_accent_multiplier(accent_multiplier(timbre));
            timbre.velocity.set_modulation_gain(modulation_value(timbre.modulation.values,
                SLATE_PARAMETER_VCA_GAIN, timbre.sound->vca_gain));
        }
        Source::reset_source(timbre);
    }

    static bool apply_modulation(Timbre& timbre, const EngineBlockContext& block) {
        const auto& values = timbre.modulation.values;
        timbre.pitch.set_modulation_pitch(modulation_value(values,
            SLATE_PARAMETER_ENGINE_PITCH_OFFSET, timbre.sound->pitch_offset), block);
        timbre.velocity.set_accent_multiplier(accent_multiplier(timbre));
        timbre.velocity.set_modulation_gain(modulation_value(values,
            SLATE_PARAMETER_VCA_GAIN, timbre.sound->vca_gain));
        return Source::apply_source(timbre, block);
    }

    static bool refresh_modulation(Timbre& timbre, const EngineBlockContext& block) {
        if (timbre.sound == nullptr || timbre.modulation_program == nullptr ||
            !update_modulation_runtime(timbre.modulation, *timbre.modulation_program,
                timbre.sound->modulation_sources, block.clock, modulation_inputs(timbre))) return false;
        return apply_modulation(timbre, block);
    }

    static void set_accent_latch(void* memory, bool accented) {
        auto& timbre = *static_cast<Timbre*>(memory);
        if (timbre.accented == accented) return;
        timbre.accented = accented;
        timbre.velocity.set_accent_multiplier(accent_multiplier(timbre));
    }

    static EngineOpStatus initialize_timbre(void* memory, const PreparedControls& controls, void*) {
        auto& timbre = *new (memory) Timbre{};
        initialize_modulation_runtime(timbre.modulation, Source::id, controls.timbre_index);
        return EngineOpStatus::applied;
    }

    static EngineOpStatus reset_timbre(void* memory, void*) {
        *static_cast<Timbre*>(memory) = {};
        return EngineOpStatus::applied;
    }

    static EngineOpStatus initialize_voice(void* memory, void* owner, const VoiceInitializationContext& identity,
                                           const EngineBlockContext&, void*) {
        auto& timbre = *static_cast<Timbre*>(owner);
        if (timbre.sound == nullptr || timbre.voice != nullptr) return EngineOpStatus::rejected;
        auto& voice = *new (memory) Voice{};
        if (!Source::initialize_voice(timbre, voice, identity) ||
            !voice.utility.initialize(timbre.sound->utility) ||
            !voice.synthesis.initialize(timbre.sound->neutral_lowpass)) {
            voice = {};
            return EngineOpStatus::rejected;
        }
        reset_articulation(timbre);
        voice.owner = &timbre;
        timbre.voice = &voice;
        return EngineOpStatus::applied;
    }

    static EngineOpStatus reset_voice(void* memory, void* owner, void*) {
        auto& timbre = *static_cast<Timbre*>(owner);
        auto& voice = *static_cast<Voice*>(memory);
        if (timbre.voice == memory || voice.owner == &timbre) {
            timbre.voice = nullptr;
            set_accent_latch(&timbre, false);
            reset_articulation(timbre);
        }
        voice = {};
        return EngineOpStatus::applied;
    }

    static EngineOpStatus apply_note_action(void* memory, void* owner, const EngineNoteAction& action,
                                            const EngineBlockContext& block, void*) {
        auto& timbre = *static_cast<Timbre*>(owner);
        auto& voice = *static_cast<Voice*>(memory);
        if (!valid_engine_note_action(action)) return EngineOpStatus::rejected;
        if (timbre.sound == nullptr || timbre.voice != &voice || voice.faulted ||
            timbre.modulation_program == nullptr) return EngineOpStatus::invariant_fault;
        if (!timbre.pitch.admits_validated(action, block)) return EngineOpStatus::rejected;
        const auto& program = *timbre.modulation_program;
        float transition_seconds = -1;
        ModulationValues preview{};
        const bool previewed = pitch_action(action);
        const auto anticipated = Source::anticipate(timbre, action);
        const float shaped_velocity = previewed ? action.velocity.shaped(timbre.sound->velocity_exponent) : 0;
        if (previewed) {
            if (!apply_note_modulation(timbre, action, block, anticipated, preview, shaped_velocity))
                return EngineOpStatus::invariant_fault;
            timbre.pitch.stage_modulation_pitch(modulation_value(preview,
                SLATE_PARAMETER_ENGINE_PITCH_OFFSET, timbre.sound->pitch_offset));
            transition_seconds = transition_override(preview, Source::portamento_parameter);
        }
        EnvelopeActionKind kind = anticipated;
        if (timbre.pitch.apply_admitted_action(action, block, kind, transition_seconds) != EngineOpStatus::applied ||
            (previewed && kind != anticipated))
            return EngineOpStatus::invariant_fault;
        Source::trigger(timbre, kind, preview);
        if (!previewed)
            apply_modulation_runtime_action(timbre.modulation, timbre.sound->modulation_sources, kind, block.clock);
        if (previewed)
            timbre.velocity.accept_shaped_note(kind, shaped_velocity, timbre.sound->velocity_vca_depth);
        else
            timbre.velocity.accept_note(kind, action.velocity, timbre.sound->velocity_exponent, timbre.sound->velocity_vca_depth);
#if defined(SLATE_TIMING)
        ProfileProbe probe(SLATE_TIMING_ENVELOPE_NOTE_ACTION);
#endif
        if (!previewed && !modulation_envelope_action_values(timbre.modulation, program,
                timbre.sound->modulation_sources, block.clock, modulation_inputs(timbre), kind, preview))
            return EngineOpStatus::invariant_fault;
        for (uint8_t role = 0; role < SLATE_ENVELOPE_ROLE_MOD1; ++role) {
            if (role == SLATE_ENVELOPE_ROLE_AMP && kind == EnvelopeActionKind::release &&
                Source::sustains_amplifier(timbre)) continue;
            const auto& base = timbre.sound->envelopes.roles[role];
            if (modulated_envelope_mask(program, preview, role, kind) != 0) {
                const auto controls = modulated_envelope_controls(base, program, preview, role, kind);
                apply_envelope_action(timbre.envelopes[role], controls, kind);
            } else {
                apply_envelope_action(timbre.envelopes[role], base, kind);
            }
        }
        if (note_entry_action(kind)) {
            if (!adopt_note_modulation(timbre.modulation, program, preview) ||
                (note_modulation_outputs(program, program.entry_mask) != 0 &&
                 !(apply_modulation(timbre, block) && Source::retarget_source(timbre, block))))
                return EngineOpStatus::invariant_fault;
        }
        timbre.velocity.prepare_gain(modulation_value(timbre.modulation.values,
            SLATE_PARAMETER_ENGINE_SUB_VELOCITY_VCA_DEPTH, timbre.sound->velocity_vca_depth));
        return EngineOpStatus::applied;
    }

    static EngineOpStatus prepare_block(void* memory, const PreparedControls& input, uint16_t frames, void*) {
        auto& timbre = *static_cast<Timbre*>(memory);
        if (timbre.voice != nullptr && timbre.voice->faulted) return EngineOpStatus::invariant_fault;
        if (!Source::admit(input) ||
            timbre.pitch.prepare_block(input, frames) != EngineOpStatus::applied) return EngineOpStatus::rejected;
        if (timbre.sound != input.sound || timbre.modulation_program != input.modulation) {
            Source::sound_changed(timbre, input);
            if (timbre.modulation.program_generation != input.modulation_generation) timbre.modulation.dirty = true;
            else timbre.modulation.reapply = true;
        }
        timbre.modulation.program_generation = input.modulation_generation;
        timbre.sound = input.sound;
        timbre.modulation_program = input.modulation;
        begin_modulation_block(timbre.modulation, input.sound->modulation_sources, input.timbre_index,
                               input.block.block_frame_start);
        timbre.pitch_bend = input.pitch_bend;
        timbre.controllers = input.controllers;
        return Source::begin_block(timbre, input) ? EngineOpStatus::applied : EngineOpStatus::invariant_fault;
    }

    static const float* render_voice_block(void* memory, void* owner, uint16_t frames,
                                           const EngineBlockContext& block, void* workspace) {
        auto& timbre = *static_cast<Timbre*>(owner);
        auto& voice = *static_cast<Voice*>(memory);
        auto& scratch = *new (workspace) Scratch;
        if (voice.faulted || timbre.voice != &voice) { voice.faulted = true; return nullptr; }
        const auto& sound = *timbre.sound;
        const bool refresh = timbre.modulation_program != nullptr &&
            modulation_refresh_due(timbre.modulation, block);
        const bool reapply = !refresh && timbre.modulation.reapply;
        if ((refresh && !refresh_modulation(timbre, block)) || (reapply && !apply_modulation(timbre, block))) {
            voice.faulted = true;
            return nullptr;
        }
        timbre.modulation.reapply = false;
        if (refresh || reapply || block.frame_offset == 0) {
            if (!Source::retarget_source(timbre, block)) {
                voice.faulted = true;
                return nullptr;
            }
#if defined(SLATE_TIMING)
            ProfileProbe probe(ProfileDspOperation::control_destinations, frames);
#endif
            const auto& program = *timbre.modulation_program;
            for (uint8_t role = 0; role < SLATE_ENVELOPE_ROLE_MOD1; ++role) {
                const auto& base = sound.envelopes.roles[role];
                if (modulated_envelope_mask(program, timbre.modulation.values, role) != 0) {
                    const auto controls = modulated_envelope_controls(base, program, timbre.modulation.values, role);
                    refresh_envelope_sustain(timbre.envelopes[role], controls);
                } else {
                    refresh_envelope_sustain(timbre.envelopes[role], base);
                }
            }
            timbre.velocity.prepare_gain(modulation_value(timbre.modulation.values,
                SLATE_PARAMETER_ENGINE_SUB_VELOCITY_VCA_DEPTH, sound.velocity_vca_depth));
            if (block.frame_offset == 0 &&
                (!prepare_frame_controls<true>(timbre) || !voice.utility.begin_block(timbre.modulated_utility) ||
                !timbre.velocity.prepare_lowpass(voice.synthesis, sound, timbre.modulated_synthesis,
                    modulation_value(timbre.modulation.values, SLATE_PARAMETER_ENGINE_SUB_VELOCITY_VCF_DEPTH,
                                     sound.velocity_vcf_depth), timbre.lowpass,
                    Source::filter_key(timbre), timbre.envelopes[SLATE_ENVELOPE_ROLE_FILTER].value,
                    timbre.cutoff_modulation + accent_cutoff(timbre),
                    block.frames))) {
                voice.faulted = true;
                return nullptr;
            }
        }
        if (!Source::render_source(timbre, voice, scratch, frames, block)) {
            voice.faulted = true;
            return nullptr;
        }
#if defined(SLATE_GAIN_ANALYSIS)
        test::measure_gain(test::GainStage::source, scratch.mono, frames);
#endif
        {
#if defined(SLATE_TIMING)
            ProfileProbe probe(ProfileDspOperation::utility, frames);
#endif
            if (!voice.utility.bypassed() && !voice.utility.render(scratch.mono, scratch.mono, frames)) {
                voice.faulted = true;
                return nullptr;
            }
        }
        {
#if defined(SLATE_TIMING)
            ProfileProbe probe(ProfileDspOperation::lowpass, frames);
#endif
            if (!voice.synthesis.render(scratch.mono, scratch.mono, frames)) { voice.faulted = true; return nullptr; }
            timbre.velocity.has_filter_output = true;
        }
        {
#if defined(SLATE_TIMING)
            ProfileProbe probe(ProfileDspOperation::envelope_vca, frames);
#endif
#if defined(SLATE_GAIN_ANALYSIS)
            test::measure_gain(test::GainStage::filter, scratch.mono, frames);
#endif
            const auto& envelopes = sound.envelopes.roles;
            const auto& program = *timbre.modulation_program;
            const bool amp_modulated = modulated_envelope_mask(program, timbre.modulation.values,
                                                               SLATE_ENVELOPE_ROLE_AMP) != 0;
            EnvelopeControls amp_copy;
            const EnvelopeControls& amp_controls = amp_modulated
                ? (amp_copy = modulated_envelope_controls(envelopes[SLATE_ENVELOPE_ROLE_AMP], program,
                                                          timbre.modulation.values, SLATE_ENVELOPE_ROLE_AMP))
                : envelopes[SLATE_ENVELOPE_ROLE_AMP];
            auto& amp = timbre.envelopes[SLATE_ENVELOPE_ROLE_AMP];
            if (amp.stage != EnvelopeStage::inactive && amp.stage != EnvelopeStage::release &&
                !Source::sustains_amplifier(timbre))
                apply_envelope_action(amp, amp_controls, EnvelopeActionKind::release);
            const bool filter_modulated = modulated_envelope_mask(program, timbre.modulation.values,
                                                                  SLATE_ENVELOPE_ROLE_FILTER) != 0;
            EnvelopeControls filter_copy;
            const EnvelopeControls& filter_controls = filter_modulated
                ? (filter_copy = modulated_envelope_controls(envelopes[SLATE_ENVELOPE_ROLE_FILTER], program,
                                                             timbre.modulation.values, SLATE_ENVELOPE_ROLE_FILTER))
                : envelopes[SLATE_ENVELOPE_ROLE_FILTER];
            const bool amp_decay_active = envelope_decay_modulated(program, SLATE_ENVELOPE_ROLE_AMP);
            const bool filter_decay_active = envelope_decay_modulated(program, SLATE_ENVELOPE_ROLE_FILTER);
            if (amp_decay_active || filter_decay_active) {
                const auto inputs = modulation_inputs(timbre);
                const ModulatedEnvelopeDecay amp_decay{timbre.modulation, program,
                    sound.modulation_sources, block, inputs, SLATE_ENVELOPE_ROLE_AMP};
                const ModulatedEnvelopeDecay filter_decay{timbre.modulation, program,
                    sound.modulation_sources, block, inputs, SLATE_ENVELOPE_ROLE_FILTER};
                apply_amplifier_block(amp, amp_controls,
                                      scratch.mono, frames, timbre.velocity.gain, amp_decay.capture(),
                                      Source::direct_lane(scratch), Source::direct_law);
                advance_filter_envelope(timbre.envelopes[SLATE_ENVELOPE_ROLE_FILTER], filter_controls,
                                        frames, filter_decay.capture());
            } else {
                apply_amplifier_block(amp, amp_controls,
                                      scratch.mono, frames, timbre.velocity.gain, {},
                                      Source::direct_lane(scratch), Source::direct_law);
                advance_filter_envelope(timbre.envelopes[SLATE_ENVELOPE_ROLE_FILTER], filter_controls,
                                        frames, {});
            }
        }
#if defined(SLATE_GAIN_ANALYSIS)
        test::measure_gain(test::GainStage::amplifier, scratch.mono, frames);
#endif
        advance_modulation_runtime(timbre.modulation, sound.modulation_sources, block.clock, frames);
        return scratch.mono;
    }

    static VoiceLifecycle query_voice_lifecycle(const void* memory) {
        const auto& voice = *static_cast<const Voice*>(memory);
        if (voice.faulted || voice.owner == nullptr) return VoiceLifecycle::faulted;
        const auto& timbre = *voice.owner;
        if (timbre.pitch.gate()) return VoiceLifecycle::active;
        const auto& amp = timbre.envelopes[SLATE_ENVELOPE_ROLE_AMP];
        return amp.stage == EnvelopeStage::inactive && amp.value == 0 &&
            !Source::transitioning(timbre, voice) && !voice.utility.transitioning()
            ? VoiceLifecycle::quiescent : VoiceLifecycle::release_tail;
    }

    static constexpr EngineRuntimeOps runtime_ops(
        EngineControlPreparation prepare,
        bool (*bank_transition)(const void*, uint8_t) = nullptr,
        void (*settle)(PreparedSoundControls&) = nullptr) {
        return {initialize_timbre, reset_timbre, initialize_voice, reset_voice,
                set_accent_latch, apply_note_action, prepare_block, render_voice_block,
                query_voice_lifecycle, prepare, bank_transition, timbre_modulation_level<Timbre>,
                advance_timbre_idle_modulation<Timbre>, settle};
    }
};
}
#endif
