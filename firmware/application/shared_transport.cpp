/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "shared_transport.h"
#include <algorithm>
#include "audio_block_timing.h"
#include "integer_division.h"
#include "step_condition.h"

namespace {
constexpr uint32_t microseconds_per_minute = slate::seconds_per_minute * SLATE_MICROSECONDS_PER_SECOND;
constexpr uint32_t microseconds_per_midi_clock_at_one_bpm = microseconds_per_minute / slate::midi_clocks_per_quarter_note;
constexpr uint32_t phase_units_per_tick = slate::grid_sub_ticks_per_tick;
constexpr uint32_t phase_units_per_pulse = phase_units_per_tick * slate::grid_ticks_per_midi_clock;
// Largest whole tick whose phase, with the largest final sub-tick, still fits 64 bits.
constexpr uint64_t maximum_whole_ticks = UINT64_MAX / phase_units_per_tick;
constexpr uint32_t maximum_final_sub_ticks = static_cast<uint32_t>(UINT64_MAX % phase_units_per_tick);
constexpr float external_ticks_microseconds_per_sample =
    static_cast<float>(slate::grid_ticks_per_midi_clock * SLATE_AUDIO_FRAME_CYCLES) /
        slate::core_cycles_per_microsecond;
constexpr uint32_t pulse_interval_tolerance_us = 1000;
constexpr uint32_t single_pulse_span = 1;
constexpr uint32_t paired_pulse_span = 2;
constexpr uint32_t missing_pulse_gap_numerator = 3;
constexpr uint32_t missing_pulse_gap_denominator = 2;

uint32_t minimum_pulse_interval_us() {
    return microseconds_per_midi_clock_at_one_bpm /
           static_cast<uint32_t>(slate_parameters[SLATE_PARAMETER_TRANSPORT_INTERNAL_TEMPO].maximum);
}

uint32_t maximum_pulse_interval_us() {
    const auto slowest_bpm = static_cast<uint32_t>(slate_parameters[SLATE_PARAMETER_TRANSPORT_INTERNAL_TEMPO].minimum);
    return (microseconds_per_midi_clock_at_one_bpm + slowest_bpm - 1) / slowest_bpm;
}

uint32_t maximum_capture_interval_us() {
    return maximum_pulse_interval_us() + pulse_interval_tolerance_us;
}

uint64_t saturating_add(uint64_t base, uint64_t increase) {
    return increase <= UINT64_MAX - base ? base + increase : UINT64_MAX;
}
}

void slate::SharedTransport::initialize() {
    *this = {};
    boundary_tick_ = no_boundary_tick;
    tempo_bpm_ = SLATE_PARAMETER_TRANSPORT_INTERNAL_TEMPO_DEFAULT_STARTUP;
    source_ = static_cast<ClockSource>(SLATE_PARAMETER_TRANSPORT_CLOCK_SOURCE_DEFAULT_STARTUP);
    launch_ = static_cast<LaunchMode>(SLATE_PARAMETER_TRANSPORT_LAUNCH_DEFAULT_STARTUP);
    loop_bars_ = SLATE_PARAMETER_TRANSPORT_LOOP_BARS_DEFAULT_STARTUP;
    start_loop_ = SLATE_PARAMETER_TRANSPORT_START_LOOP_DEFAULT_STARTUP;
    restart_loop();
}

void slate::SharedTransport::restart_loop() {
    loop_current_ = {0, static_cast<uint16_t>(start_loop_ - 1u), loop_bars_};
    loop_previous_ = loop_current_;
    loop_switch_tick_ = 0;
    observed_loop_ = loop_current_.offset;
    observed_bar_ = 0;
}

uint16_t slate::SharedTransport::loop_index(uint64_t tick) const {
    const auto& segment = this->segment(tick);
    if (segment.bars == 0) return segment.offset;
    const uint64_t elapsed = tick > segment.anchor_tick ? tick - segment.anchor_tick : 0;
    const auto loops = divide_u64_by_u32(elapsed, uint32_t{segment.bars} * grid_ticks_per_bar).whole;
    return static_cast<uint16_t>(
        (divide_u64_by_u32(loops, step_condition_loop_cycle).remainder + segment.offset) % step_condition_loop_cycle);
}

