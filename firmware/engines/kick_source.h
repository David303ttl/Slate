/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_KICK_SOURCE_H
#define SLATE_KICK_SOURCE_H

#include "block_ramp.h"
#include "direct_route.h"
#include "kick_click.h"
#include "kick_highpass.h"

namespace slate::kick {
constexpr float main_trim = 0.3745036384f;
constexpr float body_trim = 0.2500004039f;
// A hit at full levels stays within half of the filter input limit, which leaves the other half to the fade.
constexpr float main_fade_limit = filter_source_input_limit / 2;
static_assert(main_trim + main_trim + body_trim <= main_fade_limit, "a hit and the fade fit the filter input");

struct Amplitude {
    Fall decay;
    uint32_t attack_left, hold_left;
    float attack_step;
    bool pending_hold, pending_decay;

    void start(uint32_t attack) {
        attack_left = attack;
        attack_step = attack ? 1 / static_cast<float>(attack) : 0;
        pending_hold = pending_decay = true;
        hold_left = decay.remaining = 0;
    }

    bool active() const { return pending_decay || decay.remaining; }

    void render(float* __restrict__ gain, uint16_t frames, uint32_t hold, const Segment& release) {
        uint16_t frame = 0;
        while (frame < frames) {
            const uint32_t rest = frames - frame;
            if (attack_left) {
                const auto count = std::min(attack_left, rest);
                const auto end = static_cast<uint16_t>(frame + count);
                const float step = attack_step;
                float remaining = static_cast<float>(attack_left);
                attack_left -= count;
                for (; frame < end; ++frame, remaining -= 1) gain[frame] = 1 - remaining * step;
                continue;
            }
            if (pending_hold) {
                hold_left = hold;
                pending_hold = false;
            }
            if (hold_left) {
                const auto end = frame + std::min(hold_left, rest);
                hold_left -= end - frame;
                for (; frame < end; ++frame) gain[frame] = 1;
                continue;
            }
            if (pending_decay) {
                decay.start(1, 0, release);
                pending_decay = false;
            }
            if (!decay.remaining) {
                for (; frame < frames; ++frame) gain[frame] = 0;
                return;
            }
            Fall fall = decay;
            const auto end = frame + std::min(fall.remaining, rest);
            for (; frame < end; ++frame) {
                gain[frame] = fall.value;
                fall.advance<true>();
            }
            decay = fall;
        }
    }
};

struct Entry {
    ClickTone tone;
    PreparedSweep sweep;
    FallingCurve curve;
    float depth_st, knee, phase_degrees, balance, fall;
    uint32_t drop, settle, attack_body, attack_punch, delay;
    Beater beater;
    bool align, vary, body_triangle, punch_triangle;
};

struct Levels {
    float body, punch, click, harmonics, shape;
};

struct BodyCutoff {
    float fixed_hz, ratio;
    float g(float fundamental) const {
        if (!enabled()) return 0;
        return filter_bilinear_g(std::min(filter_qualified_ceiling_hz, fixed_hz + ratio * fundamental));
    }
    bool enabled() const { return fixed_hz > 0 || ratio > 0; }
};

struct Live {
    Segment body_decay, punch_decay;
    uint32_t hold;
    FilterCoefficients highpass;
    BodyCutoff cutoff;
    Levels levels;
    bool direct;
};

struct Lanes { float main, direct; };

struct Workspace {
    uint32_t phases[SLATE_AUDIO_BLOCK_FRAMES];
    float gain[SLATE_AUDIO_BLOCK_FRAMES];
};

struct LevelRamp {
    float value, step, target;
    static constexpr LevelRamp held(float level) { return {level, 0, level}; }
};

template<bool ramping, bool triangle, bool shaped>
void add_layer(float* __restrict__ lane, const Workspace& work, uint16_t frame, uint16_t end, LevelRamp amount,
               LevelRamp level, LevelRamp carry) {
    const uint32_t* __restrict__ phases = work.phases;
    const float* __restrict__ gain = work.gain;
    for (; frame < end; ++frame) {
        lane[frame] = lane[frame] * carry.value +
            layer_wave<triangle, shaped>(phases[frame], amount.value) * gain[frame] * level.value;
        if constexpr (ramping) {
            amount.value += amount.step;
            level.value += level.step;
            carry.value += carry.step;
        }
    }
}

template<bool ramping>
void add_layer(float* lane, const Workspace& work, uint16_t frame, uint16_t end, const LevelRamp& amount,
               const LevelRamp& level, const LevelRamp& carry, bool triangle) {
    if (frame == end) return;
    const bool shaped = amount.value != 0 || amount.target != 0;
    const auto render = triangle ? (shaped ? add_layer<ramping, true, true> : add_layer<ramping, true, false>)
                                 : (shaped ? add_layer<ramping, false, true> : add_layer<ramping, false, false>);
    render(lane, work, frame, end, amount, level, carry);
}

struct Hit {
    // From this frame after an update on, the levels hold their targets.
    static constexpr uint16_t last_ramp_frame = SLATE_AUDIO_BLOCK_FRAMES - 1;
    Oscillators oscillators;
    Amplitude body, punch;
    Click click;
    LayerHighpass body_hp;
    Live live;
    Levels previous;
    float direct_weight;
    uint16_t ramp_frame;
    bool ramping, body_triangle, punch_triangle;
    float hz;

