/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "modulation_sources.h"
#include "audio_cadence.h"
#include "binary32_integer.h"
#include "integer_division.h"
#include "oscillator_waveforms.h"
#include "parameter_controls.h"
#include <algorithm>
#include <cmath>
#include <limits>

namespace slate {
namespace {
constexpr float modulation_source_zero = 0.0f;
constexpr float modulation_source_one = 1.0f;
constexpr float modulation_negative_one = -1.0f;
constexpr float modulation_bipolar_span = 2.0f;
constexpr float modulation_phase_midpoint = 0.5f;
constexpr float modulation_triangle_slope = 4.0f;
constexpr float modulation_synced_lfo_maximum_rate_hz = 40.0f;
static_assert(modulation_synced_lfo_maximum_rate_hz *
              static_cast<float>(oscillator_phase_period) / audio_native_rate_hz <
              binary32_exact_integer_limit);
constexpr uint8_t random_left_shift = 13;
constexpr uint8_t random_middle_shift = 17;
constexpr uint8_t random_right_shift = 5;
constexpr uint8_t random_fraction_bits = 24;
constexpr uint8_t random_fraction_shift =
    std::numeric_limits<uint32_t>::digits - random_fraction_bits;
constexpr float random_fraction_scale =
    1 / static_cast<float>(UINT32_C(1) << random_fraction_bits);
constexpr uint32_t random_seed_fallback = UINT32_C(0x6d2b79f5);
constexpr uint32_t random_seed_increment = UINT32_C(0x9e3779b9);
constexpr uint32_t note_random_seed_offset = 2;
struct WholeNoteFraction {
    uint16_t numerator;
    uint16_t denominator;
};

constexpr WholeNoteFraction modulation_division_fractions[] = SLATE_MODULATION_DIVISION_FRACTIONS;
static_assert(sizeof(modulation_division_fractions) / sizeof(modulation_division_fractions[0]) ==
              SLATE_MODULATION_DIVISION_COUNT);

constexpr uint32_t lfo_rate_parameters[] = {
    SLATE_PARAMETER_MOD_LFO_1_RATE, SLATE_PARAMETER_MOD_LFO_2_RATE,
    SLATE_PARAMETER_MOD_LFO_3_RATE};
constexpr uint32_t lfo_shape_parameters[] = {
    SLATE_PARAMETER_MOD_LFO_1_SHAPE, SLATE_PARAMETER_MOD_LFO_2_SHAPE,
    SLATE_PARAMETER_MOD_LFO_3_SHAPE};
constexpr uint32_t lfo_timebase_parameters[] = {
    SLATE_PARAMETER_MOD_LFO_1_TIMEBASE, SLATE_PARAMETER_MOD_LFO_2_TIMEBASE,
    SLATE_PARAMETER_MOD_LFO_3_TIMEBASE};
constexpr uint32_t lfo_division_parameters[] = {
    SLATE_PARAMETER_MOD_LFO_1_DIVISION, SLATE_PARAMETER_MOD_LFO_2_DIVISION,
    SLATE_PARAMETER_MOD_LFO_3_DIVISION};
constexpr uint32_t lfo_run_mode_parameters[] = {
    SLATE_PARAMETER_MOD_LFO_1_RUN_MODE, SLATE_PARAMETER_MOD_LFO_2_RUN_MODE,
    SLATE_PARAMETER_MOD_LFO_3_RUN_MODE};
constexpr const uint16_t* lfo_amount_parameters =
    modulation_source_target_parameters + modulation_source_target_first_amount;
constexpr uint8_t sequence_amount_target = modulation_source_target_count - 1;
bool lfo_source_input(uint8_t lfo, uint32_t parameter) {
    return parameter == lfo_rate_parameters[lfo] || parameter == lfo_shape_parameters[lfo] ||
        parameter == lfo_timebase_parameters[lfo] || parameter == lfo_division_parameters[lfo] ||
        parameter == lfo_run_mode_parameters[lfo] || parameter == lfo_amount_parameters[lfo];
}

bool sequence_source_input(uint32_t parameter) {
    if (parameter == SLATE_PARAMETER_MOD_SEQUENCE_LENGTH || parameter == SLATE_PARAMETER_MOD_SEQUENCE_DIVISION ||
        parameter == SLATE_PARAMETER_MOD_SEQUENCE_PLAYBACK || parameter == SLATE_PARAMETER_MOD_SEQUENCE_TRANSITION ||
        parameter == SLATE_PARAMETER_MOD_SEQUENCE_AMOUNT)
        return true;
    for (uint8_t index = 0; index < modulation_sequence_step_count; ++index)
        if (parameter == slate_modulation_sequence_step_parameters[index]) return true;
    return false;
}

bool source_in_mask(uint32_t mask, uint8_t source) {
    return ((mask >> source) & 1u) != 0;
}

bool read_parameter(const PreparedControls& input, uint32_t id, slate_parameter_value& value) {
    const auto* authored = control_parameter(input, id);
    if (authored == nullptr || !slate_parameter_validate(id, *authored)) return false;
    value = *authored;
    return true;
}

bool read_continuous(const PreparedControls& input, uint32_t id, float& value) {
    slate_parameter_value authored{};
    if (!read_parameter(input, id, authored)) return false;
    value = authored.continuous;
    return true;
}

bool read_discrete(const PreparedControls& input, uint32_t id, int32_t& value) {
    slate_parameter_value authored{};
    if (!read_parameter(input, id, authored)) return false;
    value = authored.discrete;
    return true;
}

uint32_t division_ticks(int32_t choice) {
    if (choice < 0 || static_cast<uint32_t>(choice) >= SLATE_MODULATION_DIVISION_COUNT) return 0;
    const auto& fraction = modulation_division_fractions[choice];
    const uint32_t numerator_ticks = grid_ticks_per_whole_note * fraction.numerator;
    if (fraction.denominator == 0 || numerator_ticks % fraction.denominator != 0) return 0;
    return numerator_ticks / fraction.denominator;
}

float normalized(float value) {
    return std::isfinite(value) ? std::clamp(value, modulation_source_zero, modulation_source_one) : modulation_source_zero;
}

float bipolar(float value) {
    return std::isfinite(value) ? std::clamp(value, modulation_negative_one, modulation_source_one) : modulation_source_zero;
}

uint32_t seeded(uint32_t seed, uint32_t salt) {
    const uint32_t value = seed + salt;
    return value == 0 ? random_seed_fallback : value;
}

float random_unipolar(uint32_t& state) {
    state ^= state << random_left_shift;
    state ^= state >> random_middle_shift;
    state ^= state << random_right_shift;
    return static_cast<float>(state >> random_fraction_shift) * random_fraction_scale;
}

float random_bipolar(uint32_t& state) {
    return random_unipolar(state) * modulation_bipolar_span - modulation_source_one;
}

float lfo_rate_hz(const ModulationLfoControls& controls, const ModulationClockPoint& clock) {
    if (controls.timebase == ModulationLfoTimebase::hertz) return controls.rate_hz;
    if (controls.division_ticks == 0 || !(clock.ticks_per_sample > 0) ||
        !std::isfinite(clock.ticks_per_sample)) return modulation_source_zero;
    return clock.ticks_per_sample * audio_native_rate_hz /
           static_cast<float>(controls.division_ticks);
}

uint64_t lfo_phase_increment(float rate) {
    const float phase_word_scale = static_cast<float>(oscillator_phase_period);
    const float scaled = rate * phase_word_scale / audio_native_rate_hz;
    if (!(scaled > 0) || !std::isfinite(scaled) ||
        scaled >= static_cast<float>(binary32_exact_integer_limit)) return 0;
    const uint32_t high = static_cast<uint32_t>(scaled);
    const float fractional = scaled - static_cast<float>(high);
    const uint32_t low = static_cast<uint32_t>(fractional * phase_word_scale);
    return (static_cast<uint64_t>(high) << oscillator_phase_word_bits) | low;
}

void random_cycle(ModulationLfoState& state, ModulationLfoShape shape) {
    if (shape == ModulationLfoShape::sample_and_hold) {
        state.held_random = random_bipolar(state.random_state);
    } else if (shape == ModulationLfoShape::smooth_random) {
        state.held_random = state.next_random;
        state.next_random = random_bipolar(state.random_state);
    }
}

void update_lfo_run_mode(ModulationLfoState& state, const ModulationLfoControls& controls) {
    if (state.run_mode == controls.run_mode) return;
    state.run_mode = controls.run_mode;
    state.started = controls.run_mode == ModulationLfoRunMode::free_running;
    state.finished = false;
    if (controls.run_mode != ModulationLfoRunMode::free_running)
        state.phase_accumulator = 0;
}

void restart_lfo(ModulationLfoState& state, const ModulationLfoControls& controls) {
    state.phase_accumulator = 0;
    state.finished = false;
    if (controls.shape == ModulationLfoShape::sample_and_hold) {
        state.held_random = random_bipolar(state.random_state);
    } else if (controls.shape == ModulationLfoShape::smooth_random) {
        state.held_random = random_bipolar(state.random_state);
        state.next_random = random_bipolar(state.random_state);
    }
}

void trigger_lfo(ModulationLfoState& state, const ModulationLfoControls& controls) {
    update_lfo_run_mode(state, controls);
    if (controls.run_mode == ModulationLfoRunMode::free_running) return;
    state.started = true;
    restart_lfo(state, controls);
}

void advance_lfo(ModulationLfoState& state, const ModulationLfoControls& controls,
                 const ModulationClockPoint& clock, uint16_t frames) {
    update_lfo_run_mode(state, controls);
    if (state.finished || frames == 0 ||
        (controls.run_mode != ModulationLfoRunMode::free_running && !state.started)) return;
    uint64_t increment_q64 = 0;
    if (controls.timebase == ModulationLfoTimebase::hertz && state.modulated_increment_q64 != 0) {
        increment_q64 = state.modulated_increment_q64;
    } else if (controls.timebase == ModulationLfoTimebase::hertz &&
        controls.rate_hz == controls.cached_rate_hz && controls.cached_increment_q64 != 0) {
        increment_q64 = controls.cached_increment_q64;
    } else {
        const float rate = lfo_rate_hz(controls, clock);
        if (!(rate > 0) || !std::isfinite(rate) || !(rate < audio_native_rate_hz)) return;
        increment_q64 = lfo_phase_increment(rate);
        if (increment_q64 == 0) return;
    }
    uint16_t remaining_frames = frames;
    while (remaining_frames != 0) {
        const auto span = std::min<uint16_t>(remaining_frames, SLATE_AUDIO_BLOCK_FRAMES);
        const uint64_t increment = increment_q64 * span;
        const uint64_t next_phase = state.phase_accumulator + increment;
        const bool crossed_cycle = increment != 0 && next_phase <= state.phase_accumulator;
        if (controls.run_mode == ModulationLfoRunMode::one_shot && crossed_cycle) {
            state.phase_accumulator = next_phase;
            state.finished = true;
            if (controls.shape == ModulationLfoShape::smooth_random)
                state.held_random = state.next_random;
            return;
        }
        state.phase_accumulator = next_phase;
        if (crossed_cycle) random_cycle(state, controls.shape);
        remaining_frames -= span;
    }
}

float lfo_value(const ModulationLfoState& state, ModulationLfoShape shape) {
    if (state.finished && shape == ModulationLfoShape::sine) return modulation_source_zero;
    const auto word = static_cast<uint32_t>(state.phase_accumulator >> oscillator_phase_word_bits);
    const float phase = state.finished ? modulation_source_one : static_cast<float>(word) * oscillator_phase_to_cycles;
    switch (shape) {
    case ModulationLfoShape::sine:
        return oscillator_sine_word(word);
    case ModulationLfoShape::triangle:
        return modulation_source_one - modulation_triangle_slope *
               std::fabs(phase - modulation_phase_midpoint);
    case ModulationLfoShape::rising_ramp:
        return modulation_bipolar_span * phase - modulation_source_one;
    case ModulationLfoShape::falling_ramp:
        return modulation_source_one - modulation_bipolar_span * phase;
    case ModulationLfoShape::square:
        return phase < modulation_phase_midpoint ? modulation_source_one : modulation_negative_one;
    case ModulationLfoShape::sample_and_hold:
        return state.held_random;
    case ModulationLfoShape::smooth_random:
        return state.held_random + (state.next_random - state.held_random) * phase;
    case ModulationLfoShape::curved_rise:
        return modulation_bipolar_span * phase * phase - modulation_source_one;
    case ModulationLfoShape::curved_fall:
        return modulation_bipolar_span * (modulation_source_one - phase) *
               (modulation_source_one - phase) - modulation_source_one;
    }
    return modulation_source_zero;
}

struct SequencePosition {
    uint8_t index;
    float fraction;
    bool finished;
    bool valid;
};

SequencePosition sequence_position(const ModulationSequenceControls& controls,
                                   const ModulationSequenceState& state,
                                   const ModulationClockPoint& clock) {
    if (controls.length == 0 || controls.length > modulation_sequence_step_count ||
        controls.step_ticks == 0)
        return {};

    uint64_t whole_ticks = 0;
    uint32_t sub_tick = 0;
    if (controls.playback == ModulationSequencePlayback::loop) {
        if (clock.position.sub_tick >= grid_sub_ticks_per_tick) return {};
        whole_ticks = clock.position.tick;
        sub_tick = clock.position.sub_tick;
    } else {
        if (!state.started || state.elapsed.sub_tick >= grid_sub_ticks_per_tick) return {};
        whole_ticks = state.elapsed.tick;
        sub_tick = state.elapsed.sub_tick;
    }

    const auto division = divide_u64_by_u32(whole_ticks, controls.step_ticks);
    const uint64_t elapsed_steps = division.whole;
    const uint32_t remainder_ticks = division.remainder;
    const bool finished = controls.playback == ModulationSequencePlayback::one_shot &&
                          elapsed_steps >= controls.length;
    const uint8_t index = finished
        ? static_cast<uint8_t>(controls.length - 1)
        : static_cast<uint8_t>(divide_u64_by_u32(elapsed_steps, controls.length).remainder);
    if (finished || controls.transition == ModulationSequenceTransition::hold)
        return {index, modulation_source_zero, finished, true};
    const float remainder = static_cast<float>(remainder_ticks) +
        static_cast<float>(sub_tick) / static_cast<float>(grid_sub_ticks_per_tick);
    const float fraction = remainder / static_cast<float>(controls.step_ticks);
    return {index, fraction, false, true};
}

float sequence_value(const ModulationSequenceControls& controls,
                     const SequencePosition& position) {
    if (!position.valid) return modulation_source_zero;
    const float current = bipolar(controls.step_values[position.index]);
    if (controls.transition == ModulationSequenceTransition::hold || position.finished)
        return current;
    if (controls.playback == ModulationSequencePlayback::one_shot &&
        position.index + 1 == controls.length) return current;
    const uint8_t next_index = static_cast<uint8_t>(position.index + 1 == controls.length
        ? 0 : position.index + 1);
    const float next = bipolar(controls.step_values[next_index]);
    return current + (next - current) * position.fraction;
}

void update_sequence_playback(ModulationSequenceState& state,
                              ModulationSequencePlayback playback) {
    if (state.playback_initialized && state.playback == playback) return;
    const bool changed = state.playback_initialized;
    state.playback = playback;
    state.playback_initialized = true;
    if (changed && playback != ModulationSequencePlayback::loop) {
        state.elapsed = {};
        state.started = false;
    }
}

void advance_sequence(ModulationSequenceState& state,
                      const ModulationSequenceControls& controls,
                      const ModulationClockPoint& clock, uint16_t frames) {
    update_sequence_playback(state, controls.playback);
    if (controls.playback == ModulationSequencePlayback::loop || !state.started || frames == 0 ||
        !(clock.ticks_per_sample > 0) || !std::isfinite(clock.ticks_per_sample))
        return;
    const float sub_ticks_per_sample =
        clock.ticks_per_sample * static_cast<float>(grid_sub_ticks_per_tick);
    if (!(sub_ticks_per_sample > 0) || !std::isfinite(sub_ticks_per_sample) ||
        sub_ticks_per_sample >= static_cast<float>(binary32_exact_integer_limit))
        return;
    const uint32_t rounded_sub_ticks =
        static_cast<uint32_t>(sub_ticks_per_sample + modulation_phase_midpoint);
    const uint64_t advance = static_cast<uint64_t>(rounded_sub_ticks) * frames;
    const uint64_t total_sub_ticks = static_cast<uint64_t>(state.elapsed.sub_tick) + advance;
    if (total_sub_ticks < grid_sub_ticks_per_tick) {
        state.elapsed.sub_tick = static_cast<uint32_t>(total_sub_ticks);
        return;
    }
    const uint64_t single_carry_remainder = total_sub_ticks - grid_sub_ticks_per_tick;
    if (single_carry_remainder < grid_sub_ticks_per_tick) {
        if (state.elapsed.tick != UINT64_MAX) ++state.elapsed.tick;
        state.elapsed.sub_tick = static_cast<uint32_t>(single_carry_remainder);
    } else {
        const auto carried = divide_u64_by_u32(total_sub_ticks, grid_sub_ticks_per_tick);
        state.elapsed.tick = UINT64_MAX - state.elapsed.tick < carried.whole
            ? UINT64_MAX : state.elapsed.tick + carried.whole;
        state.elapsed.sub_tick = carried.remainder;
    }
}
}

bool modulation_source_input(uint32_t parameter) {
    for (uint8_t lfo = 0; lfo < modulation_lfo_count; ++lfo)
        if (lfo_source_input(lfo, parameter)) return true;
    return sequence_source_input(parameter);
}

bool prepare_modulation_source_controls(const PreparedControls& input,
                                        const PreparedEnvelopeControls& envelopes,
                                        ModulationSourceControls& output,
                                        const ModulationSourceControls* cached_sources,
                                        const ParameterDelta* delta) {
    if (input.modulation == nullptr || !input.compatible_with(input.modulation->engine_id)) return false;
    const bool reuse = cached_sources != nullptr && delta != nullptr;
    if (!reuse) output = {};
    else if (cached_sources != &output) output = *cached_sources;
    output.active_source_mask = 0;
    for (uint8_t route = 0; route < input.modulation->route_count; ++route) {
        const uint8_t source = input.modulation->routes[route].source;
        if (source >= SLATE_MODULATION_SOURCE_COUNT) return false;
        output.active_source_mask |= uint32_t{1} << source;
    }
    output.envelopes[0] = envelopes.roles[SLATE_ENVELOPE_ROLE_MOD1];
    output.envelopes[1] = envelopes.roles[SLATE_ENVELOPE_ROLE_MOD2];

    for (uint8_t index = 0; index < modulation_lfo_count; ++index) {
        bool changed = !reuse;
        for (uint8_t field = 0; !changed && field < delta->count; ++field)
            changed = lfo_source_input(index, delta->parameters[field]);
        if (!changed) continue;

        int32_t shape = 0;
        int32_t timebase = 0;
        int32_t division = 0;
        int32_t run_mode = 0;
        auto& lfo = output.lfos[index];
        if (!read_continuous(input, lfo_rate_parameters[index], lfo.rate_hz) ||
            !read_continuous(input, lfo_amount_parameters[index], lfo.amount) ||
            !read_discrete(input, lfo_shape_parameters[index], shape) ||
            !read_discrete(input, lfo_timebase_parameters[index], timebase) ||
            !read_discrete(input, lfo_division_parameters[index], division) ||
            !read_discrete(input, lfo_run_mode_parameters[index], run_mode)) return false;
        lfo.shape = static_cast<ModulationLfoShape>(shape);
        lfo.timebase = static_cast<ModulationLfoTimebase>(timebase);
        lfo.run_mode = static_cast<ModulationLfoRunMode>(run_mode);
        lfo.division_ticks = division_ticks(division);
        if (lfo.division_ticks == 0) return false;
        if (lfo.timebase == ModulationLfoTimebase::hertz && lfo.rate_hz > 0 &&
            std::isfinite(lfo.rate_hz) && lfo.rate_hz < audio_native_rate_hz) {
            lfo.cached_rate_hz = lfo.rate_hz;
            lfo.cached_increment_q64 = lfo_phase_increment(lfo.rate_hz);
        } else {
            lfo.cached_rate_hz = modulation_source_zero;
            lfo.cached_increment_q64 = 0;
        }
    }

    bool sequence_changed = !reuse;
    for (uint8_t field = 0; !sequence_changed && field < delta->count; ++field)
        sequence_changed = sequence_source_input(delta->parameters[field]);
    if (!sequence_changed) return true;

    int32_t length = 0;
    int32_t division = 0;
    int32_t playback = 0;
    int32_t transition = 0;
    if (!read_discrete(input, SLATE_PARAMETER_MOD_SEQUENCE_LENGTH, length) ||
        !read_discrete(input, SLATE_PARAMETER_MOD_SEQUENCE_DIVISION, division) ||
        !read_discrete(input, SLATE_PARAMETER_MOD_SEQUENCE_PLAYBACK, playback) ||
        !read_discrete(input, SLATE_PARAMETER_MOD_SEQUENCE_TRANSITION, transition) ||
        !read_continuous(input, SLATE_PARAMETER_MOD_SEQUENCE_AMOUNT, output.sequence.amount)) return false;
    if (length < 1 || static_cast<uint32_t>(length) > modulation_sequence_step_count) return false;
    output.sequence.length = static_cast<uint8_t>(length);
    output.sequence.step_ticks = division_ticks(division);
    output.sequence.playback = static_cast<ModulationSequencePlayback>(playback);
    output.sequence.transition = static_cast<ModulationSequenceTransition>(transition);
    if (output.sequence.step_ticks == 0) return false;
    for (uint8_t index = 0; index < modulation_sequence_step_count; ++index)
        if (!read_continuous(input, slate_modulation_sequence_step_parameters[index],
                             output.sequence.step_values[index])) return false;

    return true;
}

void set_modulation_source_targets(ModulationSourceState& state, uint8_t present,
                                   const float values[modulation_source_target_count]) {
    if ((present | state.source_target_mask) == 0) return;
    state.source_target_mask = present;
    for (uint8_t index = 0; index < modulation_lfo_count; ++index) {
        auto& lfo = state.lfos[index];
        const uint8_t amount = modulation_source_target_first_amount + index;
        if (((present >> index) & 1u) == 0) {
            lfo.modulated_increment_q64 = 0;
        } else if (values[index] != lfo.modulated_rate_hz || lfo.modulated_increment_q64 == 0) {
            lfo.modulated_rate_hz = values[index];
            lfo.modulated_increment_q64 = lfo_phase_increment(values[index]);
        }
        lfo.modulated_amount = (present >> amount) & 1u ? values[amount] : modulation_amount_unmodulated;
    }
    state.modulated_sequence_amount = (present >> sequence_amount_target) & 1u ?
        values[sequence_amount_target] : modulation_amount_unmodulated;
}

void initialize_modulation_sources(ModulationSourceState& state, uint32_t seed) {
    state = {};
    for (uint8_t index = 0; index < modulation_lfo_count; ++index) {
        const uint32_t salt = random_seed_increment * static_cast<uint32_t>(index + 1);
        auto& lfo = state.lfos[index];
        lfo.random_state = seeded(seed, salt);
        lfo.run_mode = ModulationLfoRunMode::free_running;
        lfo.held_random = random_bipolar(lfo.random_state);
        lfo.next_random = random_bipolar(lfo.random_state);
    }
    state.note_random_state = seeded(seed, random_seed_increment *
        static_cast<uint32_t>(modulation_lfo_count + note_random_seed_offset));
    state.note_random = modulation_source_zero;
}

void apply_modulation_action(ModulationSourceState& state,
                             const ModulationSourceControls& controls,
                             EnvelopeActionKind action, const ModulationClockPoint& clock) {
    for (uint8_t index = 0; index < modulation_lfo_count; ++index)
        if (action == EnvelopeActionKind::trigger)
            trigger_lfo(state.lfos[index], controls.lfos[index]);

    for (uint8_t index = 0; index < modulation_envelope_count; ++index)
        apply_envelope_action(state.envelopes[index], controls.envelopes[index], action);

    if (action != EnvelopeActionKind::trigger) return;
    static_cast<void>(clock);
    state.note_random = random_bipolar(state.note_random_state);
    update_sequence_playback(state.sequence, controls.sequence.playback);
    if (controls.sequence.playback == ModulationSequencePlayback::loop) return;
    state.sequence.elapsed = {};
    state.sequence.started = true;
}

void restart_entering_modulation_sources(ModulationSourceState& state, const ModulationSourceControls& controls) {
    const uint32_t entering = controls.active_source_mask & ~state.applied_source_mask;
    state.applied_source_mask = controls.active_source_mask;
    for (uint32_t pending = entering; pending != 0; pending &= pending - 1) {
        const auto source = static_cast<uint8_t>(__builtin_ctz(pending));
        switch (source) {
        case SLATE_MODULATION_SOURCE_LFO_1:
        case SLATE_MODULATION_SOURCE_LFO_2:
        case SLATE_MODULATION_SOURCE_LFO_3: {
            const uint8_t index = source - SLATE_MODULATION_SOURCE_LFO_1;
            update_lfo_run_mode(state.lfos[index], controls.lfos[index]);
            restart_lfo(state.lfos[index], controls.lfos[index]);
            break;
        }
        case SLATE_MODULATION_SOURCE_MOD_ENV_1:
        case SLATE_MODULATION_SOURCE_MOD_ENV_2:
            restart_envelope_stage(state.envelopes[source - SLATE_MODULATION_SOURCE_MOD_ENV_1]);
            break;
        case SLATE_MODULATION_SOURCE_MOD_SEQUENCER:
            update_sequence_playback(state.sequence, controls.sequence.playback);
            state.sequence.elapsed = {};
            break;
        default:
            break;
        }
    }
}

void advance_modulation_sources(ModulationSourceState& state,
                                const ModulationSourceControls& controls,
                                const ModulationClockPoint& clock, uint16_t frames,
                                uint32_t source_mask) {
    restart_entering_modulation_sources(state, controls);
    const uint32_t advancing = controls.active_source_mask & source_mask;
    for (uint8_t index = 0; index < modulation_lfo_count; ++index)
        if (source_in_mask(advancing, SLATE_MODULATION_SOURCE_LFO_1 + index))
            advance_lfo(state.lfos[index], controls.lfos[index], clock, frames);
    for (uint8_t index = 0; index < modulation_envelope_count; ++index) {
        if (!source_in_mask(advancing, SLATE_MODULATION_SOURCE_MOD_ENV_1 + index)) continue;
        refresh_envelope_sustain(state.envelopes[index], controls.envelopes[index]);
        advance_filter_envelope(state.envelopes[index], controls.envelopes[index], frames);
    }
    if (source_in_mask(advancing, SLATE_MODULATION_SOURCE_MOD_SEQUENCER))
        advance_sequence(state.sequence, controls.sequence, clock, frames);
}

namespace {
float source_value(uint8_t source, const ModulationSourceState& state, const ModulationSourceControls& controls,
                   const ModulationClockPoint& clock, const ModulationSourceInputs& inputs) {
    switch (source) {
    case SLATE_MODULATION_SOURCE_LFO_1:
    case SLATE_MODULATION_SOURCE_LFO_2:
    case SLATE_MODULATION_SOURCE_LFO_3: {
        const uint8_t index = source - SLATE_MODULATION_SOURCE_LFO_1;
        const auto& lfo = state.lfos[index];
        return bipolar(lfo_value(lfo, controls.lfos[index].shape)) *
            (lfo.modulated_amount < modulation_source_zero ? controls.lfos[index].amount : lfo.modulated_amount);
    }
    case SLATE_MODULATION_SOURCE_MOD_ENV_1:
    case SLATE_MODULATION_SOURCE_MOD_ENV_2:
        return normalized(state.envelopes[source - SLATE_MODULATION_SOURCE_MOD_ENV_1].value);
    case SLATE_MODULATION_SOURCE_AMP_ENV: return normalized(inputs.amp_envelope);
    case SLATE_MODULATION_SOURCE_FILTER_ENV: return normalized(inputs.filter_envelope);
    case SLATE_MODULATION_SOURCE_VELOCITY: return normalized(inputs.velocity);
    case SLATE_MODULATION_SOURCE_KEY_TRACKING: return bipolar(inputs.key_tracking);
    case SLATE_MODULATION_SOURCE_PITCH_BEND: return bipolar(inputs.pitch_bend);
    case SLATE_MODULATION_SOURCE_NOTE_RANDOM: return bipolar(state.note_random);
    case SLATE_MODULATION_SOURCE_MOD_SEQUENCER:
        return bipolar(sequence_value(controls.sequence, sequence_position(controls.sequence, state.sequence, clock))) *
            (state.modulated_sequence_amount < modulation_source_zero ? controls.sequence.amount
                                                                     : state.modulated_sequence_amount);
    default: {
        const auto controller = static_cast<uint8_t>(source - modulation_controller_first_source);
        return controller < modulation_controller_count ? normalized(inputs.controllers.values[controller])
                                                        : modulation_source_zero;
    }
    }
}
}

void modulation_source_values(ModulationSourceState& state,
                              const ModulationSourceControls& controls,
                              const ModulationClockPoint& clock,
                              const ModulationSourceInputs& inputs,
                              float values[SLATE_MODULATION_SOURCE_COUNT],
                              uint32_t source_mask) {
    if (values == nullptr) return;
    restart_entering_modulation_sources(state, controls);
    for (uint8_t index = 0; index < modulation_lfo_count; ++index)
        if (source_in_mask(controls.active_source_mask, SLATE_MODULATION_SOURCE_LFO_1 + index))
            update_lfo_run_mode(state.lfos[index], controls.lfos[index]);
    if (source_in_mask(controls.active_source_mask, SLATE_MODULATION_SOURCE_MOD_SEQUENCER))
        update_sequence_playback(state.sequence, controls.sequence.playback);
    std::fill_n(values, SLATE_MODULATION_SOURCE_COUNT, modulation_source_zero);
    for (uint32_t pending = controls.active_source_mask & source_mask; pending != 0; pending &= pending - 1) {
        const auto source = static_cast<uint8_t>(__builtin_ctz(pending));
        values[source] = source_value(source, state, controls, clock, inputs);
    }
}
}
