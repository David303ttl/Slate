/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_SHARED_TRANSPORT_H
#define SLATE_SHARED_TRANSPORT_H

#include <cstdint>
#include "parameters.h"
#include "modulation_clock.h"

namespace slate {
constexpr uint32_t midi_clocks_per_quarter_note = 24;
constexpr uint32_t grid_ticks_per_midi_clock = grid_ticks_per_quarter_note / midi_clocks_per_quarter_note;
constexpr uint32_t midi_clocks_per_song_position = 6;
constexpr uint32_t grid_ticks_per_song_position = grid_ticks_per_midi_clock * midi_clocks_per_song_position;

enum class ClockSource : int32_t {
    internal_master = SLATE_PARAMETER_TRANSPORT_CLOCK_SOURCE_INTERNAL_MASTER,
    din = SLATE_PARAMETER_TRANSPORT_CLOCK_SOURCE_DIN,
    usb = SLATE_PARAMETER_TRANSPORT_CLOCK_SOURCE_USB
};

enum class LaunchMode : uint8_t {
    now = SLATE_PARAMETER_TRANSPORT_LAUNCH_NOW,
    next_wrap = SLATE_PARAMETER_TRANSPORT_LAUNCH_NEXT_WRAP,
    next_bar = SLATE_PARAMETER_TRANSPORT_LAUNCH_NEXT_BAR
};
// One transport bar is a whole note on the shared grid, independent of any Pattern meter.
constexpr uint32_t grid_ticks_per_bar = grid_ticks_per_whole_note;

enum class TransportCommand : uint8_t {
    start = SLATE_PARAMETER_TRANSPORT_COMMAND_START,
    stop = SLATE_PARAMETER_TRANSPORT_COMMAND_STOP,
    resume = SLATE_PARAMETER_TRANSPORT_COMMAND_RESUME,
    song_position = UINT8_MAX
};
enum class TransportState : uint8_t {
    stopped = SLATE_PARAMETER_TRANSPORT_STATUS_STOPPED,
    waiting = SLATE_PARAMETER_TRANSPORT_STATUS_WAITING,
    playing = SLATE_PARAMETER_TRANSPORT_STATUS_PLAYING,
    lost = SLATE_PARAMETER_TRANSPORT_STATUS_LOST
};

struct LoopSegment {
    uint64_t anchor_tick;
    uint16_t offset;
    uint8_t bars;
};

struct ClockObservation {
    uint32_t capture_us;
    uint64_t mapped_capture_sample;
    uint64_t eligible_sample;
};

struct TransportDue {
    uint64_t sample;
    uint64_t generation;
};

struct TransportWindow {
    uint64_t first_sample;
    uint64_t end_sample;
    uint64_t previous_sample;
    uint64_t previous_phase;
    uint64_t last_phase;
};

class SharedTransport {
public:
    void initialize();
    ClockSource source() const { return source_; }
    uint64_t generation() const { return generation_; }
    uint64_t project_revision() const { return project_revision_; }
    void publish_stopped_tempo(slate_parameter_value value, uint64_t sample);
    bool running() const { return running_; }
    TransportState state() const;
    LaunchMode launch() const { return launch_; }
    bool read_setting(uint32_t parameter, slate_parameter_value& value) const;
    bool write_setting(uint32_t parameter, slate_parameter_value value, uint64_t sample);
    void command(TransportCommand command, uint64_t sample, uint16_t song_position = 0);
    bool observe_clock(const ClockObservation& observation);
    void check_clock_loss(uint32_t now_us, uint64_t sample);
    void retire_clock(uint64_t sample);

    GridPosition position(uint64_t sample) const;
    ModulationClockPoint modulation_point(uint64_t sample) const;
    uint64_t first_grid_tick(uint64_t sample, uint16_t division_ticks) const;
    TransportWindow window(uint64_t first_sample, uint64_t end_sample) const;
    bool due(uint64_t tick, const TransportWindow& window, TransportDue& result) const;
    bool due(GridPosition position, const TransportWindow& window, TransportDue& result) const;
    bool due(uint64_t tick, uint64_t first_sample, uint64_t end_sample, TransportDue& result) const {
        return due(GridPosition{tick, 0}, window(first_sample, end_sample), result);
    }
    bool due(GridPosition position, uint64_t first_sample, uint64_t end_sample, TransportDue& result) const {
        return due(position, window(first_sample, end_sample), result);
    }
    uint16_t loop_index(uint64_t tick) const;
    bool row_loops(uint64_t tick) const { return segment(tick).bars == 0; }
    uint16_t first_loop() const { return static_cast<uint16_t>(start_loop_ - 1u); }
    uint8_t loop_bar(uint64_t tick) const;
    void observe_loop(uint64_t sample) {
        const auto tick = position(sample).tick;
        observed_loop_ = loop_index(tick);
        observed_bar_ = loop_bar(tick);
    }
    uint8_t observed_bar() const { return observed_bar_; }
    void publish_loop_settings(slate_parameter_value bars, slate_parameter_value start_loop);

private:
    static constexpr uint64_t no_boundary_tick = UINT64_MAX;
    uint64_t phase_at(uint64_t sample) const;
    uint64_t projected_external_sample(uint64_t phase_delta) const;
    uint32_t pulse_gap_us() const;
    void reanchor(uint64_t phase, uint64_t sample, uint64_t boundary_tick = no_boundary_tick);
    void invalidate_clock(uint64_t sample);
    void expire_observations(uint64_t sample);
    void restart_loop();
    const LoopSegment& segment(uint64_t tick) const { return tick < loop_switch_tick_ ? loop_previous_ : loop_current_; }
    void set_loop(uint16_t number, uint64_t tick);
    void set_loop_bars(uint8_t bars, uint64_t tick);

    LoopSegment loop_previous_;
    LoopSegment loop_current_;
    uint64_t loop_switch_tick_;
    uint64_t phase_;
    uint64_t anchor_sample_;
    uint64_t eligible_sample_;
    uint64_t generation_;
    uint64_t project_revision_;
    uint64_t boundary_tick_;
    uint32_t last_capture_us_;
    uint32_t previous_interval_us_;
    uint32_t period_us_;
    float external_modulation_ticks_per_sample_;
    uint32_t position_revision_;
    uint32_t pulse_remainder_cycles_;
    uint32_t tempo_bpm_;
    uint16_t observed_loop_;
    uint8_t observed_bar_;
    uint8_t loop_bars_;
    uint8_t start_loop_;
    ClockSource source_;
    LaunchMode launch_;
    bool running_;
    bool observed_;
    bool anchored_;
    bool lost_;
};
}
#endif