uint8_t slate::SharedTransport::loop_bar(uint64_t tick) const {
    const auto& segment = this->segment(tick);
    if (segment.bars == 0) return 0;
    const uint64_t elapsed = tick > segment.anchor_tick ? tick - segment.anchor_tick : 0;
    return static_cast<uint8_t>(divide_u64_by_u32(divide_u64_by_u32(elapsed, grid_ticks_per_bar).whole,
                                                  segment.bars).remainder);
}

void slate::SharedTransport::set_loop(uint16_t number, uint64_t tick) {
    const uint16_t target = static_cast<uint16_t>(number - 1u);
    const uint16_t shift = static_cast<uint16_t>(
        (target + step_condition_loop_cycle - loop_index(tick)) % step_condition_loop_cycle);
    loop_previous_.offset = static_cast<uint16_t>((loop_previous_.offset + shift) % step_condition_loop_cycle);
    loop_current_.offset = static_cast<uint16_t>((loop_current_.offset + shift) % step_condition_loop_cycle);
    observed_loop_ = loop_index(tick);
}

void slate::SharedTransport::set_loop_bars(uint8_t bars, uint64_t tick) {
    loop_bars_ = bars;
    if (tick < loop_switch_tick_) {
        loop_current_.bars = bars;
        return;
    }
    const auto& segment = loop_current_;
    const uint32_t loop_ticks = uint32_t{segment.bars ? segment.bars : uint8_t{1}} * grid_ticks_per_bar;
    const uint64_t elapsed = tick > segment.anchor_tick ? tick - segment.anchor_tick : 0;
    const uint64_t boundary = segment.anchor_tick + (divide_u64_by_u32(elapsed, loop_ticks).whole + 1) * loop_ticks;
    loop_previous_ = loop_current_;
    loop_current_ = {boundary, loop_index(boundary), bars};
    loop_switch_tick_ = boundary;
}

void slate::SharedTransport::publish_loop_settings(slate_parameter_value bars, slate_parameter_value start_loop) {
    if (loop_bars_ != static_cast<uint8_t>(bars.discrete) || start_loop_ != static_cast<uint8_t>(start_loop.discrete))
        ++project_revision_;
    loop_bars_ = static_cast<uint8_t>(bars.discrete);
    start_loop_ = static_cast<uint8_t>(start_loop.discrete);
    restart_loop();
}
slate::TransportState slate::SharedTransport::state() const {
    if (!running_) return TransportState::stopped;
    if (source_ == ClockSource::internal_master || (anchored_ && period_us_ != 0))
        return TransportState::playing;
    return lost_ ? TransportState::lost : TransportState::waiting;
}
bool slate::SharedTransport::read_setting(uint32_t parameter, slate_parameter_value& value) const {
    if (parameter == SLATE_PARAMETER_TRANSPORT_CLOCK_SOURCE) value.discrete = static_cast<int32_t>(source_);
    else if (parameter == SLATE_PARAMETER_TRANSPORT_INTERNAL_TEMPO) value.discrete = static_cast<int32_t>(tempo_bpm_);
    else if (parameter == SLATE_PARAMETER_TRANSPORT_LAUNCH) value.discrete = static_cast<int32_t>(launch_);
    else if (parameter == SLATE_PARAMETER_TRANSPORT_LOOP_BARS) value.discrete = loop_bars_;
    else if (parameter == SLATE_PARAMETER_TRANSPORT_START_LOOP) value.discrete = start_loop_;
    else if (parameter == SLATE_PARAMETER_TRANSPORT_LOOP)
        value.discrete = observed_loop_ + 1;
    else return false;
    return true;
}

