/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_WAVETABLE_ENGINE_H
#define SLATE_WAVETABLE_ENGINE_H

#include "articulated_engine.h"
#include "articulated_pitch.h"
#include "synthesis_kernel.h"
#include "wavetable_source.h"
#include "velocity_response.h"

namespace slate {
template<class Sound> auto& wavetable_prepared(Sound& sound) { return engine_controls<WavetableSoundControls>(sound); }
inline WavetableBank* wavetable_prepared_bank(PreparedSoundControls& sound, uint8_t slot) {
    return &wavetable_prepared(sound).source.oscillators[slot].bank;
}
inline constexpr EngineBankFields wavetable_bank_fields{wavetable_oscillator_count, true,
    {SLATE_PARAMETER_ENGINE_WT_OSC1_BANK, SLATE_PARAMETER_ENGINE_WT_OSC2_BANK},
    {SLATE_PARAMETER_ENGINE_WT_OSC1_FRAME, SLATE_PARAMETER_ENGINE_WT_OSC2_FRAME},
    {SLATE_ENGINE_PARAMETER_WAVETABLE_ENGINE_WT_OSC1_BANK, SLATE_ENGINE_PARAMETER_WAVETABLE_ENGINE_WT_OSC2_BANK},
    {SLATE_ENGINE_PARAMETER_WAVETABLE_ENGINE_WT_OSC1_FRAME, SLATE_ENGINE_PARAMETER_WAVETABLE_ENGINE_WT_OSC2_FRAME},
    {no_bank_selector, no_bank_selector}, no_selector_choice, wavetable_prepared_bank};

struct WavetableTimbre;
using WavetableVoice = ArticulatedVoice<WavetableTimbre>;

struct WavetableTimbre : ArticulatedTimbreBase<WavetableVoice> {
    ArticulatedPitch pitch;
    uint32_t row_target;
    WavetableSource source;
    WavetableSourceValues modulated_source_values;
    WavetableSourceActivity source_activity;
    float oscillator_pitch_ratio[wavetable_oscillator_count];
    uint8_t fm_ratio_mode;
};

struct WavetableScratch {
    WavetablePhaseFrame tuned[SLATE_AUDIO_BLOCK_FRAMES];
    WavetableSourceScratch source;
    float mono[SLATE_AUDIO_BLOCK_FRAMES];
    DirectLane direct;
};

struct WavetableArticulation : ArticulationDefaults<WavetableTimbre> {
    using Timbre = WavetableTimbre;
    using Voice = WavetableVoice;
    using Scratch = WavetableScratch;
    static constexpr EngineId id = EngineId::wavetable;
    static constexpr uint16_t portamento_parameter = SLATE_PARAMETER_ENGINE_WT_ARTICULATION_PORTAMENTO_TIME;
    static bool initialize_voice(WavetableTimbre&, WavetableVoice&, const VoiceInitializationContext&) {
        return true;
    }
    static void reset_source(WavetableTimbre&) {}
    static bool apply_source(WavetableTimbre&, const EngineBlockContext&);
    static bool retarget_source(WavetableTimbre& timbre, const EngineBlockContext& block) {
        return timbre.source.retarget_block(timbre.modulated_source_values, block.frame_offset);
    }
    static void trigger(WavetableTimbre&, EnvelopeActionKind, const ModulationValues&);
    static bool admit(const PreparedControls&);
    static void sound_changed(WavetableTimbre&, const PreparedControls&);
    static bool begin_block(WavetableTimbre&, const PreparedControls&);
    static bool render_source(WavetableTimbre&, WavetableVoice&, WavetableScratch&, uint16_t,
                              const EngineBlockContext&);
    static bool transitioning(const WavetableTimbre& timbre, const WavetableVoice&) {
        return timbre.source.transitioning();
    }
    static const float* direct_lane(const WavetableScratch& scratch) {
        return scratch.direct.active ? scratch.direct.samples : nullptr;
    }
};
using WavetableLifecycle = ArticulatedEngine<WavetableArticulation>;
extern template struct ArticulatedEngine<WavetableArticulation>;

namespace wavetable_engine {
bool prepare_controls(const PreparedControls&, const PreparedControls*, const ParameterDelta*,
                      PreparedSoundControls&);
bool bank_transition_active(const void*, uint8_t oscillator);
}

struct WavetableEngine : EngineDeclaration<EngineId::wavetable, WavetableVoice, WavetableTimbre, WavetableScratch, WavetableSoundControls> {
    inline static constexpr EngineCapabilities capabilities{true, true};
    inline static constexpr EngineRuntimeOps operations =
        WavetableLifecycle::runtime_ops(wavetable_engine::prepare_controls, wavetable_engine::bank_transition_active);
    inline static constexpr const slate_engine_parameter_layout* parameter_layout =
        generated_parameter_layout_for_engine(id);
    inline static constexpr const EngineBankFields* banks = &wavetable_bank_fields;
};
}
#endif
