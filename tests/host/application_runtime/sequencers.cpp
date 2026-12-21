/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "application_runtime/support.h"

namespace {
// The shared lifecycle of a Pattern kind with one source handle per timbre: SAVE AS from timbre A, LOAD into
// timbre B, dirty tracking, SAVE write-back, a SAVE conflict from B and ERASE clearing every link. A kind
// authors its pattern and adds its own cases around these steps.
struct PatternLifecycle {
    LivePresetFixture& fixture;
    Kind kind;
    uint8_t resident_a, resident_b;
    preset::CatalogAddress catalog;

    PresetLifecycle::PatternSourceStatus status(uint8_t timbre, uint8_t resident) const {
        PresetLifecycle::PatternSourceStatus source{};
        assert(ApplicationRuntimeTestAccess::pattern_source_status(fixture.app, kind, timbre, resident, source));
        return source;
    }
    PresetLifecycle::PatternSourceStatus status(uint8_t timbre) const {
        return status(timbre, timbre == 0 ? resident_a : resident_b);
    }
    // SAVE AS links A only; LOAD into B links it to the same record. `same` compares B with A.
    template<class Same> void save_and_load(const char* name, Same same) const {
        assert(ApplicationRuntimeTestAccess::save_pattern_as(fixture.app, kind, 0, resident_a, catalog, name, fake.current_time_us, false) ==
               FatStatus::pending);
        fixture.run(FatStatus::saved);
        assert(status(0).catalog == catalog && !status(0).dirty && status(0).media_current && !status(1).linked);
        const auto mode = kind == Kind::acid_pattern ? SLATE_PARAMETER_LINEAR_MODE_ACID :
            kind == Kind::linear_pattern ? SLATE_PARAMETER_LINEAR_MODE_LINEAR :
            SLATE_PARAMETER_LINEAR_MODE_EUCLIDEAN_DIRECT;
        fixture.setting(1, SLATE_PARAMETER_LINEAR_MODE, mode);
        assert(ApplicationRuntimeTestAccess::load_pattern(fixture.app, kind, 1, resident_b, catalog, fake.current_time_us, true) == FatStatus::pending);
        fixture.run(FatStatus::loaded);
        assert(same() && status(1).catalog == catalog && !status(1).dirty);
        const auto source = fixture.synthesis.active_library_source(1);
        assert(source.valid && source.kind == static_cast<uint8_t>(kind) &&
               source.bank == catalog.bank && source.slot == catalog.slot);
        assert(!fixture.synthesis.queued_library_source(1).valid);
    }
    // An edit of A dirties its link and SAVE writes it back; B's link then names changed content, so its SAVE is
    // a conflict that writes nothing.
    template<class Edit> void edit_and_save(Edit edit) const {
        edit();
        assert(status(0).dirty);
        assert(ApplicationRuntimeTestAccess::save_pattern(fixture.app, kind, 0, resident_a, fake.current_time_us) == FatStatus::pending);
        fixture.run(FatStatus::saved);
        assert(!status(0).dirty);
        const auto writes = fixture.disk.writes;
        assert(ApplicationRuntimeTestAccess::save_pattern(fixture.app, kind, 1, resident_b, fake.current_time_us) == FatStatus::pending);
        fixture.run(FatStatus::stale);
        assert(fixture.disk.writes == writes);
    }
    void erase() const {
        assert(ApplicationRuntimeTestAccess::delete_pattern(fixture.app, kind, catalog, fake.current_time_us, false) == FatStatus::confirmation);
        assert(fixture.app.confirm_pattern_operation(true, fake.current_time_us) == FatStatus::pending);
        fixture.run(FatStatus::deleted);
        assert(!status(0).linked && !status(1).linked);
    }
};

SLATE_TEST(pattern_catalog_lifecycle_and_conflicts) {
    LivePresetFixture fixture;
    auto& handoff = slate::KernelStateProbe::handoff(fixture.synthesis);
    fixture.setting(0, SLATE_PARAMETER_LINEAR_MODE, SLATE_PARAMETER_LINEAR_MODE_ACID);
    fixture.setting(1, SLATE_PARAMETER_LINEAR_MODE, SLATE_PARAMETER_LINEAR_MODE_ACID);
    fixture.disk.install(Kind::acid_pattern, 5, {}, true);
    fixture.disk.install(Kind::acid_pattern, 7, {}, true);
    fixture.disk.install(Kind::acid_pattern, 11, {}, true);
    fixture.disk.install(Kind::acid_pattern, preset::slot_max, {}, true);
    const auto write_pattern = [&](uint8_t timbre, uint8_t slot, const AcidPatternPayload& pattern) {
        PatternRevision revision{};
        assert(handoff.acid_slot_revision(timbre, slot, revision));
        assert(handoff.set_acid_working_pattern(timbre, revision, pattern));
    };
    const auto working_pattern = [&](uint8_t timbre, uint8_t slot) {
        AcidPatternPayload pattern{};
        assert(handoff.copy_acid_working_pattern(timbre, slot, pattern));
        return pattern;
    };
    const auto source_status = [&](uint8_t timbre, uint8_t slot) {
        PresetLifecycle::PatternSourceStatus status{};
        assert(ApplicationRuntimeTestAccess::pattern_source_status(fixture.app, Kind::acid_pattern, timbre, slot, status));
        return status;
    };

    auto pattern = working_pattern(0, 0);
    pattern.pitch[0] = acid_pack_pitch(5, 2, true, true);
    write_pattern(0, 0, pattern);
    assert(ApplicationRuntimeTestAccess::save_pattern_as(fixture.app, Kind::acid_pattern, 0, 0, pattern_catalog(5), "Pattern A", fake.current_time_us, false) == FatStatus::pending);
    fixture.run(FatStatus::saved);
    auto relation = source_status(0, 0);
    assert(relation.linked && relation.catalog == pattern_catalog(5) && relation.media_current && !relation.dirty);

    pattern = working_pattern(0, 0);
    pattern.pitch[1] = acid_pack_pitch(9, 3, false, true);
    write_pattern(0, 0, pattern);
    assert(source_status(0, 0).dirty);
    assert(ApplicationRuntimeTestAccess::save_pattern(fixture.app, Kind::acid_pattern, 0, 0, fake.current_time_us) == FatStatus::pending);
    fixture.run(FatStatus::saved);
    assert(!source_status(0, 0).dirty);

    const auto slot_lba = fixture.disk.file_sector(Kind::acid_pattern, 5, true);
    const auto before_rename = fixture.disk.blocks[slot_lba];
    assert(ApplicationRuntimeTestAccess::rename_pattern(fixture.app, Kind::acid_pattern, pattern_catalog(5), "Renamed", fake.current_time_us, false) == FatStatus::confirmation);
    assert(fixture.app.confirm_pattern_operation(true, fake.current_time_us) == FatStatus::pending);
    fixture.run(FatStatus::saved);
    const auto after_rename = fixture.disk.blocks[slot_lba];
    assert(std::memcmp(before_rename.data() + preset::local_header_bytes + acid_pattern_name_capacity,
                       after_rename.data() + preset::local_header_bytes + acid_pattern_name_capacity,
                       acid_pattern_payload_bytes) == 0);
    assert(std::memcmp(before_rename.data() + fat32_test::crc_offset,
                       after_rename.data() + fat32_test::crc_offset, sizeof(uint32_t)) != 0);
    assert(std::memcmp(after_rename.data() + preset::local_header_bytes, "Renamed", 7) == 0);
    assert(!source_status(0, 0).dirty);

    assert(ApplicationRuntimeTestAccess::save_pattern_as(fixture.app, Kind::acid_pattern, 0, 0, pattern_catalog(5), "Pattern A", fake.current_time_us, false) == FatStatus::pending);
    fixture.run(FatStatus::confirmation);
    assert(fixture.app.confirm_pattern_operation(true, fake.current_time_us) == FatStatus::pending);
    fixture.run(FatStatus::saved);
    assert(source_status(0, 0).catalog == pattern_catalog(5) && !source_status(0, 0).dirty);

    auto second = working_pattern(0, 1);
    second.pitch[0] = acid_pack_pitch(2, 0, false, false);
    write_pattern(0, 1, second);
    assert(ApplicationRuntimeTestAccess::save_pattern_as(fixture.app, Kind::acid_pattern, 0, 1, pattern_catalog(7), "Pattern B", fake.current_time_us, false) == FatStatus::pending);
    fixture.run(FatStatus::saved);
    const auto saved_second = second;
    second.pitch[1] = acid_pack_pitch(11, 1, true, false);
    write_pattern(0, 1, second);
    assert(ApplicationRuntimeTestAccess::load_pattern(fixture.app, Kind::acid_pattern, 0, 1, pattern_catalog(7), fake.current_time_us, false) == FatStatus::confirmation);
    assert(fixture.app.confirm_pattern_operation(true, fake.current_time_us) == FatStatus::pending);
    auto during_read = second;
    during_read.pitch[2] = acid_pack_pitch(4, 3, false, true);
    write_pattern(0, 1, during_read);
    fixture.run(FatStatus::stale);
    assert(preset::pattern_payload_crc32(working_pattern(0, 1)) ==
           preset::pattern_payload_crc32(during_read));

    assert(ApplicationRuntimeTestAccess::load_pattern(fixture.app, Kind::acid_pattern, 0, 1, pattern_catalog(7), fake.current_time_us, true) == FatStatus::pending);
    fixture.run(FatStatus::loaded);
    relation = source_status(0, 1);
    assert(relation.linked && relation.catalog == pattern_catalog(7) && !relation.dirty);
    assert(preset::pattern_payload_crc32(working_pattern(0, 1)) ==
           preset::pattern_payload_crc32(saved_second));
    const auto playing_source = handoff.active_library_source(0);
    assert(playing_source.valid && playing_source.kind == static_cast<uint8_t>(Kind::acid_pattern) &&
           playing_source.bank == pattern_catalog(7).bank && playing_source.slot == pattern_catalog(7).slot);
    assert(!handoff.queued_library_source(0).valid);
    assert(preset::pattern_payload_crc32(handoff.acid_resident(0)->active_pattern()) ==
           preset::pattern_payload_crc32(saved_second));

    preset::Candidate external{};
    assert(preset::initialize_candidate(external, Kind::acid_pattern));
    external.pattern.pitch[3] = acid_pack_pitch(12, 2, true, false);
    fixture.disk.install(Kind::acid_pattern, 7, encode_fixture(external, Kind::acid_pattern, 7), true);
    const auto writes_before_conflict = fixture.disk.writes;
    assert(ApplicationRuntimeTestAccess::save_pattern(fixture.app, Kind::acid_pattern, 0, 1, fake.current_time_us) == FatStatus::pending);
    fixture.run(FatStatus::stale);
    assert(fixture.disk.writes == writes_before_conflict);

    auto third = working_pattern(0, 2);
    third.pitch[0] = acid_pack_pitch(1, 0, false, true);
    write_pattern(0, 2, third);
    assert(ApplicationRuntimeTestAccess::save_pattern_as(fixture.app, Kind::acid_pattern, 0, 2, pattern_catalog(11), "Twin", fake.current_time_us, false) == FatStatus::pending);
    fixture.run(FatStatus::saved);
    const auto twin_slot_lba = fixture.disk.file_sector(Kind::acid_pattern, 11, true);
    const auto twin_slot_before = fixture.disk.blocks[twin_slot_lba];
    third.pitch[0] = acid_pack_pitch(10, 3, true, false);
    write_pattern(0, 2, third);
    assert(ApplicationRuntimeTestAccess::save_pattern_as(fixture.app, Kind::acid_pattern, 0, 2, pattern_catalog(preset::slot_max), "Twin", fake.current_time_us, false) ==
           FatStatus::pending);
    fixture.run(FatStatus::saved);
    const auto last_slot_lba = fixture.disk.file_sector(Kind::acid_pattern, preset::slot_max, true);
    const auto last_slot_before_overwrite = fixture.disk.blocks[last_slot_lba];
    assert(std::memcmp(fixture.disk.blocks[twin_slot_lba].data() + preset::local_header_bytes, "Twin", 4) == 0);
    assert(std::memcmp(fixture.disk.blocks[last_slot_lba].data() + preset::local_header_bytes, "Twin", 4) == 0);
    assert(std::memcmp(fixture.disk.blocks[twin_slot_lba].data() + preset::local_header_bytes + acid_pattern_name_capacity,
                       fixture.disk.blocks[last_slot_lba].data() + preset::local_header_bytes + acid_pattern_name_capacity,
                       acid_pattern_payload_bytes) != 0);

    third.pitch[1] = acid_pack_pitch(3, 1, true, true);
    write_pattern(0, 2, third);
    assert(ApplicationRuntimeTestAccess::save_pattern_as(fixture.app, Kind::acid_pattern, 0, 2, pattern_catalog(preset::slot_max), "Twin", fake.current_time_us, false) ==
           FatStatus::pending);
    fixture.run(FatStatus::confirmation);
    assert(fixture.disk.blocks[twin_slot_lba] == twin_slot_before);
    assert(fixture.app.confirm_pattern_operation(true, fake.current_time_us) == FatStatus::pending);
    fixture.run(FatStatus::saved);
    assert(fixture.disk.blocks[twin_slot_lba] == twin_slot_before);
    assert(fixture.disk.blocks[last_slot_lba] != last_slot_before_overwrite);
    const auto twin_relation = source_status(0, 2);
    assert(twin_relation.linked && twin_relation.catalog == pattern_catalog(preset::slot_max) && !twin_relation.dirty);

    assert(ApplicationRuntimeTestAccess::delete_pattern(fixture.app, Kind::acid_pattern, pattern_catalog(5), fake.current_time_us, false) == FatStatus::confirmation);
    assert(fixture.app.confirm_pattern_operation(true, fake.current_time_us) == FatStatus::pending);
    fixture.run(FatStatus::deleted);
    assert(fixture.disk.blocks[slot_lba] == fat32_test::Block{});
    assert(!source_status(0, 0).linked);

    assert(fixture.app.save_preset(Kind::project, 0, {0, 1}) == FatStatus::pending);
    fixture.run(FatStatus::saved);
    assert(fixture.app.recall_musical_preset(Kind::project, 0, {0, 1}, fake.current_time_us, true) == FatStatus::pending);
    fixture.run(FatStatus::loaded);
    assert(!source_status(0, 1).linked);

    // The active project owns the Pattern files: saving Project 2 makes P01 active, where slot 11 is free and the
    // Twin record of P000 stays untouched.
    assert(fixture.app.save_preset(Kind::project, 0, {0, 2}) == FatStatus::pending);
    fixture.run(FatStatus::saved);
    assert(!source_status(0, 2).linked);
    third.pitch[2] = acid_pack_pitch(5, 1, false, false);
    write_pattern(0, 2, third);
    const auto other = pattern_catalog(11);
    assert(ApplicationRuntimeTestAccess::save_pattern_as(fixture.app, Kind::acid_pattern, 0, 2, other, "Other", fake.current_time_us, false) ==
           FatStatus::pending);
    fixture.run(FatStatus::saved);
    assert(fixture.disk.blocks[twin_slot_lba] == twin_slot_before);
    assert(source_status(0, 2).catalog == other && !source_status(0, 2).dirty);
    fixture.setting(0, SLATE_PARAMETER_LINEAR_MODE, SLATE_PARAMETER_LINEAR_MODE_ACID);
    assert(ApplicationRuntimeTestAccess::load_pattern(fixture.app, Kind::acid_pattern, 0, 3, other, fake.current_time_us, true) == FatStatus::pending);
    fixture.run(FatStatus::loaded);
    const auto other_copy = working_pattern(0, 3);
    assert(std::memcmp(&other_copy, &third, sizeof(third)) == 0 && source_status(0, 3).catalog == other);
    const auto other_playing_source = handoff.active_library_source(0);
    assert(other_playing_source.valid && other_playing_source.kind == static_cast<uint8_t>(Kind::acid_pattern) &&
           other_playing_source.bank == other.bank && other_playing_source.slot == other.slot);
    assert(preset::pattern_payload_crc32(handoff.acid_resident(0)->active_pattern()) ==
           preset::pattern_payload_crc32(third));
    assert(ApplicationRuntimeTestAccess::delete_pattern(fixture.app, Kind::acid_pattern, other, fake.current_time_us, false) == FatStatus::confirmation);
    assert(fixture.app.confirm_pattern_operation(true, fake.current_time_us) == FatStatus::pending);
    fixture.run(FatStatus::deleted);
    assert(!source_status(0, 3).linked);
}

SLATE_TEST(acid_pattern_status_tracks_queued_library_selection) {
    LivePresetFixture fixture;
    auto& handoff = slate::KernelStateProbe::handoff(fixture.synthesis);
    fixture.setting(0, SLATE_PARAMETER_LINEAR_MODE, SLATE_PARAMETER_LINEAR_MODE_ACID);
    slate_parameter_value clock_source{};
    clock_source.discrete = SLATE_PARAMETER_TRANSPORT_CLOCK_SOURCE_INTERNAL_MASTER;
    assert(handoff.set_transport_setting(SLATE_PARAMETER_TRANSPORT_CLOCK_SOURCE, clock_source, fake.current_time_us));
    preset::Candidate first{};
    preset::Candidate second{};
    assert(preset::initialize_candidate(first, Kind::acid_pattern));
    assert(preset::initialize_candidate(second, Kind::acid_pattern));
    first.pattern.pitch[0] = acid_pack_pitch(3, 1, true, false);
    second.pattern.pitch[0] = acid_pack_pitch(8, 2, false, true);
    fixture.disk.install(Kind::acid_pattern, 5,
                         encode_fixture(first, Kind::acid_pattern, 5), true);
    fixture.disk.install(Kind::acid_pattern, 7,
                         encode_fixture(second, Kind::acid_pattern, 7), true);

    assert(ApplicationRuntimeTestAccess::load_pattern(fixture.app, Kind::acid_pattern, 0, 0, pattern_catalog(5), fake.current_time_us, true) ==
           FatStatus::pending);
    fixture.run(FatStatus::loaded);
    const auto* resident = handoff.acid_resident(0);
    assert(resident != nullptr && resident->playing.valid);
    const auto previous_playing = resident->playing;
    const auto previous_source = handoff.active_library_source(0);
    assert(previous_source.valid && previous_source.slot == pattern_catalog(5).slot);

    handoff.command_transport(TransportCommand::start);
    render_application_audio(fixture.app);
    assert(ApplicationRuntimeTestAccess::load_pattern(fixture.app, Kind::acid_pattern, 0, 0, pattern_catalog(7), fake.current_time_us, true) ==
           FatStatus::pending);
    for (unsigned slice = 0; slice < LivePresetFixture::slice_limit &&
         !handoff.queued_library_source(0).valid; ++slice) {
        fake.current_time_us += LivePresetFixture::slice_us;
        Access::preset_step(fixture.app, fixture.disk);
    }
    assert(fixture.app.musical_preset_status() == FatStatus::loaded);
    const auto next_playing = resident->queued;
    const auto next_source = handoff.queued_library_source(0);
    assert(next_playing.valid && next_playing.slot == 0 && next_playing.incarnation != previous_playing.incarnation);
    assert(next_source.valid && next_source.kind == static_cast<uint8_t>(Kind::acid_pattern) &&
           next_source.bank == pattern_catalog(7).bank && next_source.slot == pattern_catalog(7).slot);
    assert(resident->playing.incarnation == previous_playing.incarnation &&
           resident->playing.revision == previous_playing.revision);
    const auto status_reply = transact_public(fixture.app, SLATE_MIDI_USB,
        {1, 0, Command::pattern_status, Target::pattern},
        {static_cast<uint8_t>(Kind::acid_pattern), 0, 1});
    assert(status_reply.size() == pattern_status_reply_bytes + 1u &&
           status_reply[0] == static_cast<uint8_t>(Status::ok));
    const auto* status = status_reply.data() + 1;
    const auto playing_offset = pattern_status_reply_playing_offset;
    const auto queued_offset = pattern_status_reply_queued_offset;
    assert(status[playing_offset + pattern_resident_slot_offset] == previous_playing.slot + 1u &&
           slate::le32(status + playing_offset + pattern_resident_incarnation_offset) == previous_playing.incarnation &&
           slate::le32(status + playing_offset + pattern_resident_revision_offset) == previous_playing.revision);
    assert(status[queued_offset + pattern_resident_slot_offset] == next_playing.slot + 1u &&
           slate::le32(status + queued_offset + pattern_resident_incarnation_offset) == next_playing.incarnation &&
           slate::le32(status + queued_offset + pattern_resident_revision_offset) == next_playing.revision);
    const auto active_library = pattern_status_reply_active_library_offset;
    const auto queued_library = pattern_status_reply_queued_library_offset;
    assert(status[active_library + pattern_library_source_source_kind_offset] ==
               static_cast<uint8_t>(Kind::acid_pattern) &&
           status[active_library + pattern_library_source_slot_offset] == pattern_catalog(5).slot);
    assert(status[queued_library + pattern_library_source_source_kind_offset] ==
               static_cast<uint8_t>(Kind::acid_pattern) &&
           status[queued_library + pattern_library_source_slot_offset] == pattern_catalog(7).slot);

    for (unsigned block = 0; block < 12000 && handoff.queued_library_source(0).valid; ++block)
        render_application_audio(fixture.app);
    assert(!handoff.queued_library_source(0).valid);
    const auto active_source = handoff.active_library_source(0);
    assert(active_source.valid && active_source.kind == static_cast<uint8_t>(Kind::acid_pattern) &&
           active_source.bank == pattern_catalog(7).bank && active_source.slot == pattern_catalog(7).slot);
    assert(resident->playing.incarnation == next_playing.incarnation &&
           resident->playing.revision == next_playing.revision);
    const auto adopted_reply = transact_public(fixture.app, SLATE_MIDI_USB,
        {2, 0, Command::pattern_status, Target::pattern},
        {static_cast<uint8_t>(Kind::acid_pattern), 0, 1});
    assert(adopted_reply.size() == pattern_status_reply_bytes + 1u &&
           adopted_reply[0] == static_cast<uint8_t>(Status::ok));
    const auto* adopted = adopted_reply.data() + 1;
    assert(adopted[playing_offset + pattern_resident_slot_offset] == next_playing.slot + 1u &&
           slate::le32(adopted + playing_offset + pattern_resident_incarnation_offset) == next_playing.incarnation &&
           slate::le32(adopted + playing_offset + pattern_resident_revision_offset) == next_playing.revision);
    assert(adopted[active_library + pattern_library_source_source_kind_offset] ==
               static_cast<uint8_t>(Kind::acid_pattern) &&
           adopted[active_library + pattern_library_source_slot_offset] == pattern_catalog(7).slot);
    assert(adopted[queued_library + pattern_library_source_source_kind_offset] == 0 &&
           adopted[queued_library + pattern_library_source_bank_offset] == 0 &&
           adopted[queued_library + pattern_library_source_slot_offset] == 0);
}

SLATE_TEST(linear_pattern_catalog_lifecycle) {
    LivePresetFixture fixture;
    auto& handoff = slate::KernelStateProbe::handoff(fixture.synthesis);
    const PatternLifecycle lifecycle{fixture, Kind::linear_pattern, 0, 0, pattern_catalog(9)};
    // The ACID catalog at the same address is separate and empty.
    fixture.disk.install(Kind::acid_pattern, 9, {}, true);
    const auto phrase_of = [&](uint8_t timbre) {
        const auto* phrase = handoff.sequencer().accepted_phrase(timbre);
        assert(phrase != nullptr);
        return *phrase;
    };
    const auto same = [](const LinearPhrase& left, const LinearPhrase& right) {
        if (left.length != right.length) return false;
        for (uint8_t index = 0; index < left.length; ++index)
            if (!(left.steps[index] == right.steps[index])) return false;
        return true;
    };

    // No phrase: nothing to capture.
    assert(handoff.sequencer().accepted_phrase(0) == nullptr);
    assert(ApplicationRuntimeTestAccess::save_pattern_as(fixture.app, Kind::linear_pattern, 0, 0, lifecycle.catalog, "Empty", fake.current_time_us,
                                       false) == FatStatus::pending);
    fixture.run(FatStatus::recall_fault);
    assert(!lifecycle.status(0).linked);

    const LinearPhrase walk{{{LinearStepKind::note, 0, 100}, {LinearStepKind::rest, 0, 90},
                             {LinearStepKind::note, 7, 64}}, 3};
    assert(handoff.replace_linear_phrase(0, walk));
    assert(lifecycle.status(0).dirty);
    // LOAD into timbre B adopts the phrase as one structural edit.
    lifecycle.save_and_load("Walk", [&] { return same(phrase_of(1), walk); });
    lifecycle.edit_and_save([&] { assert(handoff.edit_linear_step(0, 2, {LinearStepKind::note, 12, 64})); });

    // A dirty phrase asks before LOAD replaces it; while running the load publishes at the phrase wrap.
    assert(handoff.edit_linear_step(1, 0, {LinearStepKind::note, 5, 100}));
    assert(ApplicationRuntimeTestAccess::load_pattern(fixture.app, Kind::linear_pattern, 1, 0, lifecycle.catalog, fake.current_time_us, false) ==
           FatStatus::confirmation);
    handoff.command_transport(TransportCommand::start);
    assert(fixture.app.confirm_pattern_operation(true, fake.current_time_us) == FatStatus::pending);
    fixture.run(FatStatus::loaded);
    assert(handoff.sequencer().pending(1) && same(phrase_of(1), phrase_of(0)));
    handoff.command_transport(TransportCommand::stop);

    // An empty record cannot be loaded, and the ACID catalog at the same address is separate and empty.
    lifecycle.erase();
    assert(ApplicationRuntimeTestAccess::load_pattern(fixture.app, Kind::linear_pattern, 0, 0, lifecycle.catalog, fake.current_time_us, true) ==
           FatStatus::pending);
    fixture.run(FatStatus::missing);
    assert(ApplicationRuntimeTestAccess::load_pattern(fixture.app, Kind::acid_pattern, 0, 0, lifecycle.catalog, fake.current_time_us, true) ==
           FatStatus::pending);
    fixture.run(FatStatus::missing);
}

SLATE_TEST(euclidean_pattern_catalog_lifecycle) {
    LivePresetFixture fixture;
    auto& handoff = slate::KernelStateProbe::handoff(fixture.synthesis);
    const PatternLifecycle lifecycle{fixture, Kind::euclidean_pattern, 0, 0, pattern_catalog(17)};
    // The ACID catalog at the same address is separate and empty.
    fixture.disk.install(Kind::acid_pattern, 17, {}, true);
    const auto rhythm = [&](uint8_t timbre) {
        EuclideanSettings settings{};
        assert(handoff.sequencer().euclidean_settings(timbre, settings));
        return settings;
    };
    const auto same = [](const EuclideanSettings& left, const EuclideanSettings& right) {
        return left.steps == right.steps && left.pulses == right.pulses && left.rotation == right.rotation &&
               left.source_division == right.source_division && left.density_locked == right.density_locked &&
               left.reference_steps == right.reference_steps && left.reference_pulses == right.reference_pulses;
    };
    const auto set = [&](uint8_t timbre, uint32_t parameter, int32_t value) {
        assert(handoff.set_linear_setting(timbre, parameter, discrete(value)));
    };
    set(0, SLATE_PARAMETER_EUCLIDEAN_STEPS, 13);
    set(0, SLATE_PARAMETER_EUCLIDEAN_PULSES, 5);
    set(0, SLATE_PARAMETER_EUCLIDEAN_ROTATION, 3);
    const auto saved = rhythm(0);
    // LOAD replaces the whole rhythm atomically, including fields that would be invalid edited one at a time.
    set(1, SLATE_PARAMETER_EUCLIDEAN_STEPS, 4);
    set(1, SLATE_PARAMETER_EUCLIDEAN_PULSES, 2);
    lifecycle.save_and_load("Tresillo", [&] { return same(rhythm(1), saved); });
    lifecycle.edit_and_save([&] { set(0, SLATE_PARAMETER_EUCLIDEAN_ROTATION, 4); });
    lifecycle.erase();
    // The LINEAR catalog at the same address is a separate record.
    assert(ApplicationRuntimeTestAccess::load_pattern(fixture.app, Kind::linear_pattern, 0, 0, lifecycle.catalog, fake.current_time_us, true) ==
           FatStatus::pending);
    fixture.run(FatStatus::missing);
}

SLATE_TEST(pattern_catalog_failures_preserve_runtime_state) {
    const auto same_revision = [](PatternRevision left, PatternRevision right) {
        return left.slot == right.slot && left.incarnation == right.incarnation &&
               left.revision == right.revision && left.valid == right.valid;
    };
    const auto source_status = [](LivePresetFixture& fixture, uint8_t timbre, uint8_t slot) {
        PresetLifecycle::PatternSourceStatus status{};
        assert(ApplicationRuntimeTestAccess::pattern_source_status(fixture.app, Kind::acid_pattern, timbre, slot, status));
        return status;
    };
    const auto working_pattern = [](LivePresetFixture& fixture, uint8_t timbre, uint8_t slot) {
        AcidPatternPayload pattern{};
        assert(fixture.synthesis.copy_acid_working_pattern(timbre, slot, pattern));
        return pattern;
    };
    const auto write_pattern = [](LivePresetFixture& fixture, uint8_t timbre, uint8_t slot,
                                  const AcidPatternPayload& pattern) {
        PatternRevision revision{};
        assert(fixture.synthesis.acid_slot_revision(timbre, slot, revision));
        assert(slate::KernelStateProbe::handoff(fixture.synthesis).set_acid_working_pattern(timbre, revision, pattern));
    };

    {
        LivePresetFixture fixture;
        fixture.disk.install(Kind::acid_pattern, 5, {}, true);
        auto pattern = working_pattern(fixture, 0, 0);
        pattern.pitch[0] = acid_pack_pitch(5, 2, true, true);
        write_pattern(fixture, 0, 0, pattern);
        assert(ApplicationRuntimeTestAccess::save_pattern_as(fixture.app, Kind::acid_pattern, 0, 0, pattern_catalog(5), "Corrupt", fake.current_time_us, false) == FatStatus::pending);
        fixture.run(FatStatus::saved);

        pattern.pitch[1] = acid_pack_pitch(9, 3, false, true);
        write_pattern(fixture, 0, 0, pattern);
        PatternRevision before{};
        assert(fixture.synthesis.acid_slot_revision(0, 0, before));
        const auto working_crc = preset::pattern_payload_crc32(pattern);
        const auto slot_lba = fixture.disk.file_sector(Kind::acid_pattern, 5, true);
        const auto writes_before_cancel = fixture.disk.writes;
        assert(ApplicationRuntimeTestAccess::load_pattern(fixture.app, Kind::acid_pattern, 0, 0, pattern_catalog(5), fake.current_time_us, false) == FatStatus::confirmation);
        assert(fixture.app.confirm_pattern_operation(false, fake.current_time_us) == FatStatus::ready);
        assert(fixture.disk.writes == writes_before_cancel);
        PatternRevision after{};
        assert(fixture.synthesis.acid_slot_revision(0, 0, after) && same_revision(before, after));
        assert(preset::pattern_payload_crc32(working_pattern(fixture, 0, 0)) == working_crc);
        auto source = source_status(fixture, 0, 0);
        assert(source.linked && source.catalog == pattern_catalog(5) && source.media_current && source.dirty);

        fixture.disk.blocks[slot_lba][preset::local_header_bytes + acid_pattern_name_capacity +
                                       acid_pattern_payload_bytes - 1u] ^= 1u;
        assert(ApplicationRuntimeTestAccess::load_pattern(fixture.app, Kind::acid_pattern, 0, 0, pattern_catalog(5), fake.current_time_us, false) == FatStatus::confirmation);
        assert(fixture.app.confirm_pattern_operation(true, fake.current_time_us) == FatStatus::pending);
        fixture.run(FatStatus::damaged);
        assert(fixture.synthesis.acid_slot_revision(0, 0, after) && same_revision(before, after));
        assert(preset::pattern_payload_crc32(working_pattern(fixture, 0, 0)) == working_crc);
        source = source_status(fixture, 0, 0);
        assert(source.linked && source.catalog == pattern_catalog(5) && source.media_current && source.dirty);
    }

    {
        LivePresetFixture fixture;
        fixture.disk.install(Kind::acid_pattern, 6, {}, true);
        auto pattern = working_pattern(fixture, 0, 0);
        pattern.pitch[0] = acid_pack_pitch(7, 1, false, true);
        write_pattern(fixture, 0, 0, pattern);
        assert(ApplicationRuntimeTestAccess::save_pattern_as(fixture.app, Kind::acid_pattern, 0, 0, pattern_catalog(6), "WrongSize", fake.current_time_us, false) == FatStatus::pending);
        fixture.run(FatStatus::saved);

        pattern.pitch[1] = acid_pack_pitch(3, 2, true, false);
        write_pattern(fixture, 0, 0, pattern);
        PatternRevision before{};
        assert(fixture.synthesis.acid_slot_revision(0, 0, before));
        const auto working_crc = preset::pattern_payload_crc32(pattern);
        const auto slot_lba = fixture.disk.file_sector(Kind::acid_pattern, 6, true);
        fat32_test::dword(fixture.disk.blocks[slot_lba].data() + fat32_test::length_offset,
                          acid_pattern_name_capacity + acid_pattern_payload_bytes - 1u);
        assert(ApplicationRuntimeTestAccess::load_pattern(fixture.app, Kind::acid_pattern, 0, 0, pattern_catalog(6), fake.current_time_us, false) == FatStatus::confirmation);
        assert(fixture.app.confirm_pattern_operation(true, fake.current_time_us) == FatStatus::pending);
        fixture.run(FatStatus::damaged);
        PatternRevision after{};
        assert(fixture.synthesis.acid_slot_revision(0, 0, after) && same_revision(before, after));
        assert(preset::pattern_payload_crc32(working_pattern(fixture, 0, 0)) == working_crc);
        const auto source = source_status(fixture, 0, 0);
        assert(source.linked && source.catalog == pattern_catalog(6) && source.media_current && source.dirty);
    }

    {
        LivePresetFixture fixture;
        constexpr uint16_t empty_slot = 13;
        fixture.disk.install(Kind::acid_pattern, empty_slot, {}, true);
        fixture.disk.fail_write = fixture.disk.writes + 1u;
        assert(ApplicationRuntimeTestAccess::save_pattern_as(fixture.app, Kind::acid_pattern, 0, 0, pattern_catalog(empty_slot), "WriteFail", fake.current_time_us, false) ==
               FatStatus::pending);
        fixture.run(FatStatus::write_fail);
        const auto slot_lba = fixture.disk.file_sector(Kind::acid_pattern, empty_slot, true);
        assert(fixture.disk.blocks[slot_lba] == fat32_test::Block{});
        const auto source = source_status(fixture, 0, 0);
        assert(!source.linked && source.dirty);
    }

    {
        LivePresetFixture fixture;
        fixture.disk.install(Kind::acid_pattern, 9, {}, true);
        auto pattern = working_pattern(fixture, 0, 0);
        pattern.pitch[0] = acid_pack_pitch(11, 0, true, false);
        write_pattern(fixture, 0, 0, pattern);
        assert(ApplicationRuntimeTestAccess::save_pattern_as(fixture.app, Kind::acid_pattern, 0, 0, pattern_catalog(9), "HeldLoad", fake.current_time_us, false) == FatStatus::pending);
        fixture.run(FatStatus::saved);
        pattern.pitch[1] = acid_pack_pitch(2, 3, false, true);
        write_pattern(fixture, 0, 0, pattern);
        PatternRevision before{};
        assert(fixture.synthesis.acid_slot_revision(0, 0, before));
        const auto working_crc = preset::pattern_payload_crc32(pattern);
        const auto catalog_lba = fixture.disk.file_sector(Kind::acid_pattern, 9, true);
        const auto catalog_record = fixture.disk.blocks[catalog_lba];

        assert(ApplicationRuntimeTestAccess::load_pattern(fixture.app, Kind::acid_pattern, 0, 0, pattern_catalog(9), fake.current_time_us, true) == FatStatus::pending);
        fixture.await([&] { return fixture.disk.command.identity != 0; });
        fixture.disk.media.state = MediaState::absent;
        fixture.step();
        assert(fixture.app.musical_preset_status() == FatStatus::stale);
        fixture.disk.stale = true;
        fixture.disk.wait = false;
        fixture.step();
        fixture.disk.stale = false;
        fixture.disk.media.state = MediaState::ready;
        ++fixture.disk.media.epoch;
        fixture.await([&] { return ApplicationRuntimeTestAccess::media_status(fixture.app) == FatStatus::ready; });
        PatternRevision after{};
        assert(fixture.synthesis.acid_slot_revision(0, 0, after) && same_revision(before, after));
        assert(preset::pattern_payload_crc32(working_pattern(fixture, 0, 0)) == working_crc);
        assert(fixture.disk.blocks[catalog_lba] == catalog_record);
        const auto source = source_status(fixture, 0, 0);
        assert(source.linked && source.catalog == pattern_catalog(9) && !source.media_current && source.dirty);
    }

    {
        LivePresetFixture fixture;
        fixture.disk.install(Kind::acid_pattern, 10, {}, true);
        auto pattern = working_pattern(fixture, 0, 0);
        pattern.pitch[0] = acid_pack_pitch(4, 1, false, true);
        write_pattern(fixture, 0, 0, pattern);
        assert(ApplicationRuntimeTestAccess::save_pattern_as(fixture.app, Kind::acid_pattern, 0, 0, pattern_catalog(10), "HeldDelete", fake.current_time_us, false) == FatStatus::pending);
        fixture.run(FatStatus::saved);
        const auto catalog_lba = fixture.disk.file_sector(Kind::acid_pattern, 10, true);
        const auto catalog_record = fixture.disk.blocks[catalog_lba];
        const auto writes_before = fixture.disk.writes;

        assert(ApplicationRuntimeTestAccess::delete_pattern(fixture.app, Kind::acid_pattern, pattern_catalog(10), fake.current_time_us, false) == FatStatus::confirmation);
        assert(fixture.app.confirm_pattern_operation(true, fake.current_time_us) == FatStatus::pending);
        fixture.await([&] {
            const bool deleting = fixture.disk.command.identity != 0 &&
                                  fixture.disk.operation == fat32_test::Device::Command::write;
            if (deleting) fixture.disk.wait = true;
            return deleting;
        });
        assert(fixture.disk.writes == writes_before + 1u);
        ++fixture.disk.media.epoch;
        fixture.step();
        assert(fixture.app.musical_preset_status() == FatStatus::stale);
        fixture.disk.stale = true;
        fixture.disk.wait = false;
        fixture.step();
        fixture.disk.stale = false;
        fixture.await([&] { return ApplicationRuntimeTestAccess::media_status(fixture.app) == FatStatus::ready; });
        assert(fixture.disk.blocks[catalog_lba] == catalog_record);
        const auto source = source_status(fixture, 0, 0);
        assert(source.linked && source.catalog == pattern_catalog(10) && !source.media_current && source.dirty);
    }

    {
        LivePresetFixture fixture;
        fixture.disk.install(Kind::acid_pattern, 12, {}, true);
        auto pattern = working_pattern(fixture, 0, 0);
        pattern.pitch[0] = acid_pack_pitch(8, 2, true, false);
        write_pattern(fixture, 0, 0, pattern);
        assert(ApplicationRuntimeTestAccess::save_pattern_as(fixture.app, Kind::acid_pattern, 0, 0, pattern_catalog(12), "Performance", fake.current_time_us, false) ==
               FatStatus::pending);
        fixture.run(FatStatus::saved);
        const auto linked = source_status(fixture, 0, 0);
        assert(linked.linked && !linked.dirty);

        fixture.setting(0, SLATE_PARAMETER_LINEAR_MODE, SLATE_PARAMETER_LINEAR_MODE_ACID);
        PatternRevision launch{};
        assert(fixture.synthesis.acid_slot_revision(0, 1, launch));
        assert(fixture.app.save_preset(Kind::project, 0, {0, 1}) == FatStatus::pending);
        fixture.step();
        assert(fixture.app.musical_preset_status() == FatStatus::pending);
        assert(fixture.synthesis.queue_acid_slot(0, launch));
        fixture.run(FatStatus::busy);
        auto source = source_status(fixture, 0, 0);
        assert(source.linked && source.catalog == pattern_catalog(12) && !source.dirty);
        pattern = working_pattern(fixture, 0, 0);
        pattern.pitch[1] = acid_pack_pitch(1, 3, false, true);
        write_pattern(fixture, 0, 0, pattern);
        source = source_status(fixture, 0, 0);
        assert(source.linked && source.catalog == pattern_catalog(12) && source.dirty);

        fixture.disk.fail_write = fixture.disk.writes + 1u;
        assert(fixture.app.save_preset(Kind::project, 0, {0, 1}) == FatStatus::pending);
        fixture.run(FatStatus::write_fail);
        source = source_status(fixture, 0, 0);
        assert(source.linked && source.catalog == pattern_catalog(12) && source.dirty);

        fixture.disk.fail_write = 0;
        assert(fixture.app.save_preset(Kind::project, 0, {0, 1}) == FatStatus::pending);
        fixture.run(FatStatus::saved);
        assert(!source_status(fixture, 0, 0).linked);
    }
}

SLATE_TEST(acid_panel_edits_and_library_actions) {
    using namespace slate;
    static_assert(SLATE_DISPLAY_COLUMNS == 20, "ACID panel tests use the fixed display width");
    constexpr uint8_t feedback_row_index = SLATE_DISPLAY_ROWS - 2u;
    constexpr uint8_t help_row_index = SLATE_DISPLAY_ROWS - 1u;
    constexpr uint8_t encoder_value_columns = SLATE_PARAMETER_PANEL_VALUE_COLUMNS;
    struct PatternPanelFixture {
        PatternPanelRequest request{};
        PatternPanelStatus status{};
        FatStatus result{FatStatus::pending};
        preset::Kind status_kind{};
        uint8_t status_timbre{UINT8_MAX};
        uint8_t status_resident_slot{UINT8_MAX};
    } pattern_fixture;
    SynthesisRuntime runtime{};
    assert(runtime.initialize());
    slate_parameter_value setting{};
    setting.discrete = SLATE_PARAMETER_LINEAR_MODE_ACID;
    assert(runtime.set_linear_setting(0, SLATE_PARAMETER_LINEAR_MODE, setting));
    SoundPanel panel;
    ApplicationStatus display{};
    PanelConfig config{};
    config.context = &pattern_fixture;
    config.pattern_action = +[](void* context, const PatternPanelRequest& request, uint32_t) {
        auto& fixture = *static_cast<PatternPanelFixture*>(context);
        fixture.request = request;
        return fixture.result;
    };
    config.pattern_status = +[](void* context, preset::Kind kind, uint8_t timbre, uint8_t resident_slot,
                                PatternPanelStatus& status) {
        auto& fixture = *static_cast<PatternPanelFixture*>(context);
        fixture.status_kind = kind;
        fixture.status_timbre = timbre;
        fixture.status_resident_slot = resident_slot;
        status = fixture.status;
        return true;
    };
    const auto press = [&](uint8_t control) {
        const auto result = panel.accept({fake.current_time_us++, SLATE_PANEL_BUTTON_EDGE, control,
                                          SLATE_PANEL_PRESSED, 0}, runtime, {}, config);
        assert(result == PanelAction::redraw || result == PanelAction::none);
        return result;
    };
    const auto release = [&](uint8_t control) {
        const auto result = panel.accept({fake.current_time_us++, SLATE_PANEL_BUTTON_EDGE, control,
                                          SLATE_PANEL_RELEASED, 0}, runtime, {}, config);
        assert(result == PanelAction::redraw || result == PanelAction::none);
        return result;
    };
    const auto turn = [&](uint8_t encoder, int8_t delta) {
        const auto result = panel.accept({fake.current_time_us++, SLATE_PANEL_ENCODER_DELTA, encoder, delta, 0},
                                         runtime, {}, config);
        assert(result == PanelAction::redraw || result == PanelAction::none);
        return result;
    };
    const auto render = [&] { panel.render(display, runtime, config); };
    const auto exact_row = [&](uint8_t row, const char* text) {
        render();
        char expected[SLATE_DISPLAY_COLUMNS]{};
        const auto length = std::strlen(text);
        assert(length <= SLATE_DISPLAY_COLUMNS);
        std::memset(expected, ' ', sizeof(expected));
        std::memcpy(expected, text, length);
        if (std::memcmp(display.cells + row * SLATE_DISPLAY_COLUMNS, expected, sizeof(expected)) != 0)
            std::fprintf(stderr, "LCD row %u expected [%.*s], got [%.*s]\n", row, static_cast<int>(sizeof(expected)),
                         expected, static_cast<int>(sizeof(expected)), display.cells + row * SLATE_DISPLAY_COLUMNS);
        assert(std::memcmp(display.cells + row * SLATE_DISPLAY_COLUMNS, expected, sizeof(expected)) == 0);
    };
    const auto exact_midi_row = [&](uint8_t row, const char* text) {
        render();
        panel.render_program_change(display, runtime);
        char expected[SLATE_DISPLAY_COLUMNS]{};
        const auto length = std::strlen(text);
        assert(length <= SLATE_DISPLAY_COLUMNS);
        std::memset(expected, ' ', sizeof(expected));
        std::memcpy(expected, text, length);
        if (std::memcmp(display.cells + row * SLATE_DISPLAY_COLUMNS, expected, sizeof(expected)) != 0)
            std::fprintf(stderr, "MIDI LCD row %u expected [%.*s], got [%.*s]\n", row,
                         static_cast<int>(sizeof(expected)), expected,
                         static_cast<int>(sizeof(expected)), display.cells + row * SLATE_DISPLAY_COLUMNS);
        assert(std::memcmp(display.cells + row * SLATE_DISPLAY_COLUMNS, expected, sizeof(expected)) == 0);
    };
    const auto field_value = [&](uint8_t encoder) {
        render();
        const auto column = static_cast<uint8_t>((encoder + 1u) * encoder_value_columns - 1u);
        return display.cells[feedback_row_index * SLATE_DISPLAY_COLUMNS + column];
    };
    const auto exact_field = [&](uint8_t encoder, const char* text) {
        render();
        char expected[encoder_value_columns]{};
        assert(std::strlen(text) == sizeof(expected));
        std::memcpy(expected, text, sizeof(expected));
        const auto start = feedback_row_index * SLATE_DISPLAY_COLUMNS + encoder * encoder_value_columns;
        assert(std::memcmp(display.cells + start, expected, sizeof(expected)) == 0);
    };
    const auto pitch_note = [&](uint8_t slot, uint8_t position) {
        const auto* resident = runtime.acid_resident(0);
        assert(resident != nullptr);
        return static_cast<uint8_t>(resident->payloads[slot].pitch[position] & acid_pitch_note_mask);
    };

    assert(runtime.acid_resident(0)->editor.valid);
    press(SLATE_CONTROL_SEQ);
    assert(panel.show_performance());

    slate_parameter_value trigger{};
    turn(1, 1);
    assert(runtime.sequencer().read_setting(0, SLATE_PARAMETER_SEQUENCER_TRIGGER, trigger));
    assert(trigger.discrete == SLATE_PARAMETER_SEQUENCER_TRIGGER_EUCLIDEAN);
    turn(1, 1);
    assert(runtime.sequencer().read_setting(0, SLATE_PARAMETER_SEQUENCER_TRIGGER, trigger));
    assert(trigger.discrete == SLATE_PARAMETER_SEQUENCER_TRIGGER_CLOCK);
    turn(1, -1);
    assert(runtime.sequencer().read_setting(0, SLATE_PARAMETER_SEQUENCER_TRIGGER, trigger));
    assert(trigger.discrete == SLATE_PARAMETER_SEQUENCER_TRIGGER_EUCLIDEAN);
    turn(1, -1);
    assert(runtime.sequencer().read_setting(0, SLATE_PARAMETER_SEQUENCER_TRIGGER, trigger));
    assert(trigger.discrete == SLATE_PARAMETER_SEQUENCER_TRIGGER_CLOCK);

    turn(0, -1);
    assert(runtime.sequencer().read_setting(0, SLATE_PARAMETER_LINEAR_MODE, setting));
    assert(setting.discrete == SLATE_PARAMETER_LINEAR_MODE_EUCLIDEAN_DIRECT);
    turn(0, 1);
    assert(runtime.sequencer().read_setting(0, SLATE_PARAMETER_LINEAR_MODE, setting));
    assert(setting.discrete == SLATE_PARAMETER_LINEAR_MODE_ACID);

    setting.discrete = SLATE_PARAMETER_LINEAR_MODE_LINEAR;
    assert(runtime.set_linear_setting(1, SLATE_PARAMETER_LINEAR_MODE, setting));
    assert(runtime.capture_action(1, CaptureAction::arm));
    assert(runtime.capture_action(1, CaptureAction::rest));

    press(SLATE_CONTROL_SEQ);
    press(SLATE_CONTROL_SEQ);
    press(SLATE_CONTROL_SEQ);
    assert(runtime.transport().state() == TransportState::stopped);
    exact_row(feedback_row_index, "01:--   48      STOP");
    press(SLATE_CONTROL_PUSH);
    assert(runtime.transport().state() == TransportState::stopped);
    assert(runtime.sequencer().capture_owner() == 1 && runtime.sequencer().draft_length() == 1);

    press(SLATE_CONTROL_MENU);
    press(SLATE_CONTROL_MENU);
    press(SLATE_CONTROL_PUSH);
    exact_row(help_row_index, "DROP B? PUSH/BACK");
    assert(runtime.transport().state() == TransportState::stopped);
    assert(runtime.sequencer().capture_owner() == 1 && runtime.sequencer().draft_length() == 1);
    press(SLATE_CONTROL_PUSH);
    assert(runtime.transport().running());
    assert(runtime.sequencer().capture_owner() == SequencerRuntime::no_capture_owner);

    press(SLATE_CONTROL_SEQ);
    press(SLATE_CONTROL_SEQ);
    exact_row(feedback_row_index, "01:--   48       RUN");
    press(SLATE_CONTROL_PUSH);
    assert(runtime.transport().running());

    press(SLATE_CONTROL_SEQ);
    turn(0, 1);
    assert(runtime.acid_resident(0)->editor.slot == 1);
    turn(0, -1);
    assert(runtime.acid_resident(0)->editor.slot == 0);
    press(SLATE_CONTROL_PUSH);
    assert(runtime.acid_resident(0)->queued.valid &&
           runtime.acid_resident(0)->queued.slot == 0);
    turn(3, 1);
    press(SLATE_CONTROL_PUSH);
    assert(runtime.acid_resident(0)->queued.valid &&
           runtime.acid_resident(0)->queued.slot == 0);
    turn(3, 1);
    press(SLATE_CONTROL_PUSH);
    assert(!runtime.acid_resident(0)->queued.valid);
    turn(3, 1);
    press(SLATE_CONTROL_PUSH);
    assert(runtime.acid_resident(0)->payloads[0].length == SLATE_PARAMETER_ACID_LENGTH_DEFAULT_A);

    press(SLATE_CONTROL_SEQ);
    const auto initial_length = runtime.acid_resident(0)->payloads[0].length;
    turn(0, 1);
    assert(runtime.acid_resident(0)->payloads[0].length == initial_length + 1u);
    press(SLATE_CONTROL_SEQ);
    assert(pattern_fixture.request.action == PatternPanelAction::preview &&
           pattern_fixture.request.catalog == pattern_catalog(1) && pattern_fixture.request.resident_slot == 0);
    press(SLATE_CONTROL_SEQ);
    exact_row(3, "V1/P01");
    assert(field_value(0) == '1');
    turn(0, 15);
    exact_row(3, "V1/P16");
    assert(field_value(0) == '6');
    turn(0, 1);
    exact_row(3, "V2/P01");
    assert(field_value(0) == '1');
    turn(0, 47);
    exact_row(3, "V4/P16");
    assert(field_value(0) == '6');
    turn(0, -63);
    exact_row(3, "V1/P01");
    assert(field_value(0) == '1');

    const auto initial_note = pitch_note(0, 0);
    turn(1, 1);
    assert(runtime.acid_resident(0)->pitch_draft.active);
    const auto drafted_pitch = runtime.acid_resident(0)->pitch_draft.value;
    turn(0, 1);
    assert(runtime.acid_resident(0)->pitch_draft.active &&
           runtime.acid_resident(0)->pitch_draft.value == drafted_pitch);
    exact_row(3, "DRAFT BACK=CANCEL");
    press(SLATE_CONTROL_MENU);
    assert(!runtime.acid_resident(0)->pitch_draft.active && pitch_note(0, 0) == initial_note);
    turn(1, 1);
    press(SLATE_CONTROL_PUSH);
    assert(!runtime.acid_resident(0)->pitch_draft.active &&
           pitch_note(0, 0) == static_cast<uint8_t>((initial_note + 1u) & acid_pitch_note_mask));
    exact_row(3, "V1/P02");
    turn(0, 62);
    exact_row(3, "V4/P16");
    const auto last_note = pitch_note(0, acid_pitch_position_capacity - 1u);
    turn(1, 1);
    press(SLATE_CONTROL_PUSH);
    assert(pitch_note(0, acid_pitch_position_capacity - 1u) != last_note);
    exact_row(3, "V1/P01");

    press(SLATE_CONTROL_SEQ);
    const auto initial_time = runtime.acid_resident(0)->payloads[0].timing[0];
    turn(1, 1);
    assert(runtime.acid_resident(0)->time_draft.active);
    exact_row(3, "DRAFT BACK=CANCEL");
    press(SLATE_CONTROL_MENU);
    assert(!runtime.acid_resident(0)->time_draft.active &&
           runtime.acid_resident(0)->payloads[0].timing[0] == initial_time);
    exact_row(3, "B1/P01");
    turn(1, 1);
    press(SLATE_CONTROL_PUSH);
    assert(!runtime.acid_resident(0)->time_draft.active &&
           runtime.acid_resident(0)->payloads[0].timing[0] == initial_time + 1u);
    exact_row(3, "B1/P02");
    assert(field_value(0) == '2');

    // Meter and Grid group timing positions into bars without changing the Pattern.
    const auto edit_pattern_field = [&](uint32_t parameter, int32_t choice) {
        const auto slot = runtime.acid_resident(0)->editor.slot;
        PatternRevision revision{};
        assert(runtime.acid_slot_revision(0, slot, revision));
        slate_parameter_value value{};
        value.discrete = choice;
        assert(runtime.edit_acid_pattern_field(0, revision, 0, parameter, value));
    };
    const auto length_before_meter = runtime.acid_resident(0)->payloads[0].length;
    edit_pattern_field(SLATE_PARAMETER_ACID_METER, SLATE_PARAMETER_ACID_METER_THREE_FOUR);
    exact_row(3, "B1/P02");            // 3/4 straight: 12 positions per bar
    turn(0, 10);
    exact_row(3, "B1/P12");
    assert(field_value(0) == '2');
    turn(0, 1);
    exact_row(3, "B2/P01");
    assert(field_value(0) == '1');
    edit_pattern_field(SLATE_PARAMETER_ACID_GRID, SLATE_PARAMETER_ACID_GRID_TRIPLET);
    exact_row(3, "B2/P04");            // 3/4 triplet: 9 positions per bar
    turn(0, 5);
    exact_row(3, "B2/P09");
    turn(0, 1);
    exact_row(3, "B3/P01");
    edit_pattern_field(SLATE_PARAMETER_ACID_METER, SLATE_PARAMETER_ACID_METER_FOUR_FOUR);
    exact_row(3, "B2/P07");            // 4/4 triplet: 12 positions per bar
    edit_pattern_field(SLATE_PARAMETER_ACID_GRID, SLATE_PARAMETER_ACID_GRID_STRAIGHT);
    exact_row(3, "B2/P03");            // 4/4 straight: 16 positions per bar
    assert(runtime.acid_resident(0)->payloads[0].length == length_before_meter);
    turn(0, -17);
    exact_row(3, "B1/P02");

    press(SLATE_CONTROL_SEQ);
    const auto initial_mods = runtime.acid_resident(0)->payloads[0].pitch[0];
    turn(1, 1);
    assert(runtime.acid_resident(0)->pitch_draft.active);
    exact_row(3, "DRAFT BACK=CANCEL");
    press(SLATE_CONTROL_MENU);
    assert(!runtime.acid_resident(0)->pitch_draft.active &&
           runtime.acid_resident(0)->payloads[0].pitch[0] == initial_mods);
    turn(1, 1);
    press(SLATE_CONTROL_PUSH);
    assert(turn(2, 1) == PanelAction::none && turn(3, 1) == PanelAction::none);
    assert(runtime.pending_controls(0) == nullptr);

    for (uint8_t page = 0; page < 7; ++page) press(SLATE_CONTROL_SEQ);
    assert(pattern_fixture.request.action == PatternPanelAction::preview);
    assert(pattern_fixture.request.catalog == pattern_catalog(1));
    pattern_fixture.status.preview = pattern_catalog(1);
    pattern_fixture.status.catalog = pattern_catalog(1);
    pattern_fixture.status.status = FatStatus::loaded;
    pattern_fixture.status.catalog_name = preset::PatternName{"PATTERN"};
    exact_row(help_row_index, "PATTERN NO SOURCE");
    assert(pattern_fixture.status_timbre == 0 && pattern_fixture.status_resident_slot == 0);

    pattern_fixture.status.linked = true;
    pattern_fixture.status.dirty = false;
    pattern_fixture.status.media_current = true;
    pattern_fixture.result = FatStatus::busy;
    press(SLATE_CONTROL_PUSH);
    assert(pattern_fixture.request.action == PatternPanelAction::load && !pattern_fixture.request.confirmed);
    exact_row(help_row_index, "BUSY; PUSH TO RETRY");
    pattern_fixture.result = FatStatus::pending;
    press(SLATE_CONTROL_PUSH);
    assert(pattern_fixture.request.action == PatternPanelAction::load && !pattern_fixture.request.confirmed);
    pattern_fixture.status.status = FatStatus::pending;
    exact_row(help_row_index, "LOADING");
    pattern_fixture.status.status = FatStatus::loaded;
    pattern_fixture.status.playback_active = true;
    exact_row(help_row_index, runtime.transport().running() ?
              "LOADED: PLAYBACK SET" : "READY: START TRANSP");
    pattern_fixture.status.playback_queued = true;
    exact_row(help_row_index, "LOADED: QUEUED");
    pattern_fixture.status.playback_queued = false;
    pattern_fixture.status.playback_active = false;
    exact_row(help_row_index, "PATTERN CLEAN MEDIA");
    pattern_fixture.status.playback_active = true;

    pattern_fixture.result = FatStatus::busy;
    press(SLATE_CONTROL_PUSH);
    assert(pattern_fixture.request.action == PatternPanelAction::load);
    exact_row(help_row_index, "BUSY; PUSH TO RETRY");
    pattern_fixture.result = FatStatus::pending;
    pattern_fixture.status.status = FatStatus::pending;
    press(SLATE_CONTROL_PUSH);
    exact_row(help_row_index, "LOADING");

    pattern_fixture.result = FatStatus::busy;
    turn(0, 1);
    assert(pattern_fixture.request.action == PatternPanelAction::preview &&
           pattern_fixture.request.catalog == pattern_catalog(2));
    exact_row(help_row_index, "BUSY; PUSH TO RETRY");
    assert(field_value(0) == '1');
    pattern_fixture.result = FatStatus::pending;
    turn(0, 1);
    assert(field_value(0) == '2');
    exact_row(help_row_index, "E1 SLOT");
    // E4 selects the bank and keeps the slot.
    exact_field(3, "  000");
    turn(3, 1);
    const preset::CatalogAddress next_bank{1, 2};
    assert(pattern_fixture.request.action == PatternPanelAction::preview &&
           pattern_fixture.request.catalog == next_bank);
    exact_field(3, "  001");
    turn(3, -1);
    assert(pattern_fixture.request.catalog == pattern_catalog(2));
    exact_field(3, "  000");
    pattern_fixture.status.preview = pattern_catalog(2);
    pattern_fixture.status.catalog = pattern_catalog(1);
    pattern_fixture.status.linked = true;
    pattern_fixture.status.dirty = false;
    pattern_fixture.status.media_current = true;
    exact_row(help_row_index, "PATTERN NO SOURCE");
    pattern_fixture.status.catalog = pattern_catalog(2);
    exact_row(help_row_index, "PATTERN CLEAN MEDIA");
    pattern_fixture.status.dirty = true;
    pattern_fixture.status.media_current = false;
    exact_row(help_row_index, "PATTERN DIRTY STALE");
    pattern_fixture.status.dirty = false;
    pattern_fixture.status.media_current = true;
    pattern_fixture.status.linked = false;
    pattern_fixture.status.catalog_name.text[0] = '\0';
    pattern_fixture.status.status = FatStatus::missing;
    exact_field(2, "EMPTY");
    exact_row(help_row_index, "NO SOURCE");
    pattern_fixture.status.status = FatStatus::damaged;
    exact_field(2, "  BAD");
    pattern_fixture.status.status = FatStatus::version;
    exact_field(2, " VERS");
    pattern_fixture.status.status = FatStatus::loaded;
    pattern_fixture.status.catalog_name = preset::PatternName{"PATTERN"};
    pattern_fixture.status.linked = true;

    turn(1, 1);
    pattern_fixture.result = FatStatus::confirmation;
    press(SLATE_CONTROL_PUSH);
    assert(pattern_fixture.request.action == PatternPanelAction::save && !pattern_fixture.request.confirmed);
    exact_row(help_row_index, "PUSH=OK MENU=CANCEL");
    press(SLATE_CONTROL_MENU);
    assert(pattern_fixture.request.action == PatternPanelAction::cancel);
    assert(panel.show_performance());
    pattern_fixture.result = FatStatus::confirmation;
    press(SLATE_CONTROL_PUSH);
    pattern_fixture.result = FatStatus::saved;
    press(SLATE_CONTROL_PUSH);
    assert(pattern_fixture.request.action == PatternPanelAction::save && pattern_fixture.request.confirmed &&
           pattern_fixture.request.catalog == pattern_catalog(2) && pattern_fixture.request.resident_slot == 0);
    turn(1, 1);
    exact_row(help_row_index, "Untitled");
    exact_field(1, "SAVE+");
    {
        // Entry from an empty name appends at the cursor.
        const auto saved_name = pattern_fixture.status.catalog_name;
        pattern_fixture.status.catalog_name.text[0] = 0;
        turn(1, 1);
        exact_field(1, "RENAM");
        exact_field(2, "    _");
        turn(2, 1);
        exact_field(2, "    !");
        exact_row(help_row_index, "!");
        turn(1, -1);
        pattern_fixture.status.catalog_name = saved_name;
    }
    press(SLATE_CONTROL_PERF);
    turn(0, 1);
    turn(2, 1);
    release(SLATE_CONTROL_PERF);
    press(SLATE_CONTROL_PUSH);
    assert(pattern_fixture.request.action == PatternPanelAction::save_as &&
           pattern_fixture.request.name[0] > ' ' &&
           pattern_fixture.request.name[preset::pattern_name_bytes] == '\0');

    press(SLATE_CONTROL_SEQ);
    press(SLATE_CONTROL_SEQ);
    press(SLATE_CONTROL_SEQ);
    press(SLATE_CONTROL_SEQ);
    assert(runtime.sequencer().acid_mode(0));
    exact_row(0, "A SEQ MODE      1/10");
    turn(0, -1);
    assert(runtime.sequencer().euclidean_direct_mode(0));
    exact_row(0, "A SEQ MODE       1/8");

    // The LINEAR LIBRARY page addresses LINEAR records, and a confirmation the job asks for after PUSH is
    // confirmed by the next PUSH.
    turn(0, -1);
    assert(runtime.sequencer().linear_mode(0));
    for (uint8_t page = 0; page < SLATE_PARAMETER_PAGE_COUNT; ++page) {
        render();
        if (std::memcmp(display.cells, "A SEQ LIBRARY", sizeof("A SEQ LIBRARY") - 1) == 0) break;
        press(SLATE_CONTROL_SEQ);
    }
    exact_row(0, "A SEQ LIBRARY  10/10");
    assert(pattern_fixture.request.kind == preset::Kind::linear_pattern &&
           pattern_fixture.request.action == PatternPanelAction::preview && pattern_fixture.status_kind == preset::Kind::linear_pattern);
    pattern_fixture.result = FatStatus::pending;
    press(SLATE_CONTROL_PUSH);
    assert(pattern_fixture.request.kind == preset::Kind::linear_pattern &&
           pattern_fixture.request.action == PatternPanelAction::load && !pattern_fixture.request.confirmed &&
           pattern_fixture.request.resident_slot == 0);
    pattern_fixture.status.preview = pattern_fixture.request.catalog;
    pattern_fixture.status.status = FatStatus::confirmation;
    exact_row(help_row_index, "PUSH=OK MENU=CANCEL");
    pattern_fixture.result = FatStatus::loaded;
    press(SLATE_CONTROL_PUSH);
    assert(pattern_fixture.request.kind == preset::Kind::linear_pattern &&
           pattern_fixture.request.action == PatternPanelAction::load && pattern_fixture.request.confirmed);
    pattern_fixture.status.status = FatStatus::loaded;
    pattern_fixture.status.catalog = pattern_fixture.request.catalog;
    pattern_fixture.status.linked = true;
    pattern_fixture.status.dirty = false;
    pattern_fixture.status.media_current = true;
    pattern_fixture.status.playback_active = true;
    slate_parameter_value linear_trigger{};
    assert(runtime.sequencer().read_setting(0, SLATE_PARAMETER_SEQUENCER_TRIGGER, linear_trigger));
    exact_row(help_row_index, runtime.transport().running() ?
        (linear_trigger.discrete == SLATE_PARAMETER_SEQUENCER_TRIGGER_NOTE ?
             "LOADED: CHECK TRIG" : "LOADED: PLAYBACK SET") : "READY: START TRANSP");
    pattern_fixture.status.playback_queued = true;
    exact_row(help_row_index, "LOADED: QUEUED");
    pattern_fixture.status.playback_queued = false;
    turn(1, 8);
    exact_field(1, " WORK");
    pattern_fixture.result = FatStatus::ready;
    press(SLATE_CONTROL_PUSH);
    assert(pattern_fixture.request.kind == preset::Kind::linear_pattern &&
           pattern_fixture.request.action == PatternPanelAction::working && pattern_fixture.request.timbre == 0);

    // EUCLIDEAN DIRECT shows E-LIB after EUCLID; it addresses Euclidean records.
    pattern_fixture.status = {};
    press(SLATE_CONTROL_SEQ);
    for (uint8_t page = 0; page < SLATE_PARAMETER_PAGE_COUNT; ++page) {
        render();
        if (std::memcmp(display.cells, "A SEQ MODE", sizeof("A SEQ MODE") - 1) == 0) break;
        press(SLATE_CONTROL_SEQ);
    }
    turn(0, 1);
    assert(runtime.sequencer().euclidean_direct_mode(0));
    for (uint8_t page = 0; page < SLATE_PARAMETER_PAGE_COUNT; ++page) {
        render();
        if (std::memcmp(display.cells, "A SEQ E-LIB", sizeof("A SEQ E-LIB") - 1) == 0) break;
        press(SLATE_CONTROL_SEQ);
    }
    exact_row(0, "A SEQ E-LIB      8/8");
    assert(pattern_fixture.request.kind == preset::Kind::euclidean_pattern &&
           pattern_fixture.request.action == PatternPanelAction::preview);
    pattern_fixture.result = FatStatus::loaded;
    press(SLATE_CONTROL_PUSH);
    assert(pattern_fixture.request.kind == preset::Kind::euclidean_pattern &&
           pattern_fixture.request.action == PatternPanelAction::load && pattern_fixture.request.resident_slot == 0);
    pattern_fixture.status.preview = pattern_fixture.request.catalog;
    pattern_fixture.status.catalog = pattern_fixture.request.catalog;
    pattern_fixture.status.status = FatStatus::loaded;
    pattern_fixture.status.linked = true;
    pattern_fixture.status.dirty = false;
    pattern_fixture.status.media_current = true;
    pattern_fixture.status.playback_active = true;
    exact_row(help_row_index, runtime.transport().running() ?
              "LOADED: PLAYBACK SET" : "READY: START TRANSP");
    pattern_fixture.status.playback_queued = true;
    exact_row(help_row_index, "LOADED: QUEUED");

    auto& midi_feedback = panel;
    slate_parameter_value mode{};
    mode.discrete = SLATE_PARAMETER_LINEAR_MODE_EUCLIDEAN_DIRECT;
    assert(runtime.set_linear_setting(0, SLATE_PARAMETER_LINEAR_MODE, mode));
    assert(runtime.set_linear_setting(1, SLATE_PARAMETER_LINEAR_MODE, mode));
    midi_feedback.report_program_change(FatStatus::loaded, preset::Kind::linear_pattern, 1,
                                       static_cast<uint8_t>(timbre_bit(0) | timbre_bit(1)));
    exact_midi_row(feedback_row_index, "CHECK SEQ MODE");
    mode.discrete = SLATE_PARAMETER_LINEAR_MODE_LINEAR;
    assert(runtime.set_linear_setting(1, SLATE_PARAMETER_LINEAR_MODE, mode));
    exact_midi_row(feedback_row_index, "PATTERN SELECTED");
    assert(runtime.set_linear_setting(0, SLATE_PARAMETER_LINEAR_MODE, mode));
    mode.discrete = SLATE_PARAMETER_SEQUENCER_TRIGGER_NOTE;
    assert(runtime.set_linear_setting(0, SLATE_PARAMETER_SEQUENCER_TRIGGER, mode));
    exact_midi_row(feedback_row_index, "LINEAR: NOTE TRIG");
    runtime.command_transport(TransportCommand::stop);
    exact_midi_row(feedback_row_index, "START TRANSPORT");
    (void)midi_feedback.clear_program_result();
}

// Layer solo is volatile and ends when a recall replaces the timbre's sound.
SLATE_TEST(kick_solo_recall) {
    LivePresetFixture f;
    auto& kernel = KernelStateProbe::kernel(f.synthesis);
    assert(select_engine(f.synthesis, 0, discrete(engine_choice(EngineId::kick)), true) == ControlStageStatus::staged);
    render_application_audio(f.app);
    assert(kernel.bound_engine(0) == EngineId::kick);
    f.start_save(Kind::program, 0, 1);
    f.run(FatStatus::saved);
    kernel.cycle_solo_layer(0);
    kernel.cycle_solo_layer(1);
    assert(kernel.solo_layer(0) == 1);
    f.start_load(Kind::program, 0, 1);
    f.run(FatStatus::loaded);
    assert(kernel.bound_engine(0) == EngineId::kick && kernel.solo_layer(0) == 0);

    kernel.cycle_solo_layer(0);
    f.start_save(Kind::project, 0, 1);
    f.run(FatStatus::saved);
    assert(kernel.solo_layer(0) == 1);
    f.start_load(Kind::project, 0, 1);
    f.run(FatStatus::loaded);
    assert(kernel.solo_layer(0) == 0);

    // Auditioning a Program and cancelling back to the original sound both clear solo.
    auto& panel = ApplicationRuntimeTestAccess::panel(f.app);
    PanelConfig config{};
    config.operation = &ApplicationRuntimeTestAccess::operation(f.app);
    auto press = [&](uint8_t control) {
        panel.accept({0, SLATE_PANEL_BUTTON_EDGE, control, SLATE_PANEL_PRESSED, 0}, f.synthesis, {}, config);
    };
    auto turn = [&](uint8_t control, int8_t delta) {
        panel.accept({0, SLATE_PANEL_ENCODER_DELTA, control, delta, 0}, f.synthesis, {}, config);
    };
    auto shows = [&](const char* text) {
        ApplicationStatus display{};
        panel.render(display, f.synthesis, config);
        return std::strncmp(display.cells + 3 * SLATE_DISPLAY_COLUMNS, text, std::strlen(text)) == 0;
    };
    kernel.cycle_solo_layer(0);
    assert(kernel.solo_layer(0) == 1);
    press(SLATE_CONTROL_MENU);
    turn(0, 3);
    press(SLATE_CONTROL_PUSH);
    turn(2, -1);
    f.await([&] {
        render_application_audio(f.app);
        return shows("PUSH Keep");
    });
    assert(kernel.bound_engine(0) == EngineId::kick && kernel.solo_layer(0) == 0);
    kernel.cycle_solo_layer(0);
    assert(kernel.solo_layer(0) == 1);
    press(SLATE_CONTROL_MENU);
    f.await([&] {
        render_application_audio(f.app);
        return !panel.auditioning(&ApplicationRuntimeTestAccess::operation(f.app)) &&
               f.app.musical_preset_status() == FatStatus::ready;
    });
    assert(kernel.bound_engine(0) == EngineId::kick && kernel.solo_layer(0) == 0);
}
}  // namespace
