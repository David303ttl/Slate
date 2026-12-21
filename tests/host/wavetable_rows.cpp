/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
// Mip row selection, row fades, the safety guard and retrigger adoption of the wavetable source.
#include "host_test.h"
#include "wavetable_source.h"
#include "wavetable_test_banks.h"
#include <array>
#include <cassert>
#include <cmath>
#include <cstdio>

namespace {
using namespace slate;
constexpr uint16_t block_frames = 32;
constexpr double output_tolerance = 8e-7;
constexpr double mix_gain = 0.25;
constexpr uint32_t row0_upper = UINT32_C(1) << 24;
constexpr uint32_t row1_upper = UINT32_C(1) << 25;
constexpr uint32_t row2_upper = UINT32_C(1) << 26;
constexpr uint32_t row5_upper = UINT32_C(1) << 29;
constexpr uint32_t row0_up_threshold = row0_upper / 8 * 7;
constexpr uint32_t row0_down_threshold = row0_upper / 4 * 3;
using Pitch = std::array<WavetablePhaseFrame, block_frames>;
using Output = std::array<float, block_frames>;

struct Reference {
    WavetableBank bank;
    uint8_t row;

    double sample(unsigned index) const {
        const uint8_t* at = bank.row_pcm(row) + index * wavetable_format::pcm_sample_bytes;
        const int code = static_cast<int16_t>(at[0] | (at[1] << 8));
        return code / 32768.0;
    }

