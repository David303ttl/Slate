/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_KICK_ENGINE_H
#define SLATE_KICK_ENGINE_H

#include "articulated_engine.h"
#include "direct_route.h"
#include "kick_source.h"
#include "velocity_response.h"

namespace slate::kick {
constexpr float silence_threshold = 0.000001f;
enum class SoloLayer : uint8_t { off = 0, body = 1, punch = 2, click = 3, count = 3 };
struct Controls {
    Entry entry;
    Live live;
    FallingCurve body_curve, punch_curve;
    float tone, q, click_decay, accent_click, accent_shape;
    float note_hz, frequency_hz, slide_response;
    uint32_t slide_frames;
    int32_t mode, transpose;
};

struct Pitch {
    const Controls* controls;
    ResolvedPitch key;
    float bend, offset, target;
    ExponentialSlide slide;
    int32_t mode;
    bool held;

    void reset_articulation() { held = false; slide.reset(); }
    bool gate() const { return held; }
    const ResolvedPitch& resolved_pitch() const { return key; }
    float tracking() const { return mode == SLATE_PARAMETER_ENGINE_KICK_TUNING_MODE_KEYS ? key.key_norm : 0; }
    void stage_modulation_pitch(float value) { offset = value; }
    void set_modulation_pitch(float value, const EngineBlockContext&) { stage_modulation_pitch(value); }
    bool admits_validated(const EngineNoteAction&, const EngineBlockContext& block) const {
        return controls && block.frame_offset < block.frames && block.frames <= SLATE_AUDIO_BLOCK_FRAMES;
    }
    EngineOpStatus prepare_block(const PreparedControls&, uint16_t);
    EngineOpStatus apply_admitted_action(const EngineNoteAction&, const EngineBlockContext&, EnvelopeActionKind&, float);
    float base() const;
    float frequency() const;
    float advance(uint16_t frames);
};

struct Timbre;
using Voice = ArticulatedVoice<Timbre>;
struct Timbre : ArticulatedTimbreBase<Voice> {
    Pitch pitch;
    Generator source;
    uint8_t solo_layer;
};
struct Scratch {
    float mono[SLATE_AUDIO_BLOCK_FRAMES];
    DirectLane direct;
    float frequency[SLATE_AUDIO_BLOCK_FRAMES];
    Workspace source;
};

struct KickArticulation : ArticulationDefaults<Timbre> {
    using Timbre = kick::Timbre;
    using Voice = kick::Voice;
    using Scratch = kick::Scratch;
    static constexpr EngineId id = EngineId::kick;
    static constexpr DirectLaneLaw direct_law = DirectLaneLaw::saturated;
    static constexpr uint16_t portamento_parameter = SLATE_PARAMETER_ENGINE_KICK_SLIDE_TIME;
    static bool initialize_voice(Timbre&, Voice&, const VoiceInitializationContext&) { return true; }
    static void reset_source(Timbre& t) { t.source.reset(); }
    static bool apply_source(Timbre&, const EngineBlockContext&);
    static bool retarget_source(Timbre&, const EngineBlockContext&) { return true; }
    static void trigger(Timbre&, EnvelopeActionKind, const ModulationValues&);
    static bool admit(const PreparedControls& input) { return input.sound != nullptr; }
    static void sound_changed(Timbre&, const PreparedControls&) {}
    static bool begin_block(Timbre& t, const PreparedControls& input) {
        if (t.solo_layer != input.solo_layer) {
            t.solo_layer = input.solo_layer;
            t.modulation.reapply = true;
        }
        return true;
    }
    static bool render_source(Timbre&, Voice&, Scratch&, uint16_t, const EngineBlockContext&);
    static const float* direct_lane(const Scratch& scratch) {
        return scratch.direct.active ? scratch.direct.samples : nullptr;
    }
    /* Only a Slide from an open gate continues a hit. */
    static EnvelopeActionKind anticipate(const Timbre& t, const EngineNoteAction& action) {
        const auto kind = anticipated_action(t, action);
        return note_entry_action(kind) && kind != EnvelopeActionKind::slide ? EnvelopeActionKind::trigger : kind;
    }
    static float filter_key(const Timbre& t) { return t.pitch.tracking(); }
    static bool transitioning(const Timbre& t, const Voice&) { return t.source.sounding; }
    static bool sustains_amplifier(const Timbre& t) {
        return t.source.sounding || (t.voice && (!t.voice->utility.quiet(silence_threshold) ||
                                                !t.voice->synthesis.quiet(silence_threshold)));
    }
};
bool prepare_controls(const PreparedControls&, const PreparedControls*, const ParameterDelta*, PreparedSoundControls&);
}

namespace slate {
using KickLifecycle = ArticulatedEngine<kick::KickArticulation>;
extern template struct ArticulatedEngine<kick::KickArticulation>;
struct KickEngine : EngineDeclaration<EngineId::kick, kick::Voice, kick::Timbre, kick::Scratch, kick::Controls> {
    inline static constexpr EngineCapabilities capabilities{true, true, true, static_cast<uint8_t>(kick::SoloLayer::count)};
    inline static constexpr EngineRuntimeOps operations =
        KickLifecycle::runtime_ops(kick::prepare_controls);
    inline static constexpr const slate_engine_parameter_layout* parameter_layout =
        generated_parameter_layout_for_engine(id);
};
}
#endif
