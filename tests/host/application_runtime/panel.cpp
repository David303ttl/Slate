/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "application_runtime/support.h"

namespace {
SLATE_TEST(sound_panel_deferred_utility_edit_matches_direct_edit) {
    slate::SynthesisRuntime deferred_runtime{};
    slate::SynthesisRuntime direct_runtime{};
    assert(deferred_runtime.initialize() && direct_runtime.initialize());
    slate::SoundPanel deferred_panel;
    slate::SoundPanel direct_panel;
    slate::PanelConfig deferred{};
    deferred.defer_edits = true;
    constexpr int page_limit = 8;
    for (int press = 0; press < page_limit; ++press) {
        deferred_panel.accept({0, SLATE_PANEL_BUTTON_EDGE, SLATE_CONTROL_SOUND, SLATE_PANEL_PRESSED, 0},
                              deferred_runtime, {}, deferred);
        direct_panel.accept({0, SLATE_PANEL_BUTTON_EDGE, SLATE_CONTROL_SOUND, SLATE_PANEL_PRESSED, 0}, direct_runtime);
        slate::ApplicationStatus display{};
        deferred_panel.render(display, deferred_runtime);
        if (std::strstr(std::string(display.cells, SLATE_DISPLAY_COLUMNS).c_str(), "UTILITY") != nullptr) break;
        assert(press + 1 < page_limit);
    }
    constexpr int8_t detents = 5;
    deferred_panel.accept({0, SLATE_PANEL_ENCODER_DELTA, 0, detents, 0}, deferred_runtime, {}, deferred);
    direct_panel.accept({0, SLATE_PANEL_ENCODER_DELTA, 0, detents, 0}, direct_runtime);
    assert(deferred_panel.edit_pending() && deferred_runtime.pending_controls(0) == nullptr);
    deferred_panel.apply_pending_edit(deferred_runtime, deferred);
    assert(deferred_panel.edit_pending() && deferred_runtime.pending_controls(0) == nullptr);
    deferred_panel.apply_pending_edit(deferred_runtime, deferred);
    assert(!deferred_panel.edit_pending());
    const auto* staged = deferred_runtime.pending_controls(0);
    const auto* expected = direct_runtime.pending_controls(0);
    assert(staged != nullptr && expected != nullptr);
    assert(std::memcmp(staged->values, expected->values,
                       staged->view().value_count * sizeof(slate_parameter_value)) == 0);
}

SLATE_TEST(sound_panel_defers_encoder_edit_staging) {
    slate::SynthesisRuntime runtime{};
    assert(runtime.initialize());
    slate::SoundPanel panel;
    slate::PanelConfig config{};
    config.defer_edits = true;
    assert(panel.accept({0, SLATE_PANEL_BUTTON_EDGE, SLATE_CONTROL_SOUND, SLATE_PANEL_PRESSED, 0}, runtime, {}, config) ==
           slate::PanelAction::redraw);
    const auto revision = runtime.sound_revision(0);
    assert(panel.accept({0, SLATE_PANEL_ENCODER_DELTA, 0, 1, 0}, runtime, {}, config) == slate::PanelAction::redraw);
    assert(panel.edit_pending() && runtime.sound_revision(0) == revision && runtime.pending_controls(0) == nullptr);
    assert(panel.accept({0, SLATE_PANEL_ENCODER_DELTA, 0, 1, 0}, runtime, {}, config) == slate::PanelAction::redraw);
    assert(panel.edit_pending() && runtime.pending_controls(0) != nullptr);
    panel.apply_pending_edit(runtime, config);
    assert(!panel.edit_pending());
}

SLATE_TEST(sound_panel_prepared_render_matches_direct_render) {
    slate::SynthesisRuntime runtime{};
    assert(runtime.initialize());
    slate::SoundPanel panel;
    constexpr uint8_t sections[] = {SLATE_CONTROL_SOUND, SLATE_CONTROL_ENV, SLATE_CONTROL_MOD, SLATE_CONTROL_PERF};
    constexpr int preparation_limit = 1 + SLATE_PANEL_ENCODERS;
    constexpr int page_limit = 12;
    for (const auto button : sections) {
        for (int page = 0; page < page_limit; ++page) {
            panel.accept({0, SLATE_PANEL_BUTTON_EDGE, button, SLATE_PANEL_PRESSED, 0}, runtime);
            if (button == SLATE_CONTROL_PERF)
                panel.accept({0, SLATE_PANEL_BUTTON_EDGE, button, SLATE_PANEL_RELEASED, 0}, runtime);
            slate::SoundPanel direct = panel;
            int preparations = 0;
            while (panel.prepare_render(runtime) == slate::RenderPreparation::filled)
                assert(++preparations <= preparation_limit);
            slate::ApplicationStatus prepared{};
            slate::ApplicationStatus expected{};
            panel.render(prepared, runtime);
            direct.render(expected, runtime);
            assert(std::memcmp(prepared.cells, expected.cells, sizeof(prepared.cells)) == 0);
            assert(panel.prepare_render(runtime) != slate::RenderPreparation::filled);
        }
    }
}

SLATE_TEST(sound_panel_edits_selected_timbre_and_confirms_tools) {
    slate::SynthesisRuntime runtime{};
    assert(runtime.initialize());
    slate::SoundPanel panel;
    slate::ApplicationStatus display{};
    const auto press = [&](uint8_t button) {
        return panel.accept({0, SLATE_PANEL_BUTTON_EDGE, button, SLATE_PANEL_PRESSED, 0}, runtime);
    };
    const auto turn = [&](uint8_t encoder, int8_t steps = 1) {
        return panel.accept({0, SLATE_PANEL_ENCODER_DELTA, encoder, steps, 0}, runtime);
    };
    const auto shows = [&](const char* heading) {
        panel.render(display, runtime);
        return std::strncmp(display.cells, heading, std::strlen(heading)) == 0;
    };
    const auto shows_row = [&](uint8_t row, const char* text) {
        panel.render(display, runtime);
        return std::strncmp(display.cells + row * SLATE_DISPLAY_COLUMNS, text, std::strlen(text)) == 0;
    };
    using slate::PanelAction;
    assert(shows("A SUB MIX"));
    assert(press(SLATE_CONTROL_TIMBRE) == PanelAction::redraw && shows("B SUB MIX"));
    const auto saw = SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_OSC_SAW_LEVEL;
    const auto pulse = SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_OSC_PULSE_LEVEL;
    const float original_saw = runtime.active_controls(1)->values[saw].continuous;
    const float original_pulse = runtime.active_controls(1)->values[pulse].continuous;
    assert(turn(0, -1) == PanelAction::redraw && turn(1) == PanelAction::redraw);
    assert(runtime.pending_controls(0) == nullptr);
    assert(runtime.active_controls(1)->values[saw].continuous == original_saw);
    KernelStateProbe::kernel(runtime).prepare_block(slate::KernelStateProbe::controls(runtime), SLATE_AUDIO_BLOCK_FRAMES);
    assert(runtime.active_controls(0)->values[saw].continuous == original_saw);
    assert(runtime.active_controls(1)->values[saw].continuous < original_saw);
    assert(runtime.active_controls(1)->values[pulse].continuous > original_pulse);

    assert(press(SLATE_CONTROL_ENV) == PanelAction::redraw && shows("B SUB AMP ADSR"));
    const auto release = SLATE_ENGINE_PARAMETER_SUB_ENV_AMP_RELEASE_DURATION;
    assert(turn(3) == PanelAction::redraw);
    assert(runtime.pending_controls(1)->values[release].continuous >
           runtime.active_controls(1)->values[release].continuous);
    assert(press(SLATE_CONTROL_ENV) == PanelAction::redraw && shows("B SUB FILT ENV"));
    assert(press(SLATE_CONTROL_MOD) == PanelAction::redraw && shows("B SUB LFO1"));
    const auto lfo_timebase = SLATE_PARAMETER_MOD_LFO_1_TIMEBASE;
    assert(runtime.active_controls(1)->values[SLATE_ENGINE_PARAMETER_SUB_MOD_LFO_1_TIMEBASE].discrete ==
           SLATE_PARAMETER_MOD_LFO_1_TIMEBASE_HZ);
    assert(shows_row(1, "BASE  RATE FORM  RUN"));
    assert(turn(0) == PanelAction::redraw);
    assert(pending_parameter(runtime, 1, lfo_timebase)->discrete == SLATE_PARAMETER_MOD_LFO_1_TIMEBASE_SYNC);
    assert(shows_row(1, "BASE   DIV FORM  RUN"));
    const auto division = pending_parameter(runtime, 1, SLATE_PARAMETER_MOD_LFO_1_DIVISION)->discrete;
    const auto rate = pending_parameter(runtime, 1, SLATE_PARAMETER_MOD_LFO_1_RATE)->continuous;
    assert(turn(1) == PanelAction::redraw);
    assert(pending_parameter(runtime, 1, SLATE_PARAMETER_MOD_LFO_1_DIVISION)->discrete != division &&
           pending_parameter(runtime, 1, SLATE_PARAMETER_MOD_LFO_1_RATE)->continuous == rate);

    assert(press(SLATE_CONTROL_MENU) == PanelAction::redraw && shows("B SUB FILT ENV"));
    assert(press(SLATE_CONTROL_MENU) == PanelAction::redraw && shows("B SUB AMP ADSR"));
    assert(press(SLATE_CONTROL_MENU) == PanelAction::redraw && shows("B SUB MIX"));

    for (uint8_t visit = 0; visit < 6; ++visit) {
        assert(press(SLATE_CONTROL_ENV) == PanelAction::redraw && shows("B SUB AMP ADSR"));
        assert(press(SLATE_CONTROL_MOD) == PanelAction::redraw && shows("B SUB LFO1"));
    }
    for (uint8_t pair = 0; pair < 4; ++pair) {
        assert(press(SLATE_CONTROL_MENU) == PanelAction::redraw && shows("B SUB AMP ADSR"));
        assert(press(SLATE_CONTROL_MENU) == PanelAction::redraw && shows("B SUB LFO1"));
    }
    assert(press(SLATE_CONTROL_MENU) == PanelAction::redraw && shows("TOOLS"));
    assert(press(SLATE_CONTROL_PUSH) == PanelAction::panic);
    assert(turn(0) == PanelAction::redraw);
    assert(press(SLATE_CONTROL_PUSH) == PanelAction::redraw && shows("MAINTENANCE REQUEST"));
    panel.cancel_menu();
    assert(turn(0, -1) == PanelAction::redraw && shows("B SUB LFO1"));
    assert(pending_parameter(runtime, 1, lfo_timebase)->discrete == SLATE_PARAMETER_MOD_LFO_1_TIMEBASE_HZ);
    assert(press(SLATE_CONTROL_MENU) == PanelAction::redraw);
    assert(turn(0) == PanelAction::redraw);
    assert(press(SLATE_CONTROL_PUSH) == PanelAction::redraw);
    assert(press(SLATE_CONTROL_PUSH) == PanelAction::maintenance);

    slate::SoundPanel indexed_panel;
    const auto indexed_press = [&](uint8_t button) {
        return indexed_panel.accept({0, SLATE_PANEL_BUTTON_EDGE, button, SLATE_PANEL_PRESSED, 0}, runtime);
    };
    const auto indexed_turn = [&](uint8_t encoder, int8_t steps = 1) {
        return indexed_panel.accept({0, SLATE_PANEL_ENCODER_DELTA, encoder, steps, 0}, runtime);
    };
    const auto indexed_shows = [&](const char* heading) {
        indexed_panel.render(display, runtime);
        return std::strncmp(display.cells, heading, std::strlen(heading)) == 0;
    };
    const auto indexed_shows_row = [&](uint32_t row, const char* text) {
        indexed_panel.render(display, runtime);
        return std::strncmp(display.cells + row * SLATE_DISPLAY_COLUMNS, text, std::strlen(text)) == 0;
    };
    assert(indexed_press(SLATE_CONTROL_TIMBRE) == PanelAction::redraw);
    assert(indexed_press(SLATE_CONTROL_MOD) == PanelAction::redraw && indexed_shows("B SUB LFO1"));
    for (uint16_t page = 0; page < SLATE_PARAMETER_PAGE_COUNT && !indexed_shows("B SUB ROUTES"); ++page)
        assert(indexed_press(SLATE_CONTROL_MOD) == PanelAction::redraw);
    assert(indexed_shows("B SUB ROUTES") && indexed_shows_row(2, "01/08"));
    assert(indexed_turn(1) == PanelAction::redraw);
    assert(pending_parameter(runtime, 1, SLATE_PARAMETER_MOD_ROUTE_01_SOURCE)->discrete ==
           SLATE_MODULATION_SOURCE_LFO_1);
    assert(indexed_turn(2) == PanelAction::redraw);
    assert(pending_parameter(runtime, 1, SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION)->discrete ==
           SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_ACNT_FLT);
    assert(indexed_turn(2) == PanelAction::redraw);
    assert(pending_parameter(runtime, 1, SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION)->discrete ==
           SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_ACNT_LVL);
    assert(indexed_turn(2) == PanelAction::redraw);
    assert(pending_parameter(runtime, 1, SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION)->discrete ==
           SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_PITCH);
    assert(indexed_turn(3) == PanelAction::redraw);
    assert(pending_parameter(runtime, 1, SLATE_PARAMETER_MOD_ROUTE_01_DEPTH)->continuous > 0);
    assert(indexed_shows_row(3, "E1 ROW E2 SRC E3 DST"));

    assert(indexed_turn(0) == PanelAction::redraw && indexed_shows_row(2, "02/08"));
    assert(indexed_turn(1) == PanelAction::redraw);
    assert(pending_parameter(runtime, 1, SLATE_PARAMETER_MOD_ROUTE_02_SOURCE)->discrete ==
           SLATE_MODULATION_SOURCE_LFO_1);
    assert(indexed_turn(2) == PanelAction::redraw);
    assert(indexed_turn(2) == PanelAction::redraw);
    assert(indexed_turn(2) == PanelAction::redraw);
    assert(pending_parameter(runtime, 1, SLATE_PARAMETER_MOD_ROUTE_02_DESTINATION)->discrete ==
           SLATE_PARAMETER_MOD_ROUTE_02_DESTINATION_PITCH);
    assert(indexed_turn(3) == PanelAction::redraw);
    assert(pending_parameter(runtime, 1, SLATE_PARAMETER_MOD_ROUTE_02_DEPTH)->continuous > 0);

    for (uint16_t page = 0; page < SLATE_PARAMETER_PAGE_COUNT && !indexed_shows("B SUB MOD STEP"); ++page)
        assert(indexed_press(SLATE_CONTROL_MOD) == PanelAction::redraw);
    assert(indexed_shows("B SUB MOD STEP") && indexed_shows_row(2, "01/16"));
    assert(indexed_turn(1) == PanelAction::redraw);
    assert(pending_parameter(runtime, 1, SLATE_PARAMETER_MOD_SEQUENCE_STEP_01)->continuous != 0);
    assert(indexed_turn(0) == PanelAction::redraw && indexed_shows_row(2, "02/16"));

    slate::SoundPanel status_panel{true};
    assert(status_panel.show_status());
    for (uint8_t encoder = 0; encoder < SLATE_PANEL_ENCODERS; ++encoder)
        assert(status_panel.accept({0, SLATE_PANEL_ENCODER_DELTA, encoder, -1, 0}, runtime) == PanelAction::none);
    assert(status_panel.accept({0, SLATE_PANEL_BUTTON_EDGE, SLATE_CONTROL_PUSH, SLATE_PANEL_PRESSED, 0},
                               runtime) == PanelAction::reset_audio_load_peak);
    assert(status_panel.accept({0, SLATE_PANEL_BUTTON_EDGE, SLATE_CONTROL_MENU, SLATE_PANEL_PRESSED, 0},
                               runtime) == PanelAction::redraw);
    assert(!status_panel.show_status());
}

SLATE_TEST(sequencer_mode_selection_ends_at_acid) {
    slate::SynthesisRuntime runtime{};
    assert(runtime.initialize());
    slate::SoundPanel panel;
    slate::ApplicationStatus display{};
    using slate::PanelAction;
    assert(panel.accept({0, SLATE_PANEL_BUTTON_EDGE, SLATE_CONTROL_SEQ, SLATE_PANEL_PRESSED, 0}, runtime) ==
           PanelAction::redraw);
    panel.render(display, runtime);
    assert(std::strncmp(display.cells, "A SEQ MODE", sizeof("A SEQ MODE") - 1) == 0);
    const int32_t modes[] = {SLATE_PARAMETER_LINEAR_MODE_LINEAR, SLATE_PARAMETER_LINEAR_MODE_EUCLIDEAN_DIRECT,
                             SLATE_PARAMETER_LINEAR_MODE_ACID, SLATE_PARAMETER_LINEAR_MODE_ACID};
    for (const auto expected : modes) {
        assert(panel.accept({0, SLATE_PANEL_ENCODER_DELTA, 0, 1, 0}, runtime) == PanelAction::redraw);
        slate_parameter_value mode{};
        assert(runtime.sequencer().read_setting(0, SLATE_PARAMETER_LINEAR_MODE, mode) &&
               mode.discrete == expected && runtime.sequencer().enabled(0));
    }
    slate_parameter_value outside{};
    outside.discrete = SLATE_PARAMETER_LINEAR_MODE_ACID + 1;
    assert(!runtime.set_linear_setting(0, SLATE_PARAMETER_LINEAR_MODE, outside));
    assert(runtime.sequencer().acid_mode(0));
}

SLATE_TEST(wavetable_bank_panel_edits_each_oscillator) {
    LivePresetFixture f;
    assert(select_engine(f.synthesis, 0, discrete(engine_choice(EngineId::wavetable)), true,
                                   &test::default_wavetable_set()) ==
           ControlStageStatus::staged);
    render_application_audio(f.app);
    slate::SoundPanel panel;
    slate::ApplicationStatus display{};
    const auto press = [&](uint8_t button) {
        return panel.accept({0, SLATE_PANEL_BUTTON_EDGE, button, SLATE_PANEL_PRESSED, 0}, f.synthesis);
    };
    const auto turn = [&](uint8_t encoder) {
        return panel.accept({0, SLATE_PANEL_ENCODER_DELTA, encoder, 1, 0}, f.synthesis);
    };
    assert(press(SLATE_CONTROL_SOUND) == slate::PanelAction::redraw);
    panel.render(display, f.synthesis);
    for (uint8_t page = 0; page < SLATE_PARAMETER_PAGE_COUNT; ++page) {
        if (std::strncmp(display.cells, "A WT  BANK", std::strlen("A WT  BANK")) == 0) break;
        assert(press(SLATE_CONTROL_SOUND) == slate::PanelAction::redraw);
        panel.render(display, f.synthesis);
    }
    assert(std::strncmp(display.cells, "A WT  BANK", std::strlen("A WT  BANK")) == 0);
    const auto shows = [&](uint8_t row, const char* text) {
        panel.render(display, f.synthesis);
        return std::strncmp(display.cells + row * SLATE_DISPLAY_COLUMNS, text, std::strlen(text)) == 0;
    };
    assert(shows(1, " 1 W000            M") && shows(2, " 2 W000            M"));
    // Each encoder highlights its own oscillator; the sound changes only with resident banks.
    assert(turn(0) == slate::PanelAction::redraw && shows(1, ">1 W001 ") && shows(2, " 2 W000            M"));
    assert(press(SLATE_CONTROL_MENU) == slate::PanelAction::redraw && shows(1, " 1 W000            M"));
    assert(turn(1) == slate::PanelAction::redraw && shows(1, " 1 W000            M") && shows(2, ">2 W001 "));
    assert(press(SLATE_CONTROL_MENU) == slate::PanelAction::redraw && shows(2, " 2 W000            M"));
    assert(pending_parameter(f.synthesis, 0, SLATE_PARAMETER_ENGINE_WT_OSC1_BANK)->discrete == 0 &&
           pending_parameter(f.synthesis, 0, SLATE_PARAMETER_ENGINE_WT_OSC2_BANK)->discrete == 0);
}

SLATE_TEST(tools_midi_edits_channels_and_receive_directions) {
    slate::SynthesisRuntime runtime{};
    TestApplication application{runtime};
    assert(application.initialize());
    auto& panel = Access::panel(application);
    Access::open_sound_editor(application);
    slate::ApplicationStatus display{};
    const auto press = [&](uint8_t button) {
        Access::panel_event(application, {0, SLATE_PANEL_BUTTON_EDGE, button, SLATE_PANEL_PRESSED, 0});
    };
    const auto turn = [&](uint8_t encoder, int8_t steps) {
        Access::panel_event(application, {0, SLATE_PANEL_ENCODER_DELTA, encoder, steps, 0});
    };
    const auto shows = [&](uint8_t row, const char* text) {
        Access::render_panel(application, display);
        return std::strncmp(display.cells + row * SLATE_DISPLAY_COLUMNS, text, std::strlen(text)) == 0;
    };
    press(SLATE_CONTROL_MENU);
    turn(0, 6); assert(shows(1, "Setup"));
    press(SLATE_CONTROL_PUSH); assert(shows(0, "SETUP"));
    turn(0, 2); assert(shows(1, "MIDI"));
    press(SLATE_CONTROL_PUSH); assert(shows(0, "MIDI A RECEIVE"));
    turn(0, 2); assert(shows(2, "    3"));
    assert(runtime.receive_channel(0) == 2 && runtime.receive_channel(1) == 1);
    press(SLATE_CONTROL_TIMBRE); assert(shows(0, "MIDI B RECEIVE"));
    turn(0, 1); assert(runtime.receive_channel(1) == 2);
    assert(shows(1, " CHAN  CLK") && shows(3, "PUSH PORTS CLK=SYS"));
    turn(1, 1); assert(shows(2, "    3  DIN"));
    assert(runtime.transport().source() == slate::ClockSource::din);
    press(SLATE_CONTROL_TIMBRE); assert(shows(2, "    3  DIN"));
    turn(1, 1); assert(shows(2, "    3  USB"));
    assert(runtime.transport().source() == slate::ClockSource::usb);
    press(SLATE_CONTROL_PUSH); assert(shows(0, "MIDI PORTS"));
    assert(shows(1, " DINR DINT USBR USBT") && shows(2, "  ALL  ALL  ALL  ALL"));
    const auto din_generation = fake.capture_generation[SLATE_MIDI_DIN];
    const auto usb_generation = fake.capture_generation[SLATE_MIDI_USB];
    turn(0, -1); assert(shows(2, "  OFF  ALL  ALL  ALL"));
    assert(fake.capture_generation[SLATE_MIDI_DIN] == din_generation + 1 &&
           fake.capture_generation[SLATE_MIDI_USB] == usb_generation);
    turn(1, 1); turn(3, 1);
    assert(shows(2, "  OFF  ALL  ALL  ALL"));
    turn(2, -1); assert(shows(2, "  OFF  ALL  OFF  ALL"));
    turn(0, 1); assert(shows(2, "  ALL  ALL  OFF  ALL"));
    press(SLATE_CONTROL_PUSH); assert(shows(0, "MIDI FILTERS DIN RX"));
    press(SLATE_CONTROL_MENU); assert(shows(0, "MIDI PORTS"));
    press(SLATE_CONTROL_MENU); assert(shows(0, "SETUP"));
    press(SLATE_CONTROL_MENU); assert(shows(0, "SAVE CONFIG?"));
    press(SLATE_CONTROL_MENU); assert(shows(0, "TOOLS"));
    turn(0, -3); assert(shows(1, "Program"));
    press(SLATE_CONTROL_PUSH); assert(shows(0, "PROGRAM A"));
    assert(shows(1, "P000 B000 S001") && shows(3, "Reading slot"));
    for (uint16_t slot = 1; slot < slate::preset::slot_max; ++slot)
        turn(1, 1);
    assert(shows(1, "P000 B000 S128") && shows(3, "Reading slot"));
    turn(1, -127);
    assert(shows(1, "P000 B000 S001"));
    turn(1, 6);
    assert(shows(1, "P000 B000 S007"));
    turn(0, 3); assert(shows(1, "P000 B003 S007"));
    turn(0, 127); assert(shows(1, "P000 B127 S007"));
    turn(0, -127); assert(shows(1, "P000 B000 S007"));
    preset::Candidate candidate{};
    panel.begin_preset_request();
    panel.report_preset(FatStatus::located, &candidate);
    press(SLATE_CONTROL_PUSH); assert(panel.preset_request() == PresetRequest::submit);
    panel.begin_preset_request();
    panel.report_preset(FatStatus::loaded, &candidate);
    // Browsing opens at each timbre's own address; moving the selection leaves the address alone.
    auto browse_config = ApplicationRuntimeTestAccess::panel_config(application);
    browse_config.programs[1] = {4, 9};
    const auto press_cfg = [&](uint8_t button) {
        panel.accept({0, SLATE_PANEL_BUTTON_EDGE, button, SLATE_PANEL_PRESSED, 0}, runtime, {}, browse_config);
    };
    const auto turn_cfg = [&](uint8_t encoder, int8_t steps) {
        panel.accept({0, SLATE_PANEL_ENCODER_DELTA, encoder, steps, 0}, runtime, {}, browse_config);
    };
    const auto shows_cfg = [&](uint8_t row, const char* text) {
        panel.render(display, runtime, browse_config);
        return std::strncmp(display.cells + row * SLATE_DISPLAY_COLUMNS, text, std::strlen(text)) == 0;
    };
    press_cfg(SLATE_CONTROL_TIMBRE); assert(shows_cfg(0, "PROGRAM B") && shows_cfg(1, "P000 B004 S009"));
    turn_cfg(1, 3); assert(shows_cfg(1, "P000 B004 S012"));
    turn_cfg(3, 1);
    assert(shows_cfg(2, "Searching bank") && shows_cfg(3, "E3:Mode E4:BASS"));
    for (uint16_t visited = 0; visited < preset::slot_max; ++visited) {
        assert(panel.preset_request() == PresetRequest::preview);
        panel.begin_preset_request();
        panel.report_preset(visited ? FatStatus::missing : FatStatus::damaged, nullptr, browse_config.operation);
    }
    assert(shows_cfg(2, "No matching sounds"));
    press_cfg(SLATE_CONTROL_PUSH);
    assert(panel.preset_request() == PresetRequest::none);
    turn_cfg(1, -1);
    assert(panel.preset_request() == PresetRequest::none);
    turn_cfg(3, -1);
    assert(panel.preset_request() == PresetRequest::preview);
    press_cfg(SLATE_CONTROL_TIMBRE); assert(shows_cfg(1, "P000 B000 S001"));
    press_cfg(SLATE_CONTROL_TIMBRE); assert(shows_cfg(1, "P000 B004 S009"));
}

// TOOLS LOOP edits the Project loop clock: AUTO counts each timbre's pattern passes, PUSH resets to Start Loop.
SLATE_TEST(tools_loop_page) {
    using namespace slate;
    SynthesisRuntime runtime{};
    assert(runtime.initialize());
    SoundPanel panel;
    ApplicationStatus display{};
    PanelConfig config{};
    const auto press = [&](uint8_t button) {
        return panel.accept({0, SLATE_PANEL_BUTTON_EDGE, button, SLATE_PANEL_PRESSED, 0}, runtime, {}, config);
    };
    const auto turn = [&](uint8_t encoder, int8_t steps = 1) {
        return panel.accept({0, SLATE_PANEL_ENCODER_DELTA, encoder, steps, 0}, runtime, {}, config);
    };
    const auto row = [&](uint8_t index, const char* expected) {
        panel.render(display, runtime, config);
        const char* start = display.cells + index * SLATE_DISPLAY_COLUMNS;
        const auto length = std::strlen(expected);
        if (std::memcmp(start, expected, length) != 0)
            std::fprintf(stderr, "LCD row %u expected [%s], got [%.*s]\n", index, expected,
                         static_cast<int>(SLATE_DISPLAY_COLUMNS), start);
        assert(std::memcmp(start, expected, length) == 0);
    };
    const auto setting = [&](uint32_t parameter) {
        slate_parameter_value value{};
        assert(runtime.transport().read_setting(parameter, value));
        return value.discrete;
    };
    // SEQ no longer lists LOOP; TOOLS opens it after Projects.
    assert(press(SLATE_CONTROL_MENU) == PanelAction::redraw);
    row(0, "TOOLS");
    assert(turn(0, 5) == PanelAction::redraw);
    row(1, "Loop");
    assert(press(SLATE_CONTROL_PUSH) == PanelAction::redraw);
    row(0, "TOOLS LOOP");
    row(2, " AUTO    1    1");
    row(3, "A PASSES  PUSH RESET");
    assert(setting(SLATE_PARAMETER_TRANSPORT_LOOP_BARS) == 0);
    assert(press(SLATE_CONTROL_TIMBRE) == PanelAction::redraw);
    row(3, "B PASSES  PUSH RESET");

    assert(turn(0, 2) == PanelAction::redraw);
    row(3, "BAR 01/02 PUSH RESET");
    assert(turn(0, -1) == PanelAction::redraw);
    row(3, "PUSH RESET");
    assert(turn(0, -1) == PanelAction::redraw && setting(SLATE_PARAMETER_TRANSPORT_LOOP_BARS) == 0);

    // PUSH moves every row to Start Loop; the LOOP field shows the selected timbre's pass.
    assert(turn(1, 2) == PanelAction::redraw && setting(SLATE_PARAMETER_TRANSPORT_START_LOOP) == 3);
    assert(press(SLATE_CONTROL_PUSH) == PanelAction::redraw);
    assert(runtime.sequencer().row_loop(0) == 2 && runtime.sequencer().row_loop(1) == 2);
    row(2, " AUTO    3    3");
    assert(turn(2, 2) == PanelAction::redraw && runtime.sequencer().row_loop(0) == 4);
    assert(press(SLATE_CONTROL_MENU) == PanelAction::redraw);
    row(0, "TOOLS");
}

SLATE_TEST(performance_panel_capture_edit_and_publication) {
    using namespace slate;
    SynthesisRuntime runtime{};
    assert(runtime.initialize());
    slate_parameter_value companion_mode{};
    companion_mode.discrete = SLATE_PARAMETER_LINEAR_MODE_LINEAR;
    assert(runtime.set_linear_setting(1, SLATE_PARAMETER_LINEAR_MODE, companion_mode));
    SoundPanel panel;
    PresetOperation operation{};
    ApplicationStatus display{};
    PanelConfig config{};
    config.settings.context = &runtime;
    config.settings.write_setting = +[](void* context, uint8_t, uint32_t parameter, slate_parameter_value value, uint32_t now_us) {
        return static_cast<SynthesisRuntime*>(context)->set_transport_setting(parameter, value, now_us);
    };
    config.operation = &operation;
    const auto press = [&](uint8_t button) {
        return panel.accept({0, SLATE_PANEL_BUTTON_EDGE, button, SLATE_PANEL_PRESSED, 0}, runtime, {}, config);
    };
    const auto turn = [&](uint8_t encoder, int8_t steps = 1) {
        return panel.accept({0, SLATE_PANEL_ENCODER_DELTA, encoder, steps, 0}, runtime, {}, config);
    };
    const auto row = [&](uint8_t index, const char* expected) {
        panel.render(display, runtime, config);
        const auto length = std::strlen(expected);
        assert(length <= SLATE_DISPLAY_COLUMNS);
        const char* start = display.cells + index * SLATE_DISPLAY_COLUMNS;
        if (std::memcmp(start, expected, length) != 0)
            std::fprintf(stderr, "LCD row %u expected [%s], got [%.*s] heading [%.*s]\n", index, expected,
                         static_cast<int>(SLATE_DISPLAY_COLUMNS), start, SLATE_DISPLAY_COLUMNS, display.cells);
        assert(std::memcmp(start, expected, length) == 0);
        for (auto column = length; column < SLATE_DISPLAY_COLUMNS; ++column) assert(start[column] == ' ');
    };
    const auto go = [&](uint8_t button) {
        assert(press(button) == PanelAction::redraw);
    };
    const auto edit = [&](uint8_t encoder, int8_t steps = 1) { assert(turn(encoder, steps) == PanelAction::redraw); };

    const auto transport = [&] {
        go(SLATE_CONTROL_SEQ);
        for (uint8_t page = 0; page < SLATE_PARAMETER_PAGE_COUNT; ++page) {
            panel.render(display, runtime);
            if (std::memcmp(display.cells + 2, "SEQ TRANSP", sizeof("SEQ TRANSP") - 1) == 0) break;
            go(SLATE_CONTROL_SEQ);
        }
    };

    transport();
    row(0, "A SEQ TRANSP     2/3");
    row(1, "  CMD  BPM LNCH STAT");
    row(2, "START  120 WRAP STOP");
    row(3, "A:IDLE B:IDLE PUSH");
    assert(turn(3) == PanelAction::none);
    edit(1, 7);
    row(2, "START  127 WRAP STOP");
    edit(2);
    row(2, "START  127  BAR STOP");
    edit(2, -2);
    row(2, "START  127  NOW STOP");
    edit(2, 1);
    row(2, "START  127 WRAP STOP");

    go(SLATE_CONTROL_SEQ);
    row(0, "A SEQ KEY        3/3");
    row(2, "   +0 +0st    C CHRO");
    edit(0, -1);
    edit(3);
    row(2, "   -1 +0st    C  MAJ");
    edit(0);
    edit(3, -1);
    row(2, "   +0 +0st    C CHRO");
    go(SLATE_CONTROL_SEQ);
    row(0, "A SEQ MODE       1/3");
    row(1, " MODE");
    edit(0);
    row(0, "A SEQ MODE      1/10");
    row(1, " MODE TRIG");
    edit(1, 10);
    row(2, "  LIN NOTE");
    row(3, "WAIT CLK");
    go(SLATE_CONTROL_PUSH);
    go(SLATE_CONTROL_SEQ);
    row(0, "A SEQ TRANSP    2/10");
    go(SLATE_CONTROL_SEQ);
    row(0, "A SEQ KEY       3/10");
    go(SLATE_CONTROL_SEQ);
    row(0, "A SEQ ROOT      4/10");
    edit(0, -3);
    row(2, "   57   --   --   --");
    row(3, "   A3");
    edit(0, -56);
    row(3, " C#-1");
    edit(0, 56);
    assert(turn(1) == PanelAction::none && turn(2) == PanelAction::none && turn(3) == PanelAction::none);

    go(SLATE_CONTROL_SEQ);
    row(0, "A SEQ CLOCK     5/10");
    go(SLATE_CONTROL_SEQ);
    row(0, "A SEQ RECORD    6/10");
    row(2, "   57   --   --  ARM");
    row(3, "   A3");
    go(SLATE_CONTROL_PUSH);
    row(2, "   57    0   01 REST");
    edit(3, 2);
    go(SLATE_CONTROL_PUSH);
    row(0, "A SEQ RECORD  ! 6/10");
    go(SLATE_CONTROL_TIMBRE);
    for (uint8_t page = 0; page < 5; ++page) go(SLATE_CONTROL_SEQ);
    row(0, "B SEQ RECORD    6/10");
    row(2, "   --   --   --   --");
    row(3, "REC:A");
    assert(press(SLATE_CONTROL_PUSH) == PanelAction::none);
    go(SLATE_CONTROL_TIMBRE);
    edit(3, -2);
    go(SLATE_CONTROL_PUSH);
    edit(3);
    go(SLATE_CONTROL_PUSH);
    edit(3);
    go(SLATE_CONTROL_PUSH);
    assert(runtime.sequencer().length(0) == 2);

    go(SLATE_CONTROL_SEQ);
    row(0, "A SEQ EDIT      7/10");
    row(2, "   01 REST   --   --");
    row(3, "");
    assert(turn(2) == PanelAction::none && turn(3) == PanelAction::none);
    edit(1, -1);
    edit(2, 7);
    row(2, "   01 NOTE  +07  100");
    row(3, "PUSH/BACK    E4");
    edit(0);
    go(SLATE_CONTROL_TIMBRE);
    row(0, "A SEQ EDIT    ! 7/10");
    go(SLATE_CONTROL_MENU);
    row(2, "   01 REST   --   --");
    row(3, "");
    edit(1, -1);
    edit(2, 7);
    edit(3, 1);
    go(SLATE_CONTROL_PUSH);
    assert(!runtime.sequencer().pending(0));
    assert(runtime.sequencer().accepted_phrase(0)->steps[0].offset == 7);
    go(SLATE_CONTROL_SEQ);
    row(0, "A SEQ COND      8/10");
    go(SLATE_CONTROL_SEQ);
    row(0, "A SEQ STRUCT    9/10");
    go(SLATE_CONTROL_SEQ);
    row(0, "A SEQ LIBRARY  10/10");
    row(3, "E1 SLOT");
    assert(turn(1, 2) == PanelAction::redraw);
    row(2, "    1SAVE+    U  000");
    row(3, "Untitled");
    assert(turn(2, 1) == PanelAction::redraw);
    row(2, "    1SAVE+    V  000");
    row(3, "Vntitled");
    assert(turn(1, -2) == PanelAction::redraw);
    go(SLATE_CONTROL_SEQ);
    row(0, "A SEQ MODE      1/10");
    row(2, "  LIN NOTE");
    go(SLATE_CONTROL_SEQ);
    go(SLATE_CONTROL_SEQ);
    go(SLATE_CONTROL_SEQ);
    row(0, "A SEQ ROOT      4/10");
    row(2, "   57   --   --   --");

    transport();
    go(SLATE_CONTROL_PUSH);
    row(2, "START  127 WRAP PLAY");
    for (auto page = 0; page < 5; ++page) go(SLATE_CONTROL_SEQ);
    row(0, "A SEQ EDIT      7/10");
    edit(2, -1);
    go(SLATE_CONTROL_PUSH);
    row(3, "PEND EDIT   D#4");
    transport();
    edit(0);
    go(SLATE_CONTROL_PUSH);
    assert(runtime.sequencer().pending(0));
    for (auto page = 0; page < 4; ++page) go(SLATE_CONTROL_SEQ);
    row(0, "A SEQ RECORD    6/10");
    go(SLATE_CONTROL_PUSH);
    assert(runtime.sequencer().pending(0));
    go(SLATE_CONTROL_SEQ);
    row(3, "REC:A EDIT  D#4");

    transport();
    edit(0, -1);
    go(SLATE_CONTROL_PUSH);
    row(3, "DROP A? PUSH/BACK");
    assert(turn(0) == PanelAction::none);
    go(SLATE_CONTROL_MENU);
    row(3, "A:IDLE B:IDLE REC:A");
    assert(runtime.sequencer().capture_owner() == 0 && runtime.sequencer().pending(0));
    go(SLATE_CONTROL_PUSH);
    go(SLATE_CONTROL_TIMBRE);
    for (uint8_t page = 0; page < 6; ++page) go(SLATE_CONTROL_SEQ);
    row(0, "B SEQ TRANSP    2/10");
    row(3, "A:IDLE B:IDLE REC:A");
    go(SLATE_CONTROL_PUSH);
    go(SLATE_CONTROL_PUSH);
    row(2, "START  127 WRAP PLAY");
    assert(runtime.sequencer().pending(0) &&
           runtime.sequencer().capture_owner() == SequencerRuntime::no_capture_owner);
}

SLATE_TEST(performance_panel_full_capture_and_external_commands) {
    using namespace slate;
    reset_fixture();
    slate_midi_capture_init();
    SynthesisRuntime runtime{};
    assert(runtime.initialize());
    MidiService midi{};
    initialize_midi(midi);
    SoundPanel panel;
    PresetOperation operation{};
    PanelConfig config{};
    config.operation = &operation;
    ApplicationStatus display{};
    const auto press = [&](uint8_t button) {
        return panel.accept({fake.current_time_us, SLATE_PANEL_BUTTON_EDGE, button, SLATE_PANEL_PRESSED, 0},
                            runtime, {}, config);
    };
    const auto turn = [&](uint8_t encoder, int8_t steps) {
        return panel.accept({fake.current_time_us, SLATE_PANEL_ENCODER_DELTA, encoder, steps, 0},
                            runtime, {}, config);
    };
    const auto shows = [&](uint8_t row, const char* text) {
        panel.render(display, runtime, config);
        return std::strncmp(display.cells + row * SLATE_DISPLAY_COLUMNS, text, std::strlen(text)) == 0;
    };
    const auto usb = [&](uint8_t cin, uint8_t status, uint8_t key = 0, uint8_t velocity = 0) {
        assert(fake.midi_capture_records[SLATE_MIDI_USB].try_push(
            {fake.current_time_us, fake.capture_generation[SLATE_MIDI_USB], {cin, status, key, velocity}}));
        for (uint8_t pass = 0; pass < SLATE_MIDI_PORT_COUNT; ++pass) service_midi(midi, fake.current_time_us);
    };
    const auto render = [&] {
        slate_audio_frame frames[SLATE_AUDIO_BLOCK_FRAMES]{};
        runtime.render_audio(midi, frames, SLATE_AUDIO_BLOCK_FRAMES, fake.current_time_us);
    };
    slate_parameter_value source{};
    source.discrete = SLATE_PARAMETER_TRANSPORT_CLOCK_SOURCE_USB;
    assert(runtime.set_transport_setting(SLATE_PARAMETER_TRANSPORT_CLOCK_SOURCE, source, fake.current_time_us));

    assert(press(SLATE_CONTROL_TIMBRE) == PanelAction::redraw);
    assert(press(SLATE_CONTROL_SEQ) == PanelAction::redraw);
    assert(turn(0, 1) == PanelAction::redraw);
    for (uint8_t page = 0; page < 5; ++page) assert(press(SLATE_CONTROL_SEQ) == PanelAction::redraw);
    assert(shows(0, "B SEQ RECORD"));
    assert(press(SLATE_CONTROL_PUSH) == PanelAction::redraw);
    for (uint8_t index = 0; index < linear_phrase_capacity; ++index)
        assert(press(SLATE_CONTROL_PUSH) == PanelAction::redraw);
    assert(shows(2, "   60   64   --  FIN") && shows(3, "   C4  FULL FIN/CANC"));
    assert(press(SLATE_CONTROL_SEQ) == PanelAction::redraw && shows(2, "   --   --   --   --"));
    assert(press(SLATE_CONTROL_SEQ) == PanelAction::redraw && shows(0, "B SEQ COND"));
    assert(press(SLATE_CONTROL_SEQ) == PanelAction::redraw && shows(0, "B SEQ STRUCT"));
    assert(press(SLATE_CONTROL_SEQ) == PanelAction::redraw && shows(0, "B SEQ LIBRARY"));
    assert(press(SLATE_CONTROL_SEQ) == PanelAction::redraw && shows(0, "B SEQ MODE"));
    assert(turn(0, -1) == PanelAction::redraw);
    slate_parameter_value capture_mode{};
    assert(runtime.sequencer().read_setting(1, SLATE_PARAMETER_LINEAR_MODE, capture_mode));
    assert(capture_mode.discrete == SLATE_PARAMETER_LINEAR_MODE_LINEAR);
    assert(shows(3, "REC:B"));
    const auto transport = [&] {
        panel.render(display, runtime);
        for (uint8_t page = 0; page < SLATE_PARAMETER_PAGE_COUNT &&
             std::strncmp(display.cells + 2, "SEQ TRANSP", 10) != 0; ++page) {
            assert(press(SLATE_CONTROL_SEQ) == PanelAction::redraw);
            panel.render(display, runtime);
        }
        assert(std::strncmp(display.cells + 2, "SEQ TRANSP", 10) == 0);
    };
    transport();
    usb(0x09, 0x90, 60, 100);
    render();
    assert(shows(3, "A:GATE B:IDLE REC:B"));
    assert(turn(0, 2) == PanelAction::redraw && shows(2, " CONT  120 WRAP STOP"));
    assert(press(SLATE_CONTROL_PUSH) == PanelAction::redraw && shows(3, "DROP B? PUSH/BACK"));
    usb(SLATE_MIDI_USB_SINGLE_BYTE, SLATE_MIDI_START);
    usb(SLATE_MIDI_USB_SINGLE_BYTE, SLATE_MIDI_CLOCK);
    render();
    assert(shows(2, " CONT  120 WRAP WAIT") && shows(3, "A:GATE B:IDLE PUSH"));
    assert(runtime.sequencer().length(1) == 0);
    fake.current_time_us += 150'000;
    render();
    assert(shows(2, " CONT  120 WRAP LOST") && shows(3, "CLOCK LOST - FROZEN"));
    assert(runtime.gate_open(0));

    assert(press(SLATE_CONTROL_MENU) == PanelAction::redraw && shows(3, "CLK LOST"));
    usb(SLATE_MIDI_USB_SINGLE_BYTE, SLATE_MIDI_STOP);
    render();
    transport();
    assert(shows(3, "A:GATE B:IDLE PUSH"));

    assert(slate::KernelStateProbe::handoff(runtime).replace_linear_phrase(1, {{SequencerRuntime::default_note()}, 1}));
    assert(press(SLATE_CONTROL_SEQ) == PanelAction::redraw && shows(0, "B SEQ KEY"));
    assert(press(SLATE_CONTROL_SEQ) == PanelAction::redraw && shows(0, "B SEQ ROOT"));
    usb(0x09, 0x91, 67, 100);
    render();
    assert(shows(3, "   C4   C4    OVR:G4"));
    assert(press(SLATE_CONTROL_SEQ) == PanelAction::redraw);
    assert(press(SLATE_CONTROL_SEQ) == PanelAction::redraw);
    assert(press(SLATE_CONTROL_SEQ) == PanelAction::redraw);
    assert(shows(3, "             G4"));
    assert(turn(2, 127) == PanelAction::redraw && shows(3, "PUSH/BACK    G9"));
    assert(press(SLATE_CONTROL_MENU) == PanelAction::redraw && shows(3, "             G4"));
    usb(0x08, 0x81, 67);
    render();
    assert(shows(3, "             C4"));
    transport();

    usb(SLATE_MIDI_USB_SINGLE_BYTE, SLATE_MIDI_START);
    usb(SLATE_MIDI_USB_SINGLE_BYTE, SLATE_MIDI_CLOCK);
    render();
    assert(slate::KernelStateProbe::handoff(runtime).edit_linear_step(1, 0, {LinearStepKind::rest, 0, 100}));
    fake.current_time_us += 150'000;
    render();
    for (auto page = 0; page < 5; ++page) assert(press(SLATE_CONTROL_SEQ) == PanelAction::redraw);
    assert(shows(0, "B SEQ EDIT"));
    assert(shows(3, "PEND EDIT LOST") && runtime.gate_open(0));
    assert(slate::KernelStateProbe::handoff(runtime).edit_linear_step(1, 0, {LinearStepKind::note, 7, 100}));
    assert(shows(3, "PEND EDIT LOST") && runtime.gate_open(0));
}

SLATE_TEST(editor_layout_keeps_full_values_and_page_position) {
    using namespace slate;
    SynthesisRuntime runtime{};
    assert(runtime.initialize());
    SoundPanel panel;
    ApplicationStatus display{};
    const auto press = [&](uint8_t button) {
        const auto action = panel.accept({0, SLATE_PANEL_BUTTON_EDGE, button, SLATE_PANEL_PRESSED, 0}, runtime);
        if (button == SLATE_CONTROL_PERF) {
            assert(action == PanelAction::none);
            assert(panel.accept({0, SLATE_PANEL_BUTTON_EDGE, button, SLATE_PANEL_RELEASED, 0}, runtime) ==
                   PanelAction::redraw);
        } else assert(action == PanelAction::redraw);
    };
    const auto check_row = [&](uint32_t row, const char* expected) {
        assert(std::strlen(expected) == SLATE_DISPLAY_COLUMNS);
        panel.render(display, runtime);
        if (std::memcmp(display.cells + row * SLATE_DISPLAY_COLUMNS, expected, SLATE_DISPLAY_COLUMNS) != 0)
            std::fprintf(stderr, "row %u expected [%.20s], got [%.20s]\n", row, expected,
                         reinterpret_cast<const char*>(display.cells + row * SLATE_DISPLAY_COLUMNS));
        assert(std::memcmp(display.cells + row * SLATE_DISPLAY_COLUMNS, expected, SLATE_DISPLAY_COLUMNS) == 0);
    };
    const auto set = [&](uint32_t parameter, slate_parameter_value value) {
        const auto result = runtime.set_parameter(0, parameter, value);
        assert(result == ControlStageStatus::staged || result == ControlStageStatus::unchanged);
    };

    set(SLATE_PARAMETER_ENGINE_SUB_OSC_PULSE_LEVEL, {0.5f});
    set(SLATE_PARAMETER_ENGINE_SUB_OSC_SUB_LEVEL, {1.0f});
    set(SLATE_PARAMETER_ENGINE_SUB_OSC_NOISE_LEVEL, {1.0f});
    check_row(0, "A SUB MIX        1/6");
    check_row(1, " SAW PULS  SUB NOIS ");
    check_row(2, "100%  50% 100% 100% ");
    assert(panel.accept({0, SLATE_PANEL_ENCODER_DELTA, 1, 50, 0}, runtime) == PanelAction::redraw);
    check_row(1, " SAW PULS  SUB NOIS ");
    check_row(2, "100% 100% 100% 100% ");
    check_row(3, "                    ");
    assert(panel.accept({0, SLATE_PANEL_ENCODER_DELTA, 1, -1, 0}, runtime) == PanelAction::redraw);
    check_row(0, "A SUB MIX        1/6");
    check_row(1, " SAW PULS  SUB NOIS ");
    check_row(2, "100%  99% 100% 100% ");
    check_row(3, "                    ");

    press(SLATE_CONTROL_SOUND);
    check_row(0, "A SUB OSC        2/6");
    slate_parameter_value choice{};
    choice.discrete = SLATE_PARAMETER_ENGINE_SUB_OSC_SUB_SHAPE_SUB_2OCT_NARROW;
    set(SLATE_PARAMETER_ENGINE_SUB_OSC_SUB_SHAPE, choice);
    check_row(1, " PW  SHAP REG  DIR  ");
    check_row(2, "50%  2NRW  8'  OFF  ");
    choice.discrete = 24;
    set(SLATE_PARAMETER_ENGINE_SUB_PITCH_BEND_RANGE, choice);
    press(SLATE_CONTROL_SOUND);
    check_row(0, "A SUB ART        3/6");
    check_row(1, "TRAN PORT   GLD BEND");
    check_row(2, "RTRG  OFF 0.10s 24st");
    press(SLATE_CONTROL_SOUND);
    check_row(0, "A SUB UTILITY    4/6");
    check_row(1, " BASE  WDTH         ");
    check_row(2, "   20 18.9K         ");
    check_row(3, "BYPASS              ");
    assert(panel.accept({0, SLATE_PANEL_ENCODER_DELTA, 0, 1, 0}, runtime) == PanelAction::redraw);
    check_row(2, "   21 18.9K         ");
    check_row(3, "                    ");
    press(SLATE_CONTROL_SOUND);
    set(SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF, {1.0f});
    set(SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_RESONANCE, {1.0f});
    set(SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_TRACK, {-1.0f});
    set(SLATE_PARAMETER_ENV_FILTER_AMOUNT, {1.0f});
    check_row(0, "A SUB Low-pass   5/6");
    check_row(1, "  CUT  RES TRK% ENV%");
    check_row(2, "18.9K 100% -100 +100");
    check_row(3, "                    ");
    press(SLATE_CONTROL_TIMBRE);
    for (uint8_t page = 0; page < 4; ++page) press(SLATE_CONTROL_SOUND);
    check_row(0, "B SUB Low-pass   5/6");
    assert(panel.accept({0, SLATE_PANEL_ENCODER_DELTA, 3, -1, 0}, runtime) == PanelAction::redraw);
    check_row(1, "  CUT  RES TRK% ENV%");
    check_row(2, " 2420  15%  +50   -1");
    assert(runtime.pending_controls(1)->values[SLATE_ENGINE_PARAMETER_SUB_ENV_FILTER_AMOUNT].continuous < 0.0f);
    press(SLATE_CONTROL_TIMBRE);
    check_row(2, "18.9K 100% -100 +100");
    press(SLATE_CONTROL_SOUND);
    check_row(0, "A SUB FILTER     6/6");
    check_row(1, "TYPE DRIV BASS DTYP ");
    check_row(2, "CL12   0%   -- SOFT ");
    assert(panel.accept({0, SLATE_PANEL_ENCODER_DELTA, 2, 1, 0}, runtime) == PanelAction::none);
    assert(panel.accept({0, SLATE_PANEL_ENCODER_DELTA, 3, 1, 0}, runtime) == PanelAction::redraw);
    assert(panel.accept({0, SLATE_PANEL_ENCODER_DELTA, 0, 1, 0}, runtime) == PanelAction::redraw);
    check_row(2, "LD24   0%  OFF WARM ");
    assert(panel.accept({0, SLATE_PANEL_ENCODER_DELTA, 1, 1, 0}, runtime) == PanelAction::redraw);
    assert(panel.accept({0, SLATE_PANEL_ENCODER_DELTA, 2, 1, 0}, runtime) == PanelAction::redraw);
    assert(panel.accept({0, SLATE_PANEL_ENCODER_DELTA, 3, 1, 0}, runtime) == PanelAction::redraw);
    check_row(2, "LD24   1%   ON HARD ");
    assert(panel.accept({0, SLATE_PANEL_ENCODER_DELTA, 0, 1, 0}, runtime) == PanelAction::redraw);
    check_row(2, "MS20   1%   -- HARD ");
    press(SLATE_CONTROL_SOUND);
    check_row(0, "A SUB MIX        1/6");
    assert(panel.accept({0, SLATE_PANEL_BUTTON_EDGE, SLATE_CONTROL_PERF, SLATE_PANEL_PRESSED, 0}, runtime) ==
           PanelAction::none);
    check_row(0, "A SUB MIX        1/6");
    assert(panel.accept({0, SLATE_PANEL_BUTTON_EDGE, SLATE_CONTROL_SOUND, SLATE_PANEL_PRESSED, 0}, runtime) ==
           PanelAction::redraw);
    check_row(0, "A SUB Low-pass   5/6");
    assert(panel.accept({0, SLATE_PANEL_BUTTON_EDGE, SLATE_CONTROL_PERF, SLATE_PANEL_RELEASED, 0}, runtime) ==
           PanelAction::none);
    check_row(0, "A SUB Low-pass   5/6");
    assert(panel.accept({0, SLATE_PANEL_BUTTON_EDGE, SLATE_CONTROL_PERF, SLATE_PANEL_PRESSED, 0}, runtime) ==
           PanelAction::none);
    assert(panel.accept({0, SLATE_PANEL_BUTTON_EDGE, SLATE_CONTROL_ENV, SLATE_PANEL_PRESSED, 0}, runtime) ==
           PanelAction::redraw);
    check_row(0, "A SUB FILT ENV   2/2");
    assert(panel.accept({0, SLATE_PANEL_BUTTON_EDGE, SLATE_CONTROL_PERF, SLATE_PANEL_RELEASED, 0}, runtime) ==
           PanelAction::none);
    check_row(0, "A SUB FILT ENV   2/2");
    press(SLATE_CONTROL_MENU);
    check_row(0, "A SUB Low-pass   5/6");
    press(SLATE_CONTROL_SOUND);
    check_row(0, "A SUB FILTER     6/6");
    press(SLATE_CONTROL_SOUND);
    check_row(0, "A SUB MIX        1/6");
    press(SLATE_CONTROL_PERF);
    check_row(0, "PERF DYNAMICS  A 1/5");
    check_row(1, " VCA% VCF% ALVL AFLT");
    check_row(2, " +50%  +0%  1.9  50%");
    set(SLATE_PARAMETER_ENGINE_SUB_VELOCITY_VCA_DEPTH, {1.0f});
    set(SLATE_PARAMETER_ENGINE_SUB_VELOCITY_VCF_DEPTH, {-1.0f});
    check_row(2, "+100%-100%  1.9  50%");
    assert(panel.accept({0, SLATE_PANEL_ENCODER_DELTA, 0, -1, 0}, runtime) == PanelAction::redraw);
    assert(panel.accept({0, SLATE_PANEL_ENCODER_DELTA, 1, 1, 0}, runtime) == PanelAction::redraw);
    check_row(2, " +99% -99%  1.9  50%");
    press(SLATE_CONTROL_TIMBRE);
    check_row(0, "PERF DYNAMICS  B 1/5");
    check_row(2, " +50%  +0%  1.9  50%");
    press(SLATE_CONTROL_TIMBRE);
    press(SLATE_CONTROL_PERF);
    check_row(0, "PERF OUTPUT    A 2/5");
    check_row(1, " LEVL MUTE VCRV  ENG");
    check_row(2, "  0.0  OFF  +0%  SUB");
    set(SLATE_PARAMETER_OUTPUT_TIMBRE_LEVEL, {-60.0f});
    check_row(2, "-60.0  OFF  +0%  SUB");
    assert(panel.accept({0, SLATE_PANEL_ENCODER_DELTA, 0, 1, 0}, runtime) == PanelAction::redraw);
    assert(panel.accept({0, SLATE_PANEL_ENCODER_DELTA, 1, 1, 0}, runtime) == PanelAction::redraw);
    assert(panel.accept({0, SLATE_PANEL_ENCODER_DELTA, 3, 1, 0}, runtime) == PanelAction::redraw);
    check_row(2, "-59.5   ON  +0% ACID");
    press(SLATE_CONTROL_MENU);
    assert(runtime.bound_engine(0) == EngineId::subtractive);
    check_row(2, "-59.5   ON  +0%  SUB");
    press(SLATE_CONTROL_TIMBRE);
    check_row(0, "PERF DYNAMICS  B 1/5");
    check_row(2, " +50%  +0%  1.9  50%");
    press(SLATE_CONTROL_TIMBRE);
    press(SLATE_CONTROL_SOUND);
    check_row(0, "A SUB MIX        1/6");
    press(SLATE_CONTROL_TIMBRE);
    check_row(0, "B SUB Low-pass   5/6");
    check_row(2, " 2420  15%  +50   -1");

    press(SLATE_CONTROL_TIMBRE);
    press(SLATE_CONTROL_ENV);
    press(SLATE_CONTROL_ENV);
    set(SLATE_PARAMETER_ENV_AMP_SUSTAIN_RAMP_TARGET, {1.0f});
    set(SLATE_PARAMETER_ENV_AMP_RELEASE_DURATION, {16.0f});
    check_row(0, "A SUB AMP ADSR   1/2");
    check_row(1, " ATK  DEC  SUS  REL ");
    check_row(2, " 10m 200m    1 16.0 ");
    press(SLATE_CONTROL_ENV);
    check_row(0, "A SUB FILT ENV   2/2");
    press(SLATE_CONTROL_ENV);
    check_row(0, "A SUB AMP ADSR   1/2");
}

SLATE_TEST(physical_encoder_turns_accelerate_long_parameter_edits) {
    using namespace slate;
    reset_fixture();
    SynthesisRuntime synthesis{};
    TestApplication application{synthesis};
    assert(application.initialize());
    slate_parameter_value engine{};
    engine.discrete = SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE_ACID;
    assert(select_engine(synthesis, 1, engine, true) == ControlStageStatus::staged);
    render_application_audio(application);
    assert(synthesis.bound_engine(1) == EngineId::acid);

    SoundPanel panel;
    uint32_t time_us = UINT32_MAX - 100'000;
    const auto press = [&](uint8_t button) {
        const auto action = panel.accept({time_us, SLATE_PANEL_BUTTON_EDGE, button, SLATE_PANEL_PRESSED, 0}, synthesis);
        if (button == SLATE_CONTROL_PERF) {
            assert(action == PanelAction::none);
            assert(panel.accept({time_us, SLATE_PANEL_BUTTON_EDGE, button, SLATE_PANEL_RELEASED, 0}, synthesis) ==
                   PanelAction::redraw);
        } else {
            assert(action == PanelAction::redraw);
        }
    };
    const auto turn = [&](uint8_t encoder, uint32_t interval_us, int8_t delta = 1,
                          uint8_t flags = SLATE_PANEL_PHYSICAL_DETENT) {
        time_us += interval_us;
        assert(panel.accept({time_us, SLATE_PANEL_ENCODER_DELTA, encoder, delta, flags}, synthesis) ==
               PanelAction::redraw);
    };
    const auto position = [&](uint8_t timbre, uint32_t parameter) {
        const auto* snapshot = synthesis.pending_controls(timbre);
        if (snapshot == nullptr) snapshot = synthesis.active_controls(timbre);
        const auto* value = control_parameter(snapshot->view(), parameter);
        uint16_t index = 0;
        assert(value && slate_parameter_editor_index(parameter, value->continuous, false, &index));
        return index;
    };

    constexpr uint32_t slide = SLATE_PARAMETER_ENGINE_ACID_SLIDE_TIME;
    constexpr uint32_t decay = SLATE_PARAMETER_ENV_FILTER_DECAY_DURATION;
    constexpr uint32_t accent = SLATE_PARAMETER_ACCENT_LEVEL;
    press(SLATE_CONTROL_TIMBRE);
    press(SLATE_CONTROL_PERF);
    press(SLATE_CONTROL_SOUND);
    const auto fastest = [](uint32_t parameter) {
        uint16_t last = 0;
        assert(slate_parameter_editor_index(parameter, slate_parameters[parameter].maximum, false, &last));
        return (last + 1) / 24;
    };
    const int slide_fast = fastest(slide), decay_fast = fastest(decay), accent_fast = fastest(accent);
    assert(slide_fast > 12 && decay_fast > 12 && accent_fast > 1);
    const auto initial_slide = position(1, slide);
    turn(1, 0);                         // First detent.
    turn(1, 120'000);                    // Slow detents keep single steps across timer rollover.
    assert(position(1, slide) == initial_slide + 2);
    turn(1, 70'000);                     // Half speed.
    const int half = 1 + static_cast<int>((slide_fast - 1) * 0.25f + 0.5f);
    assert(half > 1 && position(1, slide) == initial_slide + 2 + half);
    turn(1, 20'000);
    assert(position(1, slide) == initial_slide + 2 + half + slide_fast);
    turn(1, 15'000, -1);                 // Reversal starts at one step.
    assert(position(1, slide) == initial_slide + 1 + half + slide_fast);
    turn(1, 15'000, -1);
    assert(position(1, slide) == initial_slide + 1 + half);
    turn(1, 15'000, static_cast<int8_t>(1 - half), 0);  // Injected edits use the exact requested count.
    turn(1, 15'000, -1, 0);
    turn(1, 15'000, -1);
    assert(position(1, slide) == initial_slide);

    press(SLATE_CONTROL_ENV);
    press(SLATE_CONTROL_ENV);           // ENV FILT ENV
    const auto initial_decay = position(1, decay);
    turn(1, 15'000, -1);
    turn(1, 15'000, -1);
    assert(position(1, decay) == initial_decay - 1 - decay_fast);
    press(SLATE_CONTROL_PERF);          // PERF DYNAMICS
    const auto initial_accent = position(1, accent);
    turn(2, 15'000);
    turn(2, 15'000);
    assert(position(1, accent) == initial_accent + 1 + accent_fast);
    press(SLATE_CONTROL_ENV);           // Recall ENV FILT ENV.
    turn(1, 15'000, -1);
    assert(position(1, decay) == initial_decay - 2 - decay_fast);
    for (unsigned detent = 0; detent < 50; ++detent) turn(1, 15'000, -1);
    assert(position(1, decay) == 0);
    turn(1, 15'000);
    panel.cancel_menu();                // Also used to reconcile physical input loss.
    turn(1, 15'000);
    assert(position(1, decay) == 2);
    assert(panel.accept({time_us, SLATE_PANEL_BUTTON_EDGE, SLATE_CONTROL_PERF, SLATE_PANEL_PRESSED, 0}, synthesis) ==
           PanelAction::none);
    turn(1, 15'000);
    assert(position(1, decay) == 3);

    panel.report_program_change(FatStatus::confirmation, Kind::program, 1, 1);
    assert(panel.clear_program_result());
    assert(panel.accept({time_us, SLATE_PANEL_BUTTON_EDGE, SLATE_CONTROL_PERF, SLATE_PANEL_RELEASED, 0}, synthesis) ==
           PanelAction::none);

    press(SLATE_CONTROL_ENV);
    constexpr uint32_t amp_decay = SLATE_PARAMETER_ENV_AMP_DECAY_DURATION;
    turn(1, 15'000);
    press(SLATE_CONTROL_TIMBRE);
    const auto companion_decay = position(0, amp_decay);
    turn(1, 15'000);
    assert(position(0, amp_decay) == companion_decay + 1);
}

SLATE_TEST(editor_refreshes_external_and_rejected_publications) {
    slate::SynthesisRuntime synthesis{};
    TestApplication application{synthesis};
    assert(application.initialize());
#if defined(SLATE_TIMING)
    Access::open_sound_editor(application);
#endif

    slate_parameter_value values[SLATE_ENGINE_PARAMETER_SUB_COUNT];
    const auto* active = synthesis.active_controls(0);
    std::memcpy(values, active->values, sizeof(values));
    const auto saw = SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_OSC_SAW_LEVEL;
    values[saw].continuous = 0.25f;
    const auto* engine = slate::compiled_engine(slate::EngineId::subtractive);
    assert(engine != nullptr);
    assert(slate::KernelStateProbe::controls(synthesis).stage(0, *engine, values, SLATE_ENGINE_PARAMETER_SUB_COUNT) ==
           slate::ControlStageStatus::staged);

    fake.current_time_us += 250000;
    Access::service_status(application);
    slate::SoundPanel expected_panel;
    slate::ApplicationStatus expected{};
    expected_panel.render(expected, synthesis);
    assert(std::memcmp(fake.displayed_cells, expected.cells, sizeof(fake.displayed_cells)) == 0);
    const char* const saw_label = fake.displayed_cells + SLATE_DISPLAY_COLUMNS;
    const char* const saw_value = fake.displayed_cells + 2 * SLATE_DISPLAY_COLUMNS;
    const auto shows_saw = [&](const char* value) {
        const size_t length = std::strlen(value);
        return std::memcmp(saw_label, " SAW", 4) == 0 &&
               std::memcmp(saw_value + 4 - length, value, length) == 0;
    };
    assert(shows_saw("25%"));

    values[saw].continuous = 1.0f;
    assert(slate::KernelStateProbe::controls(synthesis).stage(0, *engine, values, SLATE_ENGINE_PARAMETER_SUB_COUNT) ==
           slate::ControlStageStatus::unchanged);
    fake.current_time_us += 250000;
    Access::service_status(application);
    expected_panel.render(expected, synthesis);
    assert(std::memcmp(fake.displayed_cells, expected.cells, sizeof(fake.displayed_cells)) == 0);
    assert(shows_saw("100%"));

    values[saw].continuous = 0.25f;
    assert(slate::KernelStateProbe::controls(synthesis).stage(0, *engine, values, SLATE_ENGINE_PARAMETER_SUB_COUNT) ==
           slate::ControlStageStatus::staged);
    slate::KernelStateProbe::kernel(synthesis).prepare_block(slate::KernelStateProbe::controls(synthesis), SLATE_AUDIO_BLOCK_FRAMES);
    assert(synthesis.active_controls(0)->values[saw].continuous == 0.25f);
    fake.current_time_us += 250000;
    Access::service_status(application);
    expected_panel.render(expected, synthesis);
    assert(std::memcmp(fake.displayed_cells, expected.cells, sizeof(fake.displayed_cells)) == 0);
    assert(shows_saw("25%"));

    values[saw].continuous = -1.0f;
    assert(slate::KernelStateProbe::controls(synthesis).stage(0, *engine, values, SLATE_ENGINE_PARAMETER_SUB_COUNT) ==
           slate::ControlStageStatus::invalid_value);
    fake.current_time_us += 250000;
    Access::service_status(application);
    expected_panel.render(expected, synthesis);
    assert(std::memcmp(fake.displayed_cells, expected.cells, sizeof(fake.displayed_cells)) == 0);
    assert(shows_saw("25%"));
}

SLATE_TEST(utility_window_publication_boundaries) {
    using namespace slate;
    SynthesisRuntime runtime{};
    assert(runtime.initialize());
    constexpr auto base_id = SLATE_PARAMETER_FILTER_UTILITY_BASE;
    constexpr auto width_id = SLATE_PARAMETER_FILTER_UTILITY_WIDTH;
    const auto publish = [&] { KernelStateProbe::kernel(runtime).prepare_block(slate::KernelStateProbe::controls(runtime), SLATE_AUDIO_BLOCK_FRAMES); };
    const auto write_hz = [&](uint32_t id, float hz) {
        slate_parameter_value value{};
        assert(slate_parameter_from_physical(id, hz, &value.continuous));
        const auto status = runtime.set_parameter(0, id, value);
        assert(status == ControlStageStatus::staged || status == ControlStageStatus::unchanged);
        publish();
    };
    const auto physical = [&](uint32_t id) {
        float hz = 0;
        const auto* value = control_parameter(runtime.active_controls(0)->view(), id);
        assert(value && slate_parameter_to_physical(id, value->continuous, &hz));
        return hz;
    };
    SoundPanel panel;
    for (unsigned page = 0; page < 3; ++page)
        panel.accept({0, SLATE_PANEL_BUTTON_EDGE, SLATE_CONTROL_SOUND, SLATE_PANEL_PRESSED, 0}, runtime);
    ApplicationStatus display{};
    panel.render(display, runtime);
    assert(std::strncmp(display.cells + 3 * SLATE_DISPLAY_COLUMNS, "BYPASS", 6) == 0);
    assert(runtime.active_controls(0)->prepared.utility.bypass());
    write_hz(base_id, 500);
    assert(!runtime.active_controls(0)->prepared.utility.bypass());
    assert(std::fabs(physical(width_id) - 18400) < 0.05f);
    for (const auto& setting : {std::pair<float, float>{500, 500}, {500, 1000}, {500, 2000}, {1000, 1000}}) {
        write_hz(base_id, setting.first);
        write_hz(width_id, setting.second);
        assert(std::fabs(physical(base_id) - setting.first) < 0.05f);
        assert(std::fabs(physical(width_id) - setting.second) < 0.05f);
    }
    write_hz(base_id, 18900);
    assert(physical(base_id) <= 18880 && std::fabs(physical(base_id) - 18880) < 0.05f);
    assert(physical(width_id) >= 20 && physical(base_id) + physical(width_id) <= 18900);
    write_hz(width_id, 18900);
    assert(physical(base_id) + physical(width_id) <= 18900);
    const auto saturated = *runtime.active_controls(0);
    assert(runtime.set_parameter(0, base_id, {1}) == ControlStageStatus::unchanged);
    assert(runtime.pending_controls(0) == nullptr);
    assert(runtime.active_controls(0)->generation == saturated.generation);
    write_hz(base_id, 20);
    assert(std::fabs(physical(width_id) - 20) < 0.05f);
    write_hz(width_id, 18900);
    assert(runtime.active_controls(0)->prepared.utility.bypass());
    assert(runtime.active_controls(1)->prepared.utility.bypass());
    // Whole-control publication uses the same coupled rule as single edits.
    slate_parameter_value values[SLATE_ENGINE_PARAMETER_SUB_COUNT];
    std::memcpy(values, runtime.active_controls(0)->values, sizeof(values));
    values[SLATE_ENGINE_PARAMETER_SUB_FILTER_UTILITY_BASE].continuous = 1;
    assert(slate::KernelStateProbe::controls(runtime).stage(0, *compiled_engine(EngineId::subtractive), values,
        SLATE_ENGINE_PARAMETER_SUB_COUNT) == ControlStageStatus::staged);
    publish();
    assert(physical(base_id) + physical(width_id) <= 18900);
    const auto check_values = [&](const char* expected) {
        panel.render(display, runtime);
        assert(std::strlen(expected) == SLATE_DISPLAY_COLUMNS);
        assert(std::memcmp(display.cells + SLATE_DISPLAY_COLUMNS, " BASE  WDTH         ", SLATE_DISPLAY_COLUMNS) == 0);
        assert(std::memcmp(display.cells + 2 * SLATE_DISPLAY_COLUMNS, expected, SLATE_DISPLAY_COLUMNS) == 0);
    };
    write_hz(base_id, 4000);
    write_hz(width_id, 14000);
    check_values(" 4000 14.0K         ");
    write_hz(base_id, 14000);
    check_values("14.0K  4900         ");
    write_hz(width_id, 500);
    write_hz(base_id, 9999);
    check_values(" 9999   500         ");
    write_hz(base_id, 10000);
    check_values("10.0K   500         ");
}

SLATE_TEST(utility_panel_edits_sounding_sub) {
    using namespace slate;
    constexpr uint8_t timbre = 1;
    constexpr uint16_t frames = SLATE_AUDIO_BLOCK_FRAMES;
    constexpr auto base = SLATE_ENGINE_PARAMETER_SUB_FILTER_UTILITY_BASE;
    constexpr auto width = SLATE_ENGINE_PARAMETER_SUB_FILTER_UTILITY_WIDTH;
    SynthesisRuntime runtime{};
    assert(runtime.initialize());
    const auto* untouched = runtime.active_controls(0);
    slate_parameter_value values[SLATE_ENGINE_PARAMETER_SUB_COUNT];
    std::memcpy(values, runtime.active_controls(timbre)->values, sizeof(values));
    values[SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_OSC_SAW_LEVEL].continuous = 0;
    values[SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_OSC_NOISE_LEVEL].continuous = 1;
    values[SLATE_ENGINE_PARAMETER_SUB_FILTER_SYNTHESIS_LOWPASS_CUTOFF].continuous = 1;
    values[SLATE_ENGINE_PARAMETER_SUB_FILTER_SYNTHESIS_LOWPASS_RESONANCE].continuous = 0;
    values[SLATE_ENGINE_PARAMETER_SUB_FILTER_SYNTHESIS_LOWPASS_TRACK].continuous = 0;
    values[SLATE_ENGINE_PARAMETER_SUB_ENV_FILTER_AMOUNT].continuous = 0;
    values[SLATE_ENGINE_PARAMETER_SUB_MOD_ROUTE_01_DEPTH].continuous = 0;
    values[SLATE_ENGINE_PARAMETER_SUB_ENV_AMP_DECAY_DURATION].continuous = 0;
    values[SLATE_ENGINE_PARAMETER_SUB_ENV_AMP_SUSTAIN_RAMP_TARGET].continuous = 1;
    assert(slate_parameter_from_physical(SLATE_PARAMETER_FILTER_UTILITY_BASE, 500, &values[base].continuous));
    assert(slate_parameter_from_physical(SLATE_PARAMETER_FILTER_UTILITY_WIDTH, 500, &values[width].continuous));
    assert(slate::KernelStateProbe::controls(runtime).stage(timbre, *compiled_engine(EngineId::subtractive), values,
           SLATE_ENGINE_PARAMETER_SUB_COUNT) == ControlStageStatus::staged);
    KernelStateProbe::kernel(runtime).prepare_block(slate::KernelStateProbe::controls(runtime), frames);
    const auto note = KernelStateProbe::kernel(runtime).admit_note(timbre, {{runtime.sound_incarnation(timbre),
        EngineActionKind::note_on, StepKind::none, SharedPitchService::from_key(60), 127, 0, 0}, 0}, frames);
    assert(note.status == CoreStatus::applied);
    float samples[frames];
    render_mono_for_test(KernelStateProbe::kernel(runtime), samples, frames, {frames, 0});

    SoundPanel panel;
    const auto press = [&](uint8_t button) {
        assert(panel.accept({0, SLATE_PANEL_BUTTON_EDGE, button, SLATE_PANEL_PRESSED, 0}, runtime) == PanelAction::redraw);
    };
    const auto turn = [&](uint8_t encoder, int8_t detents) {
        assert(panel.accept({0, SLATE_PANEL_ENCODER_DELTA, encoder, detents, 0}, runtime) == PanelAction::redraw);
    };
    const auto shows = [&](const char* heading, uint32_t end, const char* label, const char* hz) {
        ApplicationStatus display{};
        panel.render(display, runtime);
        const auto* label_end = display.cells + SLATE_DISPLAY_COLUMNS + end;
        const auto* value_end = label_end + SLATE_DISPLAY_COLUMNS;
        assert(std::strncmp(display.cells, heading, std::strlen(heading)) == 0);
        assert(std::memcmp(label_end - std::strlen(label), label, std::strlen(label)) == 0);
        assert(std::memcmp(value_end - std::strlen(hz), hz, std::strlen(hz)) == 0);
    };
    const auto power = [&] {
        float result = 0;
        for (unsigned block = 0; block < 288; ++block) {
            KernelStateProbe::kernel(runtime).prepare_block(slate::KernelStateProbe::controls(runtime), frames);
            render_mono_for_test(KernelStateProbe::kernel(runtime), samples, frames, {frames, 0});
            for (const float sample : samples) {
                assert(std::fabs(sample) < 0.5f);
                if (block >= 32) result += sample * sample;
            }
        }
        assert(KernelStateProbe::kernel(runtime).primary_handle(timbre).slot_incarnation == note.handle.slot_incarnation);
        return result;
    };

    press(SLATE_CONTROL_TIMBRE);
    for (unsigned page = 0; page < 3; ++page) press(SLATE_CONTROL_SOUND);
    shows("B SUB UTILITY", 5, "BASE", "500");
    shows("B SUB UTILITY", 11, "WDTH", "500");
    const float narrow = power();
    const auto* original = runtime.active_controls(timbre);
    turn(1, 20);
    shows("B SUB UTILITY", 11, "WDTH", "993");
    const auto* pending = runtime.pending_controls(timbre);
    assert(pending != nullptr && pending->values[base].continuous == original->values[base].continuous);
    const auto lower = original->prepared.utility.highpass().a2;
    assert(pending->prepared.utility.highpass().a2 == lower);
    const float wider = power();
    assert(narrow > 0 && wider > 1.25f * narrow);

    turn(0, 20);
    shows("B SUB UTILITY", 5, "BASE", "993");
    shows("B SUB UTILITY", 11, "WDTH", "993");
    const float shifted = power();
    const auto utility = runtime.active_controls(timbre)->prepared.utility;
    assert(shifted > 0 && utility.highpass().a2 != lower);

    press(SLATE_CONTROL_SOUND);
    turn(0, -70);
    turn(0, -70);
    shows("B SUB Low-pass", 5, "CUT", "156");
    const float attenuated = power();
    assert(attenuated > 0 && attenuated < shifted * 0.01f);
    const auto& active = runtime.active_controls(timbre)->prepared;
    assert(std::fabs(active.neutral_lowpass.cutoff_hz() - 156) < 0.5f);
    const auto& after = active.utility;
    assert(std::memcmp(&after.highpass(), &utility.highpass(), sizeof(FilterCoefficients)) == 0);
    assert(std::memcmp(&after.lowpass(), &utility.lowpass(), sizeof(FilterCoefficients)) == 0);
    assert(runtime.active_controls(0) == untouched && runtime.pending_controls(0) == nullptr);
}

SLATE_TEST(performance_panel_linear_length_from_empty) {
    using namespace slate;
    reset_fixture();
    SynthesisRuntime runtime{};
    TestApplication application{runtime};
    assert(application.initialize());
    SoundPanel panel;
    PresetOperation operation{};
    PanelConfig config{};
    config.operation = &operation;
    ApplicationStatus display{};
    const auto press = [&](uint8_t control) {
        return panel.accept({fake.current_time_us, SLATE_PANEL_BUTTON_EDGE, control, SLATE_PANEL_PRESSED, 0},
                            runtime, {}, config);
    };
    const auto turn = [&](uint8_t encoder, int8_t detents = 1) {
        return panel.accept({fake.current_time_us, SLATE_PANEL_ENCODER_DELTA, encoder, detents, 0},
                            runtime, {}, config);
    };
    const auto shows = [&](uint8_t row, const char* expected) {
        panel.render(display, runtime, config);
        return std::strncmp(display.cells + row * SLATE_DISPLAY_COLUMNS, expected, std::strlen(expected)) == 0;
    };

    assert(press(SLATE_CONTROL_SEQ) == PanelAction::redraw && shows(0, "A SEQ MODE       1/3"));
    assert(turn(0) == PanelAction::redraw);
    slate_parameter_value setting{};
    assert(runtime.sequencer().read_setting(0, SLATE_PARAMETER_LINEAR_MODE, setting) &&
           setting.discrete == SLATE_PARAMETER_LINEAR_MODE_LINEAR);
    assert(runtime.sequencer().accepted_phrase(0) == nullptr);
    for (uint8_t page = 0; page < 8; ++page) assert(press(SLATE_CONTROL_SEQ) == PanelAction::redraw);
    assert(shows(0, "A SEQ STRUCT    9/10"));

    assert(turn(0) == PanelAction::none && turn(1) == PanelAction::none);
    assert(turn(2, -1) == PanelAction::redraw && runtime.sequencer().accepted_phrase(0) == nullptr);
    assert(turn(2) == PanelAction::redraw && runtime.sequencer().length(0) == 1);
    assert(turn(2, -1) == PanelAction::redraw && runtime.sequencer().length(0) == 1);
    assert(turn(2, 3) == PanelAction::redraw && runtime.sequencer().length(0) == 4);
    const auto* grown = runtime.sequencer().accepted_phrase(0);
    assert(grown != nullptr);
    for (uint8_t index = 0; index < 4; ++index) assert(grown->steps[index] == SequencerRuntime::rest_step());
    assert(turn(2, -2) == PanelAction::redraw && runtime.sequencer().length(0) == 2);
    assert(runtime.sequencer().accepted_phrase(0)->steps[2] == LinearStep{});

    for (uint8_t page = 0; page < 8; ++page) assert(press(SLATE_CONTROL_SEQ) == PanelAction::redraw);
    assert(shows(0, "A SEQ EDIT      7/10"));
    assert(turn(1) == PanelAction::redraw && operation.phrase_draft_dirty());
    assert(press(SLATE_CONTROL_PUSH) == PanelAction::redraw && !operation.phrase_draft_dirty());
    assert(runtime.sequencer().accepted_phrase(0)->steps[0].kind == LinearStepKind::tie);
}

SLATE_TEST(performance_panel_linear_time_structure_and_rearm) {
    using namespace slate;
    reset_fixture();
    SynthesisRuntime runtime{};
    TestApplication application{runtime};
    assert(application.initialize());
    SoundPanel panel;
    PresetOperation operation{};
    PanelConfig config{};
    config.operation = &operation;
    ApplicationStatus display{};
    const auto press = [&](uint8_t control) {
        return panel.accept({fake.current_time_us, SLATE_PANEL_BUTTON_EDGE, control, SLATE_PANEL_PRESSED, 0},
                            runtime, {}, config);
    };
    const auto turn = [&](uint8_t encoder, int8_t detents = 1) {
        return panel.accept({fake.current_time_us, SLATE_PANEL_ENCODER_DELTA, encoder, detents, 0},
                            runtime, {}, config);
    };
    const auto shows = [&](uint8_t row, const char* expected) {
        panel.render(display, runtime, config);
        return std::strncmp(display.cells + row * SLATE_DISPLAY_COLUMNS, expected, std::strlen(expected)) == 0;
    };
    const auto contains = [&](uint8_t row, const char* expected) {
        panel.render(display, runtime);
        const auto first = display.cells + row * SLATE_DISPLAY_COLUMNS;
        return std::search(first, first + SLATE_DISPLAY_COLUMNS, expected, expected + std::strlen(expected)) !=
            first + SLATE_DISPLAY_COLUMNS;
    };

    assert(press(SLATE_CONTROL_SEQ) == PanelAction::redraw && shows(0, "A SEQ MODE       1/3"));
    assert(turn(1) == PanelAction::none);
    assert(turn(0) == PanelAction::redraw && turn(1, 2) == PanelAction::redraw);
    slate_parameter_value setting{};
    assert(runtime.sequencer().read_setting(0, SLATE_PARAMETER_LINEAR_MODE, setting) &&
           setting.discrete == SLATE_PARAMETER_LINEAR_MODE_LINEAR);
    assert(runtime.sequencer().read_setting(0, SLATE_PARAMETER_SEQUENCER_TRIGGER, setting) &&
           setting.discrete == SLATE_PARAMETER_SEQUENCER_TRIGGER_NOTE);
    assert(press(SLATE_CONTROL_PUSH) == PanelAction::redraw);

    runtime.command_transport(TransportCommand::start);
    feed_application_note(application, SLATE_MIDI_DIN, 0, 60, 100);
    render_application_audio(application);
    uint8_t root_key{};
    assert(runtime.sequencer().note_session_root(0, root_key) && root_key == 60);
    assert(shows(3, "NOTE RUN PUSH REARM"));
    assert(press(SLATE_CONTROL_PUSH) == PanelAction::redraw);
    assert(!runtime.sequencer().note_session_root(0, root_key));

    assert(press(SLATE_CONTROL_SEQ) == PanelAction::redraw && shows(0, "A SEQ TRANSP    2/10"));
    assert(press(SLATE_CONTROL_SEQ) == PanelAction::redraw && shows(0, "A SEQ KEY       3/10"));
    assert(press(SLATE_CONTROL_SEQ) == PanelAction::redraw && shows(0, "A SEQ ROOT      4/10"));
    assert(press(SLATE_CONTROL_SEQ) == PanelAction::redraw && shows(0, "A SEQ CLOCK     5/10"));
    assert(turn(0, -1) == PanelAction::redraw && turn(1, 10) == PanelAction::redraw);
    assert(runtime.sequencer().read_setting(0, SLATE_PARAMETER_LINEAR_DIVISION, setting) && setting.discrete == 4);
    assert(runtime.sequencer().read_setting(0, SLATE_PARAMETER_LINEAR_GATE_PERCENT, setting) && setting.discrete == 60);
    assert(press(SLATE_CONTROL_PUSH) == PanelAction::none);

    runtime.command_transport(TransportCommand::stop);
    const LinearPhrase phrase{{{LinearStepKind::note, -3, 88}, {LinearStepKind::rest, 7, 91},
                               {LinearStepKind::tie, -9, 72}}, 3};
    assert(slate::KernelStateProbe::handoff(runtime).replace_linear_phrase(0, phrase));
    assert(press(SLATE_CONTROL_SEQ) == PanelAction::redraw && shows(0, "A SEQ RECORD    6/10"));
    assert(press(SLATE_CONTROL_SEQ) == PanelAction::redraw && shows(0, "A SEQ EDIT      7/10"));
    assert(press(SLATE_CONTROL_SEQ) == PanelAction::redraw && shows(0, "A SEQ COND      8/10"));
    assert(press(SLATE_CONTROL_SEQ) == PanelAction::redraw && shows(0, "A SEQ STRUCT    9/10"));

    assert(turn(1) == PanelAction::redraw);
    assert(runtime.sequencer().length(0) == 3);
    assert(press(SLATE_CONTROL_PUSH) == PanelAction::redraw);
    assert(runtime.sequencer().length(0) == 4);
    auto* accepted = runtime.sequencer().accepted_phrase(0);
    assert(accepted != nullptr && accepted->steps[1].kind == LinearStepKind::rest &&
           accepted->steps[1].offset == 0 && accepted->steps[1].velocity == SequencerRuntime::default_note().velocity);

    assert(turn(1, -1) == PanelAction::redraw);
    assert(runtime.sequencer().length(0) == 4);
    assert(press(SLATE_CONTROL_PUSH) == PanelAction::redraw);
    assert(runtime.sequencer().length(0) == 5);
    assert(turn(1, 2) == PanelAction::redraw);
    assert(runtime.sequencer().length(0) == 5);
    assert(press(SLATE_CONTROL_PUSH) == PanelAction::redraw);
    accepted = runtime.sequencer().accepted_phrase(0);
    assert(accepted != nullptr && accepted->length == 4 && accepted->steps[2] == phrase.steps[1]);

    const LinearPhrase single{{{LinearStepKind::note, 4, 80}}, 1};
    assert(slate::KernelStateProbe::handoff(runtime).replace_linear_phrase(0, single));
    assert(turn(1) == PanelAction::redraw);
    assert(press(SLATE_CONTROL_PUSH) == PanelAction::redraw);
    assert(runtime.sequencer().length(0) == 1);
    assert(shows(0, "A SEQ STRUCT  ! 9/10"));

    for (uint8_t page = 0; page < 8; ++page) assert(press(SLATE_CONTROL_SEQ) == PanelAction::redraw);
    assert(shows(0, "A SEQ EDIT      7/10"));
    assert(turn(1) == PanelAction::redraw && operation.phrase_draft_dirty());
    assert(press(SLATE_CONTROL_MENU) == PanelAction::redraw && !operation.phrase_draft_dirty());
    accepted = runtime.sequencer().accepted_phrase(0);
    assert(accepted != nullptr && accepted->steps[0] == single.steps[0]);

    assert(turn(1) == PanelAction::redraw && operation.phrase_draft_dirty());
    const LinearPhrase replacement{{{LinearStepKind::tie, -12, 73}}, 1};
    assert(slate::KernelStateProbe::handoff(runtime).replace_linear_phrase(0, replacement));
    assert(press(SLATE_CONTROL_PUSH) == PanelAction::redraw && !operation.phrase_draft_dirty());
    accepted = runtime.sequencer().accepted_phrase(0);
    assert(accepted != nullptr && accepted->steps[0] == replacement.steps[0]);
    assert(shows(0, "A SEQ EDIT    ! 7/10"));

    assert(press(SLATE_CONTROL_SEQ) == PanelAction::redraw && shows(0, "A SEQ COND      8/10"));
    assert(press(SLATE_CONTROL_SEQ) == PanelAction::redraw && shows(0, "A SEQ STRUCT    9/10"));
    assert(press(SLATE_CONTROL_SEQ) == PanelAction::redraw && shows(0, "A SEQ LIBRARY  10/10"));
    assert(press(SLATE_CONTROL_SEQ) == PanelAction::redraw && shows(0, "A SEQ MODE      1/10"));
    assert(turn(0) == PanelAction::redraw);
    assert(runtime.sequencer().read_setting(0, SLATE_PARAMETER_LINEAR_MODE, setting) &&
           setting.discrete == SLATE_PARAMETER_LINEAR_MODE_EUCLIDEAN_DIRECT);
    assert(shows(0, "A SEQ MODE       1/8") && contains(3, "EUC DIRECT"));
    assert(turn(1) == PanelAction::none);

    assert(press(SLATE_CONTROL_SEQ) == PanelAction::redraw && shows(0, "A SEQ TRANSP     2/8"));
    assert(press(SLATE_CONTROL_SEQ) == PanelAction::redraw && shows(0, "A SEQ KEY        3/8"));
    assert(press(SLATE_CONTROL_SEQ) == PanelAction::redraw && shows(0, "A SEQ ROOT       4/8"));
    assert(turn(1, 12) == PanelAction::redraw);
    assert(runtime.sequencer().read_setting(0, SLATE_PARAMETER_LINEAR_PLAYBACK_ROOT, setting) &&
           setting.discrete == 72);
    assert(turn(2) == PanelAction::redraw);
    assert(runtime.sequencer().read_setting(0, SLATE_PARAMETER_LINEAR_LATCH, setting) &&
           setting.discrete == 1);
    assert(press(SLATE_CONTROL_SEQ) == PanelAction::redraw && shows(0, "A SEQ CLOCK      5/8"));
    assert(contains(1, "SRC") && contains(2, "1/16") && !contains(1, "DIV"));
    assert(turn(0) == PanelAction::none);
    assert(turn(1, 10) == PanelAction::redraw);
    assert(runtime.sequencer().read_setting(0, SLATE_PARAMETER_LINEAR_GATE_PERCENT, setting) &&
           setting.discrete == 70);
    assert(turn(2) == PanelAction::redraw);
    assert(runtime.sequencer().read_setting(0, SLATE_PARAMETER_EUCLIDEAN_SOURCE_DIVISION, setting) &&
           setting.discrete == 6);
    assert(runtime.sequencer().read_setting(0, SLATE_PARAMETER_LINEAR_DIVISION, setting) &&
           setting.discrete == 4);
    assert(contains(1, "MUTE") && turn(3) == PanelAction::redraw);
    assert(runtime.sequencer().read_setting(0, SLATE_PARAMETER_EUCLIDEAN_MUTE, setting) &&
           setting.discrete == 1);
    assert(turn(3, -1) == PanelAction::redraw);
    assert(press(SLATE_CONTROL_SEQ) == PanelAction::redraw && shows(0, "A SEQ EUCLID     6/8"));
    assert(turn(0) == PanelAction::redraw);
    assert(runtime.sequencer().read_setting(0, SLATE_PARAMETER_EUCLIDEAN_STEPS, setting) &&
           setting.discrete == 17);
    assert(turn(1) == PanelAction::redraw);
    assert(runtime.sequencer().read_setting(0, SLATE_PARAMETER_EUCLIDEAN_PULSES, setting) &&
           setting.discrete == 5);
    assert(turn(2) == PanelAction::redraw);
    assert(runtime.sequencer().read_setting(0, SLATE_PARAMETER_EUCLIDEAN_ROTATION, setting) &&
           setting.discrete == 1);
    assert(turn(3, -1) == PanelAction::redraw);
    assert(runtime.sequencer().read_setting(0, SLATE_PARAMETER_EUCLIDEAN_DENSITY_LOCK, setting) &&
           setting.discrete == 0);
    assert(press(SLATE_CONTROL_SEQ) == PanelAction::redraw && shows(0, "A SEQ E-STEP     7/8"));
    assert(contains(1, "VEL") && contains(1, "RAND"));
    EuclideanSettings step_cells{};
    assert(runtime.sequencer().euclidean_settings(0, step_cells) &&
           step_cells.velocities[0] == SLATE_PARAMETER_EUCLIDEAN_STEP_VELOCITY_DEFAULT_A);
    assert(turn(2) == PanelAction::redraw && runtime.sequencer().euclidean_settings(0, step_cells) &&
           step_cells.velocities[0] == SLATE_PARAMETER_EUCLIDEAN_STEP_VELOCITY_DEFAULT_A + 1 &&
           step_cells.velocities[1] == SLATE_PARAMETER_EUCLIDEAN_STEP_VELOCITY_DEFAULT_A);
    assert(turn(3, 5) == PanelAction::redraw);
    assert(runtime.sequencer().read_setting(0, SLATE_PARAMETER_EUCLIDEAN_VELOCITY_RANDOM, setting) &&
           setting.discrete > 0);
    assert(turn(0) == PanelAction::redraw && turn(2) == PanelAction::redraw &&
           runtime.sequencer().euclidean_settings(0, step_cells) &&
           step_cells.velocities[1] == SLATE_PARAMETER_EUCLIDEAN_STEP_VELOCITY_DEFAULT_A + 1);
    assert(press(SLATE_CONTROL_SEQ) == PanelAction::redraw && shows(0, "A SEQ E-LIB      8/8"));
    assert(press(SLATE_CONTROL_SEQ) == PanelAction::redraw && shows(0, "A SEQ MODE       1/8"));
    for (uint8_t page = 0; page < 5; ++page) assert(press(SLATE_CONTROL_SEQ) == PanelAction::redraw);
    assert(shows(0, "A SEQ EUCLID     6/8"));

    setting.discrete = SLATE_PARAMETER_SEQUENCER_TRIGGER_EUCLIDEAN;
    assert(runtime.set_linear_setting(0, SLATE_PARAMETER_SEQUENCER_TRIGGER, setting));
    setting.discrete = SLATE_PARAMETER_LINEAR_MODE_ACID;
    assert(runtime.set_linear_setting(0, SLATE_PARAMETER_LINEAR_MODE, setting));
    bool time_page = false;
    bool rhythm_page = false;
    for (uint8_t page = 0; page < 16 && !(time_page && rhythm_page); ++page) {
        assert(press(SLATE_CONTROL_SEQ) == PanelAction::redraw);
        if (contains(0, "SEQ CLOCK")) {
            time_page = true;
            assert(contains(1, "SRC") && !contains(1, "GATE") && !contains(1, "DIV") && !contains(1, "MUTE"));
            assert(turn(2, -1) == PanelAction::redraw);
            assert(runtime.sequencer().read_setting(0, SLATE_PARAMETER_EUCLIDEAN_SOURCE_DIVISION,
                                                             setting) && setting.discrete == 5);
        } else if (contains(0, "SEQ EUCLID")) {
            rhythm_page = true;
            assert(turn(0) == PanelAction::redraw);
            assert(runtime.sequencer().read_setting(0, SLATE_PARAMETER_EUCLIDEAN_STEPS, setting) &&
                   setting.discrete == 18);
        }
    }
    assert(time_page && rhythm_page);
}

SLATE_TEST(panel_usb_audio_applies_only_on_push) {
    LivePresetFixture fixture;
    const PresetPanel panel{fixture.app};
    panel.open_setup("USB Audio");
    assert(panel.shows(0, "SETUP USB AUDIO") && panel.shows(1, "OFF  MIDI ONLY"));
    panel.turn(0, 1);
    assert(panel.shows(2, "USB MIDI DROPS > ON") && !fake.usb_audio_mode.enabled);
    panel.press(SLATE_CONTROL_MENU);
    panel.press(SLATE_CONTROL_PUSH);
    assert(panel.shows(1, "OFF  MIDI ONLY") && !fake.usb_audio_mode.enabled);
    panel.turn(0, 1);
    panel.press(SLATE_CONTROL_PUSH);
    assert(panel.shows(1, "ON 48K 16BIT STEREO") && fake.usb_audio_mode.enabled);
    slate_parameter_value saved{};
    assert(fixture.app.read_config_setting(0, SLATE_PARAMETER_SYSTEM_USB_AUDIO, saved) && saved.discrete == 1);
    panel.turn(0, -1);
    assert(panel.shows(2, "USB MIDI DROPS > OFF") && fake.usb_audio_mode.enabled);
    panel.press(SLATE_CONTROL_PUSH);
    assert(panel.shows(1, "OFF  MIDI ONLY") && !fake.usb_audio_mode.enabled);
    assert(fake.audio_output_state == SLATE_AUDIO_RUNNING);
}
}  // namespace
