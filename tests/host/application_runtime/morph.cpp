/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "application_runtime/support.h"

namespace {
SLATE_TEST(preset_morph_e2e_panel_midi_sysex_and_persistence) {
    LivePresetFixture f;
    auto& app = f.app;
    auto& synthesis = f.synthesis;
    auto& disk = f.disk;

    constexpr auto cutoff = SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF;
    constexpr auto resonance = SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_RESONANCE;
    const auto active_cutoff = [&] {
        const auto* v = control_parameter(synthesis.active_controls(0)->view(), cutoff);
        assert(v != nullptr);
        return v->continuous;
    };
    const auto authored_cutoff = [&] {
        slate_parameter_value v{};
        assert(Access::morph(app).read_authored_parameter(0, cutoff, v));
        return v.continuous;
    };

    const auto save = [&](Kind kind, uint8_t timbre, uint16_t slot) {
        f.start_save(kind, timbre, slot);
        f.run(FatStatus::saved);
    };
    const auto load = [&](Kind kind, uint8_t timbre, uint16_t slot) {
        f.start_load(kind, timbre, slot);
        f.run(FatStatus::loaded);
    };

    // Build Sub A (low cutoff) in slot 1, Sub B (high cutoff) in slot 2, Acid C in slot 3.
    f.edit(0, cutoff, 0.20f);
    f.edit(0, resonance, 0.25f);
    save(Kind::program, 0, 1);
    float a_cutoff = active_cutoff();
    assert(std::fabs(a_cutoff - 0.20f) < 1e-3f);

    f.edit(0, cutoff, 0.90f);
    f.edit(0, resonance, 0.65f);
    save(Kind::program, 0, 2);
    const float b_cutoff = active_cutoff();
    assert(std::fabs(b_cutoff - 0.90f) < 1e-3f);

    assert(select_engine(synthesis, 0, discrete(engine_choice(EngineId::acid)), true) == ControlStageStatus::staged);
    render_application_audio(app);
    f.edit(0, cutoff, 0.50f);
    save(Kind::program, 0, 3);

    // Load A back into slot 1, save Project 1 clean baseline.
    load(Kind::program, 0, 1);
    assert(synthesis.bound_engine(0) == EngineId::subtractive);
    assert(std::fabs(active_cutoff() - a_cutoff) < 1e-2f);
    save(Kind::project, 0, 1);
    assert(!app.musical_preset_dirty(Kind::program, 0) && !app.musical_preset_dirty(Kind::project));

    // Panel PERF MORPH: navigate to MORPH, open LOAD B browser, load slot 2 without moving A's address.
    PresetPanel panel{app};
    for (int p = 0; p < 6 && !panel.starts_with(0, "PERF MORPH"); ++p) panel.press(SLATE_CONTROL_PERF);
    assert(panel.starts_with(0, "PERF MORPH"));
    // E2 opens the B browser; E3 clears B; E3 without B is rejected.
    assert(panel.shows(3, "E2:LOAD B"));
    panel.turn(2, 1);
    assert(panel.starts_with(0, "PERF MORPH") && panel.contains("!"));
    panel.turn(1, 1);
    assert(panel.starts_with(0, "MORPH B A"));
    panel.turn(1, 1);
    f.await([&] { return panel.shows(3, "E3:SAME E4:ALL") && !panel.shows(2, "Searching bank"); });
    panel.press(SLATE_CONTROL_PUSH);
    f.await([&] { return panel.starts_with(0, "PERF MORPH"); });
    assert(Access::morph(app).state(0) == MorphState::active);
    assert(Access::program_address(app, 0).slot == 1);
    assert(Access::morph(app).b_address(0).slot == 2);
    assert(panel.starts_with(3, "B:") && !panel.shows(3, "E2:LOAD B"));
    // E3 only arms clearing B; any other control cancels the arm.
    panel.turn(2, 1);
    assert(panel.shows(3, "PUSH:CLEAR B") && Access::morph(app).state(0) == MorphState::active);
    panel.turn(3, 1);
    assert(panel.starts_with(3, "B:") && Access::morph(app).state(0) == MorphState::active);
    assert(!app.musical_preset_dirty(Kind::program, 0) && app.musical_preset_dirty(Kind::project));

    const auto open_filter = [&] {
        Access::panel_event(app, {fake.current_time_us, SLATE_PANEL_BUTTON_EDGE, SLATE_CONTROL_PERF, SLATE_PANEL_PRESSED, 0});
        panel.press(SLATE_CONTROL_SOUND);
        Access::panel_event(app, {fake.current_time_us, SLATE_PANEL_BUTTON_EDGE, SLATE_CONTROL_PERF, SLATE_PANEL_RELEASED, 0});
    };
    const auto open_morph = [&] {
        for (int p = 0; p < 6 && !panel.starts_with(0, "PERF MORPH"); ++p)
            panel.press(SLATE_CONTROL_PERF);
        assert(panel.starts_with(0, "PERF MORPH"));
    };
    auto& morph = Access::morph(app);
    assert(morph.target(0) == 0.0f && morph.published(0) == 0.0f);
    open_filter();
    panel.turn(0, 4);
    assert(authored_cutoff() > a_cutoff && !panel.contains("!"));
    render_application_audio(app);
    assert(active_cutoff() == authored_cutoff());
    assert(app.musical_preset_dirty(Kind::program, 0));

    const float first_edit = active_cutoff();
    panel.turn(0, 4);
    a_cutoff = authored_cutoff();
    assert(a_cutoff > first_edit);
    const auto morph_cc = slate_parameters[SLATE_PARAMETER_MORPH_AMOUNT].cc[0];
    feed_application_control(app, SLATE_MIDI_DIN, SLATE_MIDI_CHANNEL_1_INDEX, morph_cc, 64);
    drain_application_edits(app);
    f.await([&] {
        render_application_audio(app);
        return !synthesis.sound_busy(0) && morph.published(0) > 0.4f;
    });
    assert(authored_cutoff() == a_cutoff && active_cutoff() > a_cutoff && active_cutoff() < b_cutoff);
    {
        // Saving while morphing writes the blend at the authored amount to the chosen slot; A, B, the amount
        // and A's Program address stay as they were.
        auto& edit_morph = Access::edit_morph(app);
        const auto address = Access::program_address(app, 0);
        const float target = edit_morph.target(0);
        slate_parameter_value expected[SLATE_ENGINE_PARAMETER_MAX_COUNT]{};
        assert(edit_morph.blend_at_target(0, expected));
        const auto* sub_layout = generated_parameter_layout_for_engine(EngineId::subtractive);
        const float blended = expected[sub_layout->local_indices[cutoff]].continuous;
        assert(blended > a_cutoff && blended < b_cutoff);
        save(Kind::program, 0, 4);
        assert(Access::program_address(app, 0) == address && authored_cutoff() == a_cutoff);
        assert(edit_morph.target(0) == target && edit_morph.b_loaded(0));
        load(Kind::program, 1, 4);
        assert(f.sound(1, cutoff) == blended);
    }
    panel.turn(0, 2);
    assert(authored_cutoff() > a_cutoff);
    a_cutoff = authored_cutoff();
    feed_application_control(app, SLATE_MIDI_DIN, SLATE_MIDI_CHANNEL_1_INDEX, morph_cc, 0);
    drain_application_edits(app);
    f.await([&] {
        render_application_audio(app);
        return !synthesis.sound_busy(0) && morph.published(0) == 0.0f;
    });
    assert(active_cutoff() == a_cutoff && authored_cutoff() == a_cutoff);
    // With B loaded, a Program save writes the morph result as a new Program and leaves A's unsaved state.
    save(Kind::program, 0, 1);
    assert(app.musical_preset_dirty(Kind::program, 0));
    open_morph();

    // Turn E1 (MRPH) clockwise -> blends audio while authored_a stays A and Program A's state is unchanged.
    for (int i = 0; i < 10; ++i) panel.turn(0, 1);
    for (int i = 0; i < 20; ++i) {
        f.step();
        render_application_audio(app);
    }
    assert(Access::morph(app).target(0) > 0.0f);
    assert(active_cutoff() > a_cutoff && active_cutoff() < b_cutoff);
    assert(std::fabs(authored_cutoff() - a_cutoff) < 1e-2f);
    assert(app.musical_preset_dirty(Kind::program, 0) && app.musical_preset_dirty(Kind::project));

    // CC 106 = 127 reaches B; 14-bit NRPN 8192 reaches ~0.5 midpoint.
    feed_application_control(app, SLATE_MIDI_DIN, SLATE_MIDI_CHANNEL_1_INDEX, morph_cc, 127);
    drain_application_edits(app);
    f.await([&] {
        render_application_audio(app);
        return !synthesis.sound_busy(0) && Access::morph(app).published(0) == 1.0f;
    });
    assert(std::fabs(active_cutoff() - b_cutoff) < 1e-1f);
    assert(std::fabs(authored_cutoff() - a_cutoff) < 1e-2f);

    // At full B, editing A changes only the value heard on return to zero.
    open_filter();
    panel.turn(0, 3);
    const float edited_at_b = authored_cutoff();
    assert(edited_at_b > a_cutoff);
    f.await([&] {
        render_application_audio(app);
        return !morph.plan_pending(0) && !synthesis.sound_busy(0) && !morph.staging_active(0);
    });
    assert(active_cutoff() == b_cutoff);
    feed_application_control(app, SLATE_MIDI_DIN, SLATE_MIDI_CHANNEL_1_INDEX, morph_cc, 0);
    drain_application_edits(app);
    f.await([&] {
        render_application_audio(app);
        return !synthesis.sound_busy(0) && morph.published(0) == 0.0f;
    });
    assert(active_cutoff() == edited_at_b && authored_cutoff() == edited_at_b);

    // Replacing A suspends B only for an incompatible engine.
    load(Kind::program, 0, 3);
    assert(morph.state(0) == MorphState::engine_mismatch && morph.b_address(0).slot == 2);
    load(Kind::program, 0, 1);
    assert(morph.state(0) == MorphState::active && morph.b_address(0).slot == 2);
    assert(active_cutoff() == a_cutoff && authored_cutoff() == a_cutoff);
    open_morph();

    send_application_nrpn(app, SLATE_MIDI_USB, SLATE_MIDI_CHANNEL_1_INDEX,
                          SLATE_PARAMETER_MORPH_AMOUNT_NRPN_ADDRESS, 8192,
                          SLATE_PARAMETER_MIDI_FINE_VALUE_BITS);
    drain_application_edits(app);
    f.await([&] {
        render_application_audio(app);
        return !synthesis.sound_busy(0) && std::fabs(Access::morph(app).published(0) - 0.5f) < 0.01f;
    });
    assert(active_cutoff() > a_cutoff + 0.10f && active_cutoff() < b_cutoff - 0.10f);

    // Save Project 1 with morph B + m, clear B, reload Project 1 -> B and m restore cleanly.
    save(Kind::project, 0, 1);
    assert(!app.musical_preset_dirty(Kind::project));
    panel.turn(2, 1);
    panel.press(SLATE_CONTROL_PUSH);
    f.await([&] {
        render_application_audio(app);
        return Access::morph(app).state(0) == MorphState::unloaded && std::fabs(active_cutoff() - a_cutoff) < 1e-1f;
    });
    assert(app.musical_preset_dirty(Kind::project));

    load(Kind::project, 0, 1);
    f.await([&] {
        render_application_audio(app);
        return Access::morph(app).state(0) == MorphState::active && !synthesis.sound_busy(0) &&
               std::fabs(Access::morph(app).published(0) - Access::morph(app).target(0)) < 0.01f;
    });
    assert(active_cutoff() > a_cutoff + 0.10f && active_cutoff() < b_cutoff - 0.10f);

    // Auditioning slot 3 (Acid) bypasses morph cleanly and cancelling restores Sub A + B morph.
    panel.open("Program");
    panel.turn(1, 2);
    panel.turn(2, -1);
    f.await([&] {
        render_application_audio(app);
        return panel.shows(3, "PUSH Keep  BACK Undo") && synthesis.bound_engine(0) == EngineId::acid;
    });
    assert(Access::morph(app).audition_bypassed(0));
    panel.press(SLATE_CONTROL_MENU);
    f.await([&] {
        render_application_audio(app);
        return synthesis.bound_engine(0) == EngineId::subtractive && !Access::morph(app).audition_bypassed(0) &&
               !synthesis.sound_busy(0) && Access::morph(app).published(0) > 0.4f;
    });
    assert(active_cutoff() > a_cutoff + 0.10f && active_cutoff() < b_cutoff - 0.10f);

    // Public SysEx: live_status morph fields, parameter_read(morph.amount & authored_a), morph_load_b mismatch, clear.
    const auto status_of = [](const std::vector<uint8_t>& r) { return static_cast<Status>(r.at(0)); };
    const auto append_le32 = [](std::vector<uint8_t>& b, uint32_t v) {
        for (uint8_t i = 0; i < 4; ++i, v >>= 8) b.push_back(static_cast<uint8_t>(v));
    };
    const auto step_all = [&] {
        f.step();
        Access::refill_audio(app);
        Access::service_midi_input(app);
        Access::service_public(app);
        Access::service_tx(app);
        render_application_audio(app);
    };
    const auto send_once = [&](Message msg, const std::vector<uint8_t>& body) {
        fake.din_output.clear();
        fake.usb_output.clear();
        feed_public_wire(app, SLATE_MIDI_USB, public_request(msg, body), SLATE_MIDI_USB_CABLE_EDITOR);
        for (int i = 0; i < 400; ++i) {
            step_all();
            const auto wire = response(SLATE_MIDI_USB);
            if (!wire.empty() && wire.back() == 0xf7) break;
        }
        return decode_public_reply(SLATE_MIDI_USB);
    };
    const auto poll_op = [&](Message msg, const std::vector<uint8_t>& body) {
        for (int attempt = 0; attempt < 2000; ++attempt) {
            const auto reply = send_once(msg, body);
            if (status_of(reply) != Status::busy) return reply;
            for (int k = 0; k < 10; ++k) step_all();
        }
        assert(false && "morph sysex op timed out");
        return std::vector<uint8_t>{};
    };

    const auto id_r = send_once({1, 0, Command::identify, Target::device}, {});
    assert(status_of(id_r) == Status::ok && id_r.size() >= 1u + sizeof(uint32_t));
    const auto ls_r = send_once({2, 0, Command::live_status, Target::device}, {});
    assert(status_of(ls_r) == Status::ok && ls_r.size() == 1u + live_status_reply_bytes);
    const uint32_t sess = slate::le32(ls_r.data() + 1 + live_status_header_session_generation_offset);
    const uint32_t media_epoch = slate::le32(ls_r.data() + 1 + live_status_header_media_epoch_offset);
    const uint8_t active_project = ls_r.data()[1 + live_status_header_active_project_offset];
    const uint8_t* t0 = ls_r.data() + 1 + live_status_reply_timbre_offset;
    assert(t0[live_status_timbre_morph_bank_offset] == 0 &&
           t0[live_status_timbre_morph_slot_offset] == 2 &&
           t0[live_status_timbre_morph_state_offset] == morph_state_active);

    // Parameter read of cutoff returns authored_a, not blended snapshot.
    std::vector<uint8_t> rd_cut{static_cast<uint8_t>(SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF_NRPN_ADDRESS & 0xff),
                                static_cast<uint8_t>(SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF_NRPN_ADDRESS >> 8)};
    const auto rd_r = send_once({3, 0, Command::parameter_read, Target::a}, rd_cut);
    assert(status_of(rd_r) == Status::ok);
    slate_parameter_value decoded_cut{};
    assert(preset::decode_scalar(cutoff, preset::ScalarCodec::float32,
                                 rd_r.data() + 1 + parameter_read_reply_entries_offset + scalar_record_value_offset,
                                 rd_r[1 + parameter_read_reply_entries_offset + scalar_record_length_offset],
                                 decoded_cut));
    assert(std::fabs(decoded_cut.continuous - a_cutoff) < 1e-2f);

    // Load mismatched slot 3 via SysEx -> ENGINE MISMATCH (2).
    uint16_t mut_tx = 1;
    uint16_t read_tx = 10;
    const auto prog_body = [&](ProgramAction act, uint8_t slot) {
        std::vector<uint8_t> b;
        append_le32(b, sess);
        b.push_back(library_program_kind);
        b.push_back(static_cast<uint8_t>(act));
        b.push_back(active_project);
        append_le32(b, media_epoch);
        b.push_back(0);
        b.push_back(slot);
        append_le32(b, 0);
        append_le32(b, 0);
        return b;
    };
    const auto mis_r = poll_op({mut_tx++, 0, Command::library_action, Target::a}, prog_body(ProgramAction::morph_load_b, 3));
    assert(status_of(mis_r) == Status::ok);
    const auto ls_mis = send_once({read_tx++, 0, Command::live_status, Target::device}, {});
    assert(ls_mis.data()[1 + live_status_reply_timbre_offset + live_status_timbre_morph_state_offset] ==
           morph_state_engine_mismatch);

    // Reload matching slot 2 via SysEx -> Clear B.
    assert(status_of(poll_op({mut_tx++, 0, Command::library_action, Target::a}, prog_body(ProgramAction::morph_load_b, 2))) == Status::ok);
    assert(status_of(poll_op({mut_tx++, 0, Command::library_action, Target::a}, prog_body(ProgramAction::morph_clear_b, 0))) == Status::ok);
    assert(Access::morph(app).state(0) == MorphState::unloaded);
    f.await([&] {
        render_application_audio(app);
        return !synthesis.sound_busy(0) && !Access::morph(app).staging_active(0);
    });

    // Corrupt slot 2 on disk and reload Project 1 -> missing B disables cleanly without fault.
    const auto bad_sector = disk.file_sector(Kind::program, 2, true);
    disk.blocks[bad_sector][0] ^= 0xff;
    load(Kind::project, 0, 1);
    f.await([&] {
        render_application_audio(app);
        return Access::morph(app).state(0) == MorphState::missing && !Access::morph(app).active_for_audio(0);
    });
}

preset::Sound morph_test_sound(EngineId engine, float cutoff) {
    const auto* engine_entry = ProductionEngineSet::find(engine);
    assert(engine_entry != nullptr);
    const auto* layout = engine_entry->parameter_layout;
    assert(layout != nullptr);
    slate_parameter_value defaults[SLATE_ENGINE_PARAMETER_MAX_COUNT]{};
    assert(generated_defaults(*engine_entry, defaults));
    preset::Sound sound{};
    sound.engine = engine;
    std::memcpy(sound.values, defaults, layout->count * sizeof(slate_parameter_value));
    const auto cutoff_idx = layout->local_indices[SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF];
    if (cutoff_idx < layout->count) sound.values[cutoff_idx].continuous = cutoff;
    return sound;
}

void morph_test_set_route(preset::Sound& sound, uint8_t row, int32_t source, int32_t destination, float depth) {
    const auto* layout = generated_parameter_layout_for_engine(sound.engine);
    assert(layout != nullptr);
    const auto src_idx = layout->local_indices[slate_modulation_route_source_parameters[row]];
    const auto dst_idx = layout->local_indices[slate_modulation_route_destination_parameters[row]];
    const auto dep_idx = layout->local_indices[slate_modulation_route_depth_parameters[row]];
    assert(src_idx < layout->count && dst_idx < layout->count && dep_idx < layout->count);
    sound.values[src_idx].discrete = source;
    sound.values[dst_idx].discrete = destination;
    sound.values[dep_idx].continuous = depth;
}

void morph_test_count_rows(const slate_engine_parameter_layout* layout, const slate_parameter_value* values,
                           uint8_t& count, int32_t& source, float& depth) {
    count = 0;
    for (uint8_t row = 0; row < SLATE_MODULATION_ROUTE_COUNT; ++row) {
        const auto dst_idx = layout->local_indices[slate_modulation_route_destination_parameters[row]];
        if (dst_idx >= layout->count ||
            values[dst_idx].discrete != SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_MORPH) continue;
        const auto src_idx = layout->local_indices[slate_modulation_route_source_parameters[row]];
        const auto dep_idx = layout->local_indices[slate_modulation_route_depth_parameters[row]];
        source = values[src_idx].discrete;
        depth = values[dep_idx].continuous;
        ++count;
    }
}

SLATE_TEST(preset_morph_route_publishes_targets_at_knob) {
    LivePresetFixture f;
    auto& synthesis = f.synthesis;
    auto& morph = Access::edit_morph(f.app);
    const auto* layout = generated_parameter_layout_for_engine(EngineId::subtractive);
    assert(layout != nullptr);
    const auto set_choice = [&](uint32_t parameter, int32_t value) {
        slate_parameter_value v{};
        v.discrete = value;
        const auto status = synthesis.set_parameter(0, parameter, v);
        assert(status == ControlStageStatus::staged || status == ControlStageStatus::unchanged);
        render_application_audio(f.app);
    };
    set_choice(SLATE_PARAMETER_MOD_ROUTE_01_SOURCE, SLATE_PARAMETER_MOD_ROUTE_01_SOURCE_VEL);
    set_choice(SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION, SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_MORPH);
    f.edit(0, SLATE_PARAMETER_MOD_ROUTE_01_DEPTH, 1.0f);
    f.edit(0, SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF, 0.25f);
    render_application_audio(f.app);
    preset::Sound a{};
    a.engine = synthesis.bound_engine(0);
    assert(a.engine == EngineId::subtractive);
    std::memcpy(a.values, synthesis.active_controls(0)->values, layout->count * sizeof(slate_parameter_value));
    preset::Sound b = morph_test_sound(EngineId::subtractive, 0.85f);
    morph.set_authored_sound(0, a, false, true);
    morph.set_b_sound(0, {1, 3}, preset::ProgramName{"B"}, b, true);
    assert(morph.set_target(0, 0.2f));
    const auto pump = [&](auto done) {
        for (int i = 0; i < 1024; ++i) {
            if (done()) return;
            f.step();
            render_application_audio(f.app);
        }
        assert(done());
    };
    const auto stable = [&](float amount) {
        return !synthesis.sound_busy(0) && !morph.plan_pending(0) && !morph.staging_active(0) &&
               std::fabs(morph.published(0) - amount) < 1e-5f;
    };
    const auto check_blend = [&](float amount) {
        bool snap = morph.snap_high(0);
        slate_parameter_value expected[SLATE_ENGINE_PARAMETER_MAX_COUNT]{};
        assert(blend_morph_sound(morph.authored_a(0), morph.morph_b(0), morph.plan(0), amount, snap, expected));
        const auto* active = synthesis.active_controls(0);
        assert(active != nullptr);
        for (uint16_t i = 0; i < layout->count; ++i)
            assert(std::memcmp(&active->values[i], &expected[i], sizeof(slate_parameter_value)) == 0);
        const auto& program = active->modulation;
        assert(program.morph_amount == amount && program.morph_revision == morph.span(0).revision);
    };
    const auto cutoff_target = [&] {
        const auto& program = synthesis.active_controls(0)->modulation;
        for (uint8_t i = 0; i < program.destination_count; ++i)
            if (program.destinations[i].parameter == SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF)
                return (program.morph_target_mask & (uint32_t{1} << i)) != 0;
        return false;
    };
    pump([&] { return stable(0.2f) && cutoff_target(); });
    check_blend(0.2f);

    feed_application_note(f.app, SLATE_MIDI_USB, SLATE_MIDI_CHANNEL_1_INDEX, 60, 64);
    for (int i = 0; i < 64; ++i) {
        f.step();
        render_application_audio(f.app);
    }
    assert(stable(0.2f) && cutoff_target());
    check_blend(0.2f);

    assert(morph.set_target(0, 0.8f));
    pump([&] { return stable(0.8f); });
    check_blend(0.8f);

    slate_parameter_value zero_depth{};
    assert(morph.edit_authored_parameter(0, SLATE_PARAMETER_MOD_ROUTE_01_DEPTH, zero_depth) ==
           ControlStageStatus::staged);
    pump([&] {
        return stable(0.8f) && morph.span(0).engine == EngineId::unbound &&
               synthesis.active_controls(0)->modulation.morph_target_mask == 0u;
    });
    assert(synthesis.active_controls(0)->modulation.morph_destination == modulation_no_destination);
}

// A morph blend past the snap threshold publishes B's LFO timebase; the panel keeps A's RATE field.
SLATE_TEST(preset_morph_panel_follows_a) {
    LivePresetFixture f;
    auto& synthesis = f.synthesis;
    auto& morph = Access::edit_morph(f.app);
    const auto* layout = generated_parameter_layout_for_engine(EngineId::subtractive);
    assert(layout != nullptr);
    const PresetPanel panel{f.app};
    for (unsigned i = 0; i < SLATE_PARAMETER_PAGE_COUNT && !panel.contains("RATE"); ++i) panel.press(SLATE_CONTROL_MOD);
    assert(panel.contains("RATE") && !panel.contains("DIV"));
    preset::Sound a{};
    a.engine = synthesis.bound_engine(0);
    std::memcpy(a.values, synthesis.active_controls(0)->values, layout->count * sizeof(slate_parameter_value));
    preset::Sound b = morph_test_sound(EngineId::subtractive, 0.8f);
    b.values[SLATE_ENGINE_PARAMETER_SUB_MOD_LFO_1_TIMEBASE].discrete = SLATE_PARAMETER_MOD_LFO_1_TIMEBASE_SYNC;
    morph.set_authored_sound(0, a, false, true);
    morph.set_b_sound(0, {1, 3}, preset::ProgramName{"B"}, b, true);
    assert(morph.set_target(0, 0.8f));
    for (int i = 0; i < 1024 && !(morph.published(0) == 0.8f && !synthesis.sound_busy(0)); ++i) {
        f.step();
        render_application_audio(f.app);
    }
    assert(morph.published(0) == 0.8f);
    assert(synthesis.active_controls(0)->values[SLATE_ENGINE_PARAMETER_SUB_MOD_LFO_1_TIMEBASE].discrete ==
           SLATE_PARAMETER_MOD_LFO_1_TIMEBASE_SYNC);
    const auto editable = morph.editable_view(0, *synthesis.active_controls(0));
    assert(editable.values == morph.authored_a(0).values);
    assert(control_parameter(editable, SLATE_PARAMETER_MOD_LFO_1_TIMEBASE)->discrete ==
           SLATE_PARAMETER_MOD_LFO_1_TIMEBASE_HZ);
    assert(panel.contains("RATE") && !panel.contains("DIV"));

    // PERF MORPH: E3 arms clearing B and PUSH confirms it.
    for (unsigned i = 0; i < SLATE_PARAMETER_PAGE_COUNT && !panel.starts_with(0, "PERF MORPH"); ++i)
        panel.press(SLATE_CONTROL_PERF);
    assert(panel.starts_with(0, "PERF MORPH") && panel.starts_with(3, "B:"));
    panel.turn(2, 1);
    assert(panel.shows(3, "PUSH:CLEAR B") && morph.state(0) == MorphState::active);
    panel.press(SLATE_CONTROL_PUSH);
    assert(morph.state(0) == MorphState::unloaded && panel.shows(3, "E2:LOAD B"));
}

SLATE_TEST(preset_morph_pinned_and_ignored_rows_runtime) {
    LivePresetFixture f;
    auto& synthesis = f.synthesis;
    auto& morph = Access::edit_morph(f.app);
    const auto* layout = generated_parameter_layout_for_engine(EngineId::subtractive);
    assert(layout != nullptr);
    const auto set_choice = [&](uint32_t parameter, int32_t value) {
        slate_parameter_value v{};
        v.discrete = value;
        const auto status = synthesis.set_parameter(0, parameter, v);
        assert(status == ControlStageStatus::staged || status == ControlStageStatus::unchanged);
        render_application_audio(f.app);
    };
    set_choice(SLATE_PARAMETER_MOD_ROUTE_03_SOURCE, SLATE_PARAMETER_MOD_ROUTE_01_SOURCE_L1);
    set_choice(SLATE_PARAMETER_MOD_ROUTE_03_DESTINATION, SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_MORPH);
    f.edit(0, SLATE_PARAMETER_MOD_ROUTE_03_DEPTH, 0.6f);
    f.edit(0, SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF, 0.2f);
    render_application_audio(f.app);
    preset::Sound a{};
    a.engine = synthesis.bound_engine(0);
    assert(a.engine == EngineId::subtractive);
    std::memcpy(a.values, synthesis.active_controls(0)->values, layout->count * sizeof(slate_parameter_value));
    preset::Sound b = morph_test_sound(EngineId::subtractive, 0.8f);
    morph_test_set_route(b, 0, SLATE_PARAMETER_MOD_ROUTE_01_SOURCE_L2,
                         SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_MORPH, -0.4f);
    morph.set_authored_sound(0, a, false, true);
    morph.set_b_sound(0, {1, 3}, preset::ProgramName{"B"}, b, true);
    assert(morph.set_target(0, 0.25f));
    const auto pump = [&](auto done) {
        for (int i = 0; i < 1024; ++i) {
            if (done()) return;
            f.step();
            render_application_audio(f.app);
        }
        assert(done());
    };
    const auto stable = [&](float m) {
        return !synthesis.sound_busy(0) && !morph.plan_pending(0) && !morph.staging_active(0) &&
               std::fabs(morph.published(0) - m) < 1e-5f;
    };
    const auto check_blend = [&](float m) {
        bool snap = morph.snap_high(0);
        slate_parameter_value expected[SLATE_ENGINE_PARAMETER_MAX_COUNT]{};
        assert(blend_morph_sound(morph.authored_a(0), morph.morph_b(0), morph.plan(0), m, snap, expected));
        const auto* active = synthesis.active_controls(0);
        assert(active != nullptr);
        for (uint16_t i = 0; i < layout->count; ++i)
            assert(std::memcmp(&active->values[i], &expected[i], sizeof(slate_parameter_value)) == 0);
        uint8_t count = 0;
        int32_t source = -1;
        float depth = 0;
        morph_test_count_rows(layout, active->values, count, source, depth);
        assert(count == 1 && source == SLATE_PARAMETER_MOD_ROUTE_01_SOURCE_L1);
        assert(std::fabs(depth - 0.6f) < 1e-6f);
    };
    for (const float m : {0.25f, 0.5f, 0.75f, 1.0f, 0.0f, 0.51f, 0.50f, 0.49f}) {
        (void)morph.set_target(0, m);
        pump([&] { return stable(m); });
        assert(morph.plan(0).routes.has_morph_rows);
        check_blend(m);
    }
}

SLATE_TEST(preset_morph_modulation_inactive_conditions) {
    LivePresetFixture f;
    auto& synthesis = f.synthesis;
    auto& morph = Access::edit_morph(f.app);
    const auto* layout = generated_parameter_layout_for_engine(EngineId::subtractive);
    assert(layout != nullptr);
    const auto set_choice = [&](uint32_t parameter, int32_t value) {
        slate_parameter_value v{};
        v.discrete = value;
        const auto status = synthesis.set_parameter(0, parameter, v);
        assert(status == ControlStageStatus::staged || status == ControlStageStatus::unchanged);
        render_application_audio(f.app);
    };
    set_choice(SLATE_PARAMETER_MOD_ROUTE_01_SOURCE, SLATE_PARAMETER_MOD_ROUTE_01_SOURCE_VEL);
    set_choice(SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION, SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_MORPH);
    f.edit(0, SLATE_PARAMETER_MOD_ROUTE_01_DEPTH, 1.0f);
    f.edit(0, SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF, 0.3f);
    preset::Sound a{};
    a.engine = synthesis.bound_engine(0);
    assert(a.engine == EngineId::subtractive);
    std::memcpy(a.values, synthesis.active_controls(0)->values, layout->count * sizeof(slate_parameter_value));
    morph.set_authored_sound(0, a, false, true);
    assert(morph.set_target(0, 0.5f));
    const auto check_active_is_a = [&] {
        const auto* active = synthesis.active_controls(0);
        assert(active != nullptr);
        for (uint16_t i = 0; i < layout->count; ++i)
            assert(std::memcmp(&active->values[i], &a.values[i], sizeof(slate_parameter_value)) == 0);
    };
    const auto pump = [&](int iterations) {
        for (int i = 0; i < iterations; ++i) {
            f.step();
            render_application_audio(f.app);
        }
    };
    feed_application_note(f.app, SLATE_MIDI_USB, SLATE_MIDI_CHANNEL_1_INDEX, 60, 64);
    {
        assert(!morph.active_for_audio(0) && !morph.blending(0));
        pump(128);
        assert(morph.span(0).engine == EngineId::unbound &&
               synthesis.active_controls(0)->modulation.morph_target_mask == 0u);
        assert(morph.published(0) == 0.0f);
        check_active_is_a();
        slate_parameter_value destination{};
        assert(morph.read_authored_parameter(0, SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION, destination));
        assert(destination.discrete == SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_MORPH);
        slate_parameter_value depth{};
        depth.continuous = 0.25f;
        assert(morph.edit_authored_parameter(0, SLATE_PARAMETER_MOD_ROUTE_01_DEPTH, depth) ==
               ControlStageStatus::staged);
        assert(morph.edit_authored_parameter(0, SLATE_PARAMETER_MOD_ROUTE_01_DEPTH, depth) ==
               ControlStageStatus::unchanged);
        assert(morph.read_authored_parameter(0, SLATE_PARAMETER_MOD_ROUTE_01_DEPTH, depth));
        assert(std::fabs(depth.continuous - 0.25f) < 1e-6f);
        check_active_is_a();
    }
    {
        preset::Sound acid = morph_test_sound(EngineId::acid, 0.4f);
        morph.set_b_sound(0, {2, 4}, preset::ProgramName{"Acid"}, acid, true);
        assert(morph.state(0) == MorphState::engine_mismatch);
        assert(!morph.active_for_audio(0) && !morph.blending(0));
        pump(128);
        assert(morph.span(0).engine == EngineId::unbound &&
               synthesis.active_controls(0)->modulation.morph_target_mask == 0u);
        assert(morph.published(0) == 0.0f);
        check_active_is_a();
        slate_parameter_value destination{};
        assert(morph.read_authored_parameter(0, SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION, destination));
        assert(destination.discrete == SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_MORPH);
    }
    {
        preset::Sound b = morph_test_sound(EngineId::subtractive, 0.8f);
        morph.set_b_sound(0, {1, 3}, preset::ProgramName{"B"}, b, true);
        morph.set_audition_bypass(0, true);
        assert(morph.state(0) == MorphState::active);
        assert(morph.audition_bypassed(0) && !morph.active_for_audio(0) && !morph.blending(0));
        assert(morph.set_target(0, 0.8f));
        pump(128);
        assert(morph.span(0).engine == EngineId::unbound &&
               synthesis.active_controls(0)->modulation.morph_target_mask == 0u);
        assert(morph.published(0) == 0.0f);
        check_active_is_a();
        slate_parameter_value destination{};
        assert(morph.read_authored_parameter(0, SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION, destination));
        assert(destination.discrete == SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_MORPH);
        slate_parameter_value depth{};
        depth.continuous = 0.5f;
        assert(morph.edit_authored_parameter(0, SLATE_PARAMETER_MOD_ROUTE_01_DEPTH, depth) ==
               ControlStageStatus::staged);
    }
}
}  // namespace
