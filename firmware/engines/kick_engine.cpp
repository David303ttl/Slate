/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "kick_engine.h"
#include "shared_pitch.h"

namespace slate {
template struct ArticulatedEngine<kick::KickArticulation>;
}

namespace slate::kick {
namespace {
/* Hit values of the live fields. A decay that its envelope already captured keeps the authored segment. */
template<bool triggering>
Live effective(const Timbre& t, const ModulationValues& values, bool body_pending, bool punch_pending,
               Entry* entry = nullptr) {
    const auto& controls = *t.pitch.controls;
    auto live = controls.live;
    auto& levels = live.levels;
    float tone = controls.tone, decay = controls.click_decay;
    bool retune = false;
    bool sweep_depth_changed = false;
    bool sweep_timing_changed = false;
    for (uint32_t pending = values.present; pending; pending &= pending - 1) {
        const auto i = static_cast<uint32_t>(__builtin_ctz(pending));
        const auto value = values.native_values[i];
        switch (values.parameters[i]) {
        case SLATE_PARAMETER_ENGINE_KICK_BODY_LEVEL: levels.body = value; break;
        case SLATE_PARAMETER_ENGINE_KICK_PUNCH_LEVEL: levels.punch = value; break;
        case SLATE_PARAMETER_ENGINE_KICK_CLICK_LEVEL: levels.click = value; break;
        case SLATE_PARAMETER_ENGINE_KICK_BODY_HARMONICS: levels.harmonics = value; break;
        case SLATE_PARAMETER_ENGINE_KICK_PUNCH_SHAPE: levels.shape = value; break;
        case SLATE_PARAMETER_ENGINE_KICK_BODY_DECAY:
            if (body_pending) live.body_decay = Segment::prepare(intervals(value), controls.body_curve);
            break;
        case SLATE_PARAMETER_ENGINE_KICK_PUNCH_DECAY:
            if (punch_pending) live.punch_decay = Segment::prepare(intervals(value), controls.punch_curve);
            break;
        default:
            if constexpr (triggering) {
                switch (values.parameters[i]) {
                case SLATE_PARAMETER_ENGINE_KICK_SWEEP_DROP: entry->drop = intervals(value); sweep_timing_changed = true; break;
                case SLATE_PARAMETER_ENGINE_KICK_SWEEP_SETTLE: entry->settle = intervals(value); sweep_timing_changed = true; break;
                case SLATE_PARAMETER_ENGINE_KICK_SWEEP_DEPTH: entry->depth_st = value; sweep_depth_changed = true; break;
                case SLATE_PARAMETER_ENGINE_KICK_CLICK_BALANCE: entry->balance = value; break;
                case SLATE_PARAMETER_ENGINE_KICK_CLICK_FALL: entry->fall = value; break;
                case SLATE_PARAMETER_ENGINE_KICK_CLICK_TONE: tone = value; retune = true; break;
                case SLATE_PARAMETER_ENGINE_KICK_CLICK_DECAY: decay = value; retune = true; break;
                }
            }
        }
    }
    if constexpr (triggering) {
        if (retune) entry->tone = ClickTone::prepare(tone, controls.q, decay);
        if (sweep_timing_changed || (sweep_depth_changed && controls.entry.depth_st == 0)) {
            entry->sweep = PreparedSweep::prepare(entry->depth_st, entry->knee, entry->curve,
                                                  entry->drop, entry->settle);
        } else if (sweep_depth_changed) {
            entry->sweep = PreparedSweep::with_depth(controls.entry.sweep, entry->depth_st, entry->knee,
                                                     entry->curve);
        }
    }
    if (t.accented) {
        levels.shape = std::min(unity_limit, levels.shape + controls.accent_shape);
        levels.click = std::min(unity_limit, levels.click * (1 + controls.accent_click));
    }
    if (t.solo_layer != static_cast<uint8_t>(SoloLayer::off)) {
        if (t.solo_layer != static_cast<uint8_t>(SoloLayer::body)) levels.body = 0;
        if (t.solo_layer != static_cast<uint8_t>(SoloLayer::punch)) levels.punch = 0;
        if (t.solo_layer != static_cast<uint8_t>(SoloLayer::click)) levels.click = 0;
    }
    return live;
}

void update_hit(Timbre& t, const ModulationValues& values) {
    auto& hit = t.source.active;
    if (t.source.sounding) hit.update(effective<false>(t, values, hit.body.pending_decay, hit.punch.pending_decay));
}
}

bool prepare_controls(const PreparedControls& input, const PreparedControls* cached, const ParameterDelta* delta,
                      PreparedSoundControls& output) {
    if (!input.compatible_with(EngineId::kick)) return false;
    if (cached == nullptr) delta = nullptr;
    if (engine_filter_changed(delta) && (!output.utility.prepare_controls(input) ||
        !output.neutral_lowpass.prepare_controls(input, output.synthesis))) return false;
    output.pitch = {};
    auto& c = engine_controls<Controls>(output);
    if (!engine_source_changed(input, delta)) {
        if (output.engine_generation != cached->sound->engine_generation) c = engine_controls<Controls>(*cached->sound);
        return true;
    }
    const auto* v = input.values;
    if (delta != nullptr && output.engine_generation != cached->sound->engine_generation)
        c = engine_controls<Controls>(*cached->sound);
    const auto changed = [delta](uint32_t parameter) { return delta == nullptr || delta->contains(parameter); };
    if (changed(SLATE_PARAMETER_ENGINE_KICK_CLICK_TONE))
        c.tone = v[SLATE_ENGINE_PARAMETER_KICK_ENGINE_KICK_CLICK_TONE].continuous;
    if (changed(SLATE_PARAMETER_ENGINE_KICK_CLICK_Q))
        c.q = v[SLATE_ENGINE_PARAMETER_KICK_ENGINE_KICK_CLICK_Q].continuous;
    if (changed(SLATE_PARAMETER_ENGINE_KICK_CLICK_DECAY))
        c.click_decay = v[SLATE_ENGINE_PARAMETER_KICK_ENGINE_KICK_CLICK_DECAY].continuous;
    if (changed(SLATE_PARAMETER_ENGINE_KICK_ACCENT_CLICK))
        c.accent_click = v[SLATE_ENGINE_PARAMETER_KICK_ENGINE_KICK_ACCENT_CLICK].continuous;
    if (changed(SLATE_PARAMETER_ENGINE_KICK_ACCENT_SHAPE))
        c.accent_shape = v[SLATE_ENGINE_PARAMETER_KICK_ENGINE_KICK_ACCENT_SHAPE].continuous;
    if (changed(SLATE_PARAMETER_ENGINE_KICK_TUNING_MODE))
        c.mode = v[SLATE_ENGINE_PARAMETER_KICK_ENGINE_KICK_TUNING_MODE].discrete;
    if (changed(SLATE_PARAMETER_ENGINE_KICK_TRANSPOSE))
        c.transpose = v[SLATE_ENGINE_PARAMETER_KICK_ENGINE_KICK_TRANSPOSE].discrete;
    if (changed(SLATE_PARAMETER_ENGINE_KICK_TUNE_NOTE))
        c.note_hz = SharedPitchService::from_key(static_cast<uint8_t>(v[SLATE_ENGINE_PARAMETER_KICK_ENGINE_KICK_TUNE_NOTE].discrete)).reference_hz;
    if (changed(SLATE_PARAMETER_ENGINE_KICK_TUNE_FREQUENCY))
        c.frequency_hz = v[SLATE_ENGINE_PARAMETER_KICK_ENGINE_KICK_TUNE_FREQUENCY].continuous;
    if (changed(SLATE_PARAMETER_ENGINE_KICK_SLIDE_TIME)) {
        c.slide_frames = intervals(v[SLATE_ENGINE_PARAMETER_KICK_ENGINE_KICK_SLIDE_TIME].continuous);
        c.slide_response = slide_response_for_frames(c.slide_frames);
    }
    auto& e = c.entry;
    if (changed(SLATE_PARAMETER_ENGINE_KICK_CLICK_TONE) || changed(SLATE_PARAMETER_ENGINE_KICK_CLICK_Q) ||
        changed(SLATE_PARAMETER_ENGINE_KICK_CLICK_DECAY))
        e.tone = ClickTone::prepare(c.tone, c.q, c.click_decay);
    if (changed(SLATE_PARAMETER_ENGINE_KICK_CLICK_BEATER))
        e.beater = static_cast<Beater>(v[SLATE_ENGINE_PARAMETER_KICK_ENGINE_KICK_CLICK_BEATER].discrete);
    if (changed(SLATE_PARAMETER_ENGINE_KICK_CLICK_NOISE))
        e.vary = v[SLATE_ENGINE_PARAMETER_KICK_ENGINE_KICK_CLICK_NOISE].discrete == SLATE_PARAMETER_ENGINE_KICK_CLICK_NOISE_VARY;
    if (changed(SLATE_PARAMETER_ENGINE_KICK_CLICK_FALL))
        e.fall = v[SLATE_ENGINE_PARAMETER_KICK_ENGINE_KICK_CLICK_FALL].continuous;
    if (changed(SLATE_PARAMETER_ENGINE_KICK_CLICK_BALANCE))
        e.balance = v[SLATE_ENGINE_PARAMETER_KICK_ENGINE_KICK_CLICK_BALANCE].continuous;
    if (changed(SLATE_PARAMETER_ENGINE_KICK_CLICK_DELAY))
        e.delay = intervals(v[SLATE_ENGINE_PARAMETER_KICK_ENGINE_KICK_CLICK_DELAY].continuous);
    if (changed(SLATE_PARAMETER_ENGINE_KICK_BODY_PHASE_ALIGN))
        e.align = v[SLATE_ENGINE_PARAMETER_KICK_ENGINE_KICK_BODY_PHASE_ALIGN].discrete == SLATE_PARAMETER_ENGINE_KICK_BODY_PHASE_ALIGN_ON;
    if (changed(SLATE_PARAMETER_ENGINE_KICK_BODY_WAVE))
        e.body_triangle = v[SLATE_ENGINE_PARAMETER_KICK_ENGINE_KICK_BODY_WAVE].discrete == SLATE_PARAMETER_ENGINE_KICK_BODY_WAVE_TRI;
    if (changed(SLATE_PARAMETER_ENGINE_KICK_PUNCH_WAVE))
        e.punch_triangle = v[SLATE_ENGINE_PARAMETER_KICK_ENGINE_KICK_PUNCH_WAVE].discrete == SLATE_PARAMETER_ENGINE_KICK_PUNCH_WAVE_TRI;
    if (changed(SLATE_PARAMETER_ENGINE_KICK_BODY_ATTACK))
        e.attack_body = intervals(v[SLATE_ENGINE_PARAMETER_KICK_ENGINE_KICK_BODY_ATTACK].continuous);
    if (changed(SLATE_PARAMETER_ENGINE_KICK_PUNCH_ATTACK))
        e.attack_punch = intervals(v[SLATE_ENGINE_PARAMETER_KICK_ENGINE_KICK_PUNCH_ATTACK].continuous);
    if (changed(SLATE_PARAMETER_ENGINE_KICK_PUNCH_START_PHASE))
        e.phase_degrees = static_cast<float>(v[SLATE_ENGINE_PARAMETER_KICK_ENGINE_KICK_PUNCH_START_PHASE].discrete);
    const bool sweep_changed = changed(SLATE_PARAMETER_ENGINE_KICK_SWEEP_DEPTH) ||
        changed(SLATE_PARAMETER_ENGINE_KICK_SWEEP_KNEE) || changed(SLATE_PARAMETER_ENGINE_KICK_SWEEP_DROP) ||
        changed(SLATE_PARAMETER_ENGINE_KICK_SWEEP_SETTLE) || changed(SLATE_PARAMETER_ENGINE_KICK_SWEEP_CURVE);
    if (changed(SLATE_PARAMETER_ENGINE_KICK_SWEEP_DEPTH))
        e.depth_st = v[SLATE_ENGINE_PARAMETER_KICK_ENGINE_KICK_SWEEP_DEPTH].continuous;
    if (changed(SLATE_PARAMETER_ENGINE_KICK_SWEEP_KNEE))
        e.knee = v[SLATE_ENGINE_PARAMETER_KICK_ENGINE_KICK_SWEEP_KNEE].continuous;
    if (changed(SLATE_PARAMETER_ENGINE_KICK_SWEEP_DROP))
        e.drop = intervals(v[SLATE_ENGINE_PARAMETER_KICK_ENGINE_KICK_SWEEP_DROP].continuous);
    if (changed(SLATE_PARAMETER_ENGINE_KICK_SWEEP_SETTLE))
        e.settle = intervals(v[SLATE_ENGINE_PARAMETER_KICK_ENGINE_KICK_SWEEP_SETTLE].continuous);
    if (changed(SLATE_PARAMETER_ENGINE_KICK_SWEEP_CURVE))
        e.curve = FallingCurve::prepare(v[SLATE_ENGINE_PARAMETER_KICK_ENGINE_KICK_SWEEP_CURVE].continuous);
    if (sweep_changed) e.sweep = PreparedSweep::prepare(e.depth_st, e.knee, e.curve, e.drop, e.settle);
    const bool body_curve_changed = changed(SLATE_PARAMETER_ENGINE_KICK_BODY_DECAY_CURVE);
    if (body_curve_changed)
        c.body_curve = FallingCurve::prepare(v[SLATE_ENGINE_PARAMETER_KICK_ENGINE_KICK_BODY_DECAY_CURVE].continuous);
    const bool punch_curve_changed = changed(SLATE_PARAMETER_ENGINE_KICK_PUNCH_DECAY_CURVE);
    if (punch_curve_changed)
        c.punch_curve = FallingCurve::prepare(v[SLATE_ENGINE_PARAMETER_KICK_ENGINE_KICK_PUNCH_DECAY_CURVE].continuous);
    auto& live = c.live;
    if (body_curve_changed || changed(SLATE_PARAMETER_ENGINE_KICK_BODY_DECAY))
        live.body_decay = Segment::prepare(intervals(v[SLATE_ENGINE_PARAMETER_KICK_ENGINE_KICK_BODY_DECAY].continuous), c.body_curve);
    if (punch_curve_changed || changed(SLATE_PARAMETER_ENGINE_KICK_PUNCH_DECAY))
        live.punch_decay = Segment::prepare(intervals(v[SLATE_ENGINE_PARAMETER_KICK_ENGINE_KICK_PUNCH_DECAY].continuous), c.punch_curve);
    if (changed(SLATE_PARAMETER_ENGINE_KICK_BODY_HOLD))
        live.hold = intervals(v[SLATE_ENGINE_PARAMETER_KICK_ENGINE_KICK_BODY_HOLD].continuous);
    if (changed(SLATE_PARAMETER_ENGINE_KICK_BODY_HP_MODE) ||
        changed(SLATE_PARAMETER_ENGINE_KICK_BODY_HP_FREQUENCY) || changed(SLATE_PARAMETER_ENGINE_KICK_BODY_HP_RATIO)) {
        const auto mode = v[SLATE_ENGINE_PARAMETER_KICK_ENGINE_KICK_BODY_HP_MODE].discrete;
        live.cutoff = {
            mode == SLATE_PARAMETER_ENGINE_KICK_BODY_HP_MODE_FIXED ?
                v[SLATE_ENGINE_PARAMETER_KICK_ENGINE_KICK_BODY_HP_FREQUENCY].continuous : 0,
            mode == SLATE_PARAMETER_ENGINE_KICK_BODY_HP_MODE_TRACK ?
                v[SLATE_ENGINE_PARAMETER_KICK_ENGINE_KICK_BODY_HP_RATIO].continuous : 0};
    }
    if (changed(SLATE_PARAMETER_ENGINE_KICK_CLICK_HP))
        live.highpass = prepare_filter(filter_bilinear_g(v[SLATE_ENGINE_PARAMETER_KICK_ENGINE_KICK_CLICK_HP].continuous), filter_butterworth_damping);
    live.levels = {v[SLATE_ENGINE_PARAMETER_KICK_ENGINE_KICK_BODY_LEVEL].continuous, v[SLATE_ENGINE_PARAMETER_KICK_ENGINE_KICK_PUNCH_LEVEL].continuous, v[SLATE_ENGINE_PARAMETER_KICK_ENGINE_KICK_CLICK_LEVEL].continuous,
                   v[SLATE_ENGINE_PARAMETER_KICK_ENGINE_KICK_BODY_HARMONICS].continuous, v[SLATE_ENGINE_PARAMETER_KICK_ENGINE_KICK_PUNCH_SHAPE].continuous};
    live.direct = v[SLATE_ENGINE_PARAMETER_KICK_ENGINE_KICK_BODY_DIRECT].discrete == SLATE_PARAMETER_ENGINE_KICK_BODY_DIRECT_ON;
    return true;
}

float Pitch::base() const {
    if (mode == SLATE_PARAMETER_ENGINE_KICK_TUNING_MODE_NOTE) return controls->note_hz;
    if (mode == SLATE_PARAMETER_ENGINE_KICK_TUNING_MODE_HZ) return controls->frequency_hz;
    const auto transposed = std::clamp<int32_t>(key.key + controls->transpose, midi_key_min, midi_key_max);
    return SharedPitchService::from_key(static_cast<uint8_t>(transposed)).reference_hz;
}

float Pitch::frequency() const {
    return target * pitch_ratio_for_semitones(offset + bend - slide.residual);
}

float Pitch::advance(uint16_t frames) {
    slide.advance(frames);
    return frequency();
}

EngineOpStatus Pitch::prepare_block(const PreparedControls& input, uint16_t frames) {
    if (!frames || frames > SLATE_AUDIO_BLOCK_FRAMES) return EngineOpStatus::rejected;
    controls = &engine_controls<Controls>(*input.sound);
    bend = input.pitch_bend * pitch_bend_range_semitones;
    target = base();
    return EngineOpStatus::applied;
}

EngineOpStatus Pitch::apply_admitted_action(const EngineNoteAction& action, const EngineBlockContext&,
                                           EnvelopeActionKind& kind, float) {
    if (!pitch_action(action)) {
        const bool tie = action.kind == EngineActionKind::step && action.step_kind == StepKind::tie;
        kind = tie ? EnvelopeActionKind::tie : EnvelopeActionKind::release;
        if (!tie) held = false;
        return EngineOpStatus::applied;
    }
    key = action.pitch;
    held = true;
    if (kind == EnvelopeActionKind::slide) {
        if (mode == SLATE_PARAMETER_ENGINE_KICK_TUNING_MODE_KEYS) {
            const float next = base();
            slide.start(slide.residual + semitones_per_octave * octave_count(next / target),
                        controls->slide_frames, controls->slide_response);
            target = next;
        }
    } else {
        mode = controls->mode;
        target = base();
        slide.reset();
        kind = EnvelopeActionKind::trigger;
    }
    return EngineOpStatus::applied;
}

void KickArticulation::trigger(Timbre& t, EnvelopeActionKind action, const ModulationValues& values) {
    if (action == EnvelopeActionKind::slide) {
        update_hit(t, values);
        if (!t.pitch.slide.active()) t.source.active.hz = t.pitch.frequency();
        return;
    }
    if (action != EnvelopeActionKind::trigger) return;
    auto entry = t.pitch.controls->entry;
    const auto live = effective<true>(t, values, true, true, &entry);
    t.source.trigger(entry, live, t.pitch.frequency());
}

bool KickArticulation::apply_source(Timbre& t, const EngineBlockContext&) {
    if (!t.source.entering()) update_hit(t, t.modulation.values);
    return true;
}

bool KickArticulation::render_source(Timbre& t, Voice&, Scratch& scratch, uint16_t frames, const EngineBlockContext&) {
    bool moving = false;
    {
#if defined(SLATE_TIMING)
        ProfileProbe probe(ProfileDspOperation::pitch_span, frames);
#endif
        const BlockRamp ramp{t.source.active.hz, t.pitch.advance(frames)};
        moving = ramp.previous != ramp.target;
        for (uint16_t i = 0; moving && i < frames; ++i) scratch.frequency[i] = ramp.value(i, frames);
    }
#if defined(SLATE_TIMING)
    ProfileProbe probe(ProfileDspOperation::source, frames);
#endif
    scratch.direct.active = t.source.routed_direct();
    t.source.render(scratch.mono, scratch.direct.samples, scratch.source, moving ? scratch.frequency : nullptr,
                    frames, silence_threshold);
    return true;
}
}
