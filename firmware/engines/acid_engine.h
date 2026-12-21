/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_ACID_ENGINE_H
#define SLATE_ACID_ENGINE_H

#include "acid_pitch.h"
#include "acid_controls.h"
#include "engine_modulation.h"
#include "oscillator_rows.h"
#include "synthesis_kernel.h"

namespace slate {
constexpr float acid_source_calibration_gain = 0.25f;
constexpr float acid_amp_unity_gain = 1.0f;
constexpr uint32_t acid_initial_phase_word = 0;
constexpr size_t acid_scratch_bytes = sizeof(uint32_t) * SLATE_AUDIO_BLOCK_FRAMES +
                                      sizeof(float) * SLATE_AUDIO_BLOCK_FRAMES;

struct AcidTimbre;
struct AcidVoice {
    SynthesisFilter synthesis;
    AcidTimbre* owner;
    bool faulted;
};

struct AcidTimbre {
    AcidPitch pitch;
    EnvelopeState envelopes[SLATE_ENVELOPE_ROLE_FILTER + 1];
    SynthesisFilterPrepared lowpass;
    SynthesisFilterControls modulated_synthesis;
    float cutoff_modulation;
    BlockRamp waveform_blend;
    const PreparedSoundControls* sound;
    AcidVoice* voice;
    uint32_t phase;
    uint32_t phase_increment;
    uint32_t last_phase_frame;
    RowLevel saw_rows = row_level_unheld;
    uint32_t row_target;
    ModulationRuntime modulation;
    const ModulationProgram* modulation_program;
    float pitch_bend;
    ModulationControllers controllers;
    float note_velocity;
    AmplifierGain amp_gain;
    uint8_t waveform;
    bool phase_initialized;
    bool waveform_transition;
    bool accented;
};

struct AcidScratch {
    uint32_t increments[SLATE_AUDIO_BLOCK_FRAMES];
    float mono[SLATE_AUDIO_BLOCK_FRAMES];
};

namespace acid_engine {
EngineOpStatus initialize_timbre(void*, const PreparedControls&, void*);
EngineOpStatus reset_timbre(void*, void*);
EngineOpStatus initialize_voice(void*, void*, const VoiceInitializationContext&,
                                const EngineBlockContext&, void*);
EngineOpStatus reset_voice(void*, void*, void*);
void set_accent_latch(void*, bool);
EngineOpStatus apply_note_action(void*, void*, const EngineNoteAction&,
                                 const EngineBlockContext&, void*);
EngineOpStatus prepare_block(void*, const PreparedControls&, uint16_t, void*);
const float* render_voice_block(void*, void*, uint16_t,
                                const EngineBlockContext&, void*);
VoiceLifecycle query_voice_lifecycle(const void*);
}

struct AcidEngine : EngineDeclaration<EngineId::acid, AcidVoice, AcidTimbre, AcidScratch, AcidSoundControls> {
    inline static constexpr EngineCapabilities capabilities{true, true};
    inline static constexpr EngineRuntimeOps operations{
        acid_engine::initialize_timbre, acid_engine::reset_timbre,
        acid_engine::initialize_voice, acid_engine::reset_voice, acid_engine::set_accent_latch,
        acid_engine::apply_note_action, acid_engine::prepare_block,
        acid_engine::render_voice_block, acid_engine::query_voice_lifecycle,
        prepare_acid_controls, nullptr, timbre_modulation_level<AcidTimbre>,
        advance_timbre_idle_modulation<AcidTimbre>};
    inline static constexpr const slate_engine_parameter_layout* parameter_layout =
        generated_parameter_layout_for_engine(id);
};

static_assert(sizeof(AcidScratch) == acid_scratch_bytes, "bounded Acid workspace");
static_assert(std::is_trivially_copyable<AcidTimbre>::value &&
              std::is_trivially_copyable<AcidVoice>::value &&
              std::is_trivially_copyable<AcidScratch>::value, "explicit Acid state lifetime");
}
#endif