    void start(const Entry& entry, const Live& values, float fundamental, uint32_t seed) {
        live = values;
        direct_weight = values.direct ? direct_unit_weight : direct_zero_weight;
        previous = values.levels;
        ramping = false;
        ramp_frame = 0;
        hz = fundamental;
        body_hp.reset(values.cutoff.g(hz));
        oscillators.start(hz, entry.phase_degrees, entry.align,
                          entry.sweep.high != 0 ? entry.sweep
                              : PreparedSweep::prepare(entry.depth_st, entry.knee, entry.curve,
                                                       entry.drop, entry.settle));
        body_triangle = entry.body_triangle;
        punch_triangle = entry.punch_triangle;
        body.start(entry.align ? std::max<uint32_t>(SLATE_AUDIO_BLOCK_FRAMES, entry.attack_body) : entry.attack_body);
        punch.start(entry.attack_punch);
        click.start(entry.tone, entry.beater, entry.balance, entry.fall, entry.delay,
                    entry.vary ? seed : fixed_seed, live.highpass.g);
    }

    Levels current(uint16_t frame) const {
        if (!ramping) return live.levels;
        const auto interpolate = [frame](float a, float b) {
            return BlockRamp{a, b}.value(frame, SLATE_AUDIO_BLOCK_FRAMES);
        };
        const auto& target = live.levels;
        return {interpolate(previous.body, target.body), interpolate(previous.punch, target.punch),
                interpolate(previous.click, target.click), interpolate(previous.harmonics, target.harmonics),
                interpolate(previous.shape, target.shape)};
    }

    void update(const Live& values) {
        if (values.cutoff.fixed_hz != live.cutoff.fixed_hz || values.cutoff.ratio != live.cutoff.ratio)
            body_hp.retarget_highpass(values.cutoff.g(hz), live.cutoff.g(hz));
        click.hp.retarget_highpass(values.highpass.g, live.highpass.g);
        if (!ramping) previous = live.levels;
        else if (ramp_frame > 0) previous = current(ramp_frame - 1);
        live = values;
        ramping = true;
        ramp_frame = 0;
    }

    LevelRamp level(float from, float to, float trim = 1) const {
        if (!ramping || ramp_frame >= last_ramp_frame || from == to) return LevelRamp::held(to * trim);
        const float step = (to - from) * trim * block_reciprocal(SLATE_AUDIO_BLOCK_FRAMES);
        return {from * trim + step * static_cast<float>(ramp_frame + 1), step, to * trim};
    }

