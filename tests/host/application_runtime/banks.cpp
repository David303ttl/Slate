/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "application_runtime/support.h"

namespace {
SLATE_TEST(wavetable_recall_validates_the_complete_performance) {
    BankFixture f;
    auto& synthesis = f.synthesis;
    auto& kernel = KernelStateProbe::kernel(synthesis);
    auto& handoff = slate::KernelStateProbe::handoff(synthesis);
    constexpr auto wt = EngineId::wavetable;
    constexpr auto sub = EngineId::subtractive;
    const auto sweep = BankFile::morph(1), cycles = BankFile::single(12, 2), other = BankFile::morph(3);
    f.wave(15, sweep);
    f.wave(7, cycles);
    f.wave(3, other);
    auto damaged = BankFile::morph(4);
    damaged.bytes.back() ^= 1;
    f.wave(4, damaged);
    f.store(2, wt_program({3, 1}, {3, 1}));
    f.load(Kind::program, 0, 2);
    assert(kernel.bound_engine(0) == wt);
    const LinearPhrase old_phrase{{{LinearStepKind::note, 2, 100}}, 1};
    assert(handoff.replace_linear_phrase(0, old_phrase) && handoff.replace_linear_phrase(1, old_phrase));
    f.edit(1, SLATE_PARAMETER_ENGINE_SUB_OSC_SAW_LEVEL, .5f);
    feed_application_note(f.app, SLATE_MIDI_DIN, 0, 64, 90);
    feed_application_note(f.app, SLATE_MIDI_USB, 1, 67, 90);
    render_application_audio(f.app);
    const auto* a = synthesis.active_controls(0);
    const auto* b = synthesis.active_controls(1);
    const auto a_live = kernel.primary_handle(0);
    const auto b_live = kernel.primary_handle(1);
    assert(a_live.slot_incarnation && b_live.slot_incarnation);
    const bool dirty_a = f.app.musical_preset_dirty(Kind::program, 0);
    const bool dirty_b = f.app.musical_preset_dirty(Kind::program, 1);
    const bool dirty_performance = f.app.musical_preset_dirty(Kind::project);
    preset::Candidate performance{};
    assert(preset::initialize_candidate(performance, Kind::project, sub, wt));
    performance.phrases[0] = {{{LinearStepKind::note, -3, 70}, {LinearStepKind::tie, 0, 100}}, 2};
    performance.phrases[1] = {{{LinearStepKind::rest, 0, 100}, {LinearStepKind::note, 5, 82},
        {LinearStepKind::tie, 0, 100}, {LinearStepKind::rest, 0, 100}}, 4};
    *preset::setting(performance, Kind::project, SLATE_PARAMETER_LINEAR_MODE, 1) =
        discrete(SLATE_PARAMETER_LINEAR_MODE_LINEAR);
    *preset::setting(performance, Kind::project, SLATE_PARAMETER_LINEAR_DIVISION, 1) =
        discrete(SLATE_PARAMETER_LINEAR_DIVISION_FRACTION_1_96);
    *preset::setting(performance, Kind::project, SLATE_PARAMETER_TRANSPORT_INTERNAL_TEMPO, preset::shared_target) =
        discrete(300);
    const auto install = [&](WtLane first, WtLane second) {
        performance.sounds[1] = wt_program(first, second).sounds[0];
        f.disk.install(Kind::project, 1, encode_fixture(performance, Kind::project, 1), true);
    };
    const auto check_failed_recall = [&](WtLane first, WtLane second, FatStatus expected) {
        install(first, second);
        f.start_load(Kind::project, 0, 1);
        f.run(expected);
        assert(synthesis.active_controls(0) == a && synthesis.active_controls(1) == b);
        assert(kernel.replacement_mask() == 0 &&
               !kernel.binding_transition_pending(0) && !kernel.binding_transition_pending(1));
        assert(kernel.primary_handle(0).slot_incarnation == a_live.slot_incarnation &&
               kernel.primary_handle(1).slot_incarnation == b_live.slot_incarnation);
        for (uint8_t timbre = 0; timbre < timbre_count; ++timbre)
            assert(handoff.sequencer().committed_phrase(timbre)->steps[0] == old_phrase.steps[0]);
        assert(f.app.musical_preset_dirty(Kind::program, 0) == dirty_a &&
               f.app.musical_preset_dirty(Kind::program, 1) == dirty_b &&
               f.app.musical_preset_dirty(Kind::project) == dirty_performance);
        assert(other.resident(f.bank(0, 0)) && other.resident(f.bank(0, 1)));
    };
    check_failed_recall({8, 1}, {7, 1}, FatStatus::bank_missing);
    check_failed_recall({15, 1}, {8, 1}, FatStatus::bank_missing);
    check_failed_recall({15, 1}, {4, 1}, FatStatus::damaged);
    install({15, 1}, {7, 9});
    f.start_load(Kind::project, 0, 1);
    f.await([&] { return f.adoption() == ReplacementStatus::ready || f.adoption() == ReplacementStatus::fading; });
    assert(kernel.bound_engine(0) == wt && kernel.bound_engine(1) == sub);
    f.run(FatStatus::loaded);
    assert(kernel.bound_engine(0) == sub && kernel.bound_engine(1) == wt);
    assert(sweep.resident(f.bank(1, 0)) && cycles.resident(f.bank(1, 1), 9));
    assert(handoff.sequencer().committed_phrase(0)->steps[1] == performance.phrases[0].steps[1]);
    assert(handoff.sequencer().committed_phrase(1)->steps[0] == performance.phrases[1].steps[0]);
    f.settle();
    handoff.command_transport(TransportCommand::start);
    const auto advance_to = [&](uint8_t position) {
        for (unsigned blocks = 0; handoff.sequencer().position(1) != position; ++blocks) {
            assert(blocks < SLATE_AUDIO_BLOCK_FRAMES);
            fake.current_time_us += audio_block_duration_us(SLATE_AUDIO_BLOCK_FRAMES);
            render_application_audio(f.app);
        }
    };
    advance_to(1);
    assert(!handoff.gate_open(1));
    advance_to(2);
    assert(handoff.gate_open(1));
    const auto held = kernel.primary_handle(1).slot_incarnation;
    advance_to(3);
    assert(handoff.gate_open(1) && kernel.primary_handle(1).slot_incarnation == held);
    advance_to(4);
    assert(!handoff.gate_open(1));
}

// Save two WT slots and the Project with unsaved edits, overwrite slot 001, reload, preview slot 002, remove the key,
// press BACK, replace W000 and reload.
SLATE_TEST(snapshot_survives_slot_overwrite_preview_and_bank_replacement) {
    constexpr auto level = SLATE_PARAMETER_OUTPUT_TIMBRE_LEVEL;
    for (const bool program_last : {false, true}) {
        BankFixture f;
        const auto sweep = BankFile::morph(1), cycles = BankFile::single(32, 2), third = BankFile::morph(3),
                   fourth = BankFile::single(5, 4), replaced = BankFile::morph(9);
        f.wave(0, sweep);
        f.wave(255, cycles);
        f.wave(3, third);
        f.wave(4, fourth);
        f.store(1, wt_program({0, 1}, {255, 17}));
        f.store(2, wt_program({3, 1}, {4, 2}));
        f.load(Kind::program, 0, 1);
        const auto slot = f.disk.file_sector(Kind::program, 1, true);
        const auto authored = f.disk.blocks[slot];
        f.edit(0, level, -14);
        const auto snapshot = [&](const BankFile& first) {
            assert(first.resident(f.bank(0, 0)) && cycles.resident(f.bank(0, 1), 17) && f.sound(0, level) == -14);
        };
        // Neither save writes the other file, in either order.
        if (program_last) f.save(Kind::project, 0, 1);
        assert(f.disk.blocks[slot] == authored);
        f.save(Kind::program, 0, 1);
        f.save(Kind::project, 0, 1);
        assert(!f.app.musical_preset_dirty(Kind::program, 0) && !f.app.musical_preset_dirty(Kind::project));
        const auto record = f.disk.blocks[f.disk.file_sector(Kind::project, 1, true)];

        f.load(Kind::program, 0, 2);
        assert(third.resident(f.bank(0, 0)) && fourth.resident(f.bank(0, 1), 2) && f.sound(0, level) == -9);
        f.save(Kind::program, 0, 1);
        assert(f.disk.blocks[f.disk.file_sector(Kind::project, 1, true)] == record);
        f.load(Kind::project, 0, 1);
        snapshot(sweep);

        PresetPanel panel{f.app};
        panel.open("Program");
        panel.turn(1, 1);
        panel.turn(2, -1);
        f.await([&] {
            render_application_audio(f.app);
            return panel.shows(3, "PUSH Keep  BACK Undo") && third.resident(f.bank(0, 0));
        });
        assert(fourth.resident(f.bank(0, 1), 2));
        f.disk.media.state = MediaState::absent;
        const auto requests = f.disk.requests.size();
        panel.press(SLATE_CONTROL_MENU);
        f.await([&] {
            render_application_audio(f.app);
            return sweep.resident(f.bank(0, 0)) && f.app.musical_preset_status() == FatStatus::ready;
        });
        snapshot(sweep);
        f.settle();
        assert(f.disk.requests.size() == requests && !f.app.musical_preset_dirty(Kind::project));

        // The sound playing now keeps its PCM. Every later resolution of W000 reads the new file.
        f.wave(0, replaced);
        f.insert_key();
        snapshot(sweep);
        f.load(Kind::project, 0, 1);
        snapshot(replaced);
        assert(!f.app.musical_preset_dirty(Kind::project));
        preset::Candidate second{};
        assert(preset::initialize_candidate(second, Kind::project, EngineId::subtractive, EngineId::wavetable));
        second.sounds[1] = wt_program({0, 1}, {0, 1}).sounds[0];
        f.disk.install_project(1, encode_fixture(second, Kind::project, 1));
        f.load(Kind::project, 0, 2);
        assert(replaced.resident(f.bank(1, 0)) && replaced.resident(f.bank(1, 1)));
    }
}

// A recall follows the files as they are now: new content, another kind and a shorter bank. Authored values persist.
SLATE_TEST(recall_resolves_every_referenced_bank) {
    BankFixture f;
    const auto sweep = BankFile::morph(1), long_bank = BankFile::single(32, 2), short_bank = BankFile::single(5, 3);
    constexpr auto frame = SLATE_PARAMETER_ENGINE_WT_OSC1_FRAME;
    f.wave(0, long_bank);
    f.wave(1, sweep);
    f.store(1, wt_program({0, 20}, {1, 30}));
    f.load(Kind::program, 0, 1);
    assert(long_bank.resident(f.bank(0, 0), 20) && sweep.resident(f.bank(0, 1)));
    f.wave(0, short_bank);
    assert(long_bank.resident(f.bank(0, 0), 20));
    f.load(Kind::program, 0, 1);
    assert(short_bank.resident(f.bank(0, 0), 5) && f.value(0, frame) == 20);
    assert(!f.app.musical_preset_dirty(Kind::program, 0));
    f.save(Kind::program, 0, 2);
    f.wave(0, sweep);
    f.wave(1, long_bank);
    f.load(Kind::program, 0, 2);
    assert(sweep.resident(f.bank(0, 0)) && long_bank.resident(f.bank(0, 1), 30));
    assert(f.value(0, frame) == 20 && f.value(0, SLATE_PARAMETER_ENGINE_WT_OSC2_FRAME) == 30);
    f.wave(0, long_bank);
    f.load(Kind::program, 0, 2);
    assert(long_bank.resident(f.bank(0, 0), 20));
}

preset::Candidate fm_program(std::initializer_list<WtLane> operators) {
    preset::Candidate candidate{};
    assert(preset::initialize_candidate(candidate, Kind::program, EngineId::fm));
    const auto& fields = engine_bank_fields(EngineId::fm);
    auto* values = candidate.sounds[0].values;
    uint8_t slot = 0;
    for (const auto& lane : operators) {
        values[fields.selectors[slot]] = discrete(fields.selector_choice);
        values[fields.values[slot]] = discrete(lane.bank);
        values[fields.frames[slot++]] = discrete(lane.frame);
    }
    return candidate;
}

SLATE_TEST(failed_bank_recall_preserves_the_playing_sound) {
    BankFixture f;
    const auto sweep = BankFile::morph(1), cycles = BankFile::single(8, 2);
    auto damaged = BankFile::single(8, 3);
    damaged.bytes.back() ^= 1;
    f.wave(0, sweep);
    f.wave(1, cycles);
    f.wave(2, damaged);
    f.store(1, wt_program({0, 1}, {1, 3}));
    f.load(Kind::program, 0, 1);
    const auto* playing = f.synthesis.active_controls(0);
    const auto rejected = [&](const preset::Candidate& candidate, FatStatus expected) {
        f.store(2, candidate);
        f.load(Kind::program, 0, 2, expected);
        assert(f.synthesis.active_controls(0) == playing && sweep.resident(f.bank(0, 0)) &&
               cycles.resident(f.bank(0, 1), 3) && !f.app.musical_preset_dirty(Kind::program, 0));
    };
    rejected(wt_program({9, 1}, {0, 1}), FatStatus::bank_missing);
    rejected(wt_program({0, 1}, {9, 1}), FatStatus::bank_missing);
    rejected(wt_program({0, 1}, {2, 8}), FatStatus::damaged);
    rejected(fm_program({{1, 1}, {0, 1}}), FatStatus::unsupported);
    rejected(fm_program({{1, 1}, {2, 8}}), FatStatus::damaged);

    // A record whose bank field carries a number and digest is refused while decoding.
    auto wire = encode_fixture(wt_program({0, 1}, {1, 3}), Kind::program, 2);
    const uint8_t field[]{4, preset::asset_ref_bytes, 0};
    const auto found = std::search(wire.begin() + preset::local_header_bytes + preset::program_name_bytes, wire.end(),
                                   std::begin(field), std::end(field));
    assert(found != wire.end());
    found[1] = 36;
    wire.insert(found + 3, 35, 0);
    fat32_test::dword(wire.data() + fat32_test::length_offset, uint32_t(wire.size() - preset::local_header_bytes));
    uint32_t crc = UINT32_MAX;
    for (size_t i = 0; i < wire.size(); ++i) {
        if (i >= fat32_test::crc_offset && i < preset::local_header_bytes) continue;
        crc ^= wire[i];
        for (unsigned bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ (crc & 1u ? 0xedb88320u : 0u);
    }
    fat32_test::dword(wire.data() + fat32_test::crc_offset, ~crc);
    f.disk.install(Kind::program, 2, wire, true);
    f.load(Kind::program, 0, 2, FatStatus::damaged);
    assert(f.synthesis.active_controls(0) == playing);

    // FM plays on without an absent bank: only that operator is silent.
    f.store(2, fm_program({{1, 7}, {9, 4}}));
    f.load(Kind::program, 0, 2);
    assert(f.synthesis.bound_engine(0) == EngineId::fm && cycles.resident(f.bank(0, 0), 7));
    assert(f.bank(0, 1).resolved && f.bank(0, 1).number == 9 && f.bank(0, 1).pcm == nullptr &&
           f.value(0, SLATE_PARAMETER_ENGINE_FM_OP2_FRAME) == 4);
    // Absence is established by a scan, never by a missing key.
    f.remove_key();
    assert(f.app.recall_musical_preset(Kind::program, 0, {0, 1}, fake.current_time_us, true) == FatStatus::absent);
}

// Removal, replacement and cancellation at each point of a recall.
SLATE_TEST(bank_recall_survives_removal_and_cancellation) {
    enum class Moment { loading, ready, fading, adopted };
    for (const auto moment : {Moment::loading, Moment::ready, Moment::fading, Moment::adopted})
        for (const bool midi : {false, true}) {
            BankFixture f;
            const BankFile files[]{BankFile::morph(1), BankFile::morph(2), BankFile::morph(3), BankFile::morph(4)};
            for (uint8_t i = 0; i < 4; ++i) f.wave(i, files[i]);
            f.store(1, wt_program({0, 1}, {1, 1}));
            f.store(2, wt_program({2, 1}, {3, 1}));
            f.load(Kind::program, 0, 1);
            feed_application_note(f.app, SLATE_MIDI_DIN, 0, 48, 100);
            render_application_audio(f.app);
            if (midi) feed_application_program(f.app, SLATE_MIDI_DIN, 0, 1);
            else f.start_load(Kind::program, 0, 2);
            if (moment == Moment::loading) {
                f.await_loading();
                f.await([&] { return f.residency().status() == FatStatus::pending; });
                for (unsigned i = 0; i < 20; ++i) f.step();
                assert(f.residency().status() == FatStatus::pending);
            } else {
                f.await([&] { return f.adoption() == ReplacementStatus::ready; });
                if (moment != Moment::ready) render_application_audio(f.app);
                if (moment == Moment::adopted)
                    while (f.adoption() != ReplacementStatus::adopted) render_application_audio(f.app);
                assert(f.adoption() == (moment == Moment::ready ? ReplacementStatus::ready :
                    moment == Moment::fading ? ReplacementStatus::fading : ReplacementStatus::adopted));
            }
            f.remove_key();
            const bool committed = moment == Moment::fading || moment == Moment::adopted;
            f.run(committed ? FatStatus::loaded : FatStatus::stale);
            f.settle();
            const auto lane = committed ? 2 : 0;
            assert(files[lane].resident(f.bank(0, 0)) && files[lane + 1].resident(f.bank(0, 1)));
            assert(&f.residency().published().banks[0] != nullptr &&
                   f.residency().published().banks[0].pcm == f.bank(0, 0).pcm &&
                   f.residency().published().banks[1].pcm == f.bank(0, 1).pcm);
            // Every pair is available again: two further recalls each need one.
            f.insert_key();
            f.load(Kind::program, 0, committed ? 1 : 2);
            f.load(Kind::program, 0, committed ? 2 : 1);
            assert(files[lane].resident(f.bank(0, 0)) && files[lane + 1].resident(f.bank(0, 1)));
        }
}

SLATE_TEST(audition_restores_pinned_banks_without_a_key) {
    BankFixture f;
    const BankFile files[]{BankFile::morph(1), BankFile::morph(2), BankFile::morph(3),
                           BankFile::morph(4), BankFile::morph(5), BankFile::morph(6)};
    for (uint8_t i = 0; i < 6; ++i) f.wave(i, files[i]);
    for (uint8_t i = 0; i < 3; ++i) f.store(static_cast<uint16_t>(i + 1), wt_program({uint8_t(2 * i), 1}, {uint8_t(2 * i + 1), 1}));
    f.store(4, wt_program({0, 1}, {77, 1}));
    preset::Candidate plain{};
    assert(preset::initialize_candidate(plain, Kind::program, EngineId::subtractive));
    f.store(5, plain);
    f.load(Kind::program, 0, 1);
    f.edit(0, SLATE_PARAMETER_OUTPUT_TIMBRE_LEVEL, -20);
    const auto* pinned = f.bank(0, 0).pcm;
    PresetPanel panel{f.app};
    const auto plays = [&](unsigned pair) {
        return f.synthesis.bound_engine(0) == EngineId::wavetable && files[2 * pair].resident(f.bank(0, 0)) &&
            files[2 * pair + 1].resident(f.bank(0, 1));
    };
    const auto hear = [&](unsigned pair) {
        f.await([&] {
            render_application_audio(f.app);
            assert(files[0].resident({0, wavetable_format::morph_kind, 16, 0, 16, 1, true, 0, pinned}));
            return plays(pair) && panel.shows(3, "PUSH Keep  BACK Undo");
        });
    };
    const auto back = [&] {
        panel.press(SLATE_CONTROL_MENU);
        f.await([&] {
            render_application_audio(f.app);
            return plays(0) && f.app.musical_preset_status() == FatStatus::ready;
        });
        f.settle();
        assert(f.bank(0, 0).pcm == pinned && f.sound(0, SLATE_PARAMETER_OUTPUT_TIMBRE_LEVEL) == -20 &&
               f.app.musical_preset_dirty(Kind::program, 0));
    };
    const auto audition = [&](int8_t slot) {
        panel.open("Program");
        panel.turn(1, -5);
        panel.turn(1, slot);
        panel.turn(2, -1);
    };
    audition(1);
    hear(1);
    panel.turn(1, 1);
    hear(2);
    // BACK in the middle of the next load, with the key gone.
    panel.turn(1, -1);
    f.await([&] { return f.residency().status() == FatStatus::pending; });
    f.disk.media.state = MediaState::absent;
    auto requests = f.disk.requests.size();
    back();
    assert(f.disk.requests.size() == requests);

    // A preview without banks frees the audible pair; the original stays pinned.
    f.insert_key();
    audition(4);
    f.await([&] {
        render_application_audio(f.app);
        return f.synthesis.bound_engine(0) == EngineId::subtractive && panel.shows(3, "PUSH Keep  BACK Undo");
    });
    f.disk.media.state = MediaState::absent;
    requests = f.disk.requests.size();
    back();
    assert(f.disk.requests.size() == requests);

    // A preview that cannot load keeps the heard sound.
    f.insert_key();
    audition(2);
    hear(2);
    panel.turn(1, 1);
    f.await([&] {
        render_application_audio(f.app);
        return panel.shows(3, "NO WT BANK");
    });
    assert(plays(2));
    back();

    // PUSH keeps the preview and releases the original.
    audition(1);
    hear(1);
    panel.press(SLATE_CONTROL_PUSH);
    f.step();
    f.settle();
    assert(plays(1) && !f.app.musical_preset_dirty(Kind::program, 0));
    f.load(Kind::program, 0, 3);
    f.load(Kind::program, 0, 1);
    assert(plays(0));
    pinned = f.bank(0, 0).pcm;
    audition(1);
    hear(1);
}

// A recall stages only after the renderer let go of the pair that the previous recall replaced.
SLATE_TEST(recall_waits_for_the_retiring_pair) {
    BankFixture f;
    const BankFile files[]{BankFile::morph(1), BankFile::morph(2)};
    for (uint8_t i = 0; i < 2; ++i) {
        f.wave(i, files[i]);
        f.store(static_cast<uint16_t>(i + 1), wt_program({i, 1}, {i, 1}));
    }
    f.load(Kind::program, 0, 1);
    f.start_load(Kind::program, 0, 2);
    f.run(FatStatus::loaded);
    // Unpublished controls of the companion hold the transition open.
    slate_parameter_value level{};
    level.continuous = -20;
    assert(f.synthesis.set_parameter(1, SLATE_PARAMETER_OUTPUT_TIMBRE_LEVEL, level) == ControlStageStatus::staged);
    assert(f.residency().retiring());
    f.start_load(Kind::program, 0, 1);
    f.await([&] { return f.residency().status() == FatStatus::loaded; });
    for (unsigned i = 0; i < 50; ++i) f.step();
    assert(ApplicationRuntimeTestAccess::loading_banks(f.app) && f.residency().retiring() && files[1].resident(f.bank(0, 0)));
    render_application_audio(f.app);
    f.run(FatStatus::loaded);
    f.settle();
    assert(files[0].resident(f.bank(0, 0)) && f.residency().published().banks[0].pcm == f.bank(0, 0).pcm);
}

// Only the WT or FM timbre decides what stays resident.
SLATE_TEST(banks_follow_the_timbre_that_owns_them) {
    BankFixture f;
    const auto sweep = BankFile::morph(1);
    f.wave(0, sweep);
    f.store(1, wt_program({0, 1}, {0, 1}));
    preset::Candidate plain{};
    assert(preset::initialize_candidate(plain, Kind::program, EngineId::acid));
    f.store(2, plain);
    f.load(Kind::program, 0, 1);
    const auto* resident = &f.residency().published();
    const auto* pcm = f.bank(0, 0).pcm;
    f.load(Kind::program, 1, 2);
    assert(f.synthesis.bound_engine(1) == EngineId::acid && &f.residency().published() == resident &&
           f.bank(0, 0).pcm == pcm && sweep.resident(f.bank(0, 0)));
    f.load(Kind::program, 1, 1, FatStatus::engine_pair);
    assert(f.synthesis.bound_engine(1) == EngineId::acid && sweep.resident(f.bank(0, 0)));

    // The original of an audition keeps its claim while a preview without banks plays.
    PresetPanel panel{f.app};
    panel.open("Program");
    panel.turn(1, 1);
    panel.turn(2, -1);
    f.await([&] {
        render_application_audio(f.app);
        return f.synthesis.bound_engine(0) == EngineId::acid && panel.shows(3, "PUSH Keep  BACK Undo");
    });
    feed_application_program(f.app, SLATE_MIDI_DIN, 1, 0);
    f.run(FatStatus::busy);
    panel.press(SLATE_CONTROL_MENU);
    f.await([&] {
        render_application_audio(f.app);
        return f.synthesis.bound_engine(0) == EngineId::wavetable;
    });
    f.settle();
    assert(f.bank(0, 0).pcm == pcm && sweep.resident(f.bank(0, 1)));
    panel.press(SLATE_CONTROL_SOUND);

    f.load(Kind::program, 0, 2);
    assert(f.residency().published().banks[0].pcm == nullptr);
    f.load(Kind::program, 1, 1);
    assert(f.synthesis.bound_engine(1) == EngineId::wavetable && sweep.resident(f.bank(1, 0)));
}

SLATE_TEST(startup_resolves_banks_or_stays_init) {
    const auto sweep = BankFile::morph(1), cycles = BankFile::single(3, 2);
    auto damaged = sweep;
    damaged.bytes.back() ^= 1;
    preset::Candidate config{}, performance{};
    assert(preset::initialize_candidate(config, Kind::config));
    *preset::setting(config, Kind::config, SLATE_PARAMETER_PRESET_STARTUP_PROJECT, preset::shared_target) = discrete(1);
    assert(preset::initialize_candidate(performance, Kind::project, EngineId::acid, EngineId::wavetable));
    performance.sounds[1] = wt_program({15, 1}, {7, 9}).sounds[0];
    performance.phrases[1] = {{{LinearStepKind::note, 5, 82}}, 1};
    for (const auto* first : {static_cast<const BankFile*>(nullptr), static_cast<const BankFile*>(&damaged), &sweep}) {
        fat32_test::Device disk;
        disk.install(Kind::config, 0, encode_fixture(config, Kind::config, 0), true);
        disk.install(Kind::project, 1, encode_fixture(performance, Kind::project, 1), true);
        disk.install_wave(7, cycles.bytes);
        if (first) disk.install_wave(15, first->bytes);
        SynthesisRuntime restored{};
        TestApplication started{restored};
        cold_boot(started, disk);
        assert(!restored.transport().running() && disk.writes == 0);
        if (first == &sweep) {
            const auto& prepared = wavetable_prepared(restored.active_controls(1)->prepared).source;
            assert(restored.bound_engine(0) == EngineId::acid && restored.bound_engine(1) == EngineId::wavetable);
            assert(sweep.resident(prepared.oscillators[0].bank) && cycles.resident(prepared.oscillators[1].bank, 3));
            assert(restored.sequencer().length(1) == 1);
        } else {
            assert(started.musical_preset_status() == (first ? FatStatus::damaged : FatStatus::bank_missing));
            assert(restored.bound_engine(0) == EngineId::subtractive &&
                   restored.bound_engine(1) == EngineId::subtractive);
            assert(restored.sequencer().length(0) == 0 && restored.sequencer().length(1) == 0);
        }
    }
}

// The runtime with bank files on its key and every edit surface serviced.
struct BankEditFixture : BankFixture {
    static constexpr uint8_t cable = SLATE_MIDI_USB_CABLE_EDITOR;
    const BankFile sweep = BankFile::morph(1), cycles = BankFile::single(12, 2), last_low = BankFile::morph(3),
                   first_high = BankFile::single(32, 4), final_bank = BankFile::single(3, 5);
    PresetPanel panel{app};

    BankEditFixture() {
        wave(0, sweep);
        wave(2, cycles);
        wave(127, last_low);
        wave(128, first_high);
        wave(255, final_bank);
        store(1, wt_program({0, 1}, {2, 5}));
        load(Kind::program, 0, 1);
    }
    void pump() {
        step();
        Access::service_midi_input(app);
        Access::service_midi_edit(app);
        Access::service_public(app);
        Access::service_tx(app);
        render_application_audio(app);
    }
    // Runs until no edit is loading or queued and its fade has released the replaced pair.
    void finish() {
        for (unsigned i = 0; Access::bank_edit_active(app) || Access::midi_edit_metrics(app).pending != 0 ||
                             residency().retiring(); ++i) {
            assert(i < slice_limit);
            pump();
        }
        for (unsigned i = 0; i < 4; ++i) pump();
        assert(!Access::bank_edit_active(app) && !residency().retiring());
    }
    void pair(slate_midi_port port, uint8_t high_cc, uint8_t low_cc, unsigned number) {
        feed_application_control(app, port, 0, high_cc, static_cast<uint8_t>(number >> 7));
        feed_application_control(app, port, 0, low_cc, static_cast<uint8_t>(number & 127u));
    }
    int32_t number(uint8_t slot) const {
        return value(0, slot == 0 ? SLATE_PARAMETER_ENGINE_WT_OSC1_BANK : SLATE_PARAMETER_ENGINE_WT_OSC2_BANK);
    }
    bool published() const {
        for (uint8_t slot = 0; slot < wavetable_oscillator_count; ++slot)
            if (residency().published().banks[slot].pcm != bank(0, slot).pcm) return false;
        return true;
    }
    std::vector<uint8_t> send(Message message, const std::vector<uint8_t>& body, slate_midi_port port = SLATE_MIDI_USB) {
        fake.din_output.clear();
        fake.usb_output.clear();
        feed_public_wire(app, port, public_request(message, body), cable);
        for (unsigned i = 0; i < 4000; ++i) {
            pump();
            const auto wire = response(port);
            if (!wire.empty() && wire.back() == 0xf7) return decode_public_reply(port);
        }
        assert(false && "no public reply");
        return {};
    }
    static Status status(const std::vector<uint8_t>& reply) { return static_cast<Status>(reply.at(0)); }
    // Repeats a request with its transaction until it has a final status, as a client does after BUSY.
    std::vector<uint8_t> complete(Message message, const std::vector<uint8_t>& body, bool* deferred = nullptr) {
        for (unsigned attempt = 0; attempt < 400; ++attempt) {
            auto reply = send(message, body);
            if (status(reply) != Status::busy) return reply;
            if (deferred) *deferred = true;
            for (unsigned i = 0; i < 50; ++i) pump();
        }
        assert(false && "request stayed busy");
        return {};
    }
    // The answer to a request while no foreground storage work runs, or nothing while it is deferred.
    std::vector<uint8_t> immediate(Message message, const std::vector<uint8_t>& body) {
        for (unsigned i = 0; i < 400; ++i) serve();
        fake.usb_output.clear();
        feed_public_wire(app, SLATE_MIDI_USB, public_request(message, body), cable);
        for (unsigned i = 0; i < 400; ++i) serve();
        return response(SLATE_MIDI_USB).empty() ? std::vector<uint8_t>{} : decode_public_reply(SLATE_MIDI_USB);
    }
    void serve() {
        ++fake.current_time_us;
        Access::service_public(app);
        Access::service_tx(app);
    }
    // Starts a load of the OSC1 bank by MIDI.
    void start_edit(unsigned number) {
        pair(SLATE_MIDI_DIN, slate_parameter_cc_pairs[0].high_cc, slate_parameter_cc_pairs[0].low_cc, number);
        Access::service_midi_input(app);
        Access::service_midi_edit(app);
        assert(Access::bank_edit_active(app));
    }
    void show(const char* heading) {
        for (uint16_t page = 0; page < SLATE_PARAMETER_PAGE_COUNT && !panel.starts_with(0, heading); ++page)
            panel.press(SLATE_CONTROL_SOUND);
        assert(panel.starts_with(0, heading));
    }
};

SLATE_TEST(panel_browses_and_loads_banks) {
    BankEditFixture f;
    auto& panel = f.panel;
    Access::open_sound_editor(f.app);
    f.show("A WT  BANK");
    f.await([&] { return panel.shows(1, " 1 W000 T          M") && panel.shows(2, " 2 W002 T          S"); });
    // Gaps are skipped; the header arrives after the highlight.
    panel.turn(0, 1);
    assert(panel.starts_with(1, ">1 W002"));
    f.await([&] { return panel.shows(3, "SINGLE 12 PUSH APPLY"); });
    assert(panel.shows(1, ">1 W002 T          S") && f.number(0) == 0);
    panel.press(SLATE_CONTROL_MENU);
    assert(panel.starts_with(1, " 1 W000") && !Access::bank_edit_active(f.app));
    panel.turn(0, 2);
    f.await([&] { return panel.shows(3, "MORPH     PUSH APPLY"); });
    panel.turn(0, 1);
    assert(panel.starts_with(1, ">1 W128"));
    panel.turn(0, 9);
    assert(panel.starts_with(1, ">1 W255"));
    panel.press(SLATE_CONTROL_PUSH);
    assert(Access::bank_edit_active(f.app) && panel.shows(3, "BUSY") && f.number(0) == 0 && f.sweep.resident(f.bank(0, 0)));
    f.finish();
    assert(f.number(0) == 255 && f.final_bank.resident(f.bank(0, 0), 1) && f.cycles.resident(f.bank(0, 1), 5));
    assert(f.published() && panel.starts_with(1, " 1 W255"));

    // E1 follows the kind of its own oscillator. A shorter bank clamps the shown frame only.
    f.show("A WT  OSC1");
    assert(panel.starts_with(1, "FRM "));
    panel.turn(0, 1);
    f.finish();
    assert(f.value(0, SLATE_PARAMETER_ENGINE_WT_OSC1_FRAME) == 2 && f.final_bank.resident(f.bank(0, 0), 2));
    panel.turn(0, 20);
    f.finish();
    assert(f.value(0, SLATE_PARAMETER_ENGINE_WT_OSC1_FRAME) == 3 && f.final_bank.resident(f.bank(0, 0), 3));
    // Detents continue from the frame that is still loading.
    panel.turn(0, -1);
    assert(Access::bank_edit_active(f.app));
    panel.turn(0, -1);
    f.finish();
    assert(f.final_bank.resident(f.bank(0, 0), 1));
    panel.turn(0, 2);
    f.finish();
    f.show("A WT  BANK");
    panel.turn(1, -1);
    panel.press(SLATE_CONTROL_PUSH);
    f.finish();
    assert(f.number(1) == 0 && f.sweep.resident(f.bank(0, 1)) && f.final_bank.resident(f.bank(0, 0), 3));
    f.show("A WT  OSC2");
    assert(panel.starts_with(1, "POS "));
    f.show("A WT  OSC1");
    assert(panel.starts_with(1, "FRM "));

    // BACK cancels a load; a later PUSH supersedes one; removal and a missing file leave the sound alone.
    f.show("A WT  BANK");
    panel.turn(0, -1);
    panel.press(SLATE_CONTROL_PUSH);
    for (unsigned i = 0; i < 10; ++i) f.pump();
    assert(Access::bank_edit_active(f.app));
    panel.press(SLATE_CONTROL_MENU);
    assert(!Access::bank_edit_active(f.app) && panel.starts_with(0, "A WT  BANK"));
    f.finish();
    assert(f.number(0) == 255 && f.published());
    panel.turn(0, -1);
    panel.press(SLATE_CONTROL_PUSH);
    for (unsigned i = 0; i < 10; ++i) f.pump();
    panel.turn(0, -2);
    panel.press(SLATE_CONTROL_PUSH);
    f.finish();
    assert(f.number(0) == 127 && f.last_low.resident(f.bank(0, 0)));
    panel.turn(0, 1);
    panel.press(SLATE_CONTROL_PUSH);
    for (unsigned i = 0; i < 10; ++i) f.pump();
    f.remove_key();
    f.finish();
    assert(f.number(0) == 127 && f.last_low.resident(f.bank(0, 0)) && panel.shows(3, "KEY CHANGED"));
    // Every number stays reachable without a directory. Its load reports the missing key.
    panel.turn(0, 1);
    assert(panel.starts_with(1, ">1 W128"));
    panel.press(SLATE_CONTROL_PUSH);
    f.finish();
    assert(f.number(0) == 127 && panel.shows(3, "NO KEY") && f.published());
    f.insert_key();
    f.wave(128, f.cycles);
    panel.turn(0, 1);
    panel.press(SLATE_CONTROL_PUSH);
    f.finish();
    assert(f.number(0) == 128 && f.cycles.resident(f.bank(0, 0), 3));
}

SLATE_TEST(midi_selects_banks_by_pairs_and_nrpn) {
    for (const auto port : {SLATE_MIDI_DIN, SLATE_MIDI_USB}) {
        BankEditFixture f;
        const auto other = port == SLATE_MIDI_DIN ? SLATE_MIDI_USB : SLATE_MIDI_DIN;
        const uint8_t high = slate_parameter_cc_pairs[0].high_cc, low = slate_parameter_cc_pairs[0].low_cc;
        const uint8_t high2 = slate_parameter_cc_pairs[1].high_cc, low2 = slate_parameter_cc_pairs[1].low_cc;
        const uint8_t attack_cc = slate_parameters[SLATE_PARAMETER_ENV_AMP_ATTACK_DURATION].cc[0];
        const uint8_t frame_cc = slate_parameters[SLATE_PARAMETER_ENGINE_WT_OSC1_FRAME].cc[0];
        for (const unsigned number : {127u, 128u, 255u, 0u}) {
            f.pair(port, high, low, number);
            f.finish();
            assert(f.number(0) == static_cast<int32_t>(number) && f.number(1) == 2 && f.published());
        }
        f.pair(port, high2, low2, 128);
        f.finish();
        assert(f.number(0) == 0 && f.number(1) == 128 && f.first_high.resident(f.bank(0, 1), 5));

        const auto stays = [&] {
            f.finish();
            assert(f.number(0) == 0 && f.sweep.resident(f.bank(0, 0)));
        };
        // Only an armed, uninterrupted pair selects.
        feed_application_control(f.app, port, 0, low, 2);
        stays();
        feed_application_control(f.app, port, 0, high, 2);
        feed_application_control(f.app, port, 0, low, 2);
        stays();
        feed_application_control(f.app, port, 0, high, 0);
        feed_application_note(f.app, port, 0, 60, 100);
        feed_application_control(f.app, port, 0, low, 2);
        stays();
        feed_application_control(f.app, port, 0, high, 0);
        feed_application_control(f.app, port, 0, attack_cc, 40);
        feed_application_control(f.app, port, 0, low, 2);
        stays();
        feed_application_control(f.app, port, 0, high, 0);
        feed_application_control(f.app, port, 0, SLATE_MIDI_CC_BANK_SELECT_LSB, 0);
        feed_application_control(f.app, port, 0, low, 2);
        stays();
        feed_application_control(f.app, port, 0, high, 0);
        feed_application_control(f.app, other, 0, low, 2);
        stays();
        feed_application_control(f.app, port, 0, high, 0);
        feed_application_control(f.app, port, 0, high2, 0);
        feed_application_control(f.app, port, 0, low, 2);
        stays();
        // A real-time byte, another channel and a fresh high byte do not break the pair.
        feed_application_control(f.app, port, 0, high, 1);
        feed_application_control(f.app, port, 0, high, 0);
        feed_application_realtime_at(f.app, port, SLATE_MIDI_CLOCK, fake.current_time_us);
        feed_application_control(f.app, port, 5, attack_cc, 1);
        feed_application_control(f.app, port, 0, low, 2);
        f.finish();
        assert(f.number(0) == 2 && f.cycles.resident(f.bank(0, 0), 1));

        // Later edits wait for the bank: the frame message spans the frames of the new one.
        f.pair(port, high, low, 128);
        feed_application_control(f.app, port, 0, frame_cc, 127);
        f.finish();
        assert(f.number(0) == 128 && f.value(0, SLATE_PARAMETER_ENGINE_WT_OSC1_FRAME) == 32 &&
               f.first_high.resident(f.bank(0, 0), 32));
        // POS is inactive on SINGLE. An absent number leaves readback and sound alone.
        const float position = f.sound(0, SLATE_PARAMETER_ENGINE_WT_OSC1_POSITION);
        send_application_nrpn(f.app, port, 0, application_nrpn_address(SLATE_PARAMETER_ENGINE_WT_OSC1_POSITION), 12000,
                              SLATE_PARAMETER_MIDI_FINE_VALUE_BITS);
        f.pair(port, high, low, 77);
        f.finish();
        assert(f.sound(0, SLATE_PARAMETER_ENGINE_WT_OSC1_POSITION) == position && f.number(0) == 128 &&
               Access::bank_result(f.app) == FatStatus::bank_missing && f.published());

        const auto address = application_nrpn_address(SLATE_PARAMETER_ENGINE_WT_OSC1_BANK);
        for (const uint16_t number : {uint16_t{255}, uint16_t{127}, uint16_t{0}}) {
            send_application_nrpn(f.app, port, 0, address, number, SLATE_PARAMETER_MIDI_FINE_VALUE_BITS);
            f.finish();
            assert(f.number(0) == number);
        }
        send_application_nrpn(f.app, port, 0, address, 256 + 2, SLATE_PARAMETER_MIDI_FINE_VALUE_BITS);
        stays();

        // A Program Change during the load waits for it and then replaces the sound.
        f.store(2, wt_program({127, 1}, {255, 2}));
        f.pair(port, high, low, 2);
        f.pump();
        assert(Access::bank_edit_active(f.app));
        feed_application_program(f.app, port, 0, 1);
        f.finish();
        assert(f.number(0) == 2);
        f.await([&] { return f.app.musical_preset_status() == FatStatus::confirmation; });
        f.panel.press(SLATE_CONTROL_PUSH);
        f.await([&] {
            f.pump();
            return f.app.musical_preset_status() != FatStatus::pending && f.number(0) == 127;
        });
        f.settle();
        assert(f.last_low.resident(f.bank(0, 0)) && f.final_bank.resident(f.bank(0, 1), 2) && f.published());

        // Closing the CC filter retires the load of its edit.
        f.pair(port, high, low, 0);
        f.pump();
        assert(Access::bank_edit_active(f.app));
        const auto groups = port == SLATE_MIDI_DIN ? SLATE_PARAMETER_MIDI_DIN_RX_GROUPS : SLATE_PARAMETER_MIDI_USB_RX_GROUPS;
        assert(f.app.set_config_setting(0, groups, discrete(preset::midi_group_all & ~midi_group_bit(MidiGroup::cc)),
                                        fake.current_time_us));
        f.finish();
        assert(f.number(0) == 127 && f.published());
    }
}

SLATE_TEST(public_editor_lists_and_selects_banks) {
    BankEditFixture f;
    auto& app = f.app;
    const auto session = public_session(app, SLATE_MIDI_USB, f.cable);
    uint16_t tx = 10;
    const auto epoch = [&] { return le32(f.send({1, 0, Command::live_status, Target::device}, {}).data() + 1 +
                                         live_status_header_media_epoch_offset); };
    const auto list = [&](uint8_t start, uint8_t count, uint32_t expected) {
        std::vector<uint8_t> body{start, count};
        for (uint8_t i = 0; i < 4; ++i) body.push_back(static_cast<uint8_t>(expected >> (8 * i)));
        return f.complete({tx++, 0, Command::asset_list, Target::device}, body);
    };
    const auto current = epoch();
    std::vector<std::array<uint8_t, 3>> found;
    for (unsigned start = 0; start < wavetable_format::max_banks;) {
        const auto page = list(static_cast<uint8_t>(start), asset_list_max_count, start == 0 ? 0 : current);
        assert(f.status(page) == Status::ok && le32(page.data() + 1) == current);
        const auto* body = page.data() + 1;
        assert(body[asset_list_reply_start_index_offset] == start);
        const auto count = body[asset_list_reply_returned_count_offset];
        assert(page.size() == 1u + asset_list_reply_bytes + count * asset_entry_bytes);
        for (uint8_t i = 0; i < count; ++i) {
            const auto* entry = body + asset_list_reply_entries_offset + i * asset_entry_bytes;
            found.push_back({entry[0], entry[1], entry[2]});
            assert(entry[asset_entry_name_offset] == 'T' && entry[asset_entry_name_offset + 1] == 0);
        }
        start += body[asset_list_reply_scanned_count_offset];
    }
    constexpr uint8_t morph = wavetable_format::morph_kind, single = wavetable_format::single_kind;
    const std::vector<std::array<uint8_t, 3>> expected{
        {0, morph, 16}, {2, single, 12}, {127, morph, 16}, {128, single, 32}, {255, single, 3}};
    assert(found == expected);
    assert(f.status(list(0, 0, 0)) == Status::invalid && f.status(list(0, 9, 0)) == Status::invalid);
    assert(f.status(list(0, 8, current + 1)) == Status::rejected);

    const auto write = [&](uint32_t parameter, int32_t number) {
        return write_body(session, application_nrpn_address(parameter), {2, 4, static_cast<uint8_t>(number), 0, 0, 0}, 0);
    };
    const auto selection = [&](uint8_t slot) {
        const auto reply = f.send({tx++, 0, Command::live_status, Target::device}, {});
        const auto* entry = reply.data() + 1 + live_status_reply_timbre_offset +
            live_status_timbre_wavetable_selections_offset + slot * asset_selection_bytes;
        return std::array<uint8_t, 4>{entry[0], entry[1], entry[2], entry[3]};
    };
    constexpr auto bank = SLATE_PARAMETER_ENGINE_WT_OSC1_BANK, frame = SLATE_PARAMETER_ENGINE_WT_OSC1_FRAME,
                   tuning = SLATE_PARAMETER_ENGINE_WT_OSC1_TUNING;
    assert((selection(0) == std::array<uint8_t, 4>{0, morph, 16, 0}) &&
           (selection(1) == std::array<uint8_t, 4>{2, single, 12, 5}));
    bool deferred = false;
    const Message select{tx++, 0, Command::parameter_write, Target::a};
    auto reply = f.complete(select, write(bank, 128), &deferred);
    assert(deferred && f.status(reply) == Status::ok && f.number(0) == 128 && f.first_high.resident(f.bank(0, 0), 1));
    assert(f.complete(select, write(bank, 128)) == reply);  // A retry replays the receipt.
    assert((selection(0) == std::array<uint8_t, 4>{128, single, 32, 1}));
    f.finish();
    assert(f.status(f.complete({tx++, 0, Command::parameter_write, Target::a}, write(frame, 32))) == Status::ok);
    assert(f.first_high.resident(f.bank(0, 0), 32));
    f.finish();
    // Absent numbers and fields of the other kind are refused without a change.
    assert(f.status(f.complete({tx++, 0, Command::parameter_write, Target::a}, write(bank, 99))) == Status::rejected);
    std::vector<uint8_t> position{1, 4, 0, 0, 0, 0x3f};
    assert(f.status(f.complete({tx++, 0, Command::parameter_write, Target::a},
        write_body(session, application_nrpn_address(SLATE_PARAMETER_ENGINE_WT_OSC1_POSITION), position, 0))) ==
           Status::rejected);
    assert(f.number(0) == 128 && f.published());

    // While one edit loads, conflicting writes and library work answer BUSY and the sound stays.
    f.pair(SLATE_MIDI_DIN, slate_parameter_cc_pairs[0].high_cc, slate_parameter_cc_pairs[0].low_cc, 0);
    f.pump();
    assert(Access::bank_edit_active(app));
    const auto busy_level = f.value(0, tuning);
    assert(f.app.save_preset(Kind::program, 0, {0, 3}) == FatStatus::busy);
    assert(f.status(f.immediate({tx++, 0, Command::parameter_write, Target::a}, write(tuning, 7))) == Status::busy &&
           f.value(0, tuning) == busy_level);
    f.finish();
    assert(f.number(0) == 0);

    // The engine switch resolves W000 after its confirmation.
    assert(select_engine(f.synthesis, 0, discrete(engine_choice(EngineId::subtractive)), true) == ControlStageStatus::staged);
    f.finish();
    f.edit(0, SLATE_PARAMETER_OUTPUT_TIMBRE_LEVEL, -20);
    const auto engine_address = application_nrpn_address(SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE);
    const std::string token = "wavetable";
    std::vector<uint8_t> scalar{3, static_cast<uint8_t>(token.size())};
    scalar.insert(scalar.end(), token.begin(), token.end());
    reply = f.complete({tx++, 0, Command::parameter_write, Target::a}, write_body(session, engine_address, scalar, 0));
    assert(f.status(reply) == Status::confirm);
    std::vector<uint8_t> decision;
    for (const auto word : {session, le32(reply.data() + 1)})
        for (uint8_t i = 0; i < 4; ++i) decision.push_back(static_cast<uint8_t>(word >> (8 * i)));
    decision.push_back(static_cast<uint8_t>(ConfirmDecision::confirm));
    reply = f.complete({tx++, 0, Command::confirm_decision, Target::a}, decision);
    assert(f.status(reply) == Status::ok && reply.size() == 1);
    f.finish();
    assert(f.synthesis.bound_engine(0) == EngineId::wavetable && f.sweep.resident(f.bank(0, 0)) &&
           f.sweep.resident(f.bank(0, 1)) && f.published());

    f.remove_key();
    assert(f.status(list(0, 8, 0)) == Status::rejected);
    assert((selection(0) == std::array<uint8_t, 4>{0, morph, 16, 0}));
    f.wave(0, f.cycles);
    f.insert_key();
    assert(f.status(f.complete({tx++, 0, Command::parameter_write, Target::a}, write(bank, 0))) == Status::ok);
    f.finish();
    assert(f.cycles.resident(f.bank(0, 0), 1) && f.cycles.resident(f.bank(0, 1), 1));
}

SLATE_TEST(fm_operators_load_single_banks) {
    BankEditFixture f;
    auto& panel = f.panel;
    auto program = fm_program({});
    program.sounds[0].values[SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP1_BANK] = discrete(1);
    f.store(2, program);
    f.load(Kind::program, 0, 2);
    const auto& fm = [&]() -> const FmSoundControls& { return fm_prepared(f.synthesis.active_controls(0)->prepared); };
    Access::open_sound_editor(f.app);
    f.show("A FM  OP1 WAVE");
    f.await([&] { return Access::bank_directory_known(f.app); });
    const auto number = [&] { return f.value(0, SLATE_PARAMETER_ENGINE_FM_OP1_BANK); };
    // The number of an inactive operator steps over gaps without a load.
    assert(number() == 1);
    panel.turn(1, 1);
    f.finish();
    assert(number() == 2 && f.bank(0, 0).pcm == nullptr);
    const auto waveform = application_nrpn_address(SLATE_PARAMETER_ENGINE_FM_OP1_WAVEFORM);
    const auto code = slate_parameters[SLATE_PARAMETER_ENGINE_FM_OP1_WAVEFORM]
        .choices[SLATE_PARAMETER_ENGINE_FM_OP1_WAVEFORM_WT].nrpn_code;
    send_application_nrpn(f.app, SLATE_MIDI_DIN, 0, waveform, code, SLATE_PARAMETER_MIDI_COARSE_VALUE_BITS);
    f.finish();
    assert(f.cycles.resident(f.bank(0, 0), 1));
    // W127 is MORPH: the step continues to the next SINGLE bank.
    panel.turn(1, 1);
    f.finish();
    assert(number() == 128 && f.first_high.resident(fm().banks[0], 1));
    panel.turn(1, -1);
    f.finish();
    assert(number() == 2 && f.cycles.resident(fm().banks[0], 1));
    // Selected directly, MORPH is refused and an absent number silences the operator.
    const auto select = [&](uint16_t value) {
        send_application_nrpn(f.app, SLATE_MIDI_USB, 0, application_nrpn_address(SLATE_PARAMETER_ENGINE_FM_OP1_BANK), value,
                              SLATE_PARAMETER_MIDI_FINE_VALUE_BITS);
        f.finish();
    };
    select(127);
    assert(number() == 2 && Access::bank_result(f.app) == FatStatus::unsupported);
    select(40);
    assert(number() == 40 && fm().banks[0].resolved && fm().banks[0].pcm == nullptr);
    // Reselecting an already-absent FM bank after a media change clears its stale epoch over NRPN and SysEx.
    const auto stale_lanes = [&] { return Access::panel_config(f.app).banks.stale_lanes; };
    f.remove_key();
    f.insert_key();
    f.await([&] { return Access::bank_directory_known(f.app); });
    assert(stale_lanes() == bank_slot_mask(0));
    select(40);
    assert(Access::bank_result(f.app) == FatStatus::loaded && stale_lanes() == 0 &&
           number() == 40 && fm().banks[0].resolved && fm().banks[0].pcm == nullptr);
    f.remove_key();
    f.insert_key();
    f.await([&] { return Access::bank_directory_known(f.app); });
    assert(stale_lanes() == bank_slot_mask(0));
    const auto session = public_session(f.app, SLATE_MIDI_USB, f.cable);
    assert(f.status(f.complete({10, 0, Command::parameter_write, Target::a},
                               write_body(session, application_nrpn_address(SLATE_PARAMETER_ENGINE_FM_OP1_BANK),
                                          {2, 4, 40, 0, 0, 0}, 0))) == Status::ok);
    f.finish();
    assert(Access::bank_result(f.app) == FatStatus::loaded && stale_lanes() == 0 &&
           number() == 40 && fm().banks[0].resolved && fm().banks[0].pcm == nullptr);
    f.remove_key();
    f.wave(40, f.cycles);
    f.insert_key();
    select(40);
    assert(number() == 40 && f.cycles.resident(fm().banks[0], 1));
    select(255);
    assert(number() == 255 && f.final_bank.resident(fm().banks[0], 1));
}

// A staged edit publishes at the next block. Until then it can neither finish nor be cancelled.
SLATE_TEST(bank_edit_waits_for_publication) {
    BankEditFixture f;
    auto& panel = f.panel;
    constexpr auto tuning = SLATE_PARAMETER_ENGINE_WT_OSC1_TUNING;
    const auto idle = [&] { for (unsigned i = 0; i < 2000; ++i) f.step(); };
    const auto pending = [&] { return f.synthesis.pending_controls(0) != nullptr; };
    Access::open_sound_editor(f.app);
    f.show("A WT  BANK");
    f.await([&] { return Access::bank_directory_known(f.app); });
    const auto push = [&](int8_t detents) {
        panel.turn(0, detents);
        panel.press(SLATE_CONTROL_PUSH);
        assert(Access::bank_edit_active(f.app));
    };

    push(1);
    assert(f.synthesis.set_parameter(0, tuning, discrete(7)) == ControlStageStatus::staged);
    idle();
    assert(Access::bank_edit_active(f.app) && f.residency().status() != FatStatus::loaded);
    f.finish();
    assert(f.number(0) == 2 && f.value(0, tuning) == 7 && f.published());

    push(1);
    f.await(pending);
    idle();
    assert(Access::bank_edit_active(f.app) && f.number(0) == 2);
    panel.press(SLATE_CONTROL_MENU);
    assert(Access::bank_edit_active(f.app));
    f.finish();
    assert(f.number(0) == 127 && f.last_low.resident(f.bank(0, 0)) && f.published());

    // An edit that cannot start in time ends without a change.
    push(1);
    assert(f.synthesis.set_parameter(0, tuning, discrete(6)) == ControlStageStatus::staged);
    fake.current_time_us += Fat32::job_duration_us;
    f.step();
    assert(!Access::bank_edit_active(f.app) && Access::bank_result(f.app) == FatStatus::timeout);
    f.finish();
    assert(f.number(0) == 127 && f.published());

    // Another engine on the timbre ends the edit of the replaced one.
    push(1);
    assert(select_engine(f.synthesis, 0, discrete(engine_choice(EngineId::subtractive)), true) ==
           ControlStageStatus::staged);
    f.finish();
    assert(Access::bank_result(f.app) == FatStatus::stale &&
           f.synthesis.bound_engine(0) == EngineId::subtractive);
}

SLATE_TEST(bank_edits_and_recalls_exclude_each_other) {
    BankEditFixture f;
    auto& panel = f.panel;
    f.store(2, wt_program({127, 1}, {255, 2}));
    Access::open_sound_editor(f.app);
    f.show("A WT  BANK");
    f.await([&] { return Access::bank_directory_known(f.app); });
    panel.turn(0, 1);
    f.start_load(Kind::program, 0, 2);
    f.await_loading();
    panel.press(SLATE_CONTROL_PUSH);
    assert(!Access::bank_edit_active(f.app) && panel.shows(3, "BUSY"));
    f.run(FatStatus::loaded);
    f.settle();
    assert(f.number(0) == 127 && f.number(1) == 255 && f.published());

    // A panel LOAD replaces a loading edit. SAVE waits for it.
    panel.open("Program");
    panel.turn(1, -1);
    f.await([&] { return f.app.musical_preset_status() == FatStatus::located; });
    f.start_edit(0);
    panel.press(SLATE_CONTROL_PUSH);
    f.step();
    assert(!Access::bank_edit_active(f.app));
    f.run(FatStatus::loaded);
    f.settle();
    assert(f.number(0) == 0 && f.number(1) == 2 && f.published());
    // A slot preview lets a MIDI edit finish first.
    f.start_edit(255);
    panel.turn(1, 1);
    f.step();
    assert(Access::bank_edit_active(f.app));
    f.finish();
    assert(f.number(0) == 255);
    const auto previewed = [&] { return !Access::preset_active(f.app); };
    f.await(previewed);
    panel.turn(2, 1);
    f.step();
    f.await(previewed);
    f.start_edit(127);
    panel.press(SLATE_CONTROL_PUSH);
    f.step();
    assert(Access::bank_edit_active(f.app) && f.app.musical_preset_status() != FatStatus::pending);
    f.finish();
    assert(f.number(0) == 127);
}

// An engine without banks changes without a key. The published sounds stay intact until every slice is staged.
SLATE_TEST(engine_change_stages_in_slices) {
    BankEditFixture f;
    auto& kernel = KernelStateProbe::kernel(f.synthesis);
    const auto& controls = slate::KernelStateProbe::controls(f.synthesis);
    const auto acid = discrete(engine_choice(EngineId::acid)), sub = discrete(engine_choice(EngineId::subtractive));
    f.disk.media.state = MediaState::absent;
    f.pump();
    const auto* banks = &f.residency().published();
    const auto bound = kernel.bound_generation(1);
    unsigned slices = 0;
    const auto partial = [&] {
        assert(kernel.bound_engine(1) == EngineId::subtractive && kernel.bound_generation(1) == bound);
        assert(controls.pending(1) == nullptr && &f.residency().published() == banks && f.published());
    };
    assert(Access::begin_engine_change(f.app, 1, acid) == FatStatus::pending);
    for (; controls.pending(1) == nullptr; ++slices) {
        partial();
        render_application_audio(f.app);
        Access::service_bank_edit(f.app);
    }
    assert(slices > 4);
    f.finish();
    assert(kernel.bound_engine(1) == EngineId::acid && kernel.bound_engine(0) == EngineId::wavetable);
    assert(&f.residency().published() == banks && f.published());

    // Cancelled after every slice in turn, the change leaves nothing behind.
    assert(Access::begin_engine_change(f.app, 1, sub) == FatStatus::pending);
    f.finish();
    for (unsigned stop = 0; stop < slices; ++stop) {
        assert(Access::begin_engine_change(f.app, 1, acid) == FatStatus::pending);
        for (unsigned i = 0; i < stop; ++i) Access::service_bank_edit(f.app);
        Access::cancel_bank_edit(f.app);
        assert(!Access::bank_edit_active(f.app) && !kernel.binding_transition_pending(1) && controls.pending(1) == nullptr);
        render_application_audio(f.app);
        assert(kernel.bound_engine(1) == EngineId::subtractive && kernel.bound_engine(0) == EngineId::wavetable);
    }
    assert(Access::begin_engine_change(f.app, 1, acid) == FatStatus::pending);
    f.finish();
    assert(kernel.bound_engine(1) == EngineId::acid);
}

SLATE_TEST(audition_back_cancels_a_loading_edit) {
    BankEditFixture f;
    f.store(2, wt_program({127, 1}, {127, 1}));
    f.panel.open("Program");
    f.panel.turn(1, 1);
    f.panel.turn(2, -1);
    f.await([&] {
        render_application_audio(f.app);
        return f.number(0) == 127 && f.panel.shows(3, "PUSH Keep  BACK Undo");
    });
    f.settle();
    f.start_edit(255);
    f.panel.press(SLATE_CONTROL_MENU);
    f.step();
    assert(!Access::bank_edit_active(f.app));
    f.await([&] {
        render_application_audio(f.app);
        return f.number(0) == 0;
    });
    f.settle();
    assert(f.sweep.resident(f.bank(0, 0)) && f.cycles.resident(f.bank(0, 1), 5) && f.published());
}

SLATE_TEST(bank_edits_refresh_shared_numbers) {
    {
        BankEditFixture f;
        Access::open_sound_editor(f.app);
        f.show("A WT  BANK");
        f.remove_key();
        f.wave(2, f.first_high);
        f.insert_key();
        f.await([&] { return Access::bank_directory_known(f.app); });
        assert(f.panel.starts_with(2, "*2 W002") && f.panel.shows(3, "* RAM ONLY  RESELECT"));
        f.panel.turn(1, -1);
        f.panel.turn(1, 1);
        assert(f.panel.starts_with(2, ">2 W002"));
        f.panel.press(SLATE_CONTROL_PUSH);
        f.finish();
        assert(f.first_high.resident(f.bank(0, 1), 5) && f.panel.starts_with(2, " 2 W002"));
    }
    for (const bool reselect : {false, true}) {
        BankEditFixture f;
        f.remove_key();
        f.wave(2, f.first_high);
        f.insert_key();
        if (reselect) {
            f.pair(SLATE_MIDI_USB, 87, 33, 2);
            f.finish();
            assert(f.first_high.resident(f.bank(0, 1), 5));
        }
        f.pair(SLATE_MIDI_USB, slate_parameter_cc_pairs[0].high_cc, slate_parameter_cc_pairs[0].low_cc, 2);
        f.finish();
        const auto both_current = [&] {
            return f.first_high.resident(f.bank(0, 0), 1) && f.first_high.resident(f.bank(0, 1), 5);
        };
        assert(both_current());
        f.save(Kind::program, 0, 2);
        f.load(Kind::program, 0, 2);
        assert(both_current());
    }
}

// Unrelated numbers keep their PCM.
SLATE_TEST(bank_edits_read_replaced_files) {
    BankEditFixture f;
    f.wave(2, f.first_high);
    f.start_edit(127);
    f.finish();
    assert(f.last_low.resident(f.bank(0, 0)) && f.cycles.resident(f.bank(0, 1), 5));

    f.store(2, fm_program({{255, 1}}));
    f.load(Kind::program, 0, 2);
    const auto& fm = [&]() -> const FmSoundControls& { return fm_prepared(f.synthesis.active_controls(0)->prepared); };
    const auto waveform = [&](int32_t choice) {
        send_application_nrpn(f.app, SLATE_MIDI_DIN, 0, application_nrpn_address(SLATE_PARAMETER_ENGINE_FM_OP1_WAVEFORM),
                              slate_parameters[SLATE_PARAMETER_ENGINE_FM_OP1_WAVEFORM].choices[choice].nrpn_code,
                              SLATE_PARAMETER_MIDI_COARSE_VALUE_BITS);
        f.finish();
    };
    assert(f.final_bank.resident(fm().banks[0], 1));
    waveform(SLATE_PARAMETER_ENGINE_FM_OP1_WAVEFORM_SINE);
    f.wave(255, f.cycles);
    waveform(SLATE_PARAMETER_ENGINE_FM_OP1_WAVEFORM_WT);
    assert(f.cycles.resident(fm().banks[0], 1));

    // FRM is inactive on an absent bank.
    Access::open_sound_editor(f.app);
    f.show("A FM  OP1 WAVE");
    send_application_nrpn(f.app, SLATE_MIDI_USB, 0, application_nrpn_address(SLATE_PARAMETER_ENGINE_FM_OP1_BANK), 40,
                          SLATE_PARAMETER_MIDI_FINE_VALUE_BITS);
    f.finish();
    for (uint8_t encoder = 2; encoder < 4; ++encoder) f.panel.turn(encoder, 1);
    f.finish();
    assert(f.value(0, SLATE_PARAMETER_ENGINE_FM_OP1_BANK) == 40 &&
           f.value(0, SLATE_PARAMETER_ENGINE_FM_OP1_FRAME) == 1);
}

SLATE_TEST(bank_browser_follows_the_medium) {
    BankEditFixture f;
    Access::open_sound_editor(f.app);
    f.show("A WT  BANK");
    f.await([&] { return Access::bank_directory_known(f.app); });
    f.panel.turn(0, 1);
    f.await([&] { return f.panel.shows(3, "SINGLE 12 PUSH APPLY"); });
    f.remove_key();
    f.wave(2, f.final_bank);
    f.wave(77, f.cycles);
    f.insert_key();
    f.await([&] { return f.panel.shows(3, "SINGLE 03 PUSH APPLY"); });
    f.panel.turn(0, 1);
    assert(f.panel.starts_with(1, ">1 W077"));
    // PUSH stops a header read and takes the storage.
    f.await([&] { return Access::bank_browsing(f.app); });
    f.panel.press(SLATE_CONTROL_PUSH);
    assert(Access::bank_edit_active(f.app) && !Access::bank_browsing(f.app));
    f.finish();
    assert(f.number(0) == 77);
}

SLATE_TEST(bank_browser_retries_after_medium_change_during_read) {
    BankEditFixture f;
    Access::open_sound_editor(f.app);
    f.show("A WT  BANK");
    f.await([&] { return f.panel.shows(1, " 1 W000 T          M") && f.panel.shows(2, " 2 W002 T          S"); });
    f.panel.turn(0, 1);
    f.await([&] { return Access::bank_browsing(f.app); });
    f.wave(2, f.final_bank);
    f.insert_key();
    f.await([&] { return f.panel.shows(3, "SINGLE 03 PUSH APPLY"); });
    assert(f.number(0) == 0);
}

SLATE_TEST(public_requests_wait_for_a_loading_edit) {
    BankEditFixture f;
    auto& app = f.app;
    const auto session = public_session(app, SLATE_MIDI_USB, f.cable);
    uint16_t tx = 10;
    const auto epoch = [&] { return le32(f.send({1, 0, Command::live_status, Target::device}, {}).data() + 1 +
                                         live_status_header_media_epoch_offset); }();
    const auto with_epoch = [&](std::vector<uint8_t> body) {
        put_le32(body, epoch);
        return body;
    };
    const auto catalog = with_epoch({static_cast<uint8_t>(Kind::program), 0, 1, 1, 0});
    const auto assets = with_epoch({0, 8});

    // A transfer that is complete when the edit starts holds its commit back.
    preset::Candidate plain{};
    assert(preset::initialize_candidate(plain, Kind::program, EngineId::subtractive));
    preset::Codec codec{};
    assert(codec.begin_write({Kind::program, preset::Frame::portable, 0}, plain) == preset::Result::working);
    while (!codec.prepare(preset::codec_slice_bytes)) assert(codec.result() == preset::Result::working);
    std::vector<uint8_t> portable(codec.encoded_size());
    assert(codec.write(portable.data(), portable.size()) == portable.size());
    const auto transfer = tx++;
    assert(f.status(f.complete({transfer, 0, Command::import_begin, Target::b},
        sound_import_body(session, f.synthesis, 1, static_cast<uint32_t>(portable.size())))) == Status::ok);
    uint16_t sequence = 1;
    for (size_t offset = 0; offset < portable.size(); offset += chunk_bytes, ++sequence)
        assert(f.status(f.complete({transfer, sequence, Command::import_chunk, Target::b},
            session_body(session, {portable.begin() + offset,
                portable.begin() + std::min(portable.size(), offset + chunk_bytes)}))) == Status::ok);
    f.start_edit(127);
    const Message commit{transfer, sequence, Command::import_commit, Target::b};
    assert(f.status(f.immediate(commit, session_body(session))) == Status::busy && !Access::preset_active(app));
    f.finish();
    assert(f.status(f.complete(commit, session_body(session))) == Status::ok);
    f.finish();

    f.start_edit(2);
    const auto live = f.immediate({tx++, 0, Command::live_status, Target::device}, {});
    assert(live[1 + live_status_header_asset_pending_offset] == 1);
    const Message list{tx++, 0, Command::asset_list, Target::device};
    const Message page{tx++, 0, Command::catalog_list, Target::device};
    for (const auto& [message, body] : {std::pair{list, assets}, std::pair{page, catalog}}) {
        // Waiting work is refused, not admitted: the repeated request is refused again.
        assert(f.status(f.immediate(message, body)) == Status::busy && !Access::catalog_active(app));
    }
    auto project = session_body(session, {library_project_kind, static_cast<uint8_t>(ProjectAction::init), 0});
    put_le32(project, epoch);
    project.push_back(0);
    assert(f.status(f.immediate({tx++, 0, Command::library_action, Target::device}, project)) == Status::busy);
    f.finish();
    assert(f.number(0) == 2);

    const auto allow = [&](uint16_t groups) {
        assert(app.set_config_setting(0, SLATE_PARAMETER_MIDI_USB_RX_GROUPS, discrete(groups), fake.current_time_us));
        for (unsigned i = 0; i < 4; ++i) f.serve();
    };
    // A revoked source takes its loading edit and its asset page with it.
    const auto address = application_nrpn_address(SLATE_PARAMETER_ENGINE_WT_OSC1_BANK);
    const std::vector<uint8_t> scalar{2, 4, 255, 0, 0, 0};
    assert(f.immediate({tx++, 0, Command::parameter_write, Target::a}, write_body(session, address, scalar, 0)).empty() &&
           Access::bank_edit_active(app));
    allow(preset::midi_group_all & ~midi_group_bit(MidiGroup::editor));
    assert(!Access::bank_edit_active(app));
    f.finish();
    assert(f.number(0) == 2 && f.published());
    allow(preset::midi_group_all);
    f.finish();  // The audio handoff acknowledges the receive recovery.
    assert(!Access::catalog_active(app));
    feed_public_wire(app, SLATE_MIDI_USB, public_request({tx++, 0, Command::asset_list, Target::device}, assets), f.cable);
    for (unsigned i = 0; !Access::reading_asset_page(app); ++i) {
        assert(i < 400);
        f.serve();
        f.step();
    }
    allow(preset::midi_group_all & ~midi_group_bit(MidiGroup::presets));
    assert(!Access::catalog_active(app));
    for (unsigned i = 0; i < 500; ++i) f.step();
    f.load(Kind::program, 0, 1);
    assert(f.sweep.resident(f.bank(0, 0)));
    allow(preset::midi_group_all);
    f.finish();
    assert(f.status(f.complete({tx++, 0, Command::asset_list, Target::device}, assets)) == Status::ok);
}

SLATE_TEST(audition_original_blocks_the_other_engine_claim) {
    BankEditFixture f;
    f.store(2, [] {
        preset::Candidate plain{};
        assert(preset::initialize_candidate(plain, Kind::program, EngineId::subtractive));
        return plain;
    }());
    f.panel.open("Program");
    f.panel.turn(1, 1);
    f.panel.turn(2, -1);
    f.await([&] {
        render_application_audio(f.app);
        return f.synthesis.bound_engine(0) == EngineId::subtractive && f.panel.shows(3, "PUSH Keep  BACK Undo");
    });
    const auto fm = discrete(engine_choice(EngineId::fm));
    assert(select_engine(f.synthesis, 1, fm, true) == ControlStageStatus::incompatible_pending);
    f.panel.press(SLATE_CONTROL_MENU);
    f.await([&] {
        render_application_audio(f.app);
        return f.synthesis.bound_engine(0) == EngineId::wavetable;
    });
    f.settle();
    assert(f.sweep.resident(f.bank(0, 0)) && select_engine(f.synthesis, 1, fm, true) != ControlStageStatus::staged);
    render_application_audio(f.app);
    f.store(2, wt_program({127, 1}, {127, 1}));
    f.load(Kind::program, 0, 2);
    assert(f.last_low.resident(f.bank(0, 0)));
}
// A bank edit while Morph blends changes A's authored banks only; the audible banks follow the blend.
SLATE_TEST(bank_edit_with_distinct_morph_banks_builds_from_authored_a) {
    constexpr auto osc1_bank = SLATE_PARAMETER_ENGINE_WT_OSC1_BANK, osc2_bank = SLATE_PARAMETER_ENGINE_WT_OSC2_BANK;
    for (const float amount : {0.0f, 1.0f}) {
        BankEditFixture f;
        f.store(2, wt_program({127, 1}, {128, 2}));
        PresetPanel& panel = f.panel;
        for (int p = 0; p < 6 && !panel.starts_with(0, "PERF MORPH"); ++p) panel.press(SLATE_CONTROL_PERF);
        panel.turn(1, 1);
        panel.turn(1, 1);
        f.await([&] { return panel.shows(3, "E3:SAME E4:ALL") && !panel.shows(2, "Searching bank"); });
        panel.press(SLATE_CONTROL_PUSH);
        f.await([&] { return panel.starts_with(0, "PERF MORPH"); });
        auto& morph = Access::morph(f.app);
        const auto authored = [&](uint32_t parameter) {
            slate_parameter_value value{};
            assert(morph.read_authored_parameter(0, parameter, value));
            return value.discrete;
        };
        const auto settled = [&](float published) {
            f.await([&] {
                f.pump();
                return morph.state(0) == MorphState::active && !morph.b_banks_pending(0) &&
                       !morph.reblend_pending(0) && morph.published(0) == published && !f.residency().retiring();
            });
            f.finish();
        };
        settled(0.0f);
        assert(morph.b_banks_distinct(0));
        const auto morph_cc = slate_parameters[SLATE_PARAMETER_MORPH_AMOUNT].cc[0];
        constexpr uint8_t coarse_maximum = (1u << SLATE_PARAMETER_MIDI_COARSE_VALUE_BITS) - 1u;
        const auto bank_pair = slate_parameter_cc_pairs[0];
        const auto set_amount = [&](float value) {
            feed_application_control(f.app, SLATE_MIDI_DIN, SLATE_MIDI_CHANNEL_1_INDEX, morph_cc,
                                     value == 0.0f ? uint8_t{0} : coarse_maximum);
        };
        set_amount(amount);
        settled(amount);
        const bool at_b = amount > 0.5f;
        assert(f.number(0) == (at_b ? 127 : 0) && authored(osc1_bank) == 0);

        f.pair(SLATE_MIDI_DIN, bank_pair.high_cc, bank_pair.low_cc, 255);
        f.finish();
        settled(amount);
        assert(authored(osc1_bank) == 255 && authored(osc2_bank) == 2);
        assert(f.number(0) == (at_b ? 127 : 255));
        assert(at_b ? f.last_low.resident(f.bank(0, 0)) : f.final_bank.resident(f.bank(0, 0), 1));
        assert((at_b ? f.first_high : f.cycles).resident(f.bank(0, 1), at_b ? 2 : 5));
        assert(f.published() && morph.state(0) == MorphState::active);

        set_amount(1.0f - amount);
        settled(1.0f - amount);
        assert(f.number(0) == (at_b ? 255 : 127));
        assert(at_b ? f.final_bank.resident(f.bank(0, 0), 1) : f.last_low.resident(f.bank(0, 0)));
        assert((at_b ? f.cycles : f.first_high).resident(f.bank(0, 1), at_b ? 5 : 2));
        assert(f.published());
    }
}
}  // namespace
