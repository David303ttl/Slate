/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "host_test.h"
#include "wavetable_source.h"
#include "wavetable_test_banks.h"
#include "parameters.h"
#include "builtin_saw_row_reference.h"
#include <array>
#include <cassert>
#include <cmath>
#include <cstring>
#include <iterator>
#include <limits>
#include <vector>

namespace {
using namespace slate;
constexpr uint16_t block_frames = 32;
constexpr uint16_t short_id = 1;
constexpr uint16_t long_id = 7;
constexpr uint16_t low_id = 9;
constexpr uint16_t high_id = 15;
constexpr uint16_t missing_id = 2;
constexpr uint16_t paired_id = 12;
constexpr uint16_t cycle_id = 64;
using Phases = std::array<uint32_t, 2>;
using Pitch = std::array<WavetablePhaseFrame, block_frames>;
using Output = std::array<float, block_frames>;

WavetableOscillatorValues lane(float position, float level) {
    WavetableOscillatorValues value{};
    value.position = position;
    value.level = level;
    return value;
}

WavetableSourceValues banks(WavetableSourceValues values, WavetableBank first, WavetableBank second) {
    values.oscillators[0].bank = first;
    values.oscillators[1].bank = second;
    return values;
}

WavetableSourceValues same_banks(WavetableSourceValues values, WavetableBank bank) {
    return banks(values, bank, bank);
}

struct TestBanks {
    test::ResidentBank banks[6];

    static test::ResidentBank pattern(uint16_t id, bool morph, uint32_t offset, size_t misalignment) {
        return {static_cast<uint8_t>(id), morph, [=](uint32_t frame, uint8_t, uint32_t sample) {
            return static_cast<int32_t>((offset + frame * 12739u + sample * 7381u) % 65536u) - 32768;
        }, static_cast<uint8_t>(morph ? 1 : 0), misalignment};
    }
    static test::ResidentBank constant(uint16_t id, int32_t code, size_t misalignment) {
        return {static_cast<uint8_t>(id), false, [=](uint32_t, uint8_t, uint32_t) { return code; }, 0, misalignment};
    }
    explicit TestBanks(size_t misalignment = 0) : banks{
        pattern(short_id, true, 0, misalignment), pattern(long_id, true, 4099, misalignment),
        constant(low_id, -32768, misalignment), pattern(paired_id, true, 10567, misalignment),
        constant(high_id, 32767, misalignment), pattern(cycle_id, false, 2311, misalignment)} {}
    static constexpr unsigned size() { return 6; }
    WavetableBank find(uint16_t id) const {
        for (const auto& bank : banks) if (bank.view().number == id) return bank.view();
        return {};
    }
};

const TestBanks& shared_banks() {
    static const TestBanks banks;
    return banks;
}

// Reads the richest stored row independently of the production reader.
struct PackedBank {
    WavetableBank bank;
    const uint8_t* pcm;
    unsigned frame_count;
    unsigned cycle;

    PackedBank(const TestBanks& catalog, unsigned slot) : bank(catalog.banks[slot].view()), pcm(bank.pcm),
        frame_count(bank.frames), cycle(wavetable_format::row_samples[bank.start_level]) {}

    uint16_t id() const { return bank.number; }
    void check_identity(const WavetableBank& other) const { assert(other.pcm == pcm && other.same_sound(bank)); }

    double sample(unsigned frame, unsigned index) const {
        const int code = pcm[(frame * cycle + index) * 2] | pcm[(frame * cycle + index) * 2 + 1] << 8;
        return (code < 32768 ? code : code - 65536) / 32768.0;
    }

    double cycle_lookup(unsigned row, uint32_t phase) const {
        const double position = phase * (cycle / 4294967296.0);
        const auto tap = static_cast<unsigned>(position);
        const double fraction = position - tap;
        return (1 - fraction) * sample(row, tap) + fraction * sample(row, (tap + 1) % cycle);
    }