bool slate::SharedTransport::write_setting(uint32_t parameter, slate_parameter_value value, uint64_t sample) {
    if (parameter != SLATE_PARAMETER_TRANSPORT_CLOCK_SOURCE && parameter != SLATE_PARAMETER_TRANSPORT_INTERNAL_TEMPO &&
        parameter != SLATE_PARAMETER_TRANSPORT_LAUNCH && parameter != SLATE_PARAMETER_TRANSPORT_LOOP_BARS &&
        parameter != SLATE_PARAMETER_TRANSPORT_START_LOOP && parameter != SLATE_PARAMETER_TRANSPORT_LOOP) return false;
    if (!slate_parameter_validate(parameter, value)) return false;
    if (parameter == SLATE_PARAMETER_TRANSPORT_LOOP_BARS) {
        if (static_cast<uint8_t>(value.discrete) != loop_bars_) {
            set_loop_bars(static_cast<uint8_t>(value.discrete), position(sample).tick);
            ++project_revision_;
        }
    } else if (parameter == SLATE_PARAMETER_TRANSPORT_START_LOOP) {
        if (static_cast<uint8_t>(value.discrete) != start_loop_) ++project_revision_;
        start_loop_ = static_cast<uint8_t>(value.discrete);
    } else if (parameter == SLATE_PARAMETER_TRANSPORT_LOOP) {
        set_loop(static_cast<uint16_t>(value.discrete), position(sample).tick);
    } else if (parameter == SLATE_PARAMETER_TRANSPORT_LAUNCH) {
        launch_ = static_cast<LaunchMode>(value.discrete);
    } else if (parameter == SLATE_PARAMETER_TRANSPORT_CLOCK_SOURCE) {
        const auto source = static_cast<ClockSource>(value.discrete);
        if (source_ != source) {
            invalidate_clock(sample);
            source_ = source;
            external_modulation_ticks_per_sample_ = 0;
            lost_ = false;
        }
    } else if (tempo_bpm_ != static_cast<uint32_t>(value.discrete)) {
        if (source_ == ClockSource::internal_master && running_) {
            const auto phase = phase_at(sample);
            auto boundary_tick = sample == eligible_sample_ ? boundary_tick_ : no_boundary_tick;
            const auto tick = divide_u64_constant<phase_units_per_tick, uint64_t>(phase).whole;
            if (sample > anchor_sample_ && tick > position(sample - 1).tick)
                boundary_tick = tick;
            reanchor(phase, sample, boundary_tick);
        }
        tempo_bpm_ = static_cast<uint32_t>(value.discrete);
        ++project_revision_;
    }
    return true;
}

void slate::SharedTransport::publish_stopped_tempo(slate_parameter_value value, uint64_t sample) {
    reanchor(0, sample);
    observed_ = running_ = lost_ = false;
    period_us_ = 0;
    ++generation_;
    ++position_revision_;
    if (tempo_bpm_ == static_cast<uint32_t>(value.discrete)) return;
    tempo_bpm_ = static_cast<uint32_t>(value.discrete);
    ++project_revision_;
}

void slate::SharedTransport::reanchor(uint64_t phase, uint64_t sample, uint64_t boundary_tick) {
    phase_ = phase;
    anchor_sample_ = sample;
    eligible_sample_ = sample;
    anchored_ = false;
    pulse_remainder_cycles_ = 0;
    boundary_tick_ = boundary_tick;
}

void slate::SharedTransport::command(TransportCommand action, uint64_t sample, uint16_t song_position) {
    switch (action) {
    case TransportCommand::start:
        reanchor(0, sample, 0);
        restart_loop();
        running_ = true;
        lost_ = false;
        ++position_revision_;
        break;
    case TransportCommand::stop:
        reanchor(phase_at(sample), sample);
        running_ = false;
        break;
    case TransportCommand::resume:
        if (running_) return;
        reanchor(phase_, sample);
        running_ = true;
        break;
    case TransportCommand::song_position:
        reanchor(uint64_t{song_position} * grid_ticks_per_song_position * phase_units_per_tick, sample);
        ++position_revision_;
        break;
    }
    ++generation_;
}

uint32_t slate::SharedTransport::pulse_gap_us() const {
    return period_us_ == 0 ? maximum_capture_interval_us() :
        (period_us_ * missing_pulse_gap_numerator + missing_pulse_gap_denominator - 1) /
            missing_pulse_gap_denominator;
}

void slate::SharedTransport::invalidate_clock(uint64_t sample) {
    reanchor(phase_at(sample), sample);
    observed_ = false;
    period_us_ = 0;
    ++generation_;
}

void slate::SharedTransport::retire_clock(uint64_t sample) {
    if (source_ != ClockSource::internal_master && (observed_ || boundary_tick_ != no_boundary_tick)) {
        invalidate_clock(sample);
        lost_ = true;
    }
}

void slate::SharedTransport::expire_observations(uint64_t sample) {
    if (boundary_tick_ == 0 && eligible_sample_ == sample) {
        // A stale observation from before START does not consume its new origin.
        reanchor(0, sample, 0);
        observed_ = false;
        period_us_ = 0;
    } else {
        retire_clock(sample);
    }
}

