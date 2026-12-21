/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "host_test.h"
#include "shared_transport.h"
#include "audio_block_timing.h"
#include "step_condition.h"
#include <cassert>
#include <cmath>
#include <initializer_list>

namespace {
using namespace slate;
constexpr uint64_t minute_cycles = UINT64_C(60) * SLATE_CORE_CLOCK_HZ;
constexpr uint32_t tempo_index = SLATE_PARAMETER_TRANSPORT_INTERNAL_TEMPO;
constexpr uint32_t source_index = SLATE_PARAMETER_TRANSPORT_CLOCK_SOURCE;
constexpr uint32_t fastest_pulse_us = 8333;
constexpr uint32_t slowest_pulse_us = 125000;
constexpr uint32_t reference_pulse_us = 20833;
constexpr uint32_t endpoint_tolerance_us = 1000;

uint64_t ceil_ratio(uint64_t numerator, uint64_t denominator) {
    return (numerator + denominator - 1) / denominator;
}

void assert_phase(const SharedTransport& transport, uint64_t sample, uint64_t reference_numerator) {
    const auto actual = transport.position(sample);
    assert(actual.tick == reference_numerator / minute_cycles);
    assert(actual.sub_tick == (reference_numerator % minute_cycles) / grid_ticks_per_quarter_note);
}

void configure(SharedTransport& transport, uint32_t index, int32_t discrete, uint64_t sample = 0) {
    slate_parameter_value setting{};
    setting.discrete = discrete;
    assert(transport.write_setting(index, setting, sample));
    assert(transport.read_setting(index, setting) && setting.discrete == discrete);
}

uint64_t due_at(const SharedTransport& transport, uint64_t tick, uint64_t expected_sample) {
    TransportDue due{};
    assert(transport.due(tick, expected_sample, expected_sample + 1, due));
    assert(due.sample == expected_sample && due.generation == transport.generation());
    assert(!transport.due(tick, expected_sample + 1, expected_sample + SLATE_AUDIO_BLOCK_FRAMES, due));
    return due.generation;
}

SLATE_TEST(internal_phase_and_grid) {
    constexpr uint64_t long_run_samples = UINT64_C(4'600'000'000);
    constexpr uint64_t start = SLATE_AUDIO_BLOCK_FRAMES;
    constexpr uint32_t divisions[] = {grid_ticks_per_whole_note / 16, grid_ticks_per_whole_note / 12,
                                      grid_ticks_per_midi_clock};
    for (const int32_t bpm : {20, 137, 300}) {
        SharedTransport transport{};
        transport.initialize();
        TransportDue due{};
        assert(!transport.running() && !transport.due(0, 0, start, due));
        configure(transport, tempo_index, bpm);
        transport.command(TransportCommand::start, start);
        due_at(transport, 0, start);
        const uint64_t rate = uint64_t{SLATE_AUDIO_FRAME_CYCLES} * bpm * grid_ticks_per_quarter_note;
        assert_phase(transport, start + long_run_samples, long_run_samples * rate);
        for (const auto division : divisions) {
            const auto ahead = long_run_samples * rate / minute_cycles / division + 1;
            const auto step_tick = ahead * division;
            const auto sample = start + ceil_ratio(step_tick * minute_cycles, rate);
            due_at(transport, step_tick, sample);
            assert(!transport.due(step_tick, sample - 1, sample, due));
        }
        const auto a_steps = divisions[1];
        const auto b_steps = divisions[0];
        const auto shared_tick = uint64_t{divisions[0]} * divisions[1];
        const auto shared_sample = start + ceil_ratio(shared_tick * minute_cycles, rate);
        due_at(transport, a_steps * divisions[0], shared_sample);
        due_at(transport, b_steps * divisions[1], shared_sample);
    }
}

SLATE_TEST(phase_edits_and_commands) {
    constexpr uint32_t initial_tempo = 120;
    constexpr uint32_t edited_tempo = 173;
    constexpr uint64_t old_rate = uint64_t{SLATE_AUDIO_FRAME_CYCLES} * initial_tempo * grid_ticks_per_quarter_note;
    constexpr uint64_t new_rate = uint64_t{SLATE_AUDIO_FRAME_CYCLES} * edited_tempo * grid_ticks_per_quarter_note;
    constexpr uint64_t edit = (minute_cycles + old_rate - 1) / old_rate;
    constexpr uint64_t play_after_edit = 8'111;
    constexpr uint64_t stop = edit + play_after_edit;
    constexpr uint64_t resume = stop + 593'101;
    constexpr uint64_t retained = edit * old_rate + play_after_edit * new_rate;
    SharedTransport transport{};
    transport.initialize();
    configure(transport, tempo_index, initial_tempo);
    transport.command(TransportCommand::start, 0);
    const auto initial_generation = due_at(transport, 1, edit);
    configure(transport, tempo_index, edited_tempo, edit);
    due_at(transport, 1, edit);
    assert_phase(transport, edit, edit * old_rate);
    assert_phase(transport, stop, retained);
    transport.command(TransportCommand::stop, stop);
    assert(transport.generation() != initial_generation);
    assert_phase(transport, resume, retained);
    TransportDue due{};
    const uint64_t next_tick = retained / minute_cycles + 1;
    assert(!transport.due(next_tick, stop, resume, due));
    transport.command(TransportCommand::resume, resume);
    const auto next_sample = resume + ceil_ratio(next_tick * minute_cycles - retained, new_rate);
    const auto resumed_generation = due_at(transport, next_tick, next_sample);
    assert(!transport.due(next_tick - 1, resume, next_sample, due));

    constexpr uint16_t spp = 473;
    const uint64_t spp_tick = uint64_t{spp} * grid_ticks_per_song_position;
    transport.command(TransportCommand::song_position, next_sample, spp);
    assert(transport.running() && transport.generation() != resumed_generation);
    assert_phase(transport, next_sample, spp_tick * minute_cycles);
    assert(!transport.due(spp_tick, next_sample, next_sample + 1, due));
    due_at(transport, spp_tick + 1, next_sample + ceil_ratio(minute_cycles, new_rate));
    transport.command(TransportCommand::start, next_sample);
    assert_phase(transport, next_sample, 0);
    due_at(transport, 0, next_sample);
}

SLATE_TEST(fractional_grid_due_preserves_onset_phase) {
    using namespace slate;
    constexpr uint32_t tempo = 173;
    constexpr uint64_t start = 37;
    constexpr uint64_t onset = start + 19;
    constexpr uint64_t duration_ticks = 48;
    SharedTransport transport{};
    transport.initialize();
    configure(transport, tempo_index, tempo);
    transport.command(TransportCommand::start, start);

    auto target = transport.position(onset);
    assert(target.sub_tick != 0);
    target.tick += duration_ticks;
    const uint64_t rate = uint64_t{SLATE_AUDIO_FRAME_CYCLES} * tempo * grid_ticks_per_quarter_note;
    const uint64_t expected = onset + ceil_ratio(duration_ticks * minute_cycles, rate);
    TransportDue due{};
    assert(transport.due(target, onset, expected + 1, due));
    assert(due.sample == expected);
    assert(!transport.due(target, onset, expected, due));

    const GridPosition invalid{0, UINT32_MAX};
    assert(!transport.due(invalid, onset, expected + 1, due));
}

struct ClockInput {
    static constexpr uint32_t initial_capture_us = UINT32_MAX - reference_pulse_us / 2;
    static constexpr uint64_t initial_sample = 41;
    SharedTransport transport{};

    ClockInput() {
        transport.initialize();
        configure(transport, source_index, SLATE_PARAMETER_TRANSPORT_CLOCK_SOURCE_DIN);
        transport.command(TransportCommand::start, initial_sample);
    }

    static uint64_t sample(uint32_t elapsed_us) {
        return initial_sample + ceil_ratio(uint64_t{elapsed_us} * SLATE_CORE_CLOCK_HZ,
                                           uint64_t{SLATE_MICROSECONDS_PER_SECOND} * SLATE_AUDIO_FRAME_CYCLES);
    }

    bool capture(uint32_t elapsed_us, uint64_t eligible_sample) {
        return transport.observe_clock({initial_capture_us + elapsed_us, sample(elapsed_us), eligible_sample});
    }

    bool capture(uint32_t elapsed_us) { return capture(elapsed_us, sample(elapsed_us)); }
};

SLATE_TEST(external_projection_and_confirmation) {
    for (const uint32_t period : {fastest_pulse_us, reference_pulse_us, slowest_pulse_us}) {
        ClockInput input;
        auto& transport = input.transport;
        TransportDue due{};
        input.capture(0);
        due_at(transport, 0, ClockInput::initial_sample);
        assert(!transport.due(1, ClockInput::initial_sample, ClockInput::sample(period), due));
        input.capture(0);
        input.capture(100);
        transport.observe_clock({ClockInput::initial_capture_us - 1, 0, ClockInput::initial_sample});
        input.capture(period);
        due_at(transport, grid_ticks_per_midi_clock, ClockInput::sample(period));
        const uint64_t mid_sample = ClockInput::sample(period + (period + 1) / 2);
        const uint64_t half_pulse_tick = grid_ticks_per_midi_clock + grid_ticks_per_midi_clock / 2;
        // The independent reference uses the exact half-period rather than the rounded wire timestamp.
        const uint64_t mid_reference = ClockInput::initial_sample + ceil_ratio(
            uint64_t{period} * 3 * SLATE_CORE_CLOCK_HZ,
            uint64_t{2} * SLATE_MICROSECONDS_PER_SECOND * SLATE_AUDIO_FRAME_CYCLES);
        assert(mid_reference <= mid_sample);
        due_at(transport, half_pulse_tick, mid_reference);
        const auto at_projection = ClockInput::sample(period * 2);
        const auto generation = due_at(transport, grid_ticks_per_midi_clock * 2, at_projection);
        const auto available_late = at_projection + SLATE_AUDIO_BLOCK_FRAMES;
        input.capture(period * 2, available_late);
        assert(transport.generation() == generation);
        assert(!transport.due(grid_ticks_per_midi_clock * 2, available_late, ClockInput::sample(period * 3), due));
        due_at(transport, grid_ticks_per_midi_clock * 3, ClockInput::sample(period * 3));
        assert(!transport.due(grid_ticks_per_midi_clock * 4, available_late, ClockInput::sample(period * 5), due));
    }

    ClockInput early;
    early.capture(0);
    early.capture(reference_pulse_us);
    constexpr uint32_t early_us = reference_pulse_us * 2 - 350;
    early.capture(early_us);
    due_at(early.transport, grid_ticks_per_midi_clock * 2, ClockInput::sample(early_us));
}

SLATE_TEST(late_pulse_offers_its_skipped_projection_once) {
    ClockInput input;
    auto& transport = input.transport;
    TransportDue due{};
    input.capture(0);
    input.capture(reference_pulse_us);
    const uint64_t half_pulse_tick = grid_ticks_per_midi_clock * 2 + grid_ticks_per_midi_clock / 2;
    const auto eligible = ClockInput::sample(reference_pulse_us * 2 + reference_pulse_us * 3 / 4);
    assert(!transport.due(half_pulse_tick, ClockInput::sample(reference_pulse_us), eligible, due));
    input.capture(reference_pulse_us * 2, eligible);
    assert(transport.due(half_pulse_tick, eligible, eligible + SLATE_AUDIO_BLOCK_FRAMES, due) && due.sample == eligible);
    assert(!transport.due(half_pulse_tick, eligible + 1, eligible + 2 * SLATE_AUDIO_BLOCK_FRAMES, due));
    const auto later = grid_ticks_per_midi_clock * 3;
    assert(transport.due(later, eligible, ClockInput::sample(reference_pulse_us * 4), due) &&
           due.sample > eligible);
}

SLATE_TEST(fastest_clock_keeps_a_jittered_pulse) {
    constexpr uint32_t delay_us = 3000;
    ClockInput input;
    auto& transport = input.transport;
    uint32_t elapsed_us = 0;
    assert(input.capture(elapsed_us));
    for (uint32_t pulse = 1; pulse <= 4; ++pulse) assert(input.capture(elapsed_us += fastest_pulse_us));
    assert(input.capture(elapsed_us + fastest_pulse_us + delay_us));
    assert(input.capture(elapsed_us += 2 * fastest_pulse_us));
    assert(transport.position(ClockInput::sample(elapsed_us)).tick == 6 * grid_ticks_per_midi_clock);
    assert(!input.capture(elapsed_us + fastest_pulse_us - delay_us));
    assert(!input.capture(elapsed_us + fastest_pulse_us - delay_us + 1));
    assert(transport.position(ClockInput::sample(elapsed_us)).tick == 6 * grid_ticks_per_midi_clock);
}

SLATE_TEST(external_endpoint_jitter_preserves_phase_and_bounds_projection) {
    constexpr uint32_t fastest_intervals[] = {8000, 8000, 9000};
    constexpr uint32_t slowest_intervals[] = {126000, 124000};
    constexpr uint32_t pulse_count = 120;
    for (const bool fastest : {true, false}) {
        ClockInput input;
        auto& transport = input.transport;
        const auto generation = transport.generation();
        assert(input.capture(0));
        uint32_t elapsed_us = 0;
        for (uint32_t pulse = 0; pulse < pulse_count; ++pulse) {
            const auto interval = fastest ? fastest_intervals[pulse % 3] : slowest_intervals[pulse % 2];
            elapsed_us += interval;
            transport.check_clock_loss(ClockInput::initial_capture_us + elapsed_us, ClockInput::sample(elapsed_us));
            assert(input.capture(elapsed_us));
            assert(transport.state() == TransportState::playing && transport.generation() == generation);
            const auto tick = (pulse + 1) * grid_ticks_per_midi_clock;
            assert(transport.position(ClockInput::sample(elapsed_us)).tick == tick);
            const auto period = interval < fastest_pulse_us ? fastest_pulse_us :
                                interval > slowest_pulse_us ? slowest_pulse_us : interval;
            due_at(transport, tick + grid_ticks_per_midi_clock, ClockInput::sample(elapsed_us + period));
        }
    }

    ClockInput too_fast;
    assert(too_fast.capture(0));
    assert(!too_fast.capture(fastest_pulse_us - endpoint_tolerance_us - 1));
    assert(too_fast.capture(fastest_pulse_us - endpoint_tolerance_us));
    assert(too_fast.transport.state() == TransportState::playing);

    ClockInput too_slow;
    assert(too_slow.capture(0));
    assert(too_slow.capture(slowest_pulse_us));
    const auto generation = too_slow.transport.generation();
    assert(too_slow.capture(2 * slowest_pulse_us + endpoint_tolerance_us + 1));
    assert(too_slow.transport.state() == TransportState::lost);
    assert(too_slow.transport.generation() != generation);
}

SLATE_TEST(external_loss_and_frozen_position) {
    ClockInput input;
    auto& transport = input.transport;
    constexpr uint32_t late_us = reference_pulse_us * 3;
    const auto late_sample = ClockInput::sample(late_us);
    const auto reacquired_sample = ClockInput::sample(late_us + reference_pulse_us);
    input.capture(0);
    input.capture(reference_pulse_us);
    const auto old_generation = transport.generation();
    transport.check_clock_loss(ClockInput::initial_capture_us + late_us, late_sample);
    assert(transport.running() && transport.generation() != old_generation);
    const auto frozen = transport.position(late_sample);
    const auto generation = transport.generation();
    assert(frozen.tick == grid_ticks_per_midi_clock * 2 && frozen.sub_tick == 0);
    input.capture(late_us);
    assert(transport.generation() == generation);
    assert(transport.position(reacquired_sample - 1).tick == frozen.tick);
    TransportDue due{};
    assert(!transport.due(frozen.tick, late_sample, reacquired_sample, due));
    assert(!transport.due(frozen.tick + 1, late_sample, reacquired_sample, due));
    input.capture(late_us + reference_pulse_us);
    due_at(transport, frozen.tick + grid_ticks_per_midi_clock, reacquired_sample);
    assert(!transport.due(frozen.tick + 1, reacquired_sample, reacquired_sample + SLATE_AUDIO_BLOCK_FRAMES, due));

    transport.command(TransportCommand::stop, reacquired_sample);
    const auto stopped = transport.position(reacquired_sample);
    input.capture(late_us + reference_pulse_us * 2);
    const auto restart_sample = ClockInput::sample(late_us + reference_pulse_us * 3);
    assert(transport.position(restart_sample).tick == stopped.tick);
    transport.command(TransportCommand::resume, restart_sample);
    input.capture(late_us + reference_pulse_us * 3);
    assert(!transport.due(stopped.tick, restart_sample, restart_sample + SLATE_AUDIO_BLOCK_FRAMES, due));
    due_at(transport, stopped.tick + grid_ticks_per_midi_clock,
           restart_sample + ceil_ratio(uint64_t{reference_pulse_us} * core_cycles_per_microsecond,
                                        SLATE_AUDIO_FRAME_CYCLES));

    ClockInput gap;
    gap.capture(0);
    gap.capture(reference_pulse_us);
    const auto before_gap = gap.transport.generation();
    gap.capture(late_us);
    assert(gap.transport.generation() != before_gap);
    assert(!gap.transport.due(frozen.tick + 1, late_sample, reacquired_sample, due));

    ClockInput no_pulse;
    const auto no_pulse_generation = no_pulse.transport.generation();
    constexpr uint32_t expired_acquisition_us = slowest_pulse_us + endpoint_tolerance_us + 100;
    no_pulse.transport.check_clock_loss(ClockInput::initial_capture_us + expired_acquisition_us,
                                        ClockInput::sample(expired_acquisition_us));
    assert(no_pulse.transport.generation() != no_pulse_generation);
}

SLATE_TEST(external_start_offers_origin_with_expired_stopped_observation) {
    constexpr uint32_t delayed_us = slowest_pulse_us + endpoint_tolerance_us + 100;
    const auto start = ClockInput::sample(delayed_us);
    for (const bool pulse_at_start : {false, true}) {
        ClockInput input;
        auto& transport = input.transport;
        transport.command(TransportCommand::stop, ClockInput::initial_sample);
        input.capture(0);
        transport.command(TransportCommand::start, start);
        if (pulse_at_start) input.capture(delayed_us, start);
        else transport.check_clock_loss(ClockInput::initial_capture_us + delayed_us, start);
        due_at(transport, 0, start);
        assert(transport.state() == TransportState::waiting);
    }
}

SLATE_TEST(modulation_tempo_stays_independent_of_transport_position) {
    ClockInput input;
    auto& transport = input.transport;
    constexpr uint64_t start = ClockInput::initial_sample;
    assert(transport.modulation_point(start).ticks_per_sample == 0);
    assert(input.capture(0));
    assert(transport.modulation_point(start).ticks_per_sample == 0);
    assert(input.capture(reference_pulse_us));
    const auto sample = ClockInput::sample(reference_pulse_us);
    const auto acquired = transport.modulation_point(sample);
    assert(acquired.ticks_per_sample > 0 && acquired.running);
    constexpr double native_rate = 168000000.0 / 3997.0;
    constexpr double expected_tick_rate = 8.0 * 1000000.0 / reference_pulse_us;
    assert(std::abs(acquired.ticks_per_sample * native_rate - expected_tick_rate) < 0.001);

    const auto late = ClockInput::sample(reference_pulse_us * 3);
    transport.check_clock_loss(ClockInput::initial_capture_us + reference_pulse_us * 3, late);
    const auto lost = transport.modulation_point(late);
    assert(lost.ticks_per_sample == acquired.ticks_per_sample);
    assert(lost.position_revision == acquired.position_revision);
    transport.command(TransportCommand::stop, late);
    transport.command(TransportCommand::song_position, late, 2);
    const auto positioned = transport.modulation_point(late);
    assert(!positioned.running && positioned.position.tick == 2 * grid_ticks_per_song_position);
    assert(positioned.position_revision != lost.position_revision);
    assert(positioned.ticks_per_sample == acquired.ticks_per_sample);
    configure(transport, source_index, SLATE_PARAMETER_TRANSPORT_CLOCK_SOURCE_USB, late);
    const auto waiting = transport.modulation_point(late);
    assert(waiting.ticks_per_sample == 0);
    assert(waiting.position_revision == positioned.position_revision);

    configure(transport, source_index, SLATE_PARAMETER_TRANSPORT_CLOCK_SOURCE_INTERNAL_MASTER, late);
    for (int bpm : {20, 300}) {
        configure(transport, tempo_index, bpm, late);
        const auto internal = transport.modulation_point(late);
        assert(internal.ticks_per_sample > 0 && !internal.running);
        assert(std::abs(internal.ticks_per_sample * native_rate - bpm * 192.0 / 60.0) < 0.001);
    }
}

constexpr uint32_t loop_tempo_bpm = 120;
constexpr uint64_t loop_start_sample = SLATE_AUDIO_BLOCK_FRAMES;
constexpr uint32_t loop_index_cycle_repeats = 2;
constexpr uint32_t chance_draws = 200000;
constexpr uint32_t chance_tolerance_per_mille = 5;
constexpr uint32_t per_mille = 1000;

uint64_t sample_of_tick(uint64_t tick) {
    const uint64_t rate = uint64_t{SLATE_AUDIO_FRAME_CYCLES} * loop_tempo_bpm * grid_ticks_per_quarter_note;
    return loop_start_sample + ceil_ratio(tick * minute_cycles, rate);
}

void start_loop_clock(SharedTransport& transport, int32_t bars, int32_t start_loop) {
    transport.initialize();
    configure(transport, tempo_index, loop_tempo_bpm);
    configure(transport, SLATE_PARAMETER_TRANSPORT_LOOP_BARS, bars);
    configure(transport, SLATE_PARAMETER_TRANSPORT_START_LOOP, start_loop);
    transport.command(TransportCommand::start, loop_start_sample);
}

bool loop_passes(uint8_t a, uint8_t b, uint16_t loop) {
    uint32_t chance = 0;
    return step_condition_passes(step_condition_canonical[step_condition_loop_position(a, b)], loop, chance);
}

SLATE_TEST(every_ab_condition_repeats_over_the_loop_cycle) {
    SharedTransport transport{};
    start_loop_clock(transport, 1, 1);
    uint32_t passes[step_condition_loop_maximum + 1][step_condition_loop_maximum + 1]{};
    for (uint32_t loop = 0; loop < loop_index_cycle_repeats * step_condition_loop_cycle; ++loop) {
        const uint64_t first = uint64_t{loop} * grid_ticks_per_bar;
        const auto index = transport.loop_index(first);
        assert(index == loop % step_condition_loop_cycle);
        assert(transport.loop_index(first + grid_ticks_per_bar - 1) == index);
        for (uint8_t b = 1; b <= step_condition_loop_maximum; ++b) {
            uint8_t passing = 0;
            for (uint8_t a = 1; a <= b; ++a) {
                const bool passed = loop_passes(a, b, index);
                assert(passed == (loop % b == a - 1u));
                passes[a][b] += passed;
                passing += passed;
            }
            assert(passing == 1);
        }
    }
    for (uint8_t b = 1; b <= step_condition_loop_maximum; ++b)
        for (uint8_t a = 1; a <= b; ++a)
            assert(passes[a][b] == loop_index_cycle_repeats * step_condition_loop_cycle / b);
}

SLATE_TEST(chance_conditions_pass_at_their_rates_and_leave_loop_codes_alone) {
    for (uint8_t chance = 0; chance < step_condition_chance_codes; ++chance) {
        uint32_t state = step_condition_chance_seeds[0];
        uint32_t passed = 0;
        const auto code = step_condition_canonical[step_condition_loop_codes + chance];
        for (uint32_t draw = 0; draw < chance_draws; ++draw) passed += step_condition_passes(code, 0, state);
        const int64_t expected = int64_t{chance_draws} * step_condition_chance_percent[chance] / step_condition_percent_scale;
        const int64_t error = int64_t{passed} - expected;
        assert((error < 0 ? -error : error) * per_mille <= int64_t{chance_draws} * chance_tolerance_per_mille);
    }
    uint32_t state = step_condition_chance_seeds[0];
    for (uint16_t loop = 0; loop < step_condition_loop_cycle; ++loop) {
        (void)step_condition_passes(step_condition_always, loop, state);
        (void)step_condition_passes(step_condition_canonical[step_condition_loop_position(2, 3)], loop, state);
    }
    assert(state == step_condition_chance_seeds[0]);
}

SLATE_TEST(loop_length_start_loop_and_reset) {
    SharedTransport transport{};
    constexpr uint8_t bars = 4;
    constexpr uint8_t start_loop = 3;
    start_loop_clock(transport, bars, start_loop);
    const uint64_t loop_ticks = uint64_t{bars} * grid_ticks_per_bar;
    for (uint32_t loop = 0; loop < 3; ++loop) {
        const auto first = loop * loop_ticks;
        assert(transport.loop_index(first) == start_loop - 1u + loop);
        assert(transport.loop_index(first + loop_ticks - 1) == start_loop - 1u + loop);
        for (uint8_t bar = 0; bar < bars; ++bar)
            assert(transport.loop_bar(first + bar * uint64_t{grid_ticks_per_bar}) == bar);
    }

    // LOOP renumbers the running loop; the loop boundaries stay where they are.
    constexpr int32_t jumped_loop = 7;
    const uint64_t jump_tick = loop_ticks + grid_ticks_per_bar;
    configure(transport, SLATE_PARAMETER_TRANSPORT_LOOP, jumped_loop, sample_of_tick(jump_tick));
    assert(transport.loop_index(jump_tick) == jumped_loop - 1u);
    assert(transport.loop_index(2 * loop_ticks - 1) == jumped_loop - 1u);
    assert(transport.loop_index(2 * loop_ticks) == jumped_loop);
    // Reset to Start Loop.
    slate_parameter_value start{};
    assert(transport.read_setting(SLATE_PARAMETER_TRANSPORT_START_LOOP, start) && start.discrete == start_loop);
    configure(transport, SLATE_PARAMETER_TRANSPORT_LOOP, start.discrete, sample_of_tick(2 * loop_ticks + 1));
    assert(transport.loop_index(2 * loop_ticks + 1) == start_loop - 1u);
    assert(transport.loop_index(3 * loop_ticks) == start_loop);

    // The loop number is not a Project field; Start Loop and the length are.
    const auto revision = transport.project_revision();
    configure(transport, SLATE_PARAMETER_TRANSPORT_LOOP, jumped_loop, sample_of_tick(2 * loop_ticks + 2));
    assert(transport.project_revision() == revision);
    configure(transport, SLATE_PARAMETER_TRANSPORT_START_LOOP, start_loop + 1, sample_of_tick(2 * loop_ticks + 3));
    assert(transport.project_revision() == revision + 1);

    // LOOP shows and sets the whole count, beyond 8, up to the loop cycle.
    assert(slate_parameters[SLATE_PARAMETER_TRANSPORT_LOOP].maximum == step_condition_loop_cycle);
    constexpr int32_t late_loop = 11;
    configure(transport, SLATE_PARAMETER_TRANSPORT_LOOP, late_loop, sample_of_tick(2 * loop_ticks + 4));
    assert(transport.loop_index(2 * loop_ticks + 4) == late_loop - 1u);
    transport.observe_loop(sample_of_tick(2 * loop_ticks + 4));
    slate_parameter_value shown{};
    assert(transport.read_setting(SLATE_PARAMETER_TRANSPORT_LOOP, shown) && shown.discrete == late_loop);
    configure(transport, SLATE_PARAMETER_TRANSPORT_LOOP, step_condition_loop_cycle, sample_of_tick(2 * loop_ticks + 5));
    assert(transport.loop_index(3 * loop_ticks) == 0);

    // A new start counts again from Start Loop.
    transport.command(TransportCommand::stop, sample_of_tick(3 * loop_ticks));
    transport.command(TransportCommand::start, sample_of_tick(3 * loop_ticks) + SLATE_AUDIO_BLOCK_FRAMES);
    assert(transport.loop_index(0) == start_loop);
}

SLATE_TEST(loop_length_edit_waits_for_the_loop_boundary) {
    SharedTransport transport{};
    constexpr uint8_t old_bars = 2;
    constexpr uint8_t new_bars = 3;
    start_loop_clock(transport, old_bars, 1);
    const uint64_t old_loop_ticks = uint64_t{old_bars} * grid_ticks_per_bar;
    const uint64_t new_loop_ticks = uint64_t{new_bars} * grid_ticks_per_bar;
    const uint64_t edit_tick = old_loop_ticks + grid_ticks_per_bar;
    configure(transport, SLATE_PARAMETER_TRANSPORT_LOOP_BARS, new_bars, sample_of_tick(edit_tick));
    const uint64_t boundary = 2 * old_loop_ticks;
    assert(transport.loop_index(edit_tick) == 1);
    assert(transport.loop_index(boundary - 1) == 1);
    assert(transport.loop_index(boundary) == 2);
    assert(transport.loop_index(boundary + new_loop_ticks - 1) == 2);
    assert(transport.loop_index(boundary + new_loop_ticks) == 3);
    assert(transport.loop_bar(boundary + 2 * grid_ticks_per_bar) == 2);
    assert(transport.loop_bar(boundary + new_loop_ticks) == 0);
}
}