    double lookup(double position, uint32_t phase) const {
        const double frame = (frame_count - 1) * position;
        const auto row = static_cast<unsigned>(frame);
        const double morph = frame - row;
        if (morph == 0) return cycle_lookup(row, phase);
        return (1 - morph) * cycle_lookup(row, phase) + morph * cycle_lookup(row + 1, phase);
    }
};

void verify_output(const Output& output, const Pitch& pitch, Phases& phases, const PackedBank& target,
                   const WavetableSourceValues& previous, const WavetableSourceValues& values,
                   const PackedBank* retiring = nullptr, unsigned first = 0, unsigned end = block_frames) {
    for (unsigned frame = first; frame < end; ++frame) {
        const double ramp = (frame + 1) / 32.0;
        const double fade = retiring == nullptr ? 1.0 : frame / 31.0;
        double expected = 0;
        for (unsigned osc = 0; osc < phases.size(); ++osc) {
            const auto& from = previous.oscillators[osc];
            const auto& to = values.oscillators[osc];
            const double position = (1 - ramp) * from.position + ramp * to.position;
            const double level = (1 - ramp) * from.level + ramp * to.level;
            // Entering a SINGLE bank holds the retiring sweep where it was.
            const double old = retiring == nullptr ? 0 :
                retiring->lookup(target.frame_count > 1 ? position : from.position, phases[osc]);
            expected += level * ((1 - fade) * old + fade * target.lookup(position, phases[osc]));
            phases[osc] += pitch[frame].increments[osc];
        }
        assert(std::abs(output[frame] - expected / 4) <= 8e-7);
        assert(output[frame] >= -0.5f && output[frame] <= 0.5f);
    }
}

double ramp_value(double previous, double target, uint16_t start_frame, uint16_t frame) {
    if (frame + 1 == block_frames) return target;
    const double elapsed = frame - start_frame + 1;
    const double duration = block_frames - start_frame;
    return previous + (target - previous) * elapsed / duration;
}

void verify_retarget_output(const Output& output, const Pitch& pitch, Phases& phases,
                            const PackedBank& target_bank, const WavetableSourceValues& previous,
                            const WavetableSourceValues& nominal, const WavetableSourceValues& updated,
                            uint16_t boundary, const PackedBank* retiring = nullptr) {
    for (uint16_t frame = 0; frame < block_frames; ++frame) {
        const double fade = retiring == nullptr ? 1.0 : frame / 31.0;
        double expected = 0;
        for (unsigned oscillator = 0; oscillator < phases.size(); ++oscillator) {
            const auto& start = previous.oscillators[oscillator];
            const auto& original = nominal.oscillators[oscillator];
            const auto& replacement = updated.oscillators[oscillator];
            double position = ramp_value(start.position, original.position, 0, frame);
            double level = ramp_value(start.level, original.level, 0, frame);
            if (frame >= boundary) {
                if (replacement.position != original.position) {
                    const double attained = boundary == 0 ? start.position :
                        ramp_value(start.position, original.position, 0,
                                   static_cast<uint16_t>(boundary - 1));
                    position = ramp_value(attained, replacement.position, boundary, frame);
                }
                if (replacement.level != original.level) {
                    const double attained = boundary == 0 ? start.level :
                        ramp_value(start.level, original.level, 0,
                                   static_cast<uint16_t>(boundary - 1));
                    level = ramp_value(attained, replacement.level, boundary, frame);
                }
            }
            const double current = target_bank.lookup(position, phases[oscillator]);
            const double old = retiring == nullptr ? 0 :
                retiring->lookup(position, phases[oscillator]);
            expected += level * ((1 - fade) * old + fade * current);
            phases[oscillator] += pitch[frame].increments[oscillator];
        }
        assert(std::abs(output[frame] - expected / 4) <= 1.2e-6);
    }
}

void render_span(WavetableSource& source, const Pitch& pitch, Output& output, uint16_t first, uint16_t end) {
    WavetableSourceScratch scratch{};
    assert(source.render(pitch.data() + first, output.data() + first, end - first, first, false, scratch));
}

void render_constant_span(WavetableSource& source, const WavetablePhaseFrame& pitch, Output& output,
                          uint16_t first, uint16_t end) {
    WavetableSourceScratch scratch{};
    assert(source.render(&pitch, output.data() + first, end - first, first, true, scratch));
}

Pitch lookup_pitch() {
    constexpr uint32_t probes[]{0, 0xfffffffe, 0xffffffff, 0, 1, 0x007fffff, 0x00800000, 0x00ffffff,
        0x01000000, 0x01800000, 0x01ffffff, 0x02000000, 0x7f810001, 0xfcffffff, 0xfdffffff, 0xfe000000};
    Pitch pitch{};
    uint32_t phase = 0;
    for (size_t i = 0; i < pitch.size(); ++i) {
        const uint32_t next = probes[(i + 1) % std::size(probes)];
        pitch[i].increments[0] = next - phase;
        phase = next;
    }
    return pitch;
}

Pitch moving_pitch() {
    Pitch pitch{};
    for (uint32_t i = 0; i < pitch.size(); ++i)
        pitch[i] = {{0x0fb729dfu + i * 0x6431u, 0x162043b1u - i * 0x83d2u}};
    return pitch;
}

void verify_lookup(const TestBanks& catalog) {
    const Pitch pitch = lookup_pitch();
    for (unsigned slot = 0; slot < catalog.size(); ++slot) {
        const PackedBank bank(catalog, slot);
        for (float position : {0.0f, 0.125f, 0.37f, 0.75f, std::nextafter(1.0f, 0.0f), 1.0f}) {
            const WavetableSourceValues values{{lane(position, 1), lane(0, 0)}};
            WavetableSource source;
            assert(source.begin_block(same_banks(values, catalog.find(bank.id())), true));
            bank.check_identity(source.committed_bank(0));
            Output output{};
            render_span(source, pitch, output, 0, block_frames);
            Phases phases{};
            verify_output(output, pitch, phases, bank, values, values);
            if (position == 0 || position == 1 || bank.frame_count == 1)
                assert(output[0] == static_cast<float>(bank.lookup(position, 0) / 4));
        }
    }
}

// A lane keeps playing when its PCM moves to another buffer, and fades when equal numbers carry other PCM.
SLATE_TEST(resident_replacement) {
    const TestBanks& catalog = shared_banks();
    const TestBanks moved(1);
    const auto replaced = TestBanks::pattern(short_id, true, 777, 0);
    const PackedBank bank(catalog, 0);
    const auto pitch = moving_pitch();
    const WavetableSourceValues values{{lane(.37f, 1), lane(.63f, .5f)}};
    WavetableSource source;
    Phases phases{};
    Output output{};
    const auto block = [&](WavetableBank first, WavetableBank second) {
        assert(source.begin_block(banks(values, first, second), true));
        const bool fades[]{source.bank_transitioning(0), source.bank_transitioning(1)};
        render_span(source, pitch, output, 0, 11);
        render_span(source, pitch, output, 11, block_frames);
        return std::make_pair(fades[0], fades[1]);
    };
    block(catalog.find(short_id), catalog.find(short_id));
    verify_output(output, pitch, phases, bank, values, values);
    assert(block(moved.find(short_id), moved.find(short_id)) == std::make_pair(false, false));
    assert(source.committed_bank(0).pcm == moved.find(short_id).pcm);
    verify_output(output, pitch, phases, bank, values, values);
    assert(block(replaced.view(), moved.find(short_id)) == std::make_pair(true, false));
    assert(block(replaced.view(), catalog.find(short_id)) == std::make_pair(false, false));
}

// Each oscillator takes either kind. Position scans MORPH and leaves SINGLE unchanged, in both fade directions.
SLATE_TEST(mixed_kinds) {
    const TestBanks& catalog = shared_banks();
    const PackedBank morph(catalog, 0), single(catalog, 5);
    const auto pitch = moving_pitch();
    WavetableSource source;
    Output output{};
    Phases phases{};
    const auto check = [&](const auto& expected) {
        render_span(source, pitch, output, 0, 11);
        render_span(source, pitch, output, 11, block_frames);
        for (uint16_t i = 0; i < block_frames; ++i) {
            assert(std::abs(output[i] - expected(i, phases) / 4) <= 8e-7);
            for (unsigned osc = 0; osc < phases.size(); ++osc) phases[osc] += pitch[i].increments[osc];
        }
        assert(!source.transitioning() && !source.bank_transitioning(0));
    };
    auto values = banks({{lane(.37f, 1), lane(.63f, 1)}}, single.bank, morph.bank);
    assert(source.begin_block(values, true));
    check([&](uint16_t, const Phases& phase) {
        return single.cycle_lookup(0, phase[0]) + morph.lookup(.63f, phase[1]);
    });
    values.oscillators[0].position = .91f;
    assert(source.begin_block(values, true) && !source.transitioning());
    check([&](uint16_t, const Phases& phase) {
        return single.cycle_lookup(0, phase[0]) + morph.lookup(.63f, phase[1]);
    });
    std::swap(values.oscillators[0].bank, values.oscillators[1].bank);
    values.oscillators[1].position = .12f;
    assert(source.begin_block(values, true) && source.bank_transitioning(0) && source.bank_transitioning(1));
    check([&](uint16_t i, const Phases& phase) {
        const double fade = i / 31.0;
        return (1 - fade) * (single.cycle_lookup(0, phase[0]) + morph.lookup(.63f, phase[1])) +
            fade * (morph.lookup(.91f, phase[0]) + single.cycle_lookup(0, phase[1]));
    });
    assert(source.begin_block(values, true) && !source.transitioning());
    values.oscillators[1].position = .5f;
    assert(source.retarget_block(values, 0));
    check([&](uint16_t, const Phases& phase) {
        return morph.lookup(.91f, phase[0]) + single.cycle_lookup(0, phase[1]);
    });
}

SLATE_TEST(constant_pitch) {
    const TestBanks& catalog = shared_banks();
    constexpr WavetablePhaseFrame constant_pitch{{0x0fb729dfu, 0x162043b1u}};
    Pitch pitch{};
    pitch.fill(constant_pitch);

    const WavetableSourceValues values{{lane(0.14f, 0.94f), lane(0.83f, 0.31f)}};
    WavetableSource initial;
    assert(initial.begin_block(same_banks(values, catalog.find(short_id)), true));
    Output warmup{};
    render_span(initial, pitch, warmup, 0, block_frames);

    const auto compare_split = [&](WavetableSource& array_path, WavetableSource& constant_path,
                                   uint16_t split) {
        Output array_output{};
        Output constant_output{};
        if (split != 0) {
            render_span(array_path, pitch, array_output, 0, split);
            render_constant_span(constant_path, constant_pitch, constant_output, 0, split);
        }
        if (split != block_frames) {
            render_span(array_path, pitch, array_output, split, block_frames);
            render_constant_span(constant_path, constant_pitch, constant_output, split, block_frames);
        }
        assert(array_output == constant_output);
    };

    for (uint16_t split = 0; split <= block_frames; ++split) {
        WavetableSource array_path = initial;
        WavetableSource constant_path = initial;
        assert(array_path.begin_block(same_banks(values, catalog.find(long_id)), true));
        assert(constant_path.begin_block(same_banks(values, catalog.find(long_id)), true));
        compare_split(array_path, constant_path, split);
        assert(!array_path.transitioning() && !constant_path.transitioning());

        assert(array_path.begin_block(same_banks(values, catalog.find(long_id)), true));
        assert(constant_path.begin_block(same_banks(values, catalog.find(long_id)), true));
        compare_split(array_path, constant_path, split);
        assert(!array_path.transitioning() && !constant_path.transitioning());
    }
}

SLATE_TEST(fixed_pair) {
    const TestBanks& catalog = shared_banks();
    constexpr WavetablePhaseFrame pitch{{0x0fb729dfu, 0xfffffffeu}};
    const WavetableSourceValues values{{lane(0.37f, 0.94f), lane(0.63f, 0.31f)}};
    for (unsigned slot : {0u, 5u}) {
        const PackedBank bank(catalog, slot);
        WavetableSource initial;
        assert(initial.begin_block(same_banks(values, catalog.find(bank.id())), true));
        Output whole{};
        auto source = initial;
        render_constant_span(source, pitch, whole, 0, block_frames);
        Phases phases{};
        for (uint16_t frame = 0; frame < block_frames; ++frame) {
            double expected = 0;
            for (unsigned lane = 0; lane < phases.size(); ++lane) {
                const auto& osc = values.oscillators[lane];
                expected += osc.level * bank.lookup(osc.position, phases[lane]);
                phases[lane] += pitch.increments[lane];
            }
            assert(std::abs(whole[frame] - expected / 4) <= 8e-7);
        }
        for (uint16_t split = 1; split < block_frames; ++split) {
            source = initial;
            Output output{};
            render_constant_span(source, pitch, output, 0, split);
            render_constant_span(source, pitch, output, split, block_frames);
            assert(output == whole);
        }
    }
}

SLATE_TEST(fused_independent_banks) {
    const TestBanks& catalog = shared_banks();
    Pitch pitch = lookup_pitch();
    pitch.fill(pitch.front());
    for (unsigned first_slot = 0; first_slot < TestBanks::size(); ++first_slot) {
        const PackedBank first_bank(catalog, first_slot);
        for (unsigned second_slot = 0; second_slot < TestBanks::size(); ++second_slot) {
            const PackedBank second_bank(catalog, second_slot);
            if (first_bank.cycle != second_bank.cycle) continue;
            for (uint8_t frame = 0; frame < 2; ++frame) {
                auto values = WavetableSourceValues{};
                values.oscillators[0] = lane(frame == 0 ? .37f : .0f, .83f);
                values.oscillators[1] = lane(frame == 0 ? .63f : .0f, .46f);
                values = banks(values, catalog.find(first_bank.id()), catalog.find(second_bank.id()));
                WavetableSource source;
                assert(source.begin_block(values, true));
                Output output{};
                render_constant_span(source, pitch.front(), output, 0, block_frames);
                Phases phases{};
                for (uint16_t index = 0; index < block_frames; ++index) {
                    const double first = first_bank.lookup(values.oscillators[0].position, phases[0]);
                    const double second = second_bank.lookup(values.oscillators[1].position, phases[1]);
                    const double expected = (values.oscillators[0].level * first +
                                             values.oscillators[1].level * second) / 4;
                    assert(std::abs(output[index] - expected) <= 8e-7);
                    phases[0] += pitch[index].increments[0];
                    phases[1] += pitch[index].increments[1];
                }
            }
        }
    }
}

void verify_split_fade(const TestBanks& catalog, unsigned target_slot) {
    const PackedBank short_bank(catalog, 0), target_bank(catalog, target_slot);
    const Pitch pitch = moving_pitch();
    const WavetableSourceValues from{{lane(0.14f, 0.94f), lane(0.83f, 0.31f)}};
    const WavetableSourceValues to{{lane(1, 0.25f), lane(0, 1)}};
    WavetableSource original;
    Phases initial_phases{};
    Output output{};
    assert(original.begin_block(same_banks(from, catalog.find(short_id)), true));
    render_span(original, pitch, output, 0, block_frames);
    verify_output(output, pitch, initial_phases, short_bank, from, from);

    auto invalid = to;
    invalid.oscillators[1].position = std::numeric_limits<float>::quiet_NaN();
    assert(!original.begin_block(same_banks(invalid, catalog.find(long_id)), true));
    assert(!original.begin_block(same_banks(to, catalog.find(missing_id)), true));
    short_bank.check_identity(original.committed_bank(0));

    Output whole{};
    for (uint16_t split = 0; split < block_frames; ++split) {
        WavetableSource source = original;
        Phases phases = initial_phases;
        assert(source.begin_block(same_banks(to, catalog.find(target_bank.id())), true));
        target_bank.check_identity(source.committed_bank(0));
        if (split != 0) {
            render_span(source, pitch, output, 0, split);
            WavetableSourceScratch scratch{};
            assert(!source.render(pitch.data(), output.data(), 1, 0, false, scratch));
        }
        assert(source.transitioning() && !source.begin_block(same_banks(to, catalog.find(high_id)), true));
        render_span(source, pitch, output, split, block_frames);
        verify_output(output, pitch, phases, target_bank, from, to, &short_bank);
        if (split == 0) whole = output;
        else assert(whole == output);

        assert(!source.transitioning() && source.begin_block(same_banks(to, catalog.find(target_bank.id())), true));
        render_span(source, pitch, output, 0, block_frames);
        verify_output(output, pitch, phases, target_bank, to, to);
    }
}

SLATE_TEST(moving_same_geometry_fade) {
    const TestBanks& catalog = shared_banks();
    const PackedBank retiring(catalog, 0), target(catalog, 3);
    const Pitch pitch = moving_pitch();
    const WavetableSourceValues from{{lane(0.37f, 0.85f), lane(0.64f, 0.72f)}};
    const WavetableSourceValues to{{lane(1, 0.85f), lane(0.64f, 0.72f)}};
    WavetableSource initial;
    Output output{};
    Phases initial_phases{};
    assert(initial.begin_block(same_banks(from, catalog.find(retiring.id())), true));
    render_span(initial, pitch, output, 0, block_frames);
    verify_output(output, pitch, initial_phases, retiring, from, from);

    const auto render_fade = [&](uint16_t split, bool retrigger) {
        WavetableSource source = initial;
        Phases phases = initial_phases;
        Output split_output{};
        assert(source.begin_block(same_banks(to, catalog.find(target.id())), true));
        assert(source.bank_transitioning(0));
        if (split != 0) {
            render_span(source, pitch, split_output, 0, split);
            verify_output(split_output, pitch, phases, target, from, to, &retiring, 0, split);
        }
        if (retrigger) {
            source.restart_phase({});
            phases = {};
            assert(source.bank_transitioning(0));
        }
        if (split != block_frames) {
            render_span(source, pitch, split_output, split, block_frames);
            verify_output(split_output, pitch, phases, target, from, to, &retiring, split);
        }
        assert(!source.bank_transitioning(0));
        return split_output;
    };

    Output whole{};
    for (uint16_t split = 0; split <= block_frames; ++split) {
        const auto split_output = render_fade(split, false);
        if (split == 0) whole = split_output;
        else assert(split_output == whole);
        if (split != 0 && split != block_frames) render_fade(split, true);
    }
}

void verify_muted_and_idle(const TestBanks& catalog, bool constant_pitch) {
    const PackedBank short_bank(catalog, 0), long_bank(catalog, 1);
    Pitch pitch = moving_pitch();
    if (constant_pitch) pitch.fill(pitch.front());
    const WavetableSourceValues muted{{lane(0, 0), lane(1, 0)}};
    const WavetableSourceValues audible{{lane(0.4f, 1), lane(0.8f, 1)}};
    WavetableSource source;
    Phases phases{};
    Output output{};
    const auto render = [&](uint16_t first, uint16_t end) {
        if (constant_pitch) render_constant_span(source, pitch.front(), output, first, end);
        else render_span(source, pitch, output, first, end);
    };
    assert(!source.begin_block(same_banks(muted, {}), false));
    WavetableSourceScratch scratch{};
    assert(!source.render(pitch.data(), output.data(), 1, 0, false, scratch));
    assert(source.begin_block(same_banks(muted, catalog.find(short_id)), true));
    render(0, 11);
    render(11, block_frames);
    assert(output == Output{});
    verify_output(output, pitch, phases, short_bank, muted, muted);

    assert(source.begin_block(same_banks(muted, catalog.find(long_id)), true));
    assert(!source.transitioning());
    long_bank.check_identity(source.committed_bank(0));
    assert(source.begin_block(same_banks(audible, catalog.find(short_id)), false));
    short_bank.check_identity(source.committed_bank(0));
    render(0, block_frames);
    verify_output(output, pitch, phases, short_bank, muted, audible);

    assert(source.begin_block(same_banks(audible, catalog.find(long_id)), false));
    assert(!source.transitioning());
    assert(!source.render(pitch.data(), output.data(), 2, block_frames - 1, false, scratch));
    render(0, 11);
    verify_output(output, pitch, phases, long_bank, audible, audible, nullptr, 0, 11);
    source.restart_phase({});
    phases = {};
    render(11, block_frames);
    verify_output(output, pitch, phases, long_bank, audible, audible, nullptr, 11);
}

constexpr uint32_t sub_test_increment = 0x01357bdfu;
constexpr double sub_test_gain = 0.25;
constexpr double sub_test_tolerance = builtin_saw_row_reference::tolerance * sub_test_gain;
using builtin_saw_row_reference::phase_period;

// Independent unit waveforms of a cycle position in [0, 1).
/* Saw and square read the richest built-in saw row selected by a zero row hint. */
double sub_reference(uint8_t shape, uint32_t phase) {
    const double cycle = phase / phase_period;
    switch (shape) {
    case SLATE_PARAMETER_ENGINE_WT_SUB_SHAPE_TRIANGLE:
        return cycle < 0.25 ? 4 * cycle : (cycle < 0.75 ? 2 - 4 * cycle : 4 * cycle - 4);
    case SLATE_PARAMETER_ENGINE_WT_SUB_SHAPE_SAW: return builtin_saw_row_reference::saw(phase);
    case SLATE_PARAMETER_ENGINE_WT_SUB_SHAPE_SQUARE:
        return builtin_saw_row_reference::bounded(
            builtin_saw_row_reference::pulse(phase, builtin_saw_row_reference::half_cycle_word));
    default: return std::sin(2 * 3.14159265358979323846 * cycle);
    }
}

WavetableSourceValues sub_values(const TestBanks& catalog, WavetableSubValues sub) {
    WavetableSourceValues values = same_banks(WavetableSourceValues{{lane(0, 0), lane(0, 0)}},
                                              catalog.find(short_id));
    values.sub = sub;
    return values;
}

Pitch sub_pitch() {
    Pitch pitch{};
    for (auto& frame : pitch) frame.increments[wavetable_sub_lane] = sub_test_increment;
    return pitch;
}

void render_sub_block(WavetableSource& source, const Pitch& pitch, Output& output, DirectLane& direct,
                      uint16_t first = 0, uint16_t end = block_frames) {
    WavetableSourceScratch scratch{};
    assert(source.render(pitch.data() + first, output.data() + first, end - first, first, false, scratch, &direct));
}

SLATE_TEST(sub_waveforms_and_phase) {
    const TestBanks& catalog = shared_banks();
    const Pitch pitch = sub_pitch();
    for (uint8_t shape = 0; shape < 4; ++shape) {
        const auto values = sub_values(catalog, {1, shape, 0, false});
        WavetableSource source;
        assert(source.begin_block(values, true));
        source.restart_phase(values);
        uint32_t phase = 0;
        for (unsigned block = 0; block < 6; ++block) {
            Output output{};
            DirectLane direct{};
            render_sub_block(source, pitch, output, direct);
            assert(!direct.active);
            for (const float sample : output) {
                assert(std::abs(sample - sub_reference(shape, phase) * sub_test_gain) <=
                       sub_test_tolerance);
                phase += sub_test_increment;
            }
            assert(source.begin_block(values, true));
        }
        // A fresh note restarts the sub at phase zero; a connected note leaves it running.
        source.restart_phase(values);
        Output output{};
        DirectLane direct{};
        render_sub_block(source, pitch, output, direct, 0, 1);
        assert(std::abs(output[0] - sub_reference(shape, 0) * sub_test_gain) <= sub_test_tolerance);
    }
}

SLATE_TEST(sub_level_ramp_and_free_running_phase) {
    const TestBanks& catalog = shared_banks();
    const Pitch pitch = sub_pitch();
    const auto silent = sub_values(catalog, {0, SLATE_PARAMETER_ENGINE_WT_SUB_SHAPE_SAW, 0, false});
    WavetableSource source;
    assert(source.begin_block(silent, true));
    source.restart_phase(silent);
    Output output{};
    DirectLane direct{};
    render_sub_block(source, pitch, output, direct);
    assert(output == Output{} && !direct.active);
    // The phase advanced a full block while the level was zero, and the level ramps over the next block.
    const auto audible = sub_values(catalog, {1, SLATE_PARAMETER_ENGINE_WT_SUB_SHAPE_SAW, 0, false});
    assert(source.begin_block(audible, true));
    render_sub_block(source, pitch, output, direct);
    for (unsigned frame = 0; frame < block_frames; ++frame) {
        const uint32_t phase = static_cast<uint32_t>(block_frames + frame) * sub_test_increment;
        const double level = (frame + 1) / static_cast<double>(block_frames);
        assert(std::abs(output[frame] - sub_reference(SLATE_PARAMETER_ENGINE_WT_SUB_SHAPE_SAW, phase) *
                        sub_test_gain * level) <= sub_test_tolerance);
    }
}

SLATE_TEST(sub_direct_crossfade) {
    const TestBanks& catalog = shared_banks();
    const Pitch pitch = sub_pitch();
    constexpr uint8_t shape = SLATE_PARAMETER_ENGINE_WT_SUB_SHAPE_SINE;
    const auto off = sub_values(catalog, {1, shape, 0, false});
    const auto on = sub_values(catalog, {1, shape, 0, true});
    WavetableSource whole, split;
    for (auto* source : {&whole, &split}) {
        assert(source->begin_block(off, true));
        source->restart_phase(off);
        Output output{};
        DirectLane direct{};
        render_sub_block(*source, pitch, output, direct);
        assert(!direct.active);
        assert(source->begin_block(on, true));
    }
    Output output{}, split_output{};
    DirectLane direct{}, split_direct{}, split_tail{};
    render_sub_block(whole, pitch, output, direct);
    render_sub_block(split, pitch, split_output, split_direct, 0, 13);
    render_sub_block(split, pitch, split_output, split_tail, 13, block_frames);
    assert(direct.active && split_direct.active && split_tail.active);
    for (unsigned frame = 0; frame < block_frames; ++frame) {
        const uint32_t phase = static_cast<uint32_t>(block_frames + frame) * sub_test_increment;
        const double sample = sub_reference(shape, phase) * sub_test_gain;
        const double weight = (frame + 1) / static_cast<double>(block_frames);
        const float lane_sample = frame < 13 ? split_direct.samples[frame] : split_tail.samples[frame - 13];
        assert(std::abs(direct.samples[frame] - sample * weight) <= sub_test_tolerance);
        assert(std::abs(output[frame] - sample * (1 - weight)) <= sub_test_tolerance);
        assert(output[frame] == split_output[frame] && direct.samples[frame] == lane_sample);
    }
    // Settled Direct carries the whole sub; switching off crossfades back.
    assert(whole.begin_block(on, true));
    render_sub_block(whole, pitch, output, direct);
    for (unsigned frame = 0; frame < block_frames; ++frame) assert(output[frame] == 0);
    assert(whole.begin_block(off, true));
    render_sub_block(whole, pitch, output, direct);
    assert(direct.active);
    for (unsigned frame = 0; frame < block_frames; ++frame) {
        const uint32_t phase = static_cast<uint32_t>(3 * block_frames + frame) * sub_test_increment;
        const double sample = sub_reference(shape, phase) * sub_test_gain;
        const double weight = 1 - (frame + 1) / static_cast<double>(block_frames);
        assert(std::abs(direct.samples[frame] - sample * weight) <= sub_test_tolerance);
        assert(std::abs(output[frame] - sample * (1 - weight)) <= sub_test_tolerance);
    }
    assert(whole.begin_block(off, true));
    render_sub_block(whole, pitch, output, direct);
    assert(!direct.active);
}

SLATE_TEST(full_morph_ramp) {
    const TestBanks& catalog = shared_banks();
    const PackedBank bank(catalog, 1);
    const auto pitch = lookup_pitch();
    const WavetableSourceValues from{{lane(0, 1), lane(1, 1)}};
    const WavetableSourceValues to{{lane(1, 1), lane(0, 1)}};
    WavetableSource initial;
    assert(initial.begin_block(same_banks(from, catalog.find(long_id)), true));
    assert(initial.begin_block(same_banks(to, catalog.find(long_id)), true));
    Output whole{};
    for (uint16_t split = 0; split < block_frames; ++split) {
        WavetableSource source = initial;
        Phases phases{};
        Output output{};
        if (split != 0) render_span(source, pitch, output, 0, split);
        render_span(source, pitch, output, split, block_frames);
        verify_output(output, pitch, phases, bank, from, to);
        if (split == 0) whole = output;
        else assert(output == whole);
    }
}

SLATE_TEST(mid_block_retarget) {
    const TestBanks& catalog = shared_banks();
    const PackedBank bank(catalog, 1);
    Pitch pitch{};
    pitch.fill({{0x08000000u, 0x08000000u}});
    const WavetableSourceValues from{{lane(0.12f, 0.35f), lane(0.73f, 0.45f)}};
    const WavetableSourceValues nominal{{lane(0.86f, 0.91f), lane(0.22f, 0.45f)}};
    const WavetableSourceValues updated{{lane(0.18f, 0.25f), lane(0.22f, 0.45f)}};
    WavetableSource initial;
    Output output{};
    assert(initial.begin_block(same_banks(from, catalog.find(long_id)), true));
    render_span(initial, pitch, output, 0, block_frames);
    assert(initial.begin_block(same_banks(nominal, catalog.find(long_id)), true));

    for (uint16_t boundary = 0; boundary < block_frames; ++boundary) {
        WavetableSource source = initial;
        Output rendered{};
        Phases phases{};
        if (boundary != 0) render_span(source, pitch, rendered, 0, boundary);

        const uint16_t wrong_offset = boundary == 0 ? block_frames : static_cast<uint16_t>(boundary - 1);
        assert(!source.retarget_block(same_banks(updated, source.committed_bank(0)), wrong_offset));
        assert(source.retarget_block(same_banks(updated, source.committed_bank(0)), boundary));
        assert(!source.transitioning() && !source.bank_transitioning(0));
        bank.check_identity(source.committed_bank(0));
        render_span(source, pitch, rendered, boundary, block_frames);
        verify_retarget_output(rendered, pitch, phases, bank, from, nominal, updated, boundary);
        assert(!source.transitioning() && !source.bank_transitioning(0));
    }
}

SLATE_TEST(mid_block_retarget_keeps_outgoing_cycle) {
    const TestBanks& catalog = shared_banks();
    const PackedBank bank(catalog, 1);
    const PackedBank outgoing(catalog, 5);
    const Pitch pitch = moving_pitch();
    constexpr uint16_t boundary = 13;
    constexpr float initial_morph_position = 0.76f;
    constexpr float retargeted_morph_position = 0.18f;
    const WavetableSourceValues fixed{{lane(0.4f, 1), lane(0, 0)}};
    const WavetableSourceValues morph{{lane(initial_morph_position, 1), lane(0, 0)}};
    const WavetableSourceValues updated{{lane(retargeted_morph_position, 1), lane(0, 0)}};
    WavetableSource source;
    Output settled{};
    Phases phases{};
    assert(source.begin_block(same_banks(fixed, outgoing.bank), true));
    render_span(source, pitch, settled, 0, block_frames);
    for (uint16_t frame = 0; frame < block_frames; ++frame)
        for (unsigned oscillator = 0; oscillator < phases.size(); ++oscillator)
            phases[oscillator] += pitch[frame].increments[oscillator];

    assert(source.begin_block(same_banks(morph, catalog.find(long_id)), true));
    assert(source.bank_transitioning(0));
    Output output{};
    render_span(source, pitch, output, 0, boundary);
    assert(source.retarget_block(same_banks(updated, source.committed_bank(0)), boundary));
    assert(source.bank_transitioning(0));
    render_span(source, pitch, output, boundary, block_frames);

    for (uint16_t frame = 0; frame < block_frames; ++frame) {
        const double fade = frame / 31.0;
        const double position = frame < boundary ? initial_morph_position :
            ramp_value(initial_morph_position, retargeted_morph_position, boundary, frame);
        const double retiring = outgoing.cycle_lookup(0, phases[0]);
        const double target = bank.lookup(position, phases[0]);
        const double expected = ((1 - fade) * retiring + fade * target) / 4;
        assert(std::abs(output[frame] - expected) <= 1.2e-6);
        for (unsigned oscillator = 0; oscillator < phases.size(); ++oscillator)
            phases[oscillator] += pitch[frame].increments[oscillator];
    }
    assert(!source.transitioning() && !source.bank_transitioning(0));
}

SLATE_TEST(mid_block_retarget_preserves_bank_fade) {
    const TestBanks& catalog = shared_banks();
    const PackedBank retiring(catalog, 0), target(catalog, 1);
    Pitch pitch{};
    pitch.fill({{0x08000000u, 0x08000000u}});
    const WavetableSourceValues from{{lane(0.12f, 0.35f), lane(0.73f, 0.45f)}};
    const WavetableSourceValues nominal{{lane(0.86f, 0.91f), lane(0.22f, 0.45f)}};
    const WavetableSourceValues updated{{lane(0.18f, 0.25f), lane(0.22f, 0.45f)}};
    WavetableSource source;
    Output output{};
    assert(source.begin_block(same_banks(from, catalog.find(retiring.id())), true));
    render_span(source, pitch, output, 0, block_frames);
    assert(source.begin_block(same_banks(nominal, catalog.find(target.id())), true));
    assert(source.transitioning() && source.bank_transitioning(0));

    constexpr uint16_t boundary = 13;
    Phases phases{};
    Output rendered{};
    render_span(source, pitch, rendered, 0, boundary);
    assert(source.retarget_block(same_banks(updated, source.committed_bank(0)), boundary));
    assert(source.transitioning() && source.bank_transitioning(0));
    target.check_identity(source.committed_bank(0));
    render_span(source, pitch, rendered, boundary, block_frames);
    verify_retarget_output(rendered, pitch, phases, target, from, nominal, updated,
                           boundary, &retiring);
    assert(!source.transitioning() && !source.bank_transitioning(0));
}

SLATE_TEST(warp_retarget_split_invariance) {
    const TestBanks& catalog = shared_banks();
    const PackedBank bank(catalog, 1);
    constexpr uint16_t boundary = 13;
    constexpr float initial_warp = -0.6f;
    constexpr float nominal_warp = 0.7f;
    constexpr float retargeted_warp = -0.9f;
    Pitch pitch = moving_pitch();
    pitch.fill(pitch.front());
    auto from = WavetableSourceValues{};
    from.oscillators[0] = lane(0.61f, 0.75f);
    from.oscillators[0].start_phase = 0.3125f;
    from.oscillators[0].phase_warp = initial_warp;
    from.oscillators[1] = lane(0, 0);
    from = same_banks(from, catalog.find(bank.id()));
    auto nominal = from;
    nominal.oscillators[0].phase_warp = nominal_warp;
    auto updated = nominal;
    updated.oscillators[0].phase_warp = retargeted_warp;

    WavetableSource initial;
    assert(initial.begin_block(from, true));
    assert(initial.begin_block(nominal, true));
    initial.restart_phase(nominal);

    const auto render = [&](uint16_t split) {
        auto source = initial;
        Output output{};
        if (split != 0 && split < boundary) render_span(source, pitch, output, 0, split);
        if (split < boundary) render_span(source, pitch, output, split, boundary);
        else render_span(source, pitch, output, 0, boundary);
        assert(source.retarget_block(updated, boundary));
        if (split > boundary && split < block_frames)
            render_span(source, pitch, output, boundary, split);
        render_span(source, pitch, output,
                    split > boundary && split < block_frames ? split : boundary, block_frames);
        return output;
    };

    const auto whole = render(boundary);
    for (uint16_t split = 0; split <= block_frames; ++split) assert(render(split) == whole);

    const double attained_warp = ramp_value(initial_warp, nominal_warp, 0,
                                            static_cast<uint16_t>(boundary - 1));
    uint32_t phase = static_cast<uint32_t>(from.oscillators[0].start_phase * 4294967296.0);
    for (uint16_t frame = 0; frame < block_frames; ++frame) {
        const double warp = frame < boundary ?
            ramp_value(initial_warp, nominal_warp, 0, frame) :
            ramp_value(attained_warp, retargeted_warp, boundary, frame);
        const double position = phase / 4294967296.0;
        const auto offset = static_cast<int32_t>(warp * position * (1 - position) * 4294967296.0);
        const double expected = 0.75 * bank.lookup(from.oscillators[0].position,
            phase + static_cast<uint32_t>(offset)) / 4;
        assert(std::abs(whole[frame] - expected) < 2e-6);
        phase += pitch[frame].increments[0];
    }
}

// Independent binary64 phase maps of the non-BEND warp modes.
uint32_t reference_cycles(double cycles) {
    return static_cast<uint32_t>(std::min(cycles, 1 - 0x1p-24) * 4294967296.0);
}

uint32_t reference_warp(uint8_t mode, uint32_t phase, double amount) {
    const double magnitude = std::abs(amount);
    const double position = phase / 4294967296.0;
    switch (mode) {
    case SLATE_PARAMETER_ENGINE_WT_OSC1_WARP_MODE_MIRROR: {
        const double split = 1 - magnitude / 2;
        const double from = amount < 0 ? 1 - position : position;
        const double mapped = from < split ? from : split * (1 - from) / (1 - split);
        return reference_cycles(amount < 0 ? 1 - mapped : mapped);
    }
    case SLATE_PARAMETER_ENGINE_WT_OSC1_WARP_MODE_SYNC: {
        const auto multiplier = static_cast<uint64_t>((1 + 7 * magnitude) * 65536);
        const auto wrapped = static_cast<uint32_t>(phase * multiplier >> 16);
        return amount < 0 ? 0u - wrapped : wrapped;
    }
    case SLATE_PARAMETER_ENGINE_WT_OSC1_WARP_MODE_PWM: {
        const double duty = 0.5 + 0.45 * amount;
        return reference_cycles(position < duty ? 0.5 * position / duty :
                                0.5 + 0.5 * (position - duty) / (1 - duty));
    }
    default: {
        const auto bits = 10 - static_cast<int>(8 * magnitude + 0.5);
        const uint32_t kept = ~(UINT32_MAX >> bits);
        return (phase & kept) | (~kept >> 1);
    }
    }
}

SLATE_TEST(warp_modes) {
    const TestBanks& catalog = shared_banks();
    const PackedBank bank(catalog, 1);
    constexpr float start_phase = 0.3125f;
    Pitch pitch = moving_pitch();
    pitch.fill(pitch.front());
    const auto render = [&](uint8_t mode, float warp, uint16_t split) {
        auto values = WavetableSourceValues{};
        values.oscillators[0] = lane(0.61f, 0.75f);
        values.oscillators[0].start_phase = start_phase;
        values.oscillators[0].phase_warp = warp;
        values.oscillators[0].warp_mode = mode;
        values.oscillators[1] = lane(0, 0);
        values = same_banks(values, catalog.find(bank.id()));
        WavetableSource source;
        assert(source.begin_block(values, true));
        source.restart_phase(values);
        Output output{};
        if (split != 0) render_span(source, pitch, output, 0, split);
        render_span(source, pitch, output, split, block_frames);
        return output;
    };
    const auto bend = render(SLATE_PARAMETER_ENGINE_WT_OSC1_WARP_MODE_BEND, 0.5f, 0);
    for (uint8_t mode = SLATE_PARAMETER_ENGINE_WT_OSC1_WARP_MODE_MIRROR;
         mode <= SLATE_PARAMETER_ENGINE_WT_OSC1_WARP_MODE_QUANT; ++mode) {
        const auto plain = render(SLATE_PARAMETER_ENGINE_WT_OSC1_WARP_MODE_BEND, 0, 0);
        assert(render(mode, 0, 0) == plain);
        for (const float warp : {-1.f, -0.5f, -0.25f, 0.25f, 0.5f, 1.f}) {
            const auto whole = render(mode, warp, 0);
            for (const uint16_t split : {1, 13, 31}) assert(render(mode, warp, split) == whole);
            assert(whole != bend && whole != plain);
            uint32_t phase = static_cast<uint32_t>(start_phase * 4294967296.0);
            for (uint16_t frame = 0; frame < block_frames; ++frame) {
                const double expected = 0.75 * bank.lookup(0.61f, reference_warp(mode, phase, warp)) / 4;
                assert(std::abs(whole[frame] - expected) < 5e-5);
                phase += pitch[frame].increments[0];
            }
        }
    }
}

SLATE_TEST(coupled_waveforms) {
    const TestBanks& catalog = shared_banks();
    const PackedBank carrier(catalog, 0), negative(catalog, 2), positive(catalog, 4);
    auto values = banks({}, catalog.find(carrier.id()), catalog.find(negative.id()));
    values.oscillators[0].level = 1;
    values.oscillators[0].start_phase = 0.25f;
    values.oscillators[1].start_phase = 1.0f;
    const WavetablePhaseFrame pitch{{UINT32_C(0x08000000), UINT32_C(0x10000000)}};
    for (const float warp : {-1.f, 0.f, 1.f}) {
        for (const float wet : {0.f, .5f, 1.f}) {
            values.fm_depth = 1;
            values.ring_mod = wet;
            values.oscillators[0].phase_warp = warp;
            WavetableSource initial;
            assert(initial.begin_block(values, true));
            Output settled{};
            render_constant_span(initial, pitch, settled, 0, block_frames);
            assert(initial.begin_block(values, true));
            initial.restart_phase(values);
            Output whole{};
            for (uint16_t split = 0; split < block_frames; ++split) {
                auto source = initial;
                Output rendered{};
                if (split) render_constant_span(source, pitch, rendered, 0, split);
                render_constant_span(source, pitch, rendered, split, block_frames);
                if (split == 0) whole = rendered;
                else assert(rendered == whole);
            }
            uint32_t phase = UINT32_C(0x40000000);
            for (float sample : whole) {
                const double position = phase / 4294967296.0;
                const auto offset = static_cast<int32_t>(warp * position * (1.0 - position) * 4294967296.0);
                const double wave = carrier.lookup(0, phase + static_cast<uint32_t>(offset));
                const double expected = 0.25 * ((1 - wet) * wave - wet * wave);
                assert(std::abs(sample - expected) < 1e-6);
                phase -= pitch.increments[0];
            }
        }
    }

    {
        WavetableSource dry_source, ring_source;
        auto dry = values;
        dry.fm_depth = dry.ring_mod = dry.oscillators[0].phase_warp = 0;
        auto wet = dry;
        wet.ring_mod = 1;
        const WavetablePhaseFrame exact_pitch{{UINT32_C(0x317fffd3), 0}};
        Output reference{}, observed{};
        for (unsigned block = 0; block < 3; ++block) {
            assert(dry_source.begin_block(dry, true));
            assert(ring_source.begin_block(block == 0 ? wet : dry, true));
            render_constant_span(dry_source, exact_pitch, reference, 0, block_frames);
            render_constant_span(ring_source, exact_pitch, observed, 0, block_frames);
        }
        assert(reference == observed);
    }

    {
        WavetableSource invalid;
        auto broken = values;
        broken.fm_depth = std::numeric_limits<float>::quiet_NaN();
        assert(!invalid.begin_block(broken, true));
        assert(invalid.begin_block(values, true));
        assert(!invalid.retarget_block(broken, 0));
    }

    // The constant modulator banks drive the carrier by index x modulator increment, signed and clamped.
    const auto ceiling = static_cast<double>(static_cast<float>(oscillator_maximum_signed_increment));
    const auto verify_fm_phase = [&](const PackedBank& modulator, float index, const WavetablePhaseFrame& tuned) {
        const double deviation = index * static_cast<double>(tuned.increments[1]) * modulator.sample(0, 0);
        const auto step = static_cast<uint32_t>(static_cast<int32_t>(
            std::clamp(tuned.increments[0] + deviation, -ceiling, ceiling)));
        auto limited = banks(values, catalog.find(carrier.id()), catalog.find(modulator.id()));
        limited.oscillators[0].phase_warp = 0;
        limited.ring_mod = 0;
        limited.fm_depth = index;
        WavetableSource initial;
        assert(initial.begin_block(limited, true));
        initial.restart_phase(limited);
        const auto render = [&](uint16_t split) {
            auto source = initial;
            Output output{};
            if (split != 0) render_constant_span(source, tuned, output, 0, split);
            if (split < block_frames) render_constant_span(source, tuned, output, split, block_frames);
            return output;
        };
        const auto whole = render(0);
        for (uint16_t split = 1; split <= block_frames; ++split) assert(render(split) == whole);
        uint32_t phase = UINT32_C(0x40000000);
        for (float sample : whole) {
            assert(std::abs(sample - 0.25 * carrier.lookup(0, phase)) < 6e-6);
            phase += step;
        }
    };
    const WavetablePhaseFrame equal_pitch{{UINT32_C(0x60000000), UINT32_C(0x60000000)}};
    const WavetablePhaseFrame ratio_pitch{{UINT32_C(0x04000000), UINT32_C(0x02000000)}};
    verify_fm_phase(positive, 1, equal_pitch);
    verify_fm_phase(negative, 4, equal_pitch);
    verify_fm_phase(positive, 3, ratio_pitch);
    verify_fm_phase(negative, -3, ratio_pitch);
    verify_fm_phase(positive, -2, ratio_pitch);

    // Changing the muted FM modulator's bank fades its pre-level waveform.
    WavetableSource source;
    values.ring_mod = 0;
    values.oscillators[0].phase_warp = 0;
    assert(source.begin_block(values, false));
    values.oscillators[1].bank = catalog.find(positive.id());
    assert(source.begin_block(values, true));
    assert(!source.bank_transitioning(0) && source.bank_transitioning(1));
    Output output{};
    source.restart_phase(values);
    render_constant_span(source, pitch, output, 0, block_frames);
    double phase = 0.25;
    for (uint16_t frame = 0; frame < block_frames; ++frame) {
        const double weight = static_cast<double>(frame) / (block_frames - 1);
        const double modulator = (1 - weight) * negative.sample(0, 0) + weight * positive.sample(0, 0);
        const auto word = static_cast<uint32_t>(phase * 4294967296.0);
        assert(std::abs(output[frame] - 0.25 * carrier.lookup(0, word)) < 8e-5);
        phase += (pitch.increments[0] / 4294967296.0) * (1.0 + 2.0 * modulator);
        phase -= std::floor(phase);
    }
}

SLATE_TEST(route_aware_bank_fades) {
    const TestBanks& catalog = shared_banks();
    const PackedBank carrier(catalog, 0), negative(catalog, 2), positive(catalog, 4);
    auto muted = banks({}, catalog.find(carrier.id()), catalog.find(negative.id()));
    muted.oscillators[0].level = 0;
    muted.oscillators[1].level = 0;
    auto changed = banks(muted, catalog.find(positive.id()), catalog.find(carrier.id()));

    const auto check_activity = [&](const WavetableSourceActivity& activity,
                                    bool expect_first, bool expect_second) {
        WavetableSource source;
        assert(source.begin_block(muted, true));
        assert(source.begin_block(changed, true, activity));
        assert(source.bank_transitioning(0) == expect_first);
        assert(source.bank_transitioning(1) == expect_second);
    };

    check_activity({}, false, false);
    WavetableSourceActivity activity{};
    activity.oscillator_level[0] = true;
    check_activity(activity, true, false);
    activity = {};
    activity.oscillator_level[1] = true;
    check_activity(activity, false, true);
    activity = {};
    activity.fm_depth = true;
    check_activity(activity, false, true);
    activity = {};
    activity.ring_mod = true;
    check_activity(activity, true, true);

    constexpr uint16_t activation_frame = 13;
    const WavetablePhaseFrame pitch{{UINT32_C(0x08000000), UINT32_C(0x10000000)}};
    auto from = WavetableSourceValues{};
    from.oscillators[0] = lane(0, 1);
    from.oscillators[0].start_phase = 0.25f;
    from.oscillators[1] = lane(0, 0);
    from.oscillators[1].start_phase = 0;
    from = banks(from, catalog.find(carrier.id()), catalog.find(negative.id()));
    auto target = banks(from, catalog.find(carrier.id()), catalog.find(positive.id()));
    auto activated = target;
    activated.fm_depth = 1;
    activity = {};
    activity.fm_depth = true;

    const auto render_activation = [&](uint16_t split) {
        WavetableSource source;
        assert(source.begin_block(from, true));
        assert(source.begin_block(target, true, activity));
        assert(source.bank_transitioning(1));
        source.restart_phase(target);
        Output output{};
        if (split != 0 && split < activation_frame)
            render_constant_span(source, pitch, output, 0, split);
        if (split < activation_frame)
            render_constant_span(source, pitch, output, split, activation_frame);
        else
            render_constant_span(source, pitch, output, 0, activation_frame);
        assert(source.retarget_block(activated, activation_frame));
        if (split > activation_frame && split < block_frames)
            render_constant_span(source, pitch, output, activation_frame, split);
        render_constant_span(source, pitch, output,
                             split > activation_frame && split < block_frames ? split : activation_frame,
                             block_frames);
        return output;
    };

    const auto whole = render_activation(activation_frame);
    for (uint16_t split = 0; split <= block_frames; ++split)
        assert(render_activation(split) == whole);

    uint32_t carrier_phase = UINT32_C(0x40000000);
    uint32_t modulator_phase = 0;
    for (uint16_t frame = 0; frame < block_frames; ++frame) {
        const double fade = static_cast<double>(frame) / (block_frames - 1);
        const double modulator = (1 - fade) * negative.cycle_lookup(0, modulator_phase) +
            fade * positive.cycle_lookup(0, modulator_phase);
        const double expected = 0.25 * carrier.lookup(0, carrier_phase);
        assert(std::abs(whole[frame] - expected) < 2e-5);
        const float depth = frame < activation_frame ? 0.0f :
            static_cast<float>(frame - activation_frame + 1) /
                static_cast<float>(block_frames - activation_frame);
        const float increment = static_cast<float>(pitch.increments[0]) +
            depth * static_cast<float>(pitch.increments[1]) * static_cast<float>(modulator);
        carrier_phase += static_cast<uint32_t>(static_cast<int32_t>(increment));
        modulator_phase += pitch.increments[1];
    }
}

SLATE_TEST(muted_ring_selector_fade) {
    const TestBanks& catalog = shared_banks();
    const PackedBank bank(catalog, 1), single(catalog, 5);
    const Pitch pitch = moving_pitch();
    auto from = WavetableSourceValues{};
    from.oscillators[0] = lane(0.4f, 0);
    from.oscillators[1] = lane(0.76f, 0);
    from.ring_mod = 1;
    from = same_banks(from, single.bank);
    auto target = from;
    target.oscillators[1] = lane(0.18f, 0);
    target.oscillators[1].bank = bank.bank;

    WavetableSource source;
    assert(source.begin_block(from, true));
    assert(source.begin_block(target, true));
    assert(!source.bank_transitioning(0) && source.bank_transitioning(1));
    source.restart_phase(from);
    Output output{};
    render_span(source, pitch, output, 0, block_frames);

    Phases phases{};
    for (uint16_t frame = 0; frame < block_frames; ++frame) {
        const double fade = static_cast<double>(frame) / (block_frames - 1);
        const double carrier = single.cycle_lookup(0, phases[0]);
        const double retiring = single.cycle_lookup(0, phases[1]);
        const double selected = bank.lookup(target.oscillators[1].position, phases[1]);
        const double modulator = (1 - fade) * retiring + fade * selected;
        assert(std::abs(output[frame] - 0.25 * carrier * modulator) < 2e-6);
        phases[0] += pitch[frame].increments[0];
        phases[1] += pitch[frame].increments[1];
    }
}

SLATE_TEST(peak_fade) {
    const TestBanks& catalog = shared_banks();
    const PackedBank low(catalog, 2), high(catalog, 4);
    const Pitch pitch = moving_pitch();
    const WavetableSourceValues maximum{{lane(0, 1), lane(1, 1)}};
    WavetableSource source;
    Phases phases{};
    Output output{};
    assert(source.begin_block(same_banks(maximum, catalog.find(low_id)), true));
    assert(source.begin_block(same_banks(maximum, catalog.find(high_id)), true));
    render_span(source, pitch, output, 0, 1);
    assert(source.transitioning());
    render_span(source, pitch, output, 1, 12);
    render_span(source, pitch, output, 12, block_frames - 1);
    assert(source.transitioning());
    render_span(source, pitch, output, block_frames - 1, block_frames);
    assert(!source.transitioning());
    verify_output(output, pitch, phases, high, maximum, maximum, &low);
    assert(output.front() == -0.5f && output.back() == 32767.0f / 65536);
}
}