void slate::SharedTransport::check_clock_loss(uint32_t now_us, uint64_t sample) {
    if (observed_) {
        if (static_cast<int32_t>(now_us - last_capture_us_) > static_cast<int32_t>(pulse_gap_us()))
            expire_observations(sample);
    } else if (source_ != ClockSource::internal_master && boundary_tick_ != no_boundary_tick && sample > anchor_sample_ &&
               sample - anchor_sample_ > maximum_capture_interval_us() * core_cycles_per_microsecond / SLATE_AUDIO_FRAME_CYCLES) {
        retire_clock(sample);
    }
}

bool slate::SharedTransport::observe_clock(const ClockObservation& observation) {
    if (source_ == ClockSource::internal_master) return false;
    uint32_t interval_us = 0;
    if (observed_) {
        const int32_t elapsed_us = static_cast<int32_t>(observation.capture_us - last_capture_us_);
        const uint32_t pulses = previous_interval_us_ == 0 ? single_pulse_span : paired_pulse_span;
        const int64_t spanned_us = int64_t{elapsed_us} + previous_interval_us_;
        if (elapsed_us < 0 ||
            spanned_us < int64_t{pulses} * minimum_pulse_interval_us() - pulse_interval_tolerance_us) return false;
        interval_us = static_cast<uint32_t>(elapsed_us);
        if (interval_us > maximum_capture_interval_us() || interval_us > pulse_gap_us()) {
            expire_observations(observation.eligible_sample);
            interval_us = 0;
        }
    }

    if (running_) {
        if (anchored_) {
            // A projected boundary that is already behind the renderer is only confirmed here.
            const bool offer_boundary = period_us_ == 0 ||
                projected_external_sample(phase_units_per_pulse) >= observation.eligible_sample;
            const uint32_t elapsed_cycles = interval_us * core_cycles_per_microsecond + pulse_remainder_cycles_;
            anchor_sample_ += elapsed_cycles / SLATE_AUDIO_FRAME_CYCLES;
            pulse_remainder_cycles_ = elapsed_cycles % SLATE_AUDIO_FRAME_CYCLES;
            phase_ = saturating_add(phase_, phase_units_per_pulse);
            const auto capture_sample = anchor_sample_ + (pulse_remainder_cycles_ != 0);
            eligible_sample_ = capture_sample > observation.eligible_sample ? capture_sample : observation.eligible_sample;
            const auto phase = divide_u64_constant<phase_units_per_tick, uint64_t>(phase_);
            boundary_tick_ = offer_boundary && phase.remainder == 0 ? phase.whole : no_boundary_tick;
            lost_ = false;
        } else {
            const auto boundary_tick = eligible_sample_ == observation.eligible_sample ? boundary_tick_ : no_boundary_tick;
            reanchor(phase_, observation.mapped_capture_sample, boundary_tick);
            eligible_sample_ = observation.eligible_sample;
            anchored_ = true;
        }
    }
    last_capture_us_ = observation.capture_us;
    previous_interval_us_ = interval_us;
    period_us_ = interval_us == 0 ? 0 : std::clamp(interval_us, minimum_pulse_interval_us(), maximum_pulse_interval_us());
    if (period_us_ != 0)
        external_modulation_ticks_per_sample_ = external_ticks_microseconds_per_sample / static_cast<float>(period_us_);
    observed_ = true;
    return true;
}

uint64_t slate::SharedTransport::phase_at(uint64_t sample) const {
    if (!running_ || sample <= anchor_sample_) return phase_;
    const uint64_t elapsed_samples = sample - anchor_sample_;
    if (source_ == ClockSource::internal_master) {
        const uint32_t phase_per_sample = tempo_bpm_ * SLATE_AUDIO_FRAME_CYCLES;
        if (elapsed_samples > UINT32_MAX && elapsed_samples > divide_u64_by_u32(UINT64_MAX, phase_per_sample).whole)
            return UINT64_MAX;
        return saturating_add(phase_, elapsed_samples * phase_per_sample);
    }
    if (!anchored_ || period_us_ == 0) return phase_;
    const uint32_t period_cycles = period_us_ * core_cycles_per_microsecond;
    const uint32_t end_cycles = period_cycles + pulse_remainder_cycles_;
    if (elapsed_samples > end_cycles / SLATE_AUDIO_FRAME_CYCLES)
        return saturating_add(phase_, phase_units_per_pulse);
    const uint32_t elapsed_cycles = static_cast<uint32_t>(elapsed_samples) * SLATE_AUDIO_FRAME_CYCLES -
        pulse_remainder_cycles_;
    const auto progress = divide_u64_by_u32(uint64_t{elapsed_cycles} * phase_units_per_pulse, period_cycles);
    return saturating_add(phase_, progress.whole);
}

