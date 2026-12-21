/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "host_test.h"
#include "sub_pitch_test_support.h"
#include <cassert>
#include <cmath>
#include <cstring>
#include <cstdio>
#include <limits>

namespace {
using namespace slate;
using namespace sub_pitch_test;

void collect_span(ArticulatedPitch& pitch, uint16_t frames, EngineBlockContext block,
                  uint32_t* increments) {
    PhaseIncrementSpan span{};
    assert(pitch.prepare_span(span, frames, block));
    auto cursor = span.cursor();
    for (uint16_t frame = 0; frame < frames; ++frame)
        increments[frame] = span.next(frame, cursor);
}

struct Harness {
    ArticulatedPitch pitch{};
    ControlsFixture controls;
    uint16_t position = 0;
    float bend = 0;
    Harness() {
        pitch.reset();
        assert(pitch.prepare_block(controls.view(), block_frames) == EngineOpStatus::applied);
    }
    void begin() {
        assert(pitch.prepare_block(controls.view(bend), block_frames) == EngineOpStatus::applied);
        position = 0;
    }
    uint32_t next() {
        if (position == block_frames) begin();
        uint32_t result = 0;
        collect_span(pitch, 1, {block_frames, position}, &result);
        ++position;
        return result;
    }
    void finish() { while (position < block_frames) (void)next(); }
    void adopt(float value = 0) {
        finish();
        bend = value;
        ++controls.generation;
        begin();
    }
    EnvelopeActionKind apply(const EngineNoteAction& action) {
        if (position == block_frames) begin();
        EnvelopeActionKind result = EnvelopeActionKind::unchanged;
        assert(pitch.apply_action(action, {block_frames, position}, result) == EngineOpStatus::applied);
        return result;
    }
    void line(uint32_t from, uint32_t to, uint32_t duration) {
        for (uint32_t j = 1; j <= duration; ++j) {
            const uint32_t actual = next();
            const uint32_t expected = expected_line(from, to, j, duration);
            if (actual != expected) std::fprintf(stderr, "pitch %u -> %u: sample %u/%u, actual %u expected %u\n",
                from, to, j, duration, actual, expected);
            assert(actual == expected);
            assert(pitch.remaining_frames() == duration - j);
        }
        assert(pitch.increment() == to && pitch.remaining_frames() == 0);
    }
};

SLATE_TEST(test_pitch_domains) {
    for (const int reg : {SLATE_PARAMETER_ENGINE_SUB_OSC_REGISTER_REGISTER_16,
            SLATE_PARAMETER_ENGINE_SUB_OSC_REGISTER_REGISTER_8,
            SLATE_PARAMETER_ENGINE_SUB_OSC_REGISTER_REGISTER_4,
            SLATE_PARAMETER_ENGINE_SUB_OSC_REGISTER_REGISTER_2}) for (const int range : {0, 24})
        for (const float bend : {-1.0f, 0.0f, 1.0f}) for (uint16_t key = 0; key <= 127; ++key) {
            Harness h;
            h.controls.reg(reg);
            h.controls.range(range);
            h.adopt(bend);
            const auto action = note(static_cast<uint8_t>(key));
            assert(h.apply(action) == EnvelopeActionKind::trigger);
            assert(h.pitch.increment() == expected_increment(static_cast<uint8_t>(key), reg, bend, range));
            assert(h.next() == h.pitch.increment());
            assert(h.pitch.resolved_pitch().key == key);
            assert(h.pitch.resolved_pitch().reference_hz == action.pitch.reference_hz);
            assert(h.pitch.resolved_pitch().key_norm == action.pitch.key_norm);
        }
    Harness clamped;
    clamped.controls.reg(SLATE_PARAMETER_ENGINE_SUB_OSC_REGISTER_REGISTER_2);
    clamped.controls.range(24);
    clamped.adopt(1);
    clamped.apply(note(127));
    assert(clamped.pitch.increment() == expected_phase_increment_limit);
    char name[5]{};
    assert(SharedPitchService::write_scientific_name(clamped.pitch.resolved_pitch().key, name, sizeof(name)));
    assert(std::strcmp(name, "G9") == 0 && clamped.pitch.resolved_pitch().key_norm == 1);
}

SLATE_TEST(test_ordinary_transitions) {
    for (const uint8_t mode : {SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_PORTAMENTO_MODE_OFF,
            SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_PORTAMENTO_MODE_ON,
            SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_PORTAMENTO_MODE_AUTO})
        for (const uint8_t transition : {SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_TRANSITION_RETRIGGER,
                SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_TRANSITION_LEGATO}) {
        Harness h;
        h.controls.ordinary(mode, transition);
        h.controls.time_frames(73);
        h.adopt();
        assert(h.apply(note(60)) == EnvelopeActionKind::trigger);
        const uint32_t from = h.pitch.increment();
        (void)h.next();
        const bool legato = transition == SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_TRANSITION_LEGATO;
        assert(h.apply(note(72)) == (legato ? EnvelopeActionKind::legato : EnvelopeActionKind::trigger));
        const uint32_t to = expected_increment(72, SLATE_PARAMETER_ENGINE_SUB_OSC_REGISTER_REGISTER_8, 0, 2);
        const bool glide = mode == SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_PORTAMENTO_MODE_ON ||
            (mode == SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_PORTAMENTO_MODE_AUTO && legato);
        if (glide) {
            assert(h.pitch.remaining_frames() == 73 && h.pitch.portamento_frames() == 73);
            h.line(from, to, 73);
        } else assert(h.pitch.increment() == to && h.pitch.remaining_frames() == 0);
        assert(h.apply(release()) == EnvelopeActionKind::release);
        assert(h.apply(note(48)) == EnvelopeActionKind::trigger);
        assert(h.pitch.increment() == expected_increment(
            48, SLATE_PARAMETER_ENGINE_SUB_OSC_REGISTER_REGISTER_8, 0, 2) && h.pitch.remaining_frames() == 0);
    }
    for (const uint32_t duration : {0u, 1u, 37u, maximum_portamento_frames}) for (const bool down : {false, true}) {
        Harness h;
        h.controls.ordinary(SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_PORTAMENTO_MODE_ON);
        if (duration == maximum_portamento_frames)
            h.controls.values[SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_ARTICULATION_PORTAMENTO_TIME].continuous =
                maximum_portamento_seconds;
        else h.controls.time_frames(duration);
        h.adopt();
        h.apply(note(down ? 84 : 36));
        const uint32_t from = h.pitch.increment();
        h.apply(note(down ? 36 : 84));
        const uint32_t to = expected_increment(
            down ? 36 : 84, SLATE_PARAMETER_ENGINE_SUB_OSC_REGISTER_REGISTER_8, 0, 2);
        assert(h.pitch.portamento_frames() == duration);
        if (duration == 0) assert(h.pitch.increment() == to && h.pitch.remaining_frames() == 0);
        else h.line(from, to, duration);
    }
}

SLATE_TEST(test_control_edits) {
    Harness h;
    h.controls.range(24);
    h.adopt();
    h.apply(note(69));
    h.finish();
    const uint32_t initial = h.pitch.increment();
    h.adopt(1);
    const uint32_t bent = expected_increment(69, SLATE_PARAMETER_ENGINE_SUB_OSC_REGISTER_REGISTER_8, 1, 24);
    assert(h.pitch.remaining_frames() == 32);
    h.line(initial, bent, 32);
    h.controls.reg(SLATE_PARAMETER_ENGINE_SUB_OSC_REGISTER_REGISTER_16);
    h.adopt(1);
    assert(h.pitch.increment() == expected_increment(69, SLATE_PARAMETER_ENGINE_SUB_OSC_REGISTER_REGISTER_16, 1, 24));
    assert(h.pitch.remaining_frames() == 0);
    h.controls.reg(SLATE_PARAMETER_ENGINE_SUB_OSC_REGISTER_REGISTER_4);
    h.adopt(-1);
    assert(h.pitch.increment() == expected_increment(69, SLATE_PARAMETER_ENGINE_SUB_OSC_REGISTER_REGISTER_4, -1, 24));
    assert(h.pitch.remaining_frames() == 0);

    for (const bool slide_note : {false, true}) for (const uint8_t edit : {1, 2, 3, 4}) {
        Harness g;
        g.controls.ordinary(slide_note ? SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_PORTAMENTO_MODE_OFF :
            SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_PORTAMENTO_MODE_ON);
        g.controls.range(24);
        g.controls.time_frames(97);
        g.adopt(edit == 4 ? 1.0f : 0.0f);
        g.apply(note(48, slide_note));
        g.apply(note(72, slide_note, slide_note ? slide | gate_continuous : 0));
        for (int j = 0; j < 32; ++j) (void)g.next();
        const uint32_t attained = g.pitch.increment();
        assert(g.pitch.remaining_frames() == 65);
        if ((edit & 1) != 0) g.controls.reg(SLATE_PARAMETER_ENGINE_SUB_OSC_REGISTER_REGISTER_16);
        if (edit == 4) g.controls.range(0);
        g.controls.time_frames(1); // Existing motion retains its captured deadline.
        const float bend = (edit & 2) != 0 || edit == 4 ? -1.0f : 0.0f;
        g.adopt(bend);
        const uint32_t target = expected_increment(72, (edit & 1) != 0 ? 0 : 1, bend, edit == 4 ? 0 : 24);
        assert(g.pitch.remaining_frames() == 65);
        g.line(attained, target, 65);
    }
}

SLATE_TEST(test_note_retarget_and_release) {
    Harness h;
    h.controls.ordinary(SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_PORTAMENTO_MODE_ON,
        SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_TRANSITION_LEGATO);
    h.controls.time_frames(100);
    h.adopt();
    h.apply(note(48));
    h.apply(note(72));
    for (int i = 0; i < 19; ++i) (void)h.next();
    const uint32_t attained = h.pitch.increment();
    h.apply(note(36));
    assert(h.pitch.remaining_frames() == 100);
    h.line(attained, expected_increment(36, SLATE_PARAMETER_ENGINE_SUB_OSC_REGISTER_REGISTER_8, 0, 2), 100);
    for (const bool rest : {false, true}) {
        h.apply(note(84));
        for (int i = 0; i < 7; ++i) (void)h.next();
        const uint32_t held = h.pitch.increment();
        const ResolvedPitch identity = h.pitch.resolved_pitch();
        assert(h.apply(release(rest)) == EnvelopeActionKind::release);
        assert(!h.pitch.gate() && h.pitch.remaining_frames() == 0);
        h.controls.reg(SLATE_PARAMETER_ENGINE_SUB_OSC_REGISTER_REGISTER_2);
        h.controls.range(24);
        h.adopt(1);
        for (int i = 0; i < 65; ++i) assert(h.next() == held);
        assert(h.apply(tie()) == EnvelopeActionKind::tie && !h.pitch.gate());
        assert(h.next() == held && h.pitch.resolved_pitch().key == identity.key);
        assert(h.pitch.resolved_pitch().key_norm == identity.key_norm);
        assert(h.apply(note(48)) == EnvelopeActionKind::trigger);
        assert(h.pitch.increment() == expected_increment(
            48, SLATE_PARAMETER_ENGINE_SUB_OSC_REGISTER_REGISTER_2, 1, 24));
    }
}

SLATE_TEST(test_transition_deadlines) {
    for (const bool down : {false, true}) {
        Harness small;
        small.controls.ordinary(SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_PORTAMENTO_MODE_ON);
        small.controls.reg(SLATE_PARAMETER_ENGINE_SUB_OSC_REGISTER_REGISTER_16);
        small.controls.range(24);
        small.controls.values[SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_ARTICULATION_PORTAMENTO_TIME].continuous =
            maximum_portamento_seconds;
        small.adopt(-1);
        small.apply(note(down ? 1 : 0));
        const auto from = small.pitch.increment();
        small.apply(note(down ? 0 : 1));
        const auto to = expected_increment(down ? 0 : 1, SLATE_PARAMETER_ENGINE_SUB_OSC_REGISTER_REGISTER_16, -1, 24);
        assert((from > to ? from-to : to-from) < maximum_portamento_frames);
        small.line(from, to, maximum_portamento_frames);
    }
    for (const uint32_t duration : {32u, 33u, 65u, 97u}) {
        Harness h;
        h.controls.ordinary(SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_PORTAMENTO_MODE_ON);
        h.controls.range(24);
        h.controls.time_frames(duration);
        h.adopt();
        h.apply(note(48));
        h.apply(note(72));
        h.finish();
        const uint32_t attained = h.pitch.increment();
        h.controls.time_frames(0);
        h.adopt(-1);
        const uint32_t remaining = duration == 32 ? 32 : duration-32;
        assert(h.pitch.remaining_frames() == remaining);
        h.line(attained, expected_increment(72, SLATE_PARAMETER_ENGINE_SUB_OSC_REGISTER_REGISTER_8, -1, 24), remaining);
        // A later note captures the new zero duration rather than the old one.
        h.apply(note(84));
        assert(h.pitch.remaining_frames() == 0 && h.pitch.increment() == expected_increment(
            84, SLATE_PARAMETER_ENGINE_SUB_OSC_REGISTER_REGISTER_8, -1, 24));
    }
    Harness h;
    h.controls.ordinary(SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_PORTAMENTO_MODE_ON);
    h.controls.range(24);
    h.controls.time_frames(129);
    h.adopt();
    h.apply(note(48));
    h.apply(note(72));
    h.finish();
    h.adopt(-1);
    h.finish();
    const uint32_t attained = h.pitch.increment();
    h.controls.reg(SLATE_PARAMETER_ENGINE_SUB_OSC_REGISTER_REGISTER_4);
    h.controls.time_frames(1);
    h.adopt(1);
    assert(h.pitch.remaining_frames() == 65);
    h.line(attained, expected_increment(72, SLATE_PARAMETER_ENGINE_SUB_OSC_REGISTER_REGISTER_4, 1, 24), 65);
    h.apply(note(36));
    assert(h.pitch.remaining_frames() == 1);
    assert(h.next() == expected_increment(36, SLATE_PARAMETER_ENGINE_SUB_OSC_REGISTER_REGISTER_4, 1, 24));

    // A stationary revised target retains the semantic deadline for later edits.
    Harness stationary;
    stationary.controls.ordinary(SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_PORTAMENTO_MODE_ON);
    stationary.controls.range(24);
    stationary.controls.values[SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_ARTICULATION_PORTAMENTO_TIME].continuous =
        maximum_portamento_seconds;
    stationary.adopt(-1);
    stationary.apply(note(0));
    for (int i = 0; i < 31; ++i) (void)stationary.next();
    const auto start = stationary.pitch.increment();
    stationary.apply(note(12));
    assert(stationary.next() == start);
    stationary.controls.reg(SLATE_PARAMETER_ENGINE_SUB_OSC_REGISTER_REGISTER_16);
    stationary.adopt(-1);
    assert(stationary.pitch.target_increment() == start && stationary.pitch.remaining_frames() == maximum_portamento_frames - 1);
    stationary.finish();
    assert(stationary.pitch.increment() == start);
    stationary.controls.reg(SLATE_PARAMETER_ENGINE_SUB_OSC_REGISTER_REGISTER_8);
    stationary.adopt(-1);
    const auto remaining = maximum_portamento_frames - 1 - block_frames;
    assert(stationary.pitch.remaining_frames() == remaining);
    stationary.line(start, expected_increment(
        12, SLATE_PARAMETER_ENGINE_SUB_OSC_REGISTER_REGISTER_8, -1, 24), remaining);
}

SLATE_TEST(test_acid_actions) {
    for (const uint8_t mode : {SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_PORTAMENTO_MODE_OFF,
            SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_PORTAMENTO_MODE_ON,
            SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_PORTAMENTO_MODE_AUTO}) {
        Harness h;
        h.controls.ordinary(mode, SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_TRANSITION_LEGATO);
        h.controls.time_frames(81);
        h.adopt();
        assert(h.apply(tie()) == EnvelopeActionKind::tie && !h.pitch.gate());
        assert(h.apply(release(true)) == EnvelopeActionKind::release && !h.pitch.gate());
        assert(h.apply(note(60, true, slide | gate_continuous)) == EnvelopeActionKind::trigger);
        const uint32_t from = h.pitch.increment();
        assert(h.apply(note(72, true, slide | gate_continuous | accent)) == EnvelopeActionKind::slide);
        for (int i = 1; i <= 11; ++i)
            assert(h.next() == expected_line(from, expected_increment(
                72, SLATE_PARAMETER_ENGINE_SUB_OSC_REGISTER_REGISTER_8, 0, 2), i, 81));
        const uint32_t remaining = h.pitch.remaining_frames();
        const uint32_t current = h.pitch.increment();
        assert(h.apply(note(72, true, slide | gate_continuous | pitch_latch_strobe)) == EnvelopeActionKind::slide);
        assert(h.pitch.remaining_frames() == remaining && h.pitch.increment() == current);
        assert(h.apply(tie()) == EnvelopeActionKind::tie && h.pitch.remaining_frames() == remaining);
        for (uint32_t i = 12; i <= 81; ++i)
            assert(h.next() == expected_line(from, expected_increment(
                72, SLATE_PARAMETER_ENGINE_SUB_OSC_REGISTER_REGISTER_8, 0, 2), i, 81));
        assert(h.apply(note(72, true, slide)) == EnvelopeActionKind::slide && h.pitch.remaining_frames() == 0);
        assert(h.apply(note(48, true)) == EnvelopeActionKind::trigger);
        assert(h.pitch.increment() == expected_increment(
            48, SLATE_PARAMETER_ENGINE_SUB_OSC_REGISTER_REGISTER_8, 0, 2) && h.pitch.remaining_frames() == 0);
        assert(h.apply(note(60, true, gate_continuous | pitch_latch_strobe)) == EnvelopeActionKind::connected_note);
        assert(h.pitch.increment() == from && h.pitch.remaining_frames() == 0);
        assert(h.apply(note(72, false, force_retrigger)) == EnvelopeActionKind::trigger);
        assert(h.pitch.increment() == expected_increment(
            72, SLATE_PARAMETER_ENGINE_SUB_OSC_REGISTER_REGISTER_8, 0, 2) && h.pitch.remaining_frames() == 0);
    }
}

SLATE_TEST(test_segmented_spans) {
    for (const uint16_t offset : {0, 1, 31}) {
        Harness whole, split;
        for (auto* h : {&whole, &split}) {
            h->controls.ordinary(SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_PORTAMENTO_MODE_ON);
            h->controls.time_frames(71);
            h->adopt();
            h->apply(note(48));
            h->finish();
            h->begin();
        }
        uint32_t a[block_frames]{}, b[block_frames]{};
        if (offset != 0) {
            collect_span(whole.pitch, offset, {block_frames, 0}, a);
            for (uint16_t i = 0; i < offset; ++i)
                collect_span(split.pitch, 1, {block_frames, i}, b + i);
        }
        whole.position = split.position = offset;
        whole.apply(note(84));
        split.apply(note(84));
        collect_span(whole.pitch, static_cast<uint16_t>(block_frames - offset),
                     {block_frames, offset}, a + offset);
        for (uint16_t i = offset; i < block_frames; ++i)
            collect_span(split.pitch, 1, {block_frames, i}, b + i);
        assert(std::memcmp(a, b, sizeof(a)) == 0);
        for (uint16_t i = offset; i < block_frames; ++i)
            assert(a[i] == expected_line(expected_increment(
                48, SLATE_PARAMETER_ENGINE_SUB_OSC_REGISTER_REGISTER_8, 0, 2), expected_increment(84, SLATE_PARAMETER_ENGINE_SUB_OSC_REGISTER_REGISTER_8, 0, 2), i-offset+1, 71));
        assert(whole.pitch.increment() == split.pitch.increment());
        assert(whole.pitch.remaining_frames() == split.pitch.remaining_frames());
        Harness fresh;
        EnvelopeActionKind kind{};
        assert(fresh.pitch.admits(note(69), {block_frames, offset}));
        assert(fresh.pitch.apply_action(note(69), {block_frames, offset}, kind) == EngineOpStatus::applied);
        collect_span(fresh.pitch, static_cast<uint16_t>(block_frames - offset),
                     {block_frames, offset}, a + offset);
        assert(a[offset] == expected_increment(69, SLATE_PARAMETER_ENGINE_SUB_OSC_REGISTER_REGISTER_8, 0, 2));
    }
}

SLATE_TEST(test_steady_preparation_owner_and_split) {
    Harness h;
    h.controls.reg(SLATE_PARAMETER_ENGINE_SUB_OSC_REGISTER_REGISTER_8);
    h.controls.range(24);
    h.controls.ordinary(SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_PORTAMENTO_MODE_ON,
        SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_TRANSITION_LEGATO);
    h.adopt();
    h.apply(note(60));
    h.finish();

    const uint64_t generation = h.controls.generation;
    assert(h.pitch.prepare_block(h.controls.view(), block_frames) == EngineOpStatus::applied);
    h.position = 0;
    h.finish();

    const uint32_t before_bend = h.pitch.increment();
    const auto bent_controls = h.controls.view(0.5f);
    assert(bent_controls.generation == generation);
    assert(h.pitch.prepare_block(bent_controls, block_frames) == EngineOpStatus::applied);
    h.position = 0;
    const uint32_t bent_target = expected_increment(
        60, SLATE_PARAMETER_ENGINE_SUB_OSC_REGISTER_REGISTER_8, 0.5f, 24);
    assert(h.pitch.remaining_frames() == block_frames);
    h.line(before_bend, bent_target, block_frames);

    PreparedSoundControls alternate_sound = h.controls.prepared;
    alternate_sound.pitch.bend_range = 12;
    alternate_sound.pitch.portamento_frames = 13;
    alternate_sound.pitch.legato = true;
    alternate_sound.pitch.portamento_mode = PortamentoMode::on;
    PreparedControls alternate_controls{generation, h.controls.values,
        SLATE_ENGINE_PARAMETER_SUB_COUNT, &h.controls.modulation, 0.5f, &alternate_sound};
    const auto check_late_note_split = [&](uint8_t key, uint16_t offset) {
        h.position = 0;
        uint32_t prefix[block_frames]{};
        collect_span(h.pitch, offset, {block_frames, 0}, prefix);
        h.position = offset;
        const uint32_t start = h.pitch.increment();
        assert(h.apply(note(key)) == EnvelopeActionKind::legato);
        const uint32_t target = oscillator_phase_increment(
            SharedPitchService::from_key(key), octave_ratio(0.5f),
            alternate_sound.pitch.register_multiplier, sub_maximum_phase_increment);
        assert(h.pitch.remaining_frames() == alternate_sound.pitch.portamento_frames);

        const uint16_t tail_frames = block_frames - offset;
        uint32_t tail[block_frames]{};
        collect_span(h.pitch, tail_frames, {block_frames, offset}, tail);
        for (uint16_t frame = 0; frame < tail_frames; ++frame) {
            const uint32_t sample = static_cast<uint32_t>(frame) + 1;
            const uint32_t step = sample < alternate_sound.pitch.portamento_frames
                ? sample : alternate_sound.pitch.portamento_frames;
            assert(tail[frame] == expected_line(
                start, target, step, alternate_sound.pitch.portamento_frames));
        }
        h.position = block_frames;
    };

    assert(h.pitch.prepare_block(alternate_controls, block_frames) == EngineOpStatus::applied);
    check_late_note_split(72, 7);

    assert(h.pitch.prepare_block(alternate_controls, block_frames) == EngineOpStatus::applied);
    check_late_note_split(84, 9);
}

SLATE_TEST(test_cleanup_boundaries) {
    for (const bool rest : {false, true}) for (const uint16_t next_frames : {1, 16, 32}) {
        Harness h;
        h.controls.ordinary(SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_PORTAMENTO_MODE_ON);
        h.controls.time_frames(100);
        h.adopt();
        h.apply(note(60));
        h.apply(note(72));
        (void)h.next();
        EnvelopeActionKind kind = EnvelopeActionKind::unchanged;
        const auto action = release(rest);
        const ArticulatedPitch partial = h.pitch;
        // A cleanup boundary cannot rewind an incompletely consumed block.
        assert(!h.pitch.admits(action, {block_frames, 0}));
        assert(h.pitch.apply_action(action, {block_frames, 0}, kind) == EngineOpStatus::rejected);
        assert(kind == EnvelopeActionKind::unchanged);
        assert(std::memcmp(&partial, &h.pitch, sizeof(partial)) == 0);
        h.finish();
        const ArticulatedPitch completed = h.pitch;
        const auto attained = h.pitch.increment();
        assert(h.pitch.remaining_frames() == 68);
        for (const EngineBlockContext invalid : {EngineBlockContext{0, 0},
                EngineBlockContext{SLATE_AUDIO_BLOCK_FRAMES + 1, 0},
                EngineBlockContext{block_frames, 1}}) {
            assert(!h.pitch.admits(action, invalid));
            assert(h.pitch.apply_action(action, invalid, kind) == EngineOpStatus::rejected);
            assert(kind == EnvelopeActionKind::unchanged);
            assert(std::memcmp(&completed, &h.pitch, sizeof(completed)) == 0);
        }
        auto malformed = action;
        malformed.engine_generation = 0;
        assert(!h.pitch.admits(malformed, {next_frames, 0}));
        assert(h.pitch.apply_action(malformed, {next_frames, 0}, kind) == EngineOpStatus::rejected);
        assert(kind == EnvelopeActionKind::unchanged);
        assert(std::memcmp(&completed, &h.pitch, sizeof(completed)) == 0);
        for (const auto other : {note(84), tie()}) {
            assert(!h.pitch.admits(other, {next_frames, 0}));
            assert(h.pitch.apply_action(other, {next_frames, 0}, kind) == EngineOpStatus::rejected);
            assert(kind == EnvelopeActionKind::unchanged);
            assert(std::memcmp(&completed, &h.pitch, sizeof(completed)) == 0);
        }
        // Recovery may release while output is stopped, before any next prepare.
        assert(h.pitch.admits(action, {next_frames, 0}));
        assert(h.pitch.apply_action(action, {next_frames, 0}, kind) == EngineOpStatus::applied);
        assert(kind == EnvelopeActionKind::release && !h.pitch.gate());
        assert(h.pitch.increment() == attained && h.pitch.remaining_frames() == 0);
        const ArticulatedPitch released = h.pitch;
        assert(h.pitch.admits(action, {next_frames, 0}));
        assert(h.pitch.apply_action(action, {next_frames, 0}, kind) == EngineOpStatus::applied);
        assert(std::memcmp(&released, &h.pitch, sizeof(released)) == 0);
        PhaseIncrementSpan trajectory{};
        assert(!h.pitch.prepare_span(trajectory, 1, {next_frames, 0}));
        assert(std::memcmp(&released, &h.pitch, sizeof(released)) == 0);
        h.controls.reg(SLATE_PARAMETER_ENGINE_SUB_OSC_REGISTER_REGISTER_2);
        h.controls.range(24);
        ++h.controls.generation;
        assert(h.pitch.prepare_block(h.controls.view(1), next_frames) == EngineOpStatus::applied);
        assert(h.pitch.prepare_span(trajectory, next_frames, {next_frames, 0}));
        auto cursor = trajectory.cursor();
        for (uint16_t i = 0; i < next_frames; ++i) assert(trajectory.next(i, cursor) == attained);
        assert(!h.pitch.gate() && h.pitch.remaining_frames() == 0);
    }
    ArticulatedPitch cold{};
    EnvelopeActionKind kind = EnvelopeActionKind::unchanged;
    assert(!cold.admits(release(), {block_frames, 0}));
    assert(cold.apply_action(release(), {block_frames, 0}, kind) == EngineOpStatus::rejected);
    assert(kind == EnvelopeActionKind::unchanged);
}

SLATE_TEST(test_invalid_input) {
    Harness h;
    h.controls.ordinary(SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_PORTAMENTO_MODE_ON);
    h.controls.time_frames(97);
    h.adopt();
    h.apply(note(60));
    h.apply(note(72));
    h.finish();
    const ArticulatedPitch saved = h.pitch;
    for (const float bend : {NAN, INFINITY, -INFINITY, -1.01f, 1.01f}) {
        assert(h.pitch.prepare_block(h.controls.view(bend), block_frames) == EngineOpStatus::rejected);
        assert(std::memcmp(&saved, &h.pitch, sizeof(saved)) == 0);
    }
    for (const uint16_t count : {0u, SLATE_ENGINE_PARAMETER_SUB_COUNT - 1,
            SLATE_ENGINE_PARAMETER_SUB_COUNT + 1}) {
        auto input = h.controls.view(); input.value_count = count;
        assert(h.pitch.prepare_block(input, block_frames) == EngineOpStatus::rejected);
    }
    auto input = h.controls.view(); input.values = nullptr;
    assert(h.pitch.prepare_block(input, block_frames) == EngineOpStatus::rejected);
    input = h.controls.view(); input.modulation = nullptr;
    assert(h.pitch.prepare_block(input, block_frames) == EngineOpStatus::rejected);
    input = h.controls.view(); input.generation = 0;
    assert(h.pitch.prepare_block(input, block_frames) == EngineOpStatus::rejected);
    input.generation = 1;
    assert(h.pitch.prepare_block(input, block_frames) == EngineOpStatus::rejected);
    input = h.controls.view();
    const uint64_t sound_generation = h.controls.prepared.envelopes.generation;
    ++h.controls.prepared.envelopes.generation;
    assert(h.pitch.prepare_block(input, block_frames) == EngineOpStatus::rejected);
    assert(std::memcmp(&saved, &h.pitch, sizeof(saved)) == 0);
    h.controls.prepared.envelopes.generation = sound_generation;
    ++h.controls.generation;
    for (const uint16_t index : {SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_OSC_REGISTER,
            SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_PITCH_BEND_RANGE,
            SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_ARTICULATION_TRANSITION,
            SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_ARTICULATION_PORTAMENTO_MODE}) {
        const auto value = h.controls.values[index];
        h.controls.values[index].discrete = 99;
        assert(h.pitch.prepare_block(h.controls.view(), block_frames) == EngineOpStatus::rejected);
        h.controls.values[index] = value;
    }
    for (const float time : {NAN, INFINITY, -1.0f, 5.01f}) {
        h.controls.values[SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_ARTICULATION_PORTAMENTO_TIME].continuous = time;
        assert(h.pitch.prepare_block(h.controls.view(), block_frames) == EngineOpStatus::rejected);
    }
    assert(std::memcmp(&saved, &h.pitch, sizeof(saved)) == 0);
    h.controls.time_frames(97);
    h.begin();
    const ArticulatedPitch active = h.pitch;
    for (uint8_t field = 0; field < 8; ++field) {
        auto action = note(60);
        switch (field) {
        case 0: action.engine_generation = 0; break;
        case 1: action.reserved = 1; break;
        case 2: action.pitch.key = 128; break;
        case 3: action.pitch.reference_hz = NAN; break;
        case 4: action.pitch.key_norm = 1; break;
        case 5: action.pitch.reserved[0] = 1; break;
        case 6: action.flags = 128; break;
        default: action.step_kind = StepKind::tie; break;
        }
        EnvelopeActionKind kind = EnvelopeActionKind::unchanged;
        assert(!h.pitch.admits(action, {block_frames, 0}));
        assert(h.pitch.apply_action(action, {block_frames, 0}, kind) == EngineOpStatus::rejected);
        assert(kind == EnvelopeActionKind::unchanged);
        assert(std::memcmp(&active, &h.pitch, sizeof(active)) == 0);
    }
    PhaseIncrementSpan trajectory = PhaseIncrementSpan::constant(UINT32_MAX);
    const auto sentinel_cursor = trajectory.cursor();
    const auto assert_span_unchanged = [&] {
        assert(!trajectory.moving() && trajectory.target() == UINT32_MAX);
        const auto cursor = trajectory.cursor();
        assert(cursor.increment == sentinel_cursor.increment && cursor.error == sentinel_cursor.error);
    };
    assert(!h.pitch.prepare_span(trajectory, 2, {block_frames, 31}));
    assert_span_unchanged();
    assert(!h.pitch.prepare_span(trajectory, 1, {0, 0}));
    assert_span_unchanged();
    assert(!h.pitch.prepare_span(trajectory, 1, {block_frames, 1}));
    assert_span_unchanged();
    assert(!h.pitch.prepare_span(trajectory, 0, {block_frames, 0}));
    assert_span_unchanged();
    EnvelopeActionKind kind = EnvelopeActionKind::unchanged;
    assert(!h.pitch.admits(note(60), {block_frames, 32}));
    assert(h.pitch.apply_action(note(60), {block_frames, 32}, kind) == EngineOpStatus::rejected);
    assert(kind == EnvelopeActionKind::unchanged);
    assert(std::memcmp(&active, &h.pitch, sizeof(active)) == 0);
    assert_span_unchanged();
}
}