    void render_layer(float* lane, const Workspace& work, uint16_t frames, uint16_t moving, const LevelRamp& amount,
                      const LevelRamp& volume, const LevelRamp& carry, bool triangle) const {
        if (amount.step == 0 && volume.step == 0 && carry.step == 0) moving = 0;
        add_layer<true>(lane, work, 0, moving, amount, volume, carry, triangle);
        add_layer<false>(lane, work, moving, frames, LevelRamp::held(amount.target), LevelRamp::held(volume.target),
                         LevelRamp::held(carry.target), triangle);
    }

    template<bool triangle>
    void add_filtered_body(float* __restrict__ lane, const Workspace& work, uint16_t frames, uint16_t moving,
                           LevelRamp amount, LevelRamp volume, FilterCoefficients filter) {
        auto history = body_hp.high;
        const uint32_t* __restrict__ phases = work.phases;
        const float* __restrict__ gain = work.gain;
        const auto sample = [&](uint16_t i, float blend) {
            return history.advance<true>(layer_wave<triangle, true>(phases[i], blend) * gain[i], filter);
        };
        if (amount.step == 0 && volume.step == 0) moving = 0;
        for (uint16_t i = 0; i < moving; ++i) {
            lane[i] += sample(i, amount.value) * volume.value;
            amount.value += amount.step;
            volume.value += volume.step;
        }
        const float target_amount = amount.target;
        const float target_volume = volume.target;
        for (uint16_t i = moving; i < frames; ++i) lane[i] += sample(i, target_amount) * target_volume;
        body_hp.high = history;
    }

    template<bool triangle>
    static void shape_body(Workspace& work, uint16_t frames, uint16_t moving, LevelRamp amount) {
        const uint32_t* __restrict__ phases = work.phases;
        float* __restrict__ gain = work.gain;
        if (amount.step == 0) moving = 0;
        for (uint16_t i = 0; i < moving; ++i, amount.value += amount.step)
            gain[i] *= layer_wave<triangle, true>(phases[i], amount.value);
        const float target = amount.target;
        for (uint16_t i = moving; i < frames; ++i)
            gain[i] *= layer_wave<triangle, true>(phases[i], target);
    }