uint64_t slate::SharedTransport::projected_external_sample(uint64_t phase_delta) const {
    const uint32_t period_cycles = period_us_ * core_cycles_per_microsecond;
    const auto elapsed = divide_u64_constant<phase_units_per_pulse>(phase_delta * period_cycles);
    const uint32_t cycles = elapsed.whole + (elapsed.remainder != 0) + pulse_remainder_cycles_;
    return anchor_sample_ + (cycles + SLATE_AUDIO_FRAME_CYCLES - 1) / SLATE_AUDIO_FRAME_CYCLES;
}

slate::GridPosition slate::SharedTransport::position(uint64_t sample) const {
    const auto phase = divide_u64_constant<phase_units_per_tick, uint64_t>(phase_at(sample));
    return {phase.whole, phase.remainder};
}

slate::ModulationClockPoint slate::SharedTransport::modulation_point(uint64_t sample) const {
    float ticks_per_sample = external_modulation_ticks_per_sample_;
    if (source_ == ClockSource::internal_master) {
        constexpr float ticks_per_sample_per_bpm =
            static_cast<float>(SLATE_AUDIO_FRAME_CYCLES) / grid_sub_ticks_per_tick;
        ticks_per_sample = static_cast<float>(tempo_bpm_) * ticks_per_sample_per_bpm;
    }
    return {position(sample), ticks_per_sample, position_revision_, running_};
}

uint64_t slate::SharedTransport::first_grid_tick(uint64_t sample, uint16_t division_ticks) const {
    uint64_t first = position(sample == 0 ? 0 : sample - 1).tick + 1;
    if (sample <= eligible_sample_ && boundary_tick_ != no_boundary_tick) first = boundary_tick_;
    const auto division = divide_u64_by_u32(first, division_ticks);
    return (division.whole + (division.remainder != 0)) * division_ticks;
}

slate::TransportWindow slate::SharedTransport::window(uint64_t first_sample, uint64_t end_sample) const {
    TransportWindow window{first_sample, end_sample, first_sample, 0, 0};
    if (running_ && source_ == ClockSource::internal_master && first_sample < end_sample) {
        window.previous_sample = first_sample > anchor_sample_ ? first_sample - 1 : anchor_sample_;
        window.previous_phase = phase_at(window.previous_sample);
        window.last_phase = phase_at(end_sample - 1);
    }
    return window;
}

bool slate::SharedTransport::due(uint64_t tick, const TransportWindow& window, TransportDue& result) const {
    return due(GridPosition{tick, 0}, window, result);
}

bool slate::SharedTransport::due(GridPosition position, const TransportWindow& window,
                                 TransportDue& result) const {
    if (!running_ || window.end_sample <= window.first_sample || position.sub_tick >= phase_units_per_tick ||
        position.tick > maximum_whole_ticks ||
        (position.tick == maximum_whole_ticks && position.sub_tick > maximum_final_sub_ticks)) return false;
    const uint64_t target = position.tick * phase_units_per_tick + position.sub_tick;
    uint64_t sample = eligible_sample_;
    const bool boundary = position.sub_tick == 0 && position.tick == boundary_tick_;
    if (!boundary) {
        if (target <= phase_) return false;
        if (source_ == ClockSource::internal_master) {
            if (target <= window.previous_phase || target > window.last_phase) return false;
            const auto offset = divide_u64_by_u32(target - window.previous_phase, tempo_bpm_ * SLATE_AUDIO_FRAME_CYCLES);
            sample = saturating_add(window.previous_sample, offset.whole + (offset.remainder != 0));
        } else {
            const uint64_t delta = target - phase_;
            if (!anchored_ || period_us_ == 0 || delta > phase_units_per_pulse) return false;
            const uint64_t projected = projected_external_sample(delta);
            sample = projected > eligible_sample_ ? projected : eligible_sample_;
        }
    }
    if (sample < eligible_sample_ || sample < window.first_sample || sample >= window.end_sample) return false;
    result = {sample, generation_};
    return true;
}