    double lookup(uint32_t phase) const {
        const unsigned count = bank.row_samples(row);
        const double position = phase * (count / 4294967296.0);
        const auto tap = static_cast<unsigned>(position);
        const double fraction = position - tap;
        return (1 - fraction) * sample(tap) + fraction * sample((tap + 1) % count);
    }
};

WavetableSourceValues values_for(WavetableBank first, WavetableBank second = {}) {
    WavetableSourceValues values{};
    values.oscillators[0].bank = first;
    values.oscillators[1].bank = second.pcm == nullptr ? first : second;
    values.oscillators[0].level = 1;
    return values;
}

WavetableRowHint hint(uint32_t magnitude) { return {{magnitude, magnitude}, magnitude, true}; }

Pitch constant_pitch(uint32_t increment) {
    Pitch pitch{};
    for (auto& frame : pitch) frame = {{increment, increment, 0}};
    return pitch;
}

Pitch ramp_pitch(uint32_t from, uint32_t to) {
    Pitch pitch{};
    for (uint32_t i = 0; i < block_frames; ++i) {
        const uint32_t increment = from + static_cast<uint32_t>((static_cast<uint64_t>(to - from) * i) / (block_frames - 1));
        pitch[i] = {{increment, increment, 0}};
    }
    return pitch;
}

Pitch step_pitch(uint32_t before, uint32_t after, uint16_t event_frame) {
    Pitch pitch{};
    for (uint16_t i = 0; i < block_frames; ++i) {
        const uint32_t increment = i < event_frame ? before : after;
        pitch[i] = {{increment, increment, 0}};
    }
    return pitch;
}

void render_range(WavetableSource& source, const Pitch& pitch, Output& output, uint16_t first, uint16_t end,
                  const WavetableRowHint& row_hint) {
    WavetableSourceScratch scratch{};
    assert(source.render(pitch.data() + first, output.data() + first, end - first, first, false, scratch, nullptr,
                         row_hint));
}

// Output of oscillator 1 against up to two row endpoints blended with target weights 0/31 through 31/31.
void verify(const Output& output, const Pitch& pitch, uint32_t& phase, const Reference& target,
            const Reference* retiring = nullptr, unsigned first = 0, unsigned end = block_frames) {
    for (unsigned frame = first; frame < end; ++frame) {
        const double weight = retiring == nullptr ? 1.0 : frame / 31.0;
        const double old = retiring == nullptr ? 0 : retiring->lookup(phase);
        const double expected = (1 - weight) * old + weight * target.lookup(phase);
        assert(std::abs(output[frame] - expected * mix_gain) <= output_tolerance);
        phase += pitch[frame].increments[0];
    }
}

struct Fixture {
    test::ResidentBank single = test::stepped_bank(1, false), morph = test::stepped_bank(7, true, 1000);
    WavetableBank first = single.view(), second = morph.view();
};

const Fixture& shared_fixture() {
    static const Fixture fixture;
    return fixture;
}

uint8_t level_of(const WavetableSource& source) { return source.committed_row(0); }

// A block at a constant magnitude: begin, render, verify against `row`.
void settled_block(WavetableSource& source, const WavetableSourceValues& values, uint32_t magnitude, uint8_t row,
                   uint32_t& phase) {
    assert(source.begin_block(values, true, {}, hint(magnitude)));
    const auto pitch = constant_pitch(magnitude);
    Output output{};
    render_range(source, pitch, output, 0, block_frames, hint(magnitude));
    verify(output, pitch, phase, {values.oscillators[0].bank, row});
    assert(!source.transitioning());
}

SLATE_TEST(selection_bounds) {
    const Fixture& fixture = shared_fixture();
    struct Case { uint32_t magnitude; uint8_t row; };
    const Case cases[]{{0, 0}, {row0_upper, 0}, {row0_upper + 1, 1}, {row1_upper, 1}, {row1_upper + 1, 2},
                       {row2_upper, 2}, {row2_upper + 1, 3}, {UINT32_C(1) << 27, 3}, {(UINT32_C(1) << 27) + 1, 4},
                       {UINT32_C(1) << 28, 4}, {(UINT32_C(1) << 28) + 1, 5}, {row5_upper, 5},
                       {row5_upper + 1, 6}, {UINT32_MAX, 6}};
    for (const auto bank : {fixture.first, fixture.second}) {
        for (const auto& test : cases) {
            WavetableSource source;
            assert(source.begin_block(values_for(bank), false, {}, hint(test.magnitude)));
            assert(level_of(source) == bank.stored_row(test.row));
        }
    }
}

SLATE_TEST(steady_rows) {
    const Fixture& fixture = shared_fixture();
    for (const auto bank : {fixture.first, fixture.second}) {
        for (uint8_t row = bank.start_level; row < wavetable_format::row_count; ++row) {
            const uint32_t magnitude = row + 1 == wavetable_format::row_count ? UINT32_C(0x30000000)
                                                                              : wavetable_format::row_upper_increment[row] / 2 + 1;
            WavetableSource source;
            uint32_t phase = 0;
            const auto values = values_for(bank);
            assert(source.begin_block(values, false, {}, hint(magnitude)));
            assert(level_of(source) == row);
            const auto pitch = constant_pitch(magnitude);
            Output output{};
            render_range(source, pitch, output, 0, block_frames, hint(magnitude));
            verify(output, pitch, phase, {bank, row});
        }
    }
}

// An adopted row inside the upward band holds while the magnitude is stationary.
SLATE_TEST(stationary_band) {
    const Fixture& fixture = shared_fixture();
    const auto bank = fixture.first;
    const auto row = bank.start_level;
    const uint32_t upper = wavetable_format::row_upper_increment[row];
    const uint32_t magnitude = upper - upper / 16;
    const auto values = values_for(bank);
    WavetableSource source;
    uint32_t phase = 0;
    assert(source.begin_block(values, false, {}, hint(magnitude)));
    const auto pitch = constant_pitch(magnitude);
    Output output{};
    render_range(source, pitch, output, 0, block_frames, hint(magnitude));
    verify(output, pitch, phase, {bank, row});
    for (uint8_t step = 0; step < 4; ++step) settled_block(source, values, magnitude, row, phase);
}

SLATE_TEST(fades) {
    const Fixture& fixture = shared_fixture();
    const auto values = values_for(fixture.first);
    // Up at 7/8 of the bound: begin the fade to the next row, then hold it.
    {
        WavetableSource source;
        uint32_t phase = 0;
        settled_block(source, values, 1000, 0, phase);
        assert(source.begin_block(values, true, {}, hint(row0_up_threshold - 1)));
        assert(level_of(source) == 0 && !source.transitioning());
        const auto pitch = constant_pitch(row0_up_threshold - 1);
        Output output{};
        render_range(source, pitch, output, 0, block_frames, hint(row0_up_threshold - 1));
        verify(output, pitch, phase, {fixture.first, 0});
        assert(source.begin_block(values, true, {}, hint(row0_up_threshold)));
        assert(level_of(source) == 1 && source.transitioning() && !source.bank_transitioning(0));
        const auto up = constant_pitch(row0_up_threshold);
        render_range(source, up, output, 0, block_frames, hint(row0_up_threshold));
        const Reference richest{fixture.first, 0}, second_row{fixture.first, 1};
        verify(output, up, phase, second_row, &richest);
        assert(!source.transitioning());
        // Back down only below 3/4 of the bound.
        settled_block(source, values, row0_down_threshold, 1, phase);
        assert(source.begin_block(values, true, {}, hint(row0_down_threshold - 1)));
        assert(level_of(source) == 0 && source.transitioning());
        const auto down = constant_pitch(row0_down_threshold - 1);
        render_range(source, down, output, 0, block_frames, hint(row0_down_threshold - 1));
        verify(output, down, phase, richest, &second_row);
        assert(!source.transitioning());
    }
    // A magnitude beyond the current bound adopts the safe row at once.
    {
        WavetableSource source;
        uint32_t phase = 0;
        settled_block(source, values, 1000, 0, phase);
        assert(source.begin_block(values, true, {}, hint(row2_upper)));
        assert(level_of(source) == 2 && !source.transitioning());
        const auto pitch = constant_pitch(row2_upper);
        Output output{};
        render_range(source, pitch, output, 0, block_frames, hint(row2_upper));
        verify(output, pitch, phase, {fixture.first, 2});
    }
}

SLATE_TEST(guard_and_retrigger) {
    const Fixture& fixture = shared_fixture();
    const auto values = values_for(fixture.first);
    {
        WavetableSource source;
        uint32_t phase = 0;
        settled_block(source, values, 1000, 0, phase);
        assert(source.begin_block(values, true, {}, hint(1000)));
        Output output{};
        const auto slow = constant_pitch(1000);
        render_range(source, slow, output, 0, 16, hint(1000));
        verify(output, slow, phase, {fixture.first, 0}, nullptr, 0, 16);
        const auto fast = constant_pitch(row2_upper);
        render_range(source, fast, output, 16, block_frames, hint(row2_upper));
        assert(level_of(source) == 2);
        verify(output, fast, phase, {fixture.first, 2}, nullptr, 16, block_frames);
    }
    {
        WavetableSource source;
        uint32_t phase = 0;
        settled_block(source, values, row1_upper + 1, 2, phase);
        assert(source.begin_block(values, true, {}, hint(row1_upper + 1)));
        source.restart_phase(values);
        phase = 0;
        const auto pitch = constant_pitch(1000);
        Output output{};
        render_range(source, pitch, output, 0, block_frames, hint(1000));
        assert(level_of(source) == 0 && !source.transitioning());
        verify(output, pitch, phase, {fixture.first, 0});
    }
}

SLATE_TEST(mid_block_pitch_events) {
    const Fixture& fixture = shared_fixture();
    const auto values = values_for(fixture.first);
    constexpr uint16_t event_frame = block_frames / 2;
    constexpr uint32_t slow_magnitude = 1000;
    const Reference richest{fixture.first, 0}, second_row{fixture.first, 1};
    {
        WavetableSource source;
        uint32_t phase = 0;
        settled_block(source, values, slow_magnitude, 0, phase);
        assert(source.begin_block(values, true, {}, hint(slow_magnitude)));
        const auto pitch = step_pitch(slow_magnitude, row2_upper, event_frame);
        Output output{};
        render_range(source, pitch, output, 0, event_frame, hint(slow_magnitude));
        verify(output, pitch, phase, richest, nullptr, 0, event_frame);
        render_range(source, pitch, output, event_frame, block_frames, hint(row2_upper));
        assert(level_of(source) == 2 && !source.transitioning());
        verify(output, pitch, phase, {fixture.first, 2}, nullptr, event_frame, block_frames);
    }
    {
        WavetableSource source;
        uint32_t phase = 0;
        settled_block(source, values, row0_upper + 1, 1, phase);
        assert(source.begin_block(values, true, {}, hint(row0_upper + 1)));
        const auto pitch = step_pitch(row0_upper + 1, row0_down_threshold - 1, event_frame);
        Output output{};
        render_range(source, pitch, output, 0, event_frame, hint(row0_upper + 1));
        verify(output, pitch, phase, second_row, nullptr, 0, event_frame);
        render_range(source, pitch, output, event_frame, block_frames, hint(row0_down_threshold - 1));
        assert(level_of(source) == 1 && !source.transitioning());
        verify(output, pitch, phase, second_row, nullptr, event_frame, block_frames);
        const auto down = constant_pitch(row0_down_threshold - 1);
        assert(source.begin_block(values, true, {}, hint(row0_down_threshold - 1)));
        assert(level_of(source) == 0 && source.transitioning());
        Output next{};
        render_range(source, down, next, 0, block_frames, hint(row0_down_threshold - 1));
        verify(next, down, phase, richest, &second_row);
        assert(!source.transitioning());
    }
}

SLATE_TEST(split_invariance) {
    const Fixture& fixture = shared_fixture();
    const auto values = values_for(fixture.first);
    const auto render = [&](uint16_t split) {
        WavetableSource source;
        uint32_t phase = 0;
        settled_block(source, values, 1000, 0, phase);
        assert(source.begin_block(values, true, {}, hint(row0_up_threshold + 100)));
        assert(source.transitioning());
        const auto pitch = ramp_pitch(row0_up_threshold - 400000, row0_up_threshold + 100);
        Output output{};
        if (split == 0) {
            render_range(source, pitch, output, 0, block_frames, hint(row0_up_threshold + 100));
        } else {
            render_range(source, pitch, output, 0, split, hint(row0_up_threshold + 100));
            render_range(source, pitch, output, split, block_frames, hint(row0_up_threshold + 100));
        }
        return output;
    };
    const auto whole = render(0);
    for (const uint16_t split : {1, 11, 16, 31}) assert(render(split) == whole);
}

SLATE_TEST(bank_edit_with_rows) {
    const Fixture& fixture = shared_fixture();
    const auto first = values_for(fixture.first);
    const auto edited = values_for(fixture.second);
    WavetableSource source;
    uint32_t phase = 0;
    const uint32_t magnitude = row0_upper + row0_upper / 2;
    settled_block(source, first, magnitude, 1, phase);
    // The edit adopts the new bank at its own safe row and fades from the old row; the row fade is suppressed.
    assert(source.begin_block(edited, true, {}, hint(magnitude)));
    assert(source.bank_transitioning(0) && level_of(source) == fixture.second.stored_row(1));
    const auto pitch = constant_pitch(magnitude);
    Output output{};
    render_range(source, pitch, output, 0, block_frames, hint(magnitude));
    const Reference retiring_row{fixture.first, 1}, target_row{fixture.second, 1};
    verify(output, pitch, phase, target_row, &retiring_row);
    // A rising magnitude during an edit fade only drops unsafe rows; the old bank darkens to a safe row.
    settled_block(source, edited, magnitude, 1, phase);
    assert(source.begin_block(first, true, {}, hint(row2_upper)));
    assert(source.bank_transitioning(0) && level_of(source) == 2);
    const auto fast = constant_pitch(row2_upper);
    render_range(source, fast, output, 0, block_frames, hint(row2_upper));
    const Reference darkened{fixture.second, 2}, adopted{fixture.first, 2};
    verify(output, fast, phase, adopted, &darkened);
}
}