    void render(float* main, float* direct, Workspace& work, const float* pitch, uint16_t frames) {
        const auto moving = ramping && ramp_frame < last_ramp_frame
            ? std::min<uint16_t>(frames, last_ramp_frame - ramp_frame) : uint16_t{0};
        const auto& from = previous;
        const auto& to = live.levels;
        const auto click_level = level(from.click, to.click, main_trim);
        click.render(main, frames, live.highpass);
        if (punch.active()) {
            oscillators.render_punch(work.phases, hz, pitch, frames);
            punch.render(work.gain, frames, 0, live.punch_decay);
            render_layer(main, work, frames, moving, level(from.shape, to.shape), level(from.punch, to.punch, main_trim),
                         click_level, punch_triangle);
        } else {
            auto gain = click_level;
            for (uint16_t i = 0; i < moving; ++i, gain.value += gain.step) main[i] *= gain.value;
            for (uint16_t i = moving; i < frames; ++i) main[i] *= click_level.target;
        }
        std::fill_n(direct, frames, float{});
        const bool filtering = live.cutoff.enabled() || body_hp.hp_left;
        const bool sounding = body.active();
        if (sounding || filtering) {
            const bool target_direct = live.direct;
            const bool crossfading = target_direct ? direct_weight < direct_unit_weight
                                                   : direct_weight > direct_zero_weight;
            float* lane = (crossfading || target_direct) ? direct : main;
            const auto volume = level(from.body, to.body, body_trim);
            const auto amount = level(from.harmonics, to.harmonics);
            if (sounding) {
                oscillators.render_body(work.phases, hz, pitch, frames);
                body.render(work.gain, frames, live.hold, live.body_decay);
            }
            if (!filtering) {
                render_layer(lane, work, frames, moving, amount, volume, LevelRamp::held(1), body_triangle);
            } else {
                const float g = live.cutoff.g(pitch ? pitch[frames - 1] : hz);
                const auto filter = prepare_filter(g, filter_butterworth_damping);
                if (sounding && !body_hp.hp_left) {
                    if (body_triangle) add_filtered_body<true>(lane, work, frames, moving, amount, volume, filter);
                    else add_filtered_body<false>(lane, work, frames, moving, amount, volume, filter);
                    body_hp.hp_g = g;
                } else {
                    if (!sounding) std::fill_n(work.gain, frames, float{});
                    else if (body_triangle) shape_body<true>(work, frames, moving, amount);
                    else shape_body<false>(work, frames, moving, amount);
                    body_hp.render(work.gain, frames, filter);
                    const auto span = volume.step == 0 ? uint16_t{0} : moving;
                    float gain = volume.value;
                    for (uint16_t i = 0; i < span; ++i, gain += volume.step) lane[i] += work.gain[i] * gain;
                    for (uint16_t i = span; i < frames; ++i) lane[i] += work.gain[i] * volume.target;
                }
            }
            if (crossfading) {
                float weight = direct_weight;
                for (uint16_t i = 0; i < frames; ++i) {
                    weight = direct_weight_next(weight, target_direct);
                    const float sample = direct[i];
                    direct[i] = sample * weight;
                    main[i] += sample - direct[i];
                }
                direct_weight = weight;
            }
        } else {
            direct_weight = live.direct ? direct_unit_weight : direct_zero_weight;
        }
        if (ramping) {
            const uint32_t next = static_cast<uint32_t>(ramp_frame) + frames;
            if (next >= SLATE_AUDIO_BLOCK_FRAMES) {
                ramping = false;
                ramp_frame = 0;
            } else {
                ramp_frame = static_cast<uint16_t>(next);
            }
        }
        if (pitch) hz = pitch[frames - 1];
    }

    bool routed_direct() const {
        return direct_routed(direct_weight, live.direct);
    }

    bool active(float silence) const {
        return body.active() || !body_hp.high.within_bounds(silence) || punch.active() || click.active(live.highpass.g, silence);
    }
};

struct Generator {
    Hit active;
    uint32_t noise;
    uint16_t overlap;
    bool sounding, pending_entry;
    Lanes last, residual;

    void reset() {
        sounding = false;
        pending_entry = false;
        overlap = 0;
        last = {};
    }

    void trigger(const Entry& entry, const Live& live, float hz) {
        residual = {std::clamp(last.main, -main_fade_limit, main_fade_limit), std::clamp(last.direct, -body_trim, body_trim)};
        overlap = SLATE_AUDIO_BLOCK_FRAMES;
        pending_entry = true;
        if (entry.vary) noise = noise_advance(noise ? noise : fixed_seed);
        active.start(entry, live, hz, noise);
        sounding = true;
    }

    bool entering() const { return pending_entry; }

    bool routed_direct() const { return active.routed_direct() || (overlap && residual.direct != 0); }

    void render(float* main, float* direct, Workspace& work, const float* pitch, uint16_t frames, float silence) {
        if (!frames) return;
        pending_entry = false;
        active.render(main, direct, work, pitch, frames);
        if (const auto fading = std::min(frames, overlap)) {
            const Lanes step{residual.main * block_reciprocal(SLATE_AUDIO_BLOCK_FRAMES),
                             residual.direct * block_reciprocal(SLATE_AUDIO_BLOCK_FRAMES)};
            Lanes fade{step.main * overlap, step.direct * overlap};
            for (uint16_t i = 0; i < fading; ++i) {
                main[i] += fade.main;
                direct[i] += fade.direct;
                fade = {fade.main - step.main, fade.direct - step.direct};
            }
            overlap -= fading;
        }
        last = {main[frames - 1], direct[frames - 1]};
        sounding = overlap || active.active(silence);
    }
};
}
#endif