SLATE_TEST(test_modulated_portamento_captures_time_and_keeps_continuous_pitch) {
    using namespace slate;
    using namespace sub_pitch_test;
    ControlsFixture controls;
    controls.ordinary(SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_PORTAMENTO_MODE_ON);
    controls.time_frames(97);
    ArticulatedPitch pitch{};
    assert(pitch.prepare_block(controls.view(), block_frames) == EngineOpStatus::applied);
    EnvelopeActionKind kind{};
    assert(pitch.admits(note(60), {block_frames, 0}));
    assert(pitch.apply_action(note(60), {block_frames, 0}, kind) == EngineOpStatus::applied);
    PhaseIncrementSpan span;
    constexpr uint16_t onset = 8;
    assert(pitch.prepare_span(span, onset, {block_frames, 0}));
    constexpr float seconds = 0.004f;
    const auto duration = static_cast<uint32_t>(std::ceil(static_cast<double>(seconds) * expected_rate));
    const EngineBlockContext boundary{block_frames, onset};
    assert(pitch.apply_action(note(72), boundary, kind, seconds) == EngineOpStatus::applied);
    assert(pitch.remaining_frames() == duration);
    const auto unmodulated = pitch.target_increment();
    constexpr float offset_semitones = 0.375f;
    pitch.set_modulation_pitch(offset_semitones, boundary);
    assert(pitch.remaining_frames() == duration);
    const auto ratio = static_cast<double>(pitch.target_increment()) / unmodulated;
    assert(std::fabs(ratio - std::pow(2.0, offset_semitones / 12.0)) < 1e-6);
    assert(pitch.prepare_span(span, block_frames - onset, boundary));
    assert(pitch.remaining_frames() == duration - (block_frames - onset));
}
