/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "sub_engine.h"
#include "engine_modulation.h"
#if defined(SLATE_TIMING)
#include "timing_profile.h"
#endif

namespace slate {
bool SubArticulation::initialize_voice(SubTimbre& timbre, SubVoice& voice,
                                       const VoiceInitializationContext& identity) {
    return voice.source.initialize(identity, sub_prepared(*timbre.sound));
}

bool SubArticulation::apply_source(SubTimbre& timbre, const EngineBlockContext& block) {
    constexpr uint8_t saw_lane = 0;
    constexpr uint8_t pulse_lane = 1;
    constexpr uint8_t sub_lane_index = 2;
    constexpr uint8_t noise_lane = 3;
    float level_targets[sub_source_lane_count]{};
    sub_prepared(*timbre.sound).copy_level_targets(level_targets);
    float width_target = sub_prepared(*timbre.sound).width_target();
    const auto& values = timbre.modulation.values;
#pragma GCC unroll 1
    for (uint32_t pending = values.present; pending != 0; pending &= pending - 1) {
        const uint32_t index = static_cast<uint32_t>(__builtin_ctz(pending));
        const float value = values.native_values[index];
        switch (values.parameters[index]) {
        case SLATE_PARAMETER_ENGINE_SUB_OSC_SAW_LEVEL: level_targets[saw_lane] = value; break;
        case SLATE_PARAMETER_ENGINE_SUB_OSC_PULSE_LEVEL: level_targets[pulse_lane] = value; break;
        case SLATE_PARAMETER_ENGINE_SUB_OSC_SUB_LEVEL: level_targets[sub_lane_index] = value; break;
        case SLATE_PARAMETER_ENGINE_SUB_OSC_NOISE_LEVEL: level_targets[noise_lane] = value; break;
        case SLATE_PARAMETER_ENGINE_SUB_OSC_PULSE_WIDTH: width_target = value; break;
        default: break;
        }
    }
    if (!timbre.source_controls_initialized) {
        timbre.modulated_source = sub_prepared(*timbre.sound);
        timbre.source_controls_initialized = true;
    }
    if (!timbre.modulated_source.modulate_levels(sub_prepared(*timbre.sound), level_targets,
                                                 block.frame_offset)) return false;
    if (!timbre.modulated_source.modulate_width(sub_prepared(*timbre.sound), width_target,
                                                block.frame_offset)) return false;
    timbre.pwm_active = width_target != sub_prepared(*timbre.sound).width_target() ||
        timbre.modulated_source.width_transitioning();
    return true;
}

bool SubArticulation::begin_block(SubTimbre& timbre, const PreparedControls&) {
    if (timbre.source_controls_initialized) timbre.modulated_source.settle_block();
    return true;
}

bool SubArticulation::render_source(SubTimbre& timbre, SubVoice& voice, SubScratch& scratch, uint16_t frames,
                                    const EngineBlockContext& block) {
    const uint32_t target = timbre.pitch.target_increment();
    const RowHint hint{timbre.pitch.block_peak_increment(), block.frame_offset == 0 || target != timbre.row_target};
    timbre.row_target = target;
    PhaseIncrementSpan pitch_span{};
    {
#if defined(SLATE_TIMING)
        ProfileProbe probe(ProfileDspOperation::pitch_span, frames);
#endif
        if (!timbre.pitch.prepare_span(pitch_span, frames, block)) return false;
#if defined(SLATE_TIMING)
        ProfileProbe source_probe(ProfileDspOperation::source_prepare, frames);
#endif
        if (!timbre.modulated_source.prepare_span(pitch_span, frames, block, scratch.source)) return false;
    }
#if defined(SLATE_TIMING)
    ProfileProbe probe(ProfileDspOperation::source, frames);
#endif
    return voice.source.render(scratch.source, pitch_span, hint, scratch.mono, &scratch.direct);
}

template struct ArticulatedEngine<SubArticulation>;
}
