/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_FM_ENGINE_H
#define SLATE_FM_ENGINE_H

#include "articulated_engine.h"
#include "articulated_pitch.h"
#include "fm_source.h"
#include "synthesis_kernel.h"
#include "velocity_response.h"

namespace slate {
template<class Sound> auto& fm_prepared(Sound& sound) { return engine_controls<FmSoundControls>(sound); }
inline WavetableBank* fm_prepared_bank(PreparedSoundControls& sound, uint8_t slot) {
    return &fm_prepared(sound).banks[slot];
}
inline constexpr EngineBankFields fm_bank_fields{fm_operator_count, false,
    {SLATE_PARAMETER_ENGINE_FM_OP1_BANK, SLATE_PARAMETER_ENGINE_FM_OP2_BANK,
     SLATE_PARAMETER_ENGINE_FM_OP3_BANK, SLATE_PARAMETER_ENGINE_FM_OP4_BANK},
    {SLATE_PARAMETER_ENGINE_FM_OP1_FRAME, SLATE_PARAMETER_ENGINE_FM_OP2_FRAME,
     SLATE_PARAMETER_ENGINE_FM_OP3_FRAME, SLATE_PARAMETER_ENGINE_FM_OP4_FRAME},
    {SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP1_BANK, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP2_BANK,
     SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP3_BANK, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP4_BANK},
    {SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP1_FRAME, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP2_FRAME,
     SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP3_FRAME, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP4_FRAME},
    {SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP1_WAVEFORM, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP2_WAVEFORM,
     SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP3_WAVEFORM, SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP4_WAVEFORM},
    SLATE_PARAMETER_ENGINE_FM_OP1_WAVEFORM_WT, fm_prepared_bank};

struct FmTimbre;
using FmVoice = ArticulatedVoice<FmTimbre>;

struct FmTimbre : ArticulatedTimbreBase<FmVoice> {
    ArticulatedPitch pitch;
    FmSource source;
    OperatorEnvelope operators[fm_operator_count];
    uint32_t pitch_elapsed[fm_operator_count];
    float rate_scale[fm_operator_count] = {1, 1, 1, 1};
    uint32_t row_target;
    FmSourceValues modulated_source;
};

struct FmScratch {
    FmSourceScratch source;
    float root[SLATE_AUDIO_BLOCK_FRAMES];
    float operator_root[fm_operator_count][SLATE_AUDIO_BLOCK_FRAMES];
    float mono[SLATE_AUDIO_BLOCK_FRAMES];
};

struct FmArticulation : ArticulationDefaults<FmTimbre> {
    using Timbre = FmTimbre;
    using Voice = FmVoice;
    using Scratch = FmScratch;
    static constexpr EngineId id = EngineId::fm;
    static constexpr uint16_t portamento_parameter = SLATE_PARAMETER_ENGINE_FM_ARTICULATION_PORTAMENTO_TIME;
    static bool initialize_voice(FmTimbre&, FmVoice&, const VoiceInitializationContext&) { return true; }
    static void reset_source(FmTimbre&);
    static bool apply_source(FmTimbre&, const EngineBlockContext&);
    static bool retarget_source(FmTimbre&, const EngineBlockContext&) { return true; }
    static void trigger(FmTimbre&, EnvelopeActionKind, const ModulationValues&);
    static bool admit(const PreparedControls& input) { return input.sound != nullptr; }
    static void sound_changed(FmTimbre&, const PreparedControls&) {}
    static bool begin_block(FmTimbre&, const PreparedControls&) { return true; }
    static bool render_source(FmTimbre&, FmVoice&, FmScratch&, uint16_t, const EngineBlockContext&);
    static bool transitioning(const FmTimbre&, const FmVoice&) { return false; }
    /* The AMP role stays open while an operator with output level still sounds or holds a release level. */
    static bool sustains_amplifier(const FmTimbre&);
    static const float* direct_lane(const FmScratch&) { return nullptr; }
};
using FmLifecycle = ArticulatedEngine<FmArticulation>;
extern template struct ArticulatedEngine<FmArticulation>;

namespace fm_engine {
bool prepare_controls(const PreparedControls&, const PreparedControls*, const ParameterDelta*,
                      PreparedSoundControls&);
}

struct FmEngine : EngineDeclaration<EngineId::fm, FmVoice, FmTimbre, FmScratch, FmSoundControls> {
    inline static constexpr EngineCapabilities capabilities{true, true};
    inline static constexpr EngineRuntimeOps operations =
        FmLifecycle::runtime_ops(fm_engine::prepare_controls);
    inline static constexpr const slate_engine_parameter_layout* parameter_layout =
        generated_parameter_layout_for_engine(id);
    inline static constexpr const EngineBankFields* banks = &fm_bank_fields;
};
}
#endif
