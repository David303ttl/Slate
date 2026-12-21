/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "application_runtime/support.h"

namespace {
SLATE_TEST(initializes_capture_before_midi_parser) {
    slate::SynthesisRuntime application_synthesis{};
    TestApplication application{application_synthesis};
    assert(application.initialize());
    assert(fake.midi_capture_initializations == 1);
    assert(fake.midi_capture_status_reads == SLATE_MIDI_PORT_COUNT);
}

SLATE_TEST(maintenance_interrupts_a_stalled_save) {
    for (const auto terminal : {SLATE_AUDIO_STOPPED, SLATE_AUDIO_FAULT_HELD}) {
        LivePresetFixture fixture;
        fixture.start_save(Kind::program, 0, 1);
        fixture.await([&] { return fixture.disk.writes != 0; });
        fixture.disk.wait = true;
        const auto pending = fixture.disk.command;
        assert(pending.identity != 0);

        const PresetPanel panel{fixture.app};
        panel.open("Recovery");
        assert(panel.shows(0, "MAINTENANCE REQUEST") && panel.shows(2, "Unsaved edits lost"));
        assert(fake.reset_command == SLATE_RESET_NONE && fake.audio_output_state == SLATE_AUDIO_RUNNING);
        panel.press(SLATE_CONTROL_PUSH);
        assert(fake.reset_command == SLATE_RESET_NONE && fake.audio_output_state == SLATE_AUDIO_STOPPING);

        fake.audio_stop_ready = false;
        ApplicationRuntimeTestAccess::foreground(fixture.app);
        assert(fake.reset_command == SLATE_RESET_NONE && fake.audio_output_state == SLATE_AUDIO_STOPPING);
        fake.audio_output_state = terminal;
        ApplicationRuntimeTestAccess::foreground(fixture.app);
        assert(fake.reset_command == SLATE_RESET_MAINTENANCE);
        assert(fake.host_steps == 0 && fixture.disk.command.identity == pending.identity);
        assert(fixture.app.musical_preset_status() == FatStatus::pending);
    }
}

SLATE_TEST(system_config_and_startup_restore) {
    using Record = StartupFixture::Record;
    for (const auto performance : {Record::valid, Record::damaged, Record::version, Record::missing_slot}) {
        StartupFixture f{Record::valid, performance};
        f.finish();
        f.expect_config();
        assert(!f.synthesis.transport().running() && f.disk.writes == 0);
        if (performance != Record::valid) {
            f.expect_init();
            continue;
        }
        assert(f.app.musical_preset_status() == FatStatus::loaded);
        assert(f.synthesis.bound_engine(0) == EngineId::acid);
        slate_parameter_value value{};
        assert(f.synthesis.transport().read_setting(SLATE_PARAMETER_TRANSPORT_INTERNAL_TEMPO, value));
        assert(value.discrete == f.tempo);
        assert(f.synthesis.sequencer().read_setting(0, SLATE_PARAMETER_LINEAR_PLAYBACK_ROOT, value));
        assert(value.discrete == f.root && f.synthesis.sequencer().length(0) == 1);
        const auto* acid = f.synthesis.acid_resident(0);
        assert(acid != nullptr && acid->playing.valid && acid->playing.slot == 0 && acid->playing.revision == 0);
        assert(acid->working_revision[0] == 0 && acid->slot_incarnation[0] > slate::acid_initial_slot_incarnation);
        assert(std::memcmp(&acid->active_pattern(), &acid->payloads[0], sizeof(acid->payloads[0])) == 0);
        assert(f.synthesis.master_gain_decibels() == SLATE_PARAMETER_OUTPUT_MASTER_GAIN_DEFAULT_STARTUP);
        feed_application_realtime_at(f.app, SLATE_MIDI_USB, SLATE_MIDI_START, fake.current_time_us);
        render_application_audio(f.app);
        assert(f.synthesis.transport().running() && f.synthesis.member_count(0) == 1);
        assert(f.synthesis.input_metrics(0).held_count == 0);
        feed_application_realtime_at(f.app, SLATE_MIDI_USB, SLATE_MIDI_STOP, fake.current_time_us);
        render_application_audio(f.app);
        f.set(SLATE_PARAMETER_MIDI_USB_TX, 0);
        f.set(SLATE_PARAMETER_MIDI_RECEIVE_CHANNEL, 12, 1);
        f.set(SLATE_PARAMETER_OUTPUT_MODE, SLATE_PARAMETER_OUTPUT_MODE_MIX);
        assert(f.disk.writes == 0);
        assert(f.app.save_preset(Kind::config, 0, {0, 0}) == FatStatus::pending);
        f.await([&] { return f.app.musical_preset_status() != FatStatus::pending; });
        assert(f.app.musical_preset_status() == FatStatus::saved && f.disk.writes == 1);
        assert(!f.disk.command.identity);
        StartupFixture reboot;
        reboot.disk = f.disk;
        reboot.finish();
        assert(reboot.read(SLATE_PARAMETER_MIDI_USB_TX) == 0);
        assert(reboot.read(SLATE_PARAMETER_MIDI_RECEIVE_CHANNEL, 1) == 12);
        assert(reboot.read(SLATE_PARAMETER_OUTPUT_MODE) == SLATE_PARAMETER_OUTPUT_MODE_MIX);
        assert(reboot.read(SLATE_PARAMETER_MIDI_DIN_TX_GROUPS) == f.din_tx_groups);
        assert(reboot.synthesis.bound_engine(0) == EngineId::acid);
    }
    for (const auto config : {Record::damaged, Record::version, Record::missing_slot}) {
        StartupFixture f{config};
        f.finish();
        f.expect_init();
        assert(f.read(SLATE_PARAMETER_PRESET_STARTUP_PROJECT) == SLATE_PARAMETER_PRESET_STARTUP_PROJECT_DEFAULT_STARTUP);
        assert(f.read(SLATE_PARAMETER_OUTPUT_MODE) == SLATE_PARAMETER_OUTPUT_MODE_DEFAULT_STARTUP);
        assert(f.read(preset::din_rx.enable) == SLATE_PARAMETER_MIDI_DIN_RX_DEFAULT_STARTUP);
        assert(!f.synthesis.transport().running() && f.disk.writes == 0);
    }
}

SLATE_TEST(startup_takeover_and_late_completions) {
    using Access = ApplicationRuntimeTestAccess;
    enum class Action { note, midi_edit, panel_edit, start };
    for (const bool config : {true, false}) {
        for (const auto action : {Action::note, Action::midi_edit, Action::panel_edit, Action::start}) {
            StartupFixture f;
            f.await([&] {
                return f.disk.command.identity && (config ? Access::reading_startup_config(f.app) :
                                                             Access::reading_startup_performance(f.app));
            });
            f.disk.wait = true;
            const auto channel = f.synthesis.receive_channel(0);
            switch (action) {
            case Action::note: feed_application_note(f.app, SLATE_MIDI_USB, channel, 60, 100); break;
            case Action::midi_edit:
                feed_application_control(f.app, SLATE_MIDI_USB, channel,
                                         slate_parameters[SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF].cc[0], 32);
                break;
            case Action::panel_edit:
                Access::panel_event(f.app, {fake.current_time_us, SLATE_PANEL_BUTTON_EDGE, SLATE_CONTROL_SOUND, SLATE_PANEL_PRESSED, 0});
                Access::panel_event(f.app, {fake.current_time_us, SLATE_PANEL_ENCODER_DELTA, 0, -1, 0});
                break;
            case Action::start:
                if (config) {
                    for (const auto event : {
                        slate_panel_event{fake.current_time_us, SLATE_PANEL_BUTTON_EDGE, SLATE_CONTROL_SEQ, SLATE_PANEL_PRESSED, 0},
                        slate_panel_event{fake.current_time_us, SLATE_PANEL_BUTTON_EDGE, SLATE_CONTROL_SEQ, SLATE_PANEL_PRESSED, 0},
                        slate_panel_event{fake.current_time_us, SLATE_PANEL_BUTTON_EDGE, SLATE_CONTROL_PUSH, SLATE_PANEL_PRESSED, 0}})
                        Access::panel_event(f.app, event);
                } else feed_application_realtime_at(f.app, SLATE_MIDI_USB, SLATE_MIDI_START, fake.current_time_us);
                break;
            }
            assert(!Access::startup_active(f.app));
            drain_application_edits(f.app);
            render_application_audio(f.app);
            const auto revision = f.synthesis.active_controls(0)->generation;
            f.disk.wait = false;
            f.await([&] { return Access::media_status(f.app) == FatStatus::ready && !f.disk.command.identity; });
            f.expect_init();
            assert(f.synthesis.active_controls(0)->generation == revision && f.disk.writes == 0);
            assert(f.synthesis.input_metrics(0).held_count == (action == Action::note));
            assert(f.synthesis.transport().running() == (action == Action::start));
            if (config) assert(f.read(SLATE_PARAMETER_PRESET_STARTUP_PROJECT) == 0);
            else f.expect_config();
        }
    }
    for (const bool attached : {false, true}) {
        StartupFixture f;
        if (!attached) f.disk.media.state = MediaState::absent;
        else f.disk.wait = true;
        f.finish();
        assert(f.app.musical_preset_status() == (attached ? FatStatus::timeout : FatStatus::absent));
        f.expect_init();
        feed_application_note(f.app, SLATE_MIDI_DIN, 0, 60, 100);
        render_application_audio(f.app);
        f.disk.wait = false;
        f.disk.media.state = MediaState::ready;
        ++f.disk.media.epoch;
        f.await([&] { return Access::media_status(f.app) == FatStatus::ready; });
        f.expect_init();
        assert(f.synthesis.input_metrics(0).held_count == 1 && f.disk.writes == 0);
    }
    StartupFixture passive;
    while (Access::startup_active(passive.app)) {
        feed_application_realtime_at(passive.app, SLATE_MIDI_USB, SLATE_MIDI_CLOCK, fake.current_time_us);
        feed_application_realtime_at(passive.app, SLATE_MIDI_USB, SLATE_MIDI_ACTIVE_SENSING, fake.current_time_us);
        feed_application_note(passive.app, SLATE_MIDI_USB, 15, 64, 100);
        render_application_audio(passive.app);
        ++fake.current_time_us;
        Access::preset_step(passive.app, passive.disk);
        assert(fake.current_time_us < Fat32::job_duration_us);
    }
    assert(passive.app.musical_preset_status() == FatStatus::loaded);

    for (bool expired : {false, true}) {
        StartupFixture f;
        f.await([&] { return Access::sequence_transition_active(f.app); }, false);
        if (expired) fake.current_time_us = 100 + 3 * SLATE_MICROSECONDS_PER_SECOND;
        else feed_application_note(f.app, SLATE_MIDI_USB, StartupFixture::channel_a - 1, 60, 100);
        render_application_audio(f.app);
        assert(!Access::startup_active(f.app));
        assert(f.app.musical_preset_status() == (expired ? FatStatus::timeout : FatStatus::stale));
        f.expect_config();
        f.expect_init();
        assert(f.synthesis.input_metrics(0).held_count == (expired ? 0 : 1));
    }

    StartupFixture replaced;
    replaced.await([&] { return Access::reading_startup_performance(replaced.app) && replaced.disk.command.identity; });
    replaced.disk.media.state = MediaState::absent;
    replaced.finish();
    assert(replaced.app.musical_preset_status() == FatStatus::stale);
    replaced.disk.media.state = MediaState::ready;
    ++replaced.disk.media.epoch;
    replaced.await([&] { return Access::media_status(replaced.app) == FatStatus::ready; });
    replaced.expect_config();
    replaced.expect_init();

    StartupFixture recalled;
    recalled.await([&] { return Access::reading_startup_config(recalled.app) && recalled.disk.command.identity; });
    recalled.disk.wait = true;
    assert(recalled.app.recall_musical_preset(Kind::project, 0, {0, static_cast<uint8_t>(recalled.slot)},
                                              fake.current_time_us, true) == FatStatus::pending);
    assert(!Access::startup_active(recalled.app));
    Access::preset_step(recalled.app, recalled.disk);
    assert(recalled.app.musical_preset_status() == FatStatus::pending);
    recalled.disk.wait = false;
    recalled.await([&] { return recalled.app.musical_preset_status() != FatStatus::pending; });
    assert(recalled.app.musical_preset_status() == FatStatus::loaded);
    assert(recalled.read(SLATE_PARAMETER_PRESET_STARTUP_PROJECT) == 0);
}

SLATE_TEST(mandatory_display_and_panel_failures_stop_initialization) {
    fake.display_initialization_succeeds = false;
    slate::SynthesisRuntime display_failure_synthesis{};
    TestApplication display_failure{display_failure_synthesis};
    assert(!display_failure.initialize());
    assert(fake.panel_initializations == 0 && fake.usb_initializations == 0);

    reset_fixture();
    fake.panel_sample_succeeds = false;
    slate::SynthesisRuntime panel_failure_synthesis{};
    TestApplication panel_failure{panel_failure_synthesis};
    assert(!panel_failure.initialize());
    assert(fake.panel_initializations == 1 && fake.usb_initializations == 0);
}

SLATE_TEST(screensaver_animates_and_consumes_wake_gestures) {
    constexpr uint32_t minute_us = 60000000u, idle_us = 2u * minute_us, frame_us = 500000u;
    reset_fixture();
    fake.current_time_us = UINT32_MAX - idle_us - 10u;
    const uint32_t boot_us = fake.current_time_us;
    SynthesisRuntime synthesis{};
    TestApplication app{synthesis};
    assert(app.initialize());
    PresetPanel panel{app};
    panel.open_setup("General");
    ApplicationRuntimeTestAccess::service_status(app);

    const auto display = [&] { ApplicationRuntimeTestAccess::service_display(app); };
    const auto shows = [](uint32_t row, const char* text) {
        const char* first = fake.displayed_cells + row * SLATE_DISPLAY_COLUMNS;
        const auto length = std::strlen(text);
        assert(length <= SLATE_DISPLAY_COLUMNS);
        assert(std::equal(text, text + length, first));
        assert(std::all_of(first + length, first + SLATE_DISPLAY_COLUMNS, [](char cell) { return cell == ' '; }));
    };
    const auto physical = [&](uint8_t kind, uint8_t control, int8_t value) {
        assert(Access::submit_panel(app, {fake.current_time_us, kind, control, value,
                                      static_cast<uint8_t>(kind == SLATE_PANEL_ENCODER_DELTA ? SLATE_PANEL_PHYSICAL_DETENT : 0)}));
        ApplicationRuntimeTestAccess::service_panel(app);
    };

    feed_application_note(app, SLATE_MIDI_USB, 0, 60, 100);
    render_application_audio(app);
    assert(synthesis.input_metrics(0).held_count == 1);
    fake.current_time_us = boot_us + idle_us - 1u;
    display();
    shows(0, "GENERAL        START");
    ++fake.current_time_us;
    display();
    const char matrix_glyphs[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ@#$%&*+-=<>?/\\|";
    const auto is_matrix_cell = [&](char cell) {
        return cell == ' ' || std::strchr(matrix_glyphs, cell) != nullptr;
    };
    const char* const first_row = fake.displayed_cells;
    assert(std::any_of(first_row, first_row + SLATE_DISPLAY_COLUMNS, [](char cell) { return cell != ' '; }));
    assert(std::all_of(fake.displayed_cells, fake.displayed_cells + sizeof(fake.displayed_cells), is_matrix_cell));
    for (uint32_t row = 1; row < SLATE_DISPLAY_ROWS; ++row) shows(row, "");
    char first_rain_row[SLATE_DISPLAY_COLUMNS];
    std::memcpy(first_rain_row, first_row, sizeof(first_rain_row));

    fake.current_time_us += frame_us;
    display();
    assert(std::equal(first_rain_row, first_rain_row + SLATE_DISPLAY_COLUMNS,
                      fake.displayed_cells + SLATE_DISPLAY_COLUMNS));
    assert(std::all_of(fake.displayed_cells, fake.displayed_cells + sizeof(fake.displayed_cells), is_matrix_cell));
    assert(synthesis.input_metrics(0).held_count == 1);

    panel.turn(3, 1);
    ApplicationRuntimeTestAccess::service_status(app);
    assert(std::all_of(fake.displayed_cells, fake.displayed_cells + sizeof(fake.displayed_cells), is_matrix_cell));
    physical(SLATE_PANEL_ENCODER_DELTA, 2, -1);
    shows(0, "GENERAL*       START");
    shows(2, "             2MSPLIT");
    physical(SLATE_PANEL_ENCODER_DELTA, 2, -2);
    ApplicationRuntimeTestAccess::service_status(app);
    shows(2, "            OFFSPLIT");
    fake.current_time_us += 10u * minute_us + frame_us;
    display();
    shows(0, "GENERAL*       START");

    physical(SLATE_PANEL_ENCODER_DELTA, 2, 1);
    fake.current_time_us += minute_us - 1u;
    display();
    shows(0, "GENERAL*       START");
    ++fake.current_time_us;
    display();
    assert(std::all_of(fake.displayed_cells, fake.displayed_cells + sizeof(fake.displayed_cells), is_matrix_cell));
    physical(SLATE_PANEL_BUTTON_EDGE, SLATE_CONTROL_MENU, SLATE_PANEL_PRESSED);
    shows(0, "GENERAL*       START");
    physical(SLATE_PANEL_BUTTON_EDGE, SLATE_CONTROL_MENU, SLATE_PANEL_RELEASED);
    assert(panel.shows(0, "GENERAL*       START"));
    physical(SLATE_PANEL_BUTTON_EDGE, SLATE_CONTROL_MENU, SLATE_PANEL_PRESSED);
    assert(panel.shows(0, "SETUP              *"));
    physical(SLATE_PANEL_BUTTON_EDGE, SLATE_CONTROL_MENU, SLATE_PANEL_RELEASED);
    physical(SLATE_PANEL_BUTTON_EDGE, SLATE_CONTROL_MENU, SLATE_PANEL_PRESSED);
    assert(panel.shows(0, "SAVE CONFIG?"));
    physical(SLATE_PANEL_BUTTON_EDGE, SLATE_CONTROL_MENU, SLATE_PANEL_RELEASED);
    physical(SLATE_PANEL_BUTTON_EDGE, SLATE_CONTROL_MENU, SLATE_PANEL_PRESSED);
    assert(panel.shows(0, "TOOLS"));
}

SLATE_TEST(usb_failure_is_diagnostic_and_nonfatal) {
    fake.usb_initialization_succeeds = false;
    slate::SynthesisRuntime application_synthesis{};
    TestApplication application{application_synthesis};
    assert(application.initialize());
    assert(fake.usb_initializations == 1);
    assert(slate_diagnostics.platform_error == 1);
}

SLATE_TEST(audio_start_failure_stops_initialization) {
    fake.audio_start_succeeds = false;
    slate::SynthesisRuntime application_synthesis{};
    TestApplication application{application_synthesis};
    assert(!application.initialize());
    assert(fake.midi_capture_initializations == 1 && fake.usb_initializations == 1);
}

SLATE_TEST(synthesis_storage_is_owned_by_each_runtime) {
    slate::SynthesisRuntime first{};
    slate::SynthesisRuntime second{};
    TestApplication first_runtime{first};
    TestApplication second_runtime{second};
    assert(first_runtime.initialize());
    auto* first_controls = const_cast<slate::ControlSnapshot*>(first.active_controls(0));
    first_controls->generation = 23;
    reset_fixture();  // Each runtime boots on its own platform.
    assert(second_runtime.initialize());
    assert(first.active_controls(0) != second.active_controls(0));
    assert(first.active_controls(0)->generation == 23);
    assert(second.active_controls(0)->generation == 1);
    reset_fixture();
    assert(first_runtime.initialize());
    assert(first.active_controls(0)->generation == 1);
}

SLATE_TEST(euclidean_staging_is_owned_by_application_runtime) {
    slate::SynthesisRuntime synthesis{};
    TestApplication application{synthesis};
    assert(application.initialize());
    const auto& staging = Access::euclidean_staging(application);
    for (uint8_t timbre = 0; timbre < slate::direct_midi_timbre_count; ++timbre)
        assert(synthesis.sequencer().prepared_euclidean(timbre) == &staging.pending[timbre]);
    reset_fixture();
    assert(application.initialize());
    for (uint8_t timbre = 0; timbre < slate::direct_midi_timbre_count; ++timbre)
        assert(synthesis.sequencer().prepared_euclidean(timbre) == &staging.pending[timbre]);
}
}  // namespace
