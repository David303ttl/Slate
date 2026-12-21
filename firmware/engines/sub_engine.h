/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_SUB_ENGINE_H
#define SLATE_SUB_ENGINE_H

#include "articulated_engine.h"
#include "synthesis_kernel.h"
#include "sub_source.h"
#include "sub_controls.h"
#include "velocity_response.h"

namespace slate {
struct SubTimbre;
struct SubVoice : ArticulatedVoice<SubTimbre> {
    SubSource source;
};
struct SubTimbre : ArticulatedTimbreBase<SubVoice> {
    ArticulatedPitch pitch;
    SubSourceControls modulated_source;
    bool pwm_active;
    bool source_controls_initialized;
    uint32_t row_target;
};
struct SubScratch {
    SubSourceSpan source;
    float mono[SLATE_AUDIO_BLOCK_FRAMES];
    DirectLane direct;
};

struct SubArticulation : ArticulationDefaults<SubTimbre> {
    using Timbre = SubTimbre;
    using Voice = SubVoice;
    using Scratch = SubScratch;
    static constexpr EngineId id = EngineId::subtractive;
    static constexpr uint16_t portamento_parameter = SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_PORTAMENTO_TIME;
    static bool initialize_voice(SubTimbre&, SubVoice&, const VoiceInitializationContext&);
    static void reset_source(SubTimbre&) {}
    static bool apply_source(SubTimbre&, const EngineBlockContext&);
    static bool retarget_source(SubTimbre&, const EngineBlockContext&) { return true; }
    static void trigger(SubTimbre&, EnvelopeActionKind, const ModulationValues&) {}
    static bool admit(const PreparedControls&) { return true; }
    static void sound_changed(SubTimbre&, const PreparedControls&) {}
    static bool begin_block(SubTimbre&, const PreparedControls&);
    static bool render_source(SubTimbre&, SubVoice&, SubScratch&, uint16_t, const EngineBlockContext&);
    static bool transitioning(const SubTimbre&, const SubVoice& voice) { return voice.source.transitioning(); }
    static const float* direct_lane(const SubScratch& scratch) {
        return scratch.direct.active ? scratch.direct.samples : nullptr;
    }
};
using SubLifecycle = ArticulatedEngine<SubArticulation>;
extern template struct ArticulatedEngine<SubArticulation>;

struct SubEngine : EngineDeclaration<EngineId::subtractive, SubVoice, SubTimbre, SubScratch, SubSourceControls> {
    inline static constexpr EngineCapabilities capabilities{
        true, true};
    inline static constexpr EngineRuntimeOps operations =
        SubLifecycle::runtime_ops(prepare_sub_controls, nullptr, settle_sub_controls);
    inline static constexpr const slate_engine_parameter_layout* parameter_layout =
        generated_parameter_layout_for_engine(id);
};
}
#endif