SLATE_TEST(fm_peak_increment) {
    constexpr uint32_t carrier = UINT32_C(0x04000000), modulator = UINT32_C(0x02000000);
    assert(slate::fm_peak_increment(carrier, modulator, 0) == carrier);
    assert(slate::fm_peak_increment(carrier, modulator, 3) == carrier + 3 * modulator);
    assert(slate::fm_peak_increment(carrier, modulator, -3) == carrier + 3 * modulator);
    assert(slate::fm_peak_increment(carrier, modulator, 0.5f) == carrier + modulator / 2);
    assert(slate::fm_peak_increment(carrier, modulator, 64) == slate::oscillator_maximum_signed_increment);
    assert(slate::fm_peak_increment(carrier, 0, 8) == carrier);
}

SLATE_TEST(lookup) {
    verify_lookup(shared_banks());
    verify_lookup(TestBanks(1));
}

SLATE_TEST(split_fade) {
    const TestBanks& banks = shared_banks();
    verify_split_fade(banks, 1);
    verify_split_fade(banks, 3);
    verify_split_fade(banks, 5);
}

SLATE_TEST(muted_and_idle) {
    const TestBanks& banks = shared_banks();
    verify_muted_and_idle(banks, false);
    verify_muted_and_idle(banks, true);
}
