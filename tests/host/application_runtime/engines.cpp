/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "application_runtime/support.h"
#include "curve_graph_cells.h"

namespace {
SLATE_TEST(kick_panel) {
    LivePresetFixture f;
    auto& runtime = f.synthesis;
    KernelStateProbe::kernel(runtime).initialize();
    slate::KernelStateProbe::controls(runtime).initialize();
    const auto& engine = *ProductionEngineSet::find(EngineId::kick);
    assert(KernelStateProbe::kernel(runtime).request_binding(0, engine.id) == CoreStatus::applied);
    slate_parameter_value values[SLATE_ENGINE_PARAMETER_KICK_COUNT]{};
    assert(generated_defaults(engine, values));
    assert(slate::KernelStateProbe::controls(runtime).stage(0, engine, values, engine.parameter_layout->count) == ControlStageStatus::staged);
    KernelStateProbe::kernel(runtime).prepare_block(slate::KernelStateProbe::controls(runtime), SLATE_AUDIO_BLOCK_FRAMES);
    const PresetPanel panel{f.app};
    panel.press(SLATE_CONTROL_SOUND);
    for (unsigned i = 0; i < SLATE_PARAMETER_PAGE_COUNT && !panel.contains("TUNE"); ++i)
        panel.press(SLATE_CONTROL_SOUND);
    assert(panel.contains("F1") && panel.contains("--"));
    panel.turn(0, 1);
    assert(panel.contains("43.65"));
    panel.turn(0, 1);
    assert(panel.contains("KEYS") && panel.contains("+0"));
    panel.press(SLATE_CONTROL_PERF);
    assert(panel.contains("KICK MIX") && panel.shows(3, "PUSH SOLO BODY"));
    const auto* pending = runtime.pending_controls(0);
    for (const uint8_t solo : {uint8_t{1}, uint8_t{2}, uint8_t{3}, uint8_t{0}}) {
        panel.press(SLATE_CONTROL_PUSH);
        assert(runtime.solo_layer(0) == solo && runtime.pending_controls(0) == pending);
        if (solo == 1) assert(panel.shows(3, "SOLO BODY PUSH SOLO"));
        if (solo == 2) assert(panel.shows(3, "SOLO PNCH PUSH SOLO"));
        if (solo == 3) assert(panel.shows(3, "SOLO CLIK PUSH SOLO"));
    }
    panel.press(SLATE_CONTROL_PERF);
    assert(panel.contains("KICK HIT"));
    panel.press(SLATE_CONTROL_PERF);
    assert(panel.contains("DYNAMICS"));
    panel.press(SLATE_CONTROL_PERF);
    assert(panel.contains("OUTPUT"));
    panel.press(SLATE_CONTROL_PERF);
    assert(panel.contains("MORPH"));
    panel.press(SLATE_CONTROL_PERF);
    assert(panel.contains("RANDOM"));
    panel.press(SLATE_CONTROL_PERF);
    assert(panel.contains("RND GRP"));
    panel.press(SLATE_CONTROL_PERF);
    assert(panel.contains("KICK MIX"));

    const auto publish = [&] {
        KernelStateProbe::kernel(runtime).prepare_block(slate::KernelStateProbe::controls(runtime), SLATE_AUDIO_BLOCK_FRAMES);
    };
    const auto read = [&](uint32_t parameter) {
        const auto* value = control_parameter(runtime.active_controls(0)->view(), parameter);
        assert(value);
        return *value;
    };
    const auto nrpn = [&](uint32_t parameter, uint16_t wire) {
        const auto bits = slate_parameters[parameter].nrpn_value_bits;
        send_application_nrpn(f.app, SLATE_MIDI_USB, 0, application_nrpn_address(parameter), wire, bits);
        drain_application_edits(f.app);
        publish();
        const auto actual = read(parameter);
        const auto expected = application_nrpn_value(parameter, wire, bits);
        if (slate_parameters[parameter].type == SLATE_PARAMETER_CONTINUOUS)
            assert(actual.continuous == expected.continuous);
        else assert(actual.discrete == expected.discrete);
    };
    constexpr uint32_t kick_perf_parameters[] = {
        SLATE_PARAMETER_ENGINE_KICK_BODY_LEVEL,
        SLATE_PARAMETER_ENGINE_KICK_PUNCH_LEVEL,
        SLATE_PARAMETER_ENGINE_KICK_CLICK_LEVEL,
        SLATE_PARAMETER_ENGINE_KICK_CLICK_TONE,
        SLATE_PARAMETER_ENGINE_KICK_SWEEP_DEPTH,
        SLATE_PARAMETER_ENGINE_KICK_SWEEP_SETTLE,
        SLATE_PARAMETER_ENGINE_KICK_PUNCH_DECAY,
        SLATE_PARAMETER_ENGINE_KICK_BODY_DECAY,
    };
    publish();
    for (uint8_t index = 0; index < sizeof(kick_perf_parameters) / sizeof(kick_perf_parameters[0]); ++index) {
        if (index == 4) panel.press(SLATE_CONTROL_PERF);
        const auto parameter = kick_perf_parameters[index];
        const auto cc = slate_parameters[parameter].cc[0];
        assert(slate_parameter_cc_binding(SLATE_PARAMETER_ENGINE_KICK, cc) == parameter);
        const auto before = read(parameter).continuous;
        panel.turn(index % 4, 1);
        publish();
        assert(read(parameter).continuous > before);
        feed_application_control(f.app, SLATE_MIDI_USB, 0, cc, 127);
        drain_application_edits(f.app);
        publish();
        const auto maximum = read(parameter).continuous;
        assert(maximum > before);
        nrpn(parameter, 0);
        assert(read(parameter).continuous < maximum);
        nrpn(parameter, (1u << slate_parameters[parameter].nrpn_value_bits) - 1);
        assert(read(parameter).continuous == maximum);
    }
    const auto select_page = [&](uint8_t section, const char* heading) {
        for (unsigned i = 0; i < SLATE_PARAMETER_PAGE_COUNT && !panel.contains(heading); ++i)
            panel.press(section);
        assert(panel.contains(heading));
    };
    const auto displayed = [&](uint8_t encoder) {
        ApplicationStatus display{};
        ApplicationRuntimeTestAccess::render_panel(f.app, display);
        const auto width = SLATE_DISPLAY_COLUMNS / SLATE_PANEL_ENCODERS;
        const std::string text(display.cells + 2 * SLATE_DISPLAY_COLUMNS + encoder * width, width);
        assert(text.find_first_not_of(' ') != std::string::npos && text.find("--") == std::string::npos);
        const auto first = text.find_first_not_of(' ');
        return text.substr(first, text.find_last_not_of(' ') - first + 1);
    };
    struct Mirror {
        uint8_t section;
        const char* heading;
        uint8_t detail, perf;
    };
    constexpr Mirror mirrors[] = {
        {SLATE_CONTROL_SOUND, "CLICK EQ", 0, 3}, {SLATE_CONTROL_ENV, "SWEEP", 0, 4},
        {SLATE_CONTROL_ENV, "SWEEP", 3, 5}, {SLATE_CONTROL_ENV, "PUNCH EG", 1, 6},
        {SLATE_CONTROL_ENV, "BODY EG", 2, 7}
    };
    for (const auto& mirror : mirrors) {
        const auto* heading = mirror.perf < 4 ? "KICK MIX" : "KICK HIT";
        const auto encoder = mirror.perf % 4;
        const auto parameter = kick_perf_parameters[mirror.perf];
        select_page(SLATE_CONTROL_PERF, heading);
        panel.turn(encoder, -12);
        publish();
        const auto edited = read(parameter).continuous;
        const auto perf = displayed(encoder);
        select_page(mirror.section, mirror.heading);
        assert(displayed(mirror.detail) == perf);
        panel.turn(mirror.detail, -12);
        publish();
        assert(read(parameter).continuous < edited);
        const auto detail = displayed(mirror.detail);
        select_page(SLATE_CONTROL_PERF, heading);
        assert(displayed(encoder) == detail);
    }
    for (uint16_t mode : {SLATE_PARAMETER_ENGINE_KICK_TUNING_MODE_NOTE,
                          SLATE_PARAMETER_ENGINE_KICK_TUNING_MODE_HZ,
                          SLATE_PARAMETER_ENGINE_KICK_TUNING_MODE_KEYS})
        nrpn(SLATE_PARAMETER_ENGINE_KICK_TUNING_MODE, mode);
    nrpn(SLATE_PARAMETER_ENGINE_KICK_TUNE_NOTE, 60);
    nrpn(SLATE_PARAMETER_ENGINE_KICK_TUNE_FREQUENCY, 8192);
    nrpn(SLATE_PARAMETER_ENGINE_KICK_TUNING_MODE, SLATE_PARAMETER_ENGINE_KICK_TUNING_MODE_HZ);
    const auto shown_value = [&](uint32_t parameter, float value, const char* section_heading, uint8_t section, uint8_t encoder) {
        slate_parameter_value edit{};
        edit.continuous = value;
        assert(runtime.set_parameter(0, parameter, edit) == ControlStageStatus::staged);
        publish();
        select_page(section, section_heading);
        return displayed(encoder);
    };
    const auto frequency = [&](float value) {
        return shown_value(SLATE_PARAMETER_ENGINE_KICK_TUNE_FREQUENCY, value, "TUNE", SLATE_CONTROL_SOUND, 1);
    };
    assert(frequency(99.99f) == "99.99" && frequency(99.997f) == "100.0" && frequency(265) == "265.0");
    // Click HP is Off or at least 30 Hz from every source, including preset load.
    for (uint16_t wire : {1, 20, 60, 90, 16383}) {
        nrpn(SLATE_PARAMETER_ENGINE_KICK_CLICK_HP, wire);
        const float hz = read(SLATE_PARAMETER_ENGINE_KICK_CLICK_HP).continuous;
        assert(hz == 0 || hz >= 30);
    }
    for (float hz : {1.0f, 15.0f, 29.9f}) {
        uint8_t bytes[4]{};
        std::memcpy(bytes, &hz, sizeof(bytes));
        slate_parameter_value decoded{};
        assert(!preset::decode_scalar(SLATE_PARAMETER_ENGINE_KICK_CLICK_HP, preset::ScalarCodec::float32,
                                      bytes, sizeof(bytes), decoded));
    }
    for (float hz : {0.0f, 30.0f}) {
        uint8_t bytes[4]{};
        std::memcpy(bytes, &hz, sizeof(bytes));
        slate_parameter_value decoded{};
        assert(preset::decode_scalar(SLATE_PARAMETER_ENGINE_KICK_CLICK_HP, preset::ScalarCodec::float32,
                                     bytes, sizeof(bytes), decoded) && decoded.continuous == hz);
    }
    assert(shown_value(SLATE_PARAMETER_ENGINE_KICK_CLICK_HP, 0, "CLICK EQ", SLATE_CONTROL_SOUND, 2) == "OFF");
    assert(shown_value(SLATE_PARAMETER_ENGINE_KICK_CLICK_HP, 30, "CLICK EQ", SLATE_CONTROL_SOUND, 2) == "30");
    select_page(SLATE_CONTROL_SOUND, "BODY HP");
    assert(displayed(0) == "OFF");
    nrpn(SLATE_PARAMETER_ENGINE_KICK_BODY_HP_MODE, SLATE_PARAMETER_ENGINE_KICK_BODY_HP_MODE_FIXED);
    assert(displayed(0) == "FIXED");
    assert(shown_value(SLATE_PARAMETER_ENGINE_KICK_BODY_HP_FREQUENCY, 35, "BODY HP", SLATE_CONTROL_SOUND, 1) == "35");
    feed_application_control(f.app, SLATE_MIDI_USB, 0,
                             slate_parameters[SLATE_PARAMETER_ENGINE_KICK_BODY_HP_MODE].cc[0],
                             SLATE_PARAMETER_ENGINE_KICK_BODY_HP_MODE_TRACK);
    drain_application_edits(f.app);
    publish();
    assert(displayed(0) == "TRACK");
    assert(shown_value(SLATE_PARAMETER_ENGINE_KICK_BODY_HP_RATIO, 0.75f, "BODY HP", SLATE_CONTROL_SOUND, 2) == "75%");
    nrpn(SLATE_PARAMETER_ENGINE_KICK_TRANSPOSE, 0);
}

SLATE_TEST(fm_algorithm_map_view) {
    LivePresetFixture f;
    auto& runtime = f.synthesis;
    assert(select_engine(runtime, 0, discrete(engine_choice(EngineId::fm)), true) == ControlStageStatus::staged);
    render_application_audio(f.app);
    const PresetPanel panel{f.app};
    f.edit(0, SLATE_PARAMETER_ENGINE_FM_OP1_LEVEL, 1);
    f.edit(0, SLATE_PARAMETER_ENGINE_FM_OP2_LEVEL, 0);
    f.edit(0, SLATE_PARAMETER_ENGINE_FM_OP3_LEVEL, 1);
    f.edit(0, SLATE_PARAMETER_ENGINE_FM_OP4_LEVEL, 1);
    panel.press(SLATE_CONTROL_SOUND);
    for (uint16_t page = 0; page < SLATE_PARAMETER_PAGE_COUNT && !panel.starts_with(0, "A FM  ALGO"); ++page)
        panel.press(SLATE_CONTROL_SOUND);
    assert(panel.shows(3, "1C 2- 3C 4C PUSH MAP"));
    const auto shows_map = [&](uint8_t algorithm) {
        for (uint8_t row = 0; row < fm_algorithm_map_rows; ++row)
            if (!panel.shows(static_cast<uint8_t>(row + 1u), fm_algorithms[algorithm].map[row])) return false;
        return true;
    };
    panel.press(SLATE_CONTROL_PUSH);
    assert(panel.shows(0, "A ADDITIVE      FB:1") && shows_map(SLATE_PARAMETER_ENGINE_FM_ALGORITHM_ADDITIVE));
    assert(runtime.set_parameter(0, SLATE_PARAMETER_ENGINE_FM_ALGORITHM,
                                 discrete(SLATE_PARAMETER_ENGINE_FM_ALGORITHM_FULL_LOOP)) == ControlStageStatus::staged);
    panel.turn(2, 1);
    assert(pending_parameter(runtime, 0, SLATE_PARAMETER_ENGINE_FM_FEEDBACK_OPERATOR)->discrete ==
           SLATE_PARAMETER_ENGINE_FM_FEEDBACK_OPERATOR_OP2);
    assert(panel.shows(0, "A FULL LOOP     FB:2") && shows_map(SLATE_PARAMETER_ENGINE_FM_ALGORITHM_FULL_LOOP));
    f.edit(0, SLATE_PARAMETER_ENGINE_FM_ROUTE_4_1, 2);
    panel.press(SLATE_CONTROL_PUSH);
    assert(panel.starts_with(0, "A FM  ALGO") && panel.shows(3, "1C 2- 3C 4B PUSH MAP"));
    panel.press(SLATE_CONTROL_PUSH);
    assert(panel.starts_with(0, "A FULL LOOP"));
    panel.press(SLATE_CONTROL_SOUND);
    for (uint16_t page = 0; page < SLATE_PARAMETER_PAGE_COUNT && !panel.starts_with(0, "A FM  ALGO"); ++page)
        panel.press(SLATE_CONTROL_SOUND);
    assert(panel.starts_with(0, "A FM  ALGO"));
}

bool shows_graph(const PresetPanel& panel, const int8_t (&expected)[SLATE_DISPLAY_COLUMNS]) {
    ApplicationStatus display{};
    ApplicationRuntimeTestAccess::render_panel(panel.app, display);
    int8_t pixels[SLATE_DISPLAY_COLUMNS];
    return slate::test::decode_curve_graph(display.cells, 1, pixels) &&
           std::memcmp(pixels, expected, sizeof(pixels)) == 0;
}

SLATE_TEST(envelope_graph_view) {
    LivePresetFixture f;
    render_application_audio(f.app);
    const PresetPanel panel{f.app};
    f.edit(0, SLATE_PARAMETER_ENV_AMP_ATTACK_DURATION, 0.01f);
    f.edit(0, SLATE_PARAMETER_ENV_AMP_DECAY_DURATION, 0.1f);
    f.edit(0, SLATE_PARAMETER_ENV_AMP_SUSTAIN_RAMP_TARGET, 0.5f);
    f.edit(0, SLATE_PARAMETER_ENV_AMP_RELEASE_DURATION, 1.0f);
    panel.press(SLATE_CONTROL_ENV);
    assert(panel.starts_with(0, "A SUB AMP ADSR") && panel.shows(3, "          PUSH GRAPH"));
    panel.press(SLATE_CONTROL_PUSH);
    assert(panel.shows(0, "A AMP ADSR"));
    assert(shows_graph(panel, {8, 15, 23, 18, 14, 12, 12, 12, 12, 12, 12, 7, 4, 2, 0, 0, -1, -1, -1, -1}));
    // The heading follows the encoder last turned; the graph follows the edit.
    panel.turn(2, 4);
    const auto sustain = pending_parameter(f.synthesis, 0, SLATE_PARAMETER_ENV_AMP_SUSTAIN_RAMP_TARGET)->continuous;
    assert(sustain > 0.5f && panel.shows(0, "A AMP ADSR SUS  .540"));
    panel.turn(1, 1);
    assert(panel.starts_with(0, "A AMP ADSR DEC "));
    panel.turn(3, 1);
    assert(panel.starts_with(0, "A AMP ADSR REL "));
    // PUSH returns to the fields; a page change leaves the view.
    panel.press(SLATE_CONTROL_PUSH);
    assert(panel.starts_with(0, "A SUB AMP ADSR"));
    panel.press(SLATE_CONTROL_PUSH);
    panel.press(SLATE_CONTROL_ENV);
    assert(panel.starts_with(0, "A SUB FILT ENV") && panel.shows(3, "          PUSH GRAPH"));
    panel.press(SLATE_CONTROL_ENV);
    assert(panel.starts_with(0, "A SUB AMP ADSR"));
    // The MOD envelopes of SUB and FM offer the view too; a timbre change leaves it.
    for (const bool fm : {false, true}) {
        if (fm) assert(select_engine(f.synthesis, 0, discrete(engine_choice(EngineId::fm)), true) == ControlStageStatus::staged);
        render_application_audio(f.app);
        for (const char* heading : {"MOD1", "MOD2"}) {
            panel.press(SLATE_CONTROL_MOD);
            for (uint16_t page = 0; page < SLATE_PARAMETER_PAGE_COUNT && !panel.contains(heading); ++page)
                panel.press(SLATE_CONTROL_MOD);
            assert(panel.contains(heading) && panel.shows(3, "          PUSH GRAPH"));
            panel.press(SLATE_CONTROL_PUSH);
            assert(!panel.shows(3, "          PUSH GRAPH") && panel.starts_with(0, "A MOD"));
            panel.press(SLATE_CONTROL_TIMBRE);
            panel.press(SLATE_CONTROL_TIMBRE);
            assert(panel.shows(3, "          PUSH GRAPH"));
        }
    }
}

SLATE_TEST(kick_graph_view) {
    LivePresetFixture f;
    assert(select_engine(f.synthesis, 0, discrete(engine_choice(EngineId::kick)), true) == ControlStageStatus::staged);
    render_application_audio(f.app);
    const PresetPanel panel{f.app};
    const auto authored = [&f](uint16_t parameter) { return pending_parameter(f.synthesis, 0, parameter)->continuous; };
    const auto expect = [](auto render, int8_t (&pixels)[SLATE_DISPLAY_COLUMNS]) {
        char cells[SLATE_DISPLAY_ROWS * SLATE_DISPLAY_COLUMNS]{};
        render(cells);
        assert(slate::test::decode_curve_graph(cells, 1, pixels));
    };
    int8_t expected[SLATE_DISPLAY_COLUMNS];
    panel.press(SLATE_CONTROL_ENV);
    assert(panel.starts_with(0, "A KCK BODY EG") && panel.shows(3, "          PUSH GRAPH"));
    panel.press(SLATE_CONTROL_PUSH);
    assert(panel.shows(0, "A BODY EG"));
    panel.turn(3, -10);
    assert(panel.starts_with(0, "A BODY EG CURV"));
    expect([&](char* cells) {
        render_kick_envelope_graph(cells, 1, {authored(SLATE_PARAMETER_ENGINE_KICK_BODY_ATTACK),
            authored(SLATE_PARAMETER_ENGINE_KICK_BODY_HOLD), authored(SLATE_PARAMETER_ENGINE_KICK_BODY_DECAY),
            authored(SLATE_PARAMETER_ENGINE_KICK_BODY_DECAY_CURVE)});
    }, expected);
    assert(shows_graph(panel, expected));
    panel.press(SLATE_CONTROL_PUSH);
    for (const char* page : {"A KCK SWEEP", "A KCK PUNCH EG"}) {
        panel.press(SLATE_CONTROL_ENV);
        assert(panel.starts_with(0, page) && panel.shows(3, "          PUSH GRAPH"));
    }
    panel.press(SLATE_CONTROL_PUSH);
    panel.turn(2, 1);
    expect([&](char* cells) {
        render_kick_envelope_graph(cells, 1, {authored(SLATE_PARAMETER_ENGINE_KICK_PUNCH_ATTACK), 0,
            authored(SLATE_PARAMETER_ENGINE_KICK_PUNCH_DECAY), authored(SLATE_PARAMETER_ENGINE_KICK_PUNCH_DECAY_CURVE)});
    }, expected);
    assert(shows_graph(panel, expected));
    panel.turn(3, 1);
    assert(panel.starts_with(0, "A PUNCH EG SWP"));
    expect([&](char* cells) {
        render_kick_sweep_graph(cells, 1, {authored(SLATE_PARAMETER_ENGINE_KICK_SWEEP_DEPTH),
            authored(SLATE_PARAMETER_ENGINE_KICK_SWEEP_KNEE), authored(SLATE_PARAMETER_ENGINE_KICK_SWEEP_DROP),
            authored(SLATE_PARAMETER_ENGINE_KICK_SWEEP_SETTLE), authored(SLATE_PARAMETER_ENGINE_KICK_SWEEP_CURVE)});
    }, expected);
    assert(shows_graph(panel, expected));
}

SLATE_TEST(fm_routes_follow_algorithm) {
    LivePresetFixture f;
    auto& runtime = f.synthesis;
    assert(select_engine(runtime, 0, discrete(engine_choice(EngineId::fm)), true) == ControlStageStatus::staged);
    render_application_audio(f.app);
    const PresetPanel panel{f.app};
    const auto select_algorithm = [&](int32_t algorithm) {
        assert(runtime.set_parameter(0, SLATE_PARAMETER_ENGINE_FM_ALGORITHM, discrete(algorithm)) ==
               ControlStageStatus::staged);
        render_application_audio(f.app);
    };
    for (uint16_t page = 0; page < SLATE_PARAMETER_PAGE_COUNT && !panel.starts_with(0, "A FM  ROUTES"); ++page)
        panel.press(SLATE_CONTROL_SOUND);
    assert(panel.shows(0, "A FM  ROUTES    2/12") && panel.shows(3, "NO ROUTES"));
    const auto route_two_four = pending_parameter(runtime, 0, SLATE_PARAMETER_ENGINE_FM_ROUTE_2_4)->continuous;
    panel.turn(0, 1);
    assert(pending_parameter(runtime, 0, SLATE_PARAMETER_ENGINE_FM_ROUTE_1_2)->continuous == 0);

    select_algorithm(SLATE_PARAMETER_ENGINE_FM_ALGORITHM_FULL_MATRIX);
    assert(panel.starts_with(1, "  1>2  1>3  1>4  2>3") && panel.shows(3, "PART 1/2  PUSH NEXT"));
    panel.press(SLATE_CONTROL_PUSH);
    assert(panel.starts_with(1, "  2>4  3>4") && panel.shows(3, "PART 2/2  PUSH NEXT"));
    panel.turn(0, 1);
    assert(pending_parameter(runtime, 0, SLATE_PARAMETER_ENGINE_FM_ROUTE_2_4)->continuous > route_two_four);
    render_application_audio(f.app);

    select_algorithm(SLATE_PARAMETER_ENGINE_FM_ALGORITHM_TRIO_DRIVE);
    assert(panel.starts_with(1, "  3>4  1<3"));
    panel.turn(1, 1);
    assert(pending_parameter(runtime, 0, SLATE_PARAMETER_ENGINE_FM_ROUTE_3_1)->continuous > 0);
    select_algorithm(SLATE_PARAMETER_ENGINE_FM_ALGORITHM_FULL_LOOP);
    assert(panel.starts_with(1, "  1>2  2>3  3>4  1<4") && panel.shows(3, ""));
    panel.press(SLATE_CONTROL_PUSH);
    assert(panel.starts_with(1, "  1>2"));

    f.edit(0, SLATE_PARAMETER_ENGINE_FM_OP1_LEVEL, 0);
    for (uint16_t page = 0; page < SLATE_PARAMETER_PAGE_COUNT && !panel.starts_with(0, "A FM  OP1 "); ++page)
        panel.press(SLATE_CONTROL_SOUND);
    assert(panel.shows(3, "->2 <4      PUSH OP2"));
    f.edit(0, SLATE_PARAMETER_ENGINE_FM_ROUTE_1_2, 3);
    assert(panel.shows(3, "M>2 <4      PUSH OP2"));
    panel.press(SLATE_CONTROL_PUSH);
    panel.press(SLATE_CONTROL_PUSH);
    panel.press(SLATE_CONTROL_PUSH);
    assert(panel.shows(3, "C>1 <3      PUSH OP1"));
}

SLATE_TEST(fm_modulation_destinations_follow_algorithm) {
    LivePresetFixture f;
    auto& runtime = f.synthesis;
    assert(select_engine(runtime, 0, discrete(engine_choice(EngineId::fm)), true) == ControlStageStatus::staged);
    render_application_audio(f.app);
    assert(runtime.set_parameter(0, SLATE_PARAMETER_ENGINE_FM_ALGORITHM,
                                 discrete(SLATE_PARAMETER_ENGINE_FM_ALGORITHM_PAIRS)) == ControlStageStatus::staged);
    render_application_audio(f.app);
    const PresetPanel panel{f.app};
    for (uint16_t page = 0; page < SLATE_PARAMETER_PAGE_COUNT && !panel.starts_with(0, "A FM  ROUTES"); ++page)
        panel.press(SLATE_CONTROL_MOD);
    assert(panel.starts_with(0, "A FM  ROUTES"));

    const auto set_destination = [&](int32_t destination) {
        assert(runtime.set_parameter(0, SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION, discrete(destination)) ==
               ControlStageStatus::staged);
    };
    const auto destination = [&] {
        return pending_parameter(runtime, 0, SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION)->discrete;
    };
    set_destination(SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_FM_R13);
    panel.turn(2, -1);
    assert(destination() == SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_FM_R12);
    panel.turn(2, 1);
    assert(destination() == SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_FM_R34);

    assert(runtime.set_parameter(0, SLATE_PARAMETER_ENGINE_FM_ALGORITHM,
                                 discrete(SLATE_PARAMETER_ENGINE_FM_ALGORITHM_TRIO_DRIVE)) ==
           ControlStageStatus::staged);
    set_destination(SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_FM_R24);
    panel.turn(2, 1);
    assert(destination() == SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_FM_R31);
    set_destination(SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_FM_R34);
    assert(runtime.set_parameter(0, SLATE_PARAMETER_ENGINE_FM_ALGORITHM,
                                 discrete(SLATE_PARAMETER_ENGINE_FM_ALGORITHM_FULL_MATRIX)) ==
           ControlStageStatus::staged);
    panel.turn(2, -1);
    assert(destination() == SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_FM_R24);

    assert(runtime.set_parameter(0, SLATE_PARAMETER_ENGINE_FM_ALGORITHM,
                                 discrete(SLATE_PARAMETER_ENGINE_FM_ALGORITHM_SERIAL)) ==
           ControlStageStatus::staged);
    panel.turn(2, -1);
    assert(destination() == SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_FM_R23);
}

SLATE_TEST(fm_operator_focus_spans_sound_and_env) {
    LivePresetFixture f;
    auto& runtime = f.synthesis;
    assert(select_engine(runtime, 0, discrete(engine_choice(EngineId::fm)), true) == ControlStageStatus::staged);
    render_application_audio(f.app);
    assert(runtime.bound_engine(0) == EngineId::fm);
    const PresetPanel panel{f.app};
    const auto value = [&](uint32_t parameter) { return pending_parameter(runtime, 0, parameter)->continuous; };

    for (uint16_t page = 0; page < SLATE_PARAMETER_PAGE_COUNT && !panel.starts_with(0, "A FM  OP1 "); ++page)
        panel.press(SLATE_CONTROL_SOUND);
    assert(panel.shows(0, "A FM  OP1       4/12") && panel.starts_with(1, " RAT1 FIN1"));
    assert(panel.shows(3, "C           PUSH OP2"));
    const float fine_one = value(SLATE_PARAMETER_ENGINE_FM_OP1_FINE_TUNING);
    const float fine_two = value(SLATE_PARAMETER_ENGINE_FM_OP2_FINE_TUNING);
    panel.turn(1, 1);
    assert(value(SLATE_PARAMETER_ENGINE_FM_OP1_FINE_TUNING) > fine_one &&
           value(SLATE_PARAMETER_ENGINE_FM_OP2_FINE_TUNING) == fine_two);
    render_application_audio(f.app);

    panel.press(SLATE_CONTROL_PUSH);
    assert(panel.shows(0, "A FM  OP2       4/12") && panel.starts_with(1, " RAT2 FIN2"));
    assert(panel.shows(3, "C           PUSH OP3"));
    panel.turn(1, 1);
    assert(value(SLATE_PARAMETER_ENGINE_FM_OP2_FINE_TUNING) > fine_two);
    render_application_audio(f.app);

    panel.press(SLATE_CONTROL_SOUND);
    assert(panel.shows(0, "A FM  OP2 WAVE  5/12") && panel.starts_with(1, " WAV2 BNK2 FRM2"));

    for (uint8_t page = 0; page < 2; ++page) panel.press(SLATE_CONTROL_ENV);
    assert(panel.shows(0, "A FM  OP2 A/D    2/4") && panel.starts_with(1, " AT2"));
    const float attack_two = value(SLATE_PARAMETER_ENGINE_FM_OP2_ENV_ATTACK_TIME);
    const float attack_four = value(SLATE_PARAMETER_ENGINE_FM_OP4_ENV_ATTACK_TIME);
    panel.press(SLATE_CONTROL_PUSH);
    panel.press(SLATE_CONTROL_PUSH);
    assert(panel.shows(0, "A FM  OP4 A/D    2/4") && panel.shows(3, "C           PUSH OP1"));
    panel.turn(0, 1);
    assert(value(SLATE_PARAMETER_ENGINE_FM_OP4_ENV_ATTACK_TIME) > attack_four &&
           value(SLATE_PARAMETER_ENGINE_FM_OP2_ENV_ATTACK_TIME) == attack_two);
    render_application_audio(f.app);
    panel.press(SLATE_CONTROL_ENV);
    assert(panel.shows(0, "A FM  OP4 S/R    3/4"));
    panel.press(SLATE_CONTROL_ENV);
    assert(panel.shows(0, "A FM  OP4 CRV    4/4"));
    panel.press(SLATE_CONTROL_PUSH);
    assert(panel.shows(0, "A FM  OP1 CRV    4/4"));
    panel.press(SLATE_CONTROL_ENV);
    assert(panel.shows(0, "A FM  FILT ENV   1/4"));

    panel.press(SLATE_CONTROL_SOUND);
    assert(panel.shows(0, "A FM  OP1 WAVE  5/12"));
    panel.press(SLATE_CONTROL_ENV);
    assert(panel.shows(0, "A FM  FILT ENV   1/4"));
    panel.press(SLATE_CONTROL_TIMBRE);
    assert(panel.shows(0, "B SUB AMP ADSR   1/2"));
    panel.press(SLATE_CONTROL_ENV);
    assert(panel.shows(0, "B SUB FILT ENV   2/2"));
    panel.press(SLATE_CONTROL_TIMBRE);
    assert(panel.shows(0, "A FM  FILT ENV   1/4"));
    panel.press(SLATE_CONTROL_TIMBRE);
    assert(panel.shows(0, "B SUB FILT ENV   2/2"));
    panel.press(SLATE_CONTROL_TIMBRE);
    panel.press(SLATE_CONTROL_ENV);
    assert(panel.shows(0, "A FM  OP1 A/D    2/4"));

    panel.press(SLATE_CONTROL_PERF);
    assert(panel.shows(0, "PERF DYNAMICS  A 1/5"));
    const auto sub = discrete(engine_choice(EngineId::subtractive));
    assert(select_engine(runtime, 0, sub, true) == ControlStageStatus::staged);
    render_application_audio(f.app);
    assert(panel.shows(0, "PERF DYNAMICS  A 1/5"));
    assert(select_engine(runtime, 0, discrete(engine_choice(EngineId::fm)), true) == ControlStageStatus::staged);
    render_application_audio(f.app);
    assert(panel.shows(0, "PERF DYNAMICS  A 1/5"));
    panel.press(SLATE_CONTROL_ENV);
    assert(panel.shows(0, "A FM  FILT ENV   1/4"));

    slate_parameter_value mode{};
    mode.discrete = SLATE_PARAMETER_LINEAR_MODE_LINEAR;
    assert(runtime.set_linear_setting(0, SLATE_PARAMETER_LINEAR_MODE, mode));
    assert(panel.shows(0, "A FM  FILT ENV   1/4"));
    panel.press(SLATE_CONTROL_SEQ);
    assert(panel.shows(0, "A SEQ MODE      1/10"));
    for (uint8_t page = 0; page < 6; ++page) panel.press(SLATE_CONTROL_SEQ);
    assert(panel.shows(0, "A SEQ EDIT      7/10"));
    panel.press(SLATE_CONTROL_PERF);
    mode.discrete = SLATE_PARAMETER_LINEAR_MODE_OFF;
    assert(runtime.set_linear_setting(0, SLATE_PARAMETER_LINEAR_MODE, mode));
    assert(panel.shows(0, "PERF DYNAMICS  A 1/5"));
    mode.discrete = SLATE_PARAMETER_LINEAR_MODE_LINEAR;
    assert(runtime.set_linear_setting(0, SLATE_PARAMETER_LINEAR_MODE, mode));
    assert(panel.shows(0, "PERF DYNAMICS  A 1/5"));
    panel.press(SLATE_CONTROL_SEQ);
    assert(panel.shows(0, "A SEQ MODE      1/10"));
}

SLATE_TEST(fm_selection_pairing_and_render) {
    LivePresetFixture f;
    auto& runtime = f.synthesis;
    const auto fm = discrete(engine_choice(EngineId::fm));
    assert(select_engine(runtime, 0, fm, true) == ControlStageStatus::staged);
    render_application_audio(f.app);
    assert(runtime.bound_engine(0) == EngineId::fm);
    assert(select_engine(runtime, 1, fm, true) != ControlStageStatus::staged);
    render_application_audio(f.app);
    assert(runtime.bound_engine(1) != EngineId::fm);
    assert(select_engine(runtime, 1, discrete(engine_choice(EngineId::wavetable)), true) != ControlStageStatus::staged);
    render_application_audio(f.app);
    assert(runtime.bound_engine(1) != EngineId::wavetable);
    assert(runtime.bound_engine(0) == EngineId::fm && runtime.bound_engine(1) == EngineId::subtractive);

    const auto edit = [&](uint32_t parameter, int32_t value) {
        assert(runtime.set_parameter(0, parameter, discrete(value)) == ControlStageStatus::staged);
        render_application_audio(f.app);
    };
    edit(SLATE_PARAMETER_ENGINE_FM_ALGORITHM, SLATE_PARAMETER_ENGINE_FM_ALGORITHM_FULL_LOOP);
    edit(SLATE_PARAMETER_ENGINE_FM_FEEDBACK_OPERATOR, SLATE_PARAMETER_ENGINE_FM_FEEDBACK_OPERATOR_OP3);
    edit(SLATE_PARAMETER_ENGINE_FM_OP1_WAVEFORM, SLATE_PARAMETER_ENGINE_FM_OP1_WAVEFORM_SAW);
    edit(SLATE_PARAMETER_ENGINE_FM_OP2_FINE_TUNING, 100);
    edit(SLATE_PARAMETER_ENGINE_FM_OP4_ENV_SUSTAIN_SHAPE, SLATE_PARAMETER_ENGINE_FM_OP4_ENV_SUSTAIN_SHAPE_PLUCK);
    for (const auto level : {SLATE_PARAMETER_ENGINE_FM_OP1_LEVEL, SLATE_PARAMETER_ENGINE_FM_OP2_LEVEL,
                             SLATE_PARAMETER_ENGINE_FM_OP3_LEVEL})
        f.edit(0, level, 0);
    f.edit(0, SLATE_PARAMETER_ENGINE_FM_OP4_LEVEL, 1);
    f.edit(0, SLATE_PARAMETER_ENGINE_FM_ROUTE_3_4, 2);
    f.edit(0, SLATE_PARAMETER_ENGINE_FM_FEEDBACK, -1.5f);
    f.edit(0, SLATE_PARAMETER_ENGINE_FM_OP4_ENV_RELEASE_TIME, .01f);

    const auto& prepared = fm_prepared(runtime.active_controls(0)->prepared);
    assert(prepared.source.algorithm == SLATE_PARAMETER_ENGINE_FM_ALGORITHM_FULL_LOOP &&
           prepared.source.feedback_operator == SLATE_PARAMETER_ENGINE_FM_FEEDBACK_OPERATOR_OP3 &&
           prepared.source.feedback == -1.5f);
    assert(prepared.source.operators[0].waveform == static_cast<uint8_t>(FmWaveform::saw));
    assert(std::fabs(prepared.source.operators[1].ratio - std::exp2(1.0f / 12)) < 1e-5f);
    assert(prepared.source.operators[3].level == 1 && prepared.source.routes[2][3] == 2);
    // The ratio choice index is the table index and the CC value; FIN composes after the catalog value.
    static_assert(fm_ratio_count == 128 && fm_ratio_values[0] == 0.125f && fm_ratio_values[fm_ratio_count - 1] == 16.0f);
    for (uint8_t index = 1; index < fm_ratio_count; ++index) assert(fm_ratio_values[index] > fm_ratio_values[index - 1]);
    assert(fm_ratio_values[SLATE_PARAMETER_ENGINE_FM_OP1_RATIO_RATIO_1_1] == 1.0f &&
           fm_ratio_values[SLATE_PARAMETER_ENGINE_FM_OP1_RATIO_RATIO_3_2] == 1.5f);
    slate_parameter_value cc{};
    assert(slate_parameter_cc_route_value(SLATE_PARAMETER_ENGINE_FM_OP1_RATIO, 20, SLATE_PARAMETER_ENGINE_FM_OP1_RATIO_RATIO_4_3, &cc) &&
           cc.discrete == SLATE_PARAMETER_ENGINE_FM_OP1_RATIO_RATIO_4_3);
    assert(slate_parameter_cc_route_value(SLATE_PARAMETER_ENGINE_FM_OP4_RATIO, 23, fm_ratio_count - 1, &cc) &&
           cc.discrete == fm_ratio_count - 1 && !slate_parameter_cc_route_value(SLATE_PARAMETER_ENGINE_FM_OP1_RATIO, 21, 0, &cc));
    assert(prepared.source.operators[0].ratio == 1.0f);
    edit(SLATE_PARAMETER_ENGINE_FM_OP1_RATIO, SLATE_PARAMETER_ENGINE_FM_OP1_RATIO_RATIO_4_3);
    edit(SLATE_PARAMETER_ENGINE_FM_OP2_RATIO, SLATE_PARAMETER_ENGINE_FM_OP2_RATIO_RATIO_PI);
    assert(fm_prepared(runtime.active_controls(0)->prepared).source.operators[0].ratio == fm_ratio_values[65]);
    assert(std::fabs(fm_prepared(runtime.active_controls(0)->prepared).source.operators[1].ratio -
                     fm_ratio_values[SLATE_PARAMETER_ENGINE_FM_OP2_RATIO_RATIO_PI] * std::exp2(1.0f / 12)) < 1e-5f);
    edit(SLATE_PARAMETER_ENGINE_FM_OP1_RATIO, SLATE_PARAMETER_ENGINE_FM_OP1_RATIO_RATIO_1_1);
    edit(SLATE_PARAMETER_ENGINE_FM_OP2_RATIO, SLATE_PARAMETER_ENGINE_FM_OP2_RATIO_RATIO_1_1);
    assert(prepared.envelopes[3].shapes[operator_envelope_sustain] ==
           SLATE_PARAMETER_ENGINE_FM_OP4_ENV_SUSTAIN_SHAPE_PLUCK);
    assert(prepared.envelopes[3].samples[operator_envelope_release] == operator_envelope_samples(.01f));
    // Only WT operators reference resident SINGLE frames.
    slate_parameter_value initial_bank{};
    assert(slate_parameter_default(SLATE_PARAMETER_ENGINE_FM_OP1_BANK, SLATE_CONTEXT_FM_NEUTRAL, &initial_bank));
    const auto first = test::stepped_bank(initial_bank.discrete, false), seventh = test::stepped_bank(7, false, 700);
    auto second_cycle = seventh.view();
    second_cycle.source_frame = 2;
    second_cycle.source_frames = 8;
    const auto missing = [](uint8_t number) {
        WavetableBank absent{};
        absent.number = number;
        absent.resolved = true;
        return absent;
    };
    const auto banks = test::resident_set({first.view(), second_cycle, missing(2), first.view()});
    const auto edit_bank = [&](uint32_t parameter, int32_t value) {
        assert(runtime.set_parameter(0, parameter, discrete(value), nullptr, nullptr, &banks) == ControlStageStatus::staged);
        render_application_audio(f.app);
    };
    assert(fm_prepared(runtime.active_controls(0)->prepared).banks[0].pcm == nullptr);
    edit_bank(SLATE_PARAMETER_ENGINE_FM_OP1_WAVEFORM, SLATE_PARAMETER_ENGINE_FM_OP1_WAVEFORM_WT);
    assert(fm_prepared(runtime.active_controls(0)->prepared).banks[0].number == initial_bank.discrete &&
           fm_prepared(runtime.active_controls(0)->prepared).banks[0].pcm != nullptr);
    edit(SLATE_PARAMETER_ENGINE_FM_OP2_BANK, 7);
    edit(SLATE_PARAMETER_ENGINE_FM_OP2_FRAME, 2);
    edit(SLATE_PARAMETER_ENGINE_FM_OP3_BANK, 2);
    edit_bank(SLATE_PARAMETER_ENGINE_FM_OP2_WAVEFORM, SLATE_PARAMETER_ENGINE_FM_OP2_WAVEFORM_WT);
    const auto& sound = runtime.active_controls(0)->prepared;
    const auto& banked = fm_prepared(sound);
    assert(banked.banks[1].number == 7 && banked.banks[1].pcm != nullptr && banked.banks[1].source_frame == 2);
    assert(banked.banks[2].pcm == nullptr);
    // An FM frame field spans the frames of its operator's resident bank.
    const auto& fields = engine_bank_fields(EngineId::fm);
    assert(selected_bank_frames(fields, sound, SLATE_PARAMETER_ENGINE_FM_OP1_FRAME) == 1 &&
           selected_bank_frames(fields, sound, SLATE_PARAMETER_ENGINE_FM_OP2_FRAME) == 8 &&
           selected_bank_frames(fields, sound, SLATE_PARAMETER_ENGINE_FM_OP3_FRAME) == 0 &&
           selected_bank_frames(fields, sound, SLATE_PARAMETER_ENGINE_FM_OP3_BANK) == 0);
    edit_bank(SLATE_PARAMETER_ENGINE_FM_OP4_WAVEFORM, SLATE_PARAMETER_ENGINE_FM_OP4_WAVEFORM_WT);
    assert(fm_prepared(runtime.active_controls(0)->prepared).source.operators[3].waveform ==
           static_cast<uint8_t>(FmWaveform::wavetable));

    const auto& ops = FmEngine::operations;
    FmTimbre timbre{};
    FmVoice voice{};
    FmScratch scratch{};
    constexpr uint16_t frames = SLATE_AUDIO_BLOCK_FRAMES;
    const auto prepare = [&] {
        assert(ops.prepare_block(&timbre, runtime.active_controls(0)->view(0), frames, &scratch) ==
               EngineOpStatus::applied);
    };
    const auto action = [&](EngineActionKind kind) {
        const bool on = kind == EngineActionKind::note_on;
        const EngineNoteAction note{1, kind, StepKind::none,
            on ? SharedPitchService::from_key(57) : ResolvedPitch{}, NoteVelocity(on ? 100 : 0), 0, 0};
        assert(ops.apply_note_action(&voice, &timbre, note, {frames, 0}, &scratch) == EngineOpStatus::applied);
    };
    float energy = 0;
    const auto render = [&] {
        const auto* samples = ops.render_voice_block(&voice, &timbre, frames, {frames, 0}, &scratch);
        assert(samples == scratch.mono && !voice.faulted);
        for (uint16_t i = 0; i < frames; ++i) {
            assert(std::isfinite(samples[i]));
            energy += samples[i] * samples[i];
        }
    };
    assert(ops.initialize_timbre(&timbre, {}, &scratch) == EngineOpStatus::applied);
    prepare();
    assert(ops.initialize_voice(&voice, &timbre, {1, 1, 0}, {frames, 0}, &scratch) == EngineOpStatus::applied);
    action(EngineActionKind::note_on);
    for (const auto& envelope : timbre.operators) assert(envelope.stage() == OperatorEnvelope::Stage::attack);
    for (uint8_t block = 0; block < frames; ++block) {
        render();
        prepare();
    }
    assert(energy > 0 && ops.query_voice_lifecycle(&voice) == VoiceLifecycle::active);
    // Operators 1 and 2 are silent and drive nothing; operator 3 modulates the carrier.
    assert(timbre.source.phase(0) == 0 && timbre.source.phase(1) == 0);
    assert(timbre.source.phase(2) != 0 && timbre.source.phase(3) != 0);
    action(EngineActionKind::note_off);
    for (const auto& envelope : timbre.operators) assert(envelope.stage() == OperatorEnvelope::Stage::release);
    render();
    prepare();
    assert(timbre.source.phase(3) != 0);
    action(EngineActionKind::note_on);
    assert(timbre.source.phase(3) == 0);
    render();
    // Phase mode is per operator: OP4 runs free while OP3 still restarts.
    edit(SLATE_PARAMETER_ENGINE_FM_OP4_PHASE_MODE, SLATE_PARAMETER_ENGINE_FM_OP4_PHASE_MODE_FREE);
    assert(!fm_prepared(runtime.active_controls(0)->prepared).response[3].retrigger &&
           fm_prepared(runtime.active_controls(0)->prepared).response[2].retrigger);
    prepare();
    const auto free_phase = timbre.source.phase(3);
    assert(free_phase != 0 && timbre.source.phase(2) != 0);
    action(EngineActionKind::note_on);
    assert(timbre.source.phase(3) == free_phase && timbre.source.phase(2) == 0);
    render();
    assert(ops.reset_voice(&voice, &timbre, &scratch) == EngineOpStatus::applied);
    for (const auto& envelope : timbre.operators) assert(envelope.stage() == OperatorEnvelope::Stage::idle);
}

/* Per-operator velocity, key tracking, fixed frequency and pitch sweep reach the rendered block. */
SLATE_TEST(fm_operator_response_controls) {
    LivePresetFixture f;
    auto& runtime = f.synthesis;
    assert(select_engine(runtime, 0, discrete(engine_choice(EngineId::fm)), true) == ControlStageStatus::staged);
    render_application_audio(f.app);
    const auto choose = [&](uint32_t parameter, int32_t value) {
        assert(runtime.set_parameter(0, parameter, discrete(value)) == ControlStageStatus::staged);
        render_application_audio(f.app);
    };
    // OP4 is the only audible carrier; it renders alone so its phase and level are the measurements.
    for (const auto level : {SLATE_PARAMETER_ENGINE_FM_OP1_LEVEL, SLATE_PARAMETER_ENGINE_FM_OP2_LEVEL,
                             SLATE_PARAMETER_ENGINE_FM_OP3_LEVEL})
        f.edit(0, level, 0);
    f.edit(0, SLATE_PARAMETER_ENGINE_FM_OP4_LEVEL, 0.25f);
    // Hold the neutral decay down so the first blocks sit at the attack level.
    f.edit(0, SLATE_PARAMETER_ENGINE_FM_OP4_ENV_DECAY_TIME, 0);
    f.edit(0, SLATE_PARAMETER_ENGINE_FM_OP4_ENV_DECAY_LEVEL, 1);

    const auto& ops = FmEngine::operations;
    constexpr uint16_t frames = SLATE_AUDIO_BLOCK_FRAMES;
    struct Take {
        uint32_t phase;
        float energy;
        float rate_scale;
    };
    const auto play = [&](uint8_t key, uint8_t velocity) {
        FmTimbre timbre{};
        FmVoice voice{};
        FmScratch scratch{};
        assert(ops.initialize_timbre(&timbre, {}, &scratch) == EngineOpStatus::applied);
        assert(ops.prepare_block(&timbre, runtime.active_controls(0)->view(0), frames, &scratch) ==
               EngineOpStatus::applied);
        assert(ops.initialize_voice(&voice, &timbre, {1, 1, 0}, {frames, 0}, &scratch) == EngineOpStatus::applied);
        const EngineNoteAction note{1, EngineActionKind::note_on, StepKind::none,
            SharedPitchService::from_key(key), NoteVelocity(velocity), 0, 0};
        assert(ops.apply_note_action(&voice, &timbre, note, {frames, 0}, &scratch) == EngineOpStatus::applied);
        Take take{0, 0, timbre.rate_scale[3]};
        const auto* samples = ops.render_voice_block(&voice, &timbre, frames, {frames, 0}, &scratch);
        assert(samples == scratch.mono && !voice.faulted);
        for (uint16_t i = 0; i < frames; ++i) take.energy += samples[i] * samples[i];
        take.phase = timbre.source.phase(3);
        assert(ops.reset_voice(&voice, &timbre, &scratch) == EngineOpStatus::applied);
        return take;
    };
    constexpr uint8_t middle_key = 57, high_key = 81, low_key = 33, loud = 127, soft = 24;
    const auto reference = play(middle_key, loud);
    assert(reference.energy > 0 && reference.rate_scale == 1);

    // Velocity: positive sensitivity quiets soft notes, negative sensitivity quiets loud ones.
    f.edit(0, SLATE_PARAMETER_ENGINE_FM_OP4_VELOCITY, 1);
    assert(play(middle_key, soft).energy < reference.energy * 0.25f);
    assert(std::fabs(play(middle_key, loud).energy / reference.energy - 1.0f) < 1e-3f);
    f.edit(0, SLATE_PARAMETER_ENGINE_FM_OP4_VELOCITY, -1);
    assert(play(middle_key, loud).energy < reference.energy * 0.01f);
    f.edit(0, SLATE_PARAMETER_ENGINE_FM_OP4_VELOCITY, 0);

    // Key level: +6 dB per octave quiets keys below the C4 reference and raises keys above it.
    f.edit(0, SLATE_PARAMETER_ENGINE_FM_OP4_KEY_LEVEL, 6);
    assert(play(low_key, loud).energy < play(high_key, loud).energy * 0.01f);
    f.edit(0, SLATE_PARAMETER_ENGINE_FM_OP4_KEY_LEVEL, 0);

    // Key rate: envelope time halves per octave above C4 at +100% and doubles per octave below it.
    f.edit(0, SLATE_PARAMETER_ENGINE_FM_OP4_KEY_RATE, 1);
    assert(std::fabs(play(72, loud).rate_scale - 0.5f) < 1e-3f);
    assert(std::fabs(play(48, loud).rate_scale - 2.0f) < 1e-3f);
    choose(SLATE_PARAMETER_ENGINE_FM_OP4_KEY_REFERENCE, 57);
    assert(play(57, loud).rate_scale == 1 && std::fabs(play(69, loud).rate_scale - 0.5f) < 1e-3f);
    choose(SLATE_PARAMETER_ENGINE_FM_OP4_KEY_REFERENCE, 60);
    f.edit(0, SLATE_PARAMETER_ENGINE_FM_OP4_KEY_RATE, 0);

    // Fixed frequency: the played key does not set the pitch, including sub-audio rates.
    choose(SLATE_PARAMETER_ENGINE_FM_OP4_FIXED, SLATE_PARAMETER_ENGINE_FM_OP4_FIXED_ON);
    f.edit(0, SLATE_PARAMETER_ENGINE_FM_OP4_FIXED_FREQUENCY, 600.0f);
    float hertz = 0;
    assert(slate_parameter_to_physical(SLATE_PARAMETER_ENGINE_FM_OP4_FIXED_FREQUENCY, 600.0f, &hertz));
    assert(hertz == 600.0f);
    const auto fixed_low = play(low_key, loud);
    const auto fixed_high = play(high_key, loud);
    assert(fixed_low.phase == fixed_high.phase);
    const float expected = hertz / hz_per_phase_increment * static_cast<float>(frames);
    assert(std::fabs(static_cast<float>(fixed_low.phase) / expected - 1.0f) < 1e-3f);
    f.edit(0, SLATE_PARAMETER_ENGINE_FM_OP4_FIXED_FREQUENCY, 0.01f);
    assert(slate_parameter_to_physical(SLATE_PARAMETER_ENGINE_FM_OP4_FIXED_FREQUENCY, 0.01f, &hertz));
    const auto sub_audio = play(high_key, loud);
    const float expected_sub = hertz / hz_per_phase_increment * static_cast<float>(frames);
    assert(std::fabs(static_cast<float>(sub_audio.phase) / expected_sub - 1.0f) < 1e-3f);
    f.edit(0, SLATE_PARAMETER_ENGINE_FM_OP4_FIXED_FREQUENCY, 600.0f);
    // The key reference alone sets the level adjustment: the ratio to the unadjusted level at the same key
    // is 1 at the reference and equal for equal offsets.
    f.edit(0, SLATE_PARAMETER_ENGINE_FM_OP4_KEY_LEVEL, 6);
    int32_t reference_key = 60;
    const auto set_reference = [&](int32_t key) {
        if (key != reference_key) choose(SLATE_PARAMETER_ENGINE_FM_OP4_KEY_REFERENCE, key);
        reference_key = key;
    };
    const auto adjustment = [&](uint8_t key, int32_t reference) {
        set_reference(key);
        const float unadjusted = play(key, loud).energy;
        set_reference(reference);
        return play(key, loud).energy / unadjusted;
    };
    constexpr int32_t c4 = 60;
    assert(adjustment(57, 57) == 1);
    const float octave = adjustment(c4 + 12, c4);
    assert(octave > 3 && std::fabs(adjustment(69, 57) / octave - 1.0f) < 1e-3f);
    set_reference(c4);
    f.edit(0, SLATE_PARAMETER_ENGINE_FM_OP4_KEY_LEVEL, 0);
    choose(SLATE_PARAMETER_ENGINE_FM_OP4_FIXED, SLATE_PARAMETER_ENGINE_FM_OP4_FIXED_OFF);
    const auto tracked = play(middle_key, loud);
    assert(tracked.phase == reference.phase);

    // Pitch sweep: an octave above the played pitch at note entry, settling over the sweep time.
    f.edit(0, SLATE_PARAMETER_ENGINE_FM_OP4_PITCH_ENV_AMOUNT, 12);
    f.edit(0, SLATE_PARAMETER_ENGINE_FM_OP4_PITCH_ENV_TIME, 1);
    const auto swept = play(middle_key, loud);
    const float ratio = static_cast<float>(swept.phase) / static_cast<float>(reference.phase);
    assert(ratio > 1.98f && ratio < 2.0f);
    f.edit(0, SLATE_PARAMETER_ENGINE_FM_OP4_PITCH_ENV_AMOUNT, 0);
    assert(play(middle_key, loud).phase == reference.phase);
}

/* Operators alone shape FM amplitude: no AMP or VCA% controls, no AE source, and a fixed gate that
 * closes over two blocks once no audible operator is sounding. */
SLATE_TEST(fm_operator_gate) {
    LivePresetFixture f;
    auto& runtime = f.synthesis;
    assert(select_engine(runtime, 0, discrete(engine_choice(EngineId::fm)), true) == ControlStageStatus::staged);
    render_application_audio(f.app);

    const auto* layout = generated_parameter_layout_for_engine(EngineId::fm);
    for (const auto parameter : {SLATE_PARAMETER_ENV_AMP_ATTACK_DURATION, SLATE_PARAMETER_ENV_AMP_DECAY_DURATION,
                                 SLATE_PARAMETER_ENV_AMP_SUSTAIN_RAMP_TARGET, SLATE_PARAMETER_ENV_AMP_RELEASE_DURATION,
                                 SLATE_PARAMETER_ENGINE_SUB_VELOCITY_VCA_DEPTH})
        assert(layout->local_indices[parameter] >= layout->count);
    const auto& gate = runtime.active_controls(0)->prepared.envelopes.roles[SLATE_ENVELOPE_ROLE_AMP];
    assert(gate.attack.samples == 0 && gate.decay.samples == 0 && gate.sustain == 1 &&
           gate.release.samples == 2 * SLATE_AUDIO_BLOCK_FRAMES);

    uint32_t gain_destination = SLATE_MODULATION_DESTINATION_COUNT;
    for (uint32_t index = 0; index < SLATE_MODULATION_DESTINATION_COUNT; ++index)
        if (slate_modulation_destination_parameters[index] == SLATE_PARAMETER_VCA_GAIN) gain_destination = index;
    assert(gain_destination != SLATE_MODULATION_DESTINATION_COUNT);
    const auto source = static_cast<int32_t>(SLATE_MODULATION_SOURCE_AMP_ENV);
    assert(modulation_route_pair_available(SLATE_PARAMETER_ENGINE_SUB, source, gain_destination) &&
           !modulation_route_pair_available(SLATE_PARAMETER_ENGINE_FM, source, gain_destination) &&
           modulation_route_pair_available(SLATE_PARAMETER_ENGINE_FM, SLATE_MODULATION_SOURCE_FILTER_ENV,
                                           gain_destination));

    for (const auto level : {SLATE_PARAMETER_ENGINE_FM_OP1_LEVEL, SLATE_PARAMETER_ENGINE_FM_OP2_LEVEL,
                             SLATE_PARAMETER_ENGINE_FM_OP3_LEVEL})
        f.edit(0, level, 0);
    f.edit(0, SLATE_PARAMETER_ENGINE_FM_OP4_LEVEL, 0.25f);
    f.edit(0, SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_RESONANCE, 1);
    f.edit(0, SLATE_PARAMETER_ENGINE_FM_OP4_ENV_DECAY_TIME, 0);
    f.edit(0, SLATE_PARAMETER_ENGINE_FM_OP4_ENV_DECAY_LEVEL, 1);
    f.edit(0, SLATE_PARAMETER_ENGINE_FM_OP4_ENV_SUSTAIN_TIME, 0);
    f.edit(0, SLATE_PARAMETER_ENGINE_FM_OP4_ENV_SUSTAIN_LEVEL, 1);

    const auto& ops = FmEngine::operations;
    constexpr uint16_t frames = SLATE_AUDIO_BLOCK_FRAMES;
    constexpr unsigned hold_blocks = 40;
    struct Take {
        float last_energy;
        unsigned silent_from;
        VoiceLifecycle lifecycle;
        bool reopened;
    };
    /* Holds a note for `hold`, releases it and renders `release_blocks`; `silent_from` is the first
     * block after which every block is exactly silent; `reopened` marks sound after a silent held block. */
    const auto play = [&](unsigned release_blocks, unsigned hold) {
        FmTimbre timbre{};
        FmVoice voice{};
        FmScratch scratch{};
        assert(ops.initialize_timbre(&timbre, {}, &scratch) == EngineOpStatus::applied);
        const auto prepare = [&] {
            assert(ops.prepare_block(&timbre, runtime.active_controls(0)->view(0), frames, &scratch) ==
                   EngineOpStatus::applied);
        };
        const auto action = [&](EngineActionKind kind) {
            const bool on = kind == EngineActionKind::note_on;
            const EngineNoteAction note{1, kind, StepKind::none,
                on ? SharedPitchService::from_key(57) : ResolvedPitch{}, NoteVelocity(on ? 100 : 0), 0, 0};
            assert(ops.apply_note_action(&voice, &timbre, note, {frames, 0}, &scratch) == EngineOpStatus::applied);
        };
        Take take{0, 0, VoiceLifecycle::active, false};
        unsigned block = 0;
        const auto render = [&] {
            const auto* samples = ops.render_voice_block(&voice, &timbre, frames, {frames, 0}, &scratch);
            assert(samples == scratch.mono && !voice.faulted);
            take.last_energy = 0;
            for (uint16_t i = 0; i < frames; ++i) take.last_energy += samples[i] * samples[i];
            if (take.last_energy != 0) take.silent_from = block + 1;
            ++block;
            prepare();
        };
        prepare();
        assert(ops.initialize_voice(&voice, &timbre, {1, 1, 0}, {frames, 0}, &scratch) == EngineOpStatus::applied);
        action(EngineActionKind::note_on);
        bool gap = false;
        for (unsigned i = 0; i < hold; ++i) {
            render();
            if (take.last_energy == 0) gap = true;
            else if (gap) take.reopened = true;
        }
        assert(take.silent_from != 0 && ops.query_voice_lifecycle(&voice) == VoiceLifecycle::active);
        action(EngineActionKind::note_off);
        take.silent_from = 0;
        block = 0;
        for (unsigned i = 0; i < release_blocks; ++i) render();
        take.lifecycle = ops.query_voice_lifecycle(&voice);
        assert(ops.reset_voice(&voice, &timbre, &scratch) == EngineOpStatus::applied);
        return take;
    };
    const auto blocks = [](float seconds) {
        return static_cast<unsigned>(seconds * static_cast<float>(audio_native_rate_hz) / frames);
    };

    // An operator tail longer than any AMP release keeps sounding after the note ends.
    f.edit(0, SLATE_PARAMETER_ENGINE_FM_OP4_ENV_RELEASE_TIME, 1);
    const auto tail = play(blocks(0.6f), hold_blocks);
    assert(tail.last_energy > 0 && tail.lifecycle == VoiceLifecycle::release_tail);

    // The gate closes within two blocks of the last operator finishing, then the voice ends.
    f.edit(0, SLATE_PARAMETER_ENGINE_FM_OP4_ENV_RELEASE_TIME, 0.01f);
    const unsigned operator_blocks = blocks(0.01f) + 1;
    const auto finished = play(operator_blocks + 6, hold_blocks);
    assert(finished.lifecycle == VoiceLifecycle::quiescent && finished.last_energy == 0 &&
           finished.silent_from <= operator_blocks + 2);

    // A release level above zero on an audible operator drones until the next note.
    f.edit(0, SLATE_PARAMETER_ENGINE_FM_OP4_ENV_RELEASE_LEVEL, 0.3f);
    const auto drone = play(blocks(2), hold_blocks);
    assert(drone.last_energy > 0 && drone.lifecycle == VoiceLifecycle::release_tail);

    // A release level on an operator with no output level does not hold the voice.
    f.edit(0, SLATE_PARAMETER_ENGINE_FM_OP4_ENV_RELEASE_LEVEL, 0);
    f.edit(0, SLATE_PARAMETER_ENGINE_FM_OP1_ENV_RELEASE_LEVEL, 0.3f);
    const auto muted = play(operator_blocks + 6, hold_blocks);
    assert(muted.lifecycle == VoiceLifecycle::quiescent && muted.last_energy == 0);

    // A level route that swings the only audible operator to zero gates it without ending the note.
    const auto choose = [&](uint32_t parameter, int32_t choice) {
        slate_parameter_value authored{};
        authored.discrete = choice;
        const auto status = runtime.set_parameter(0, parameter, authored);
        assert(status == ControlStageStatus::staged || status == ControlStageStatus::unchanged);
        render_application_audio(f.app);
    };
    f.edit(0, SLATE_PARAMETER_ENGINE_FM_OP1_ENV_RELEASE_LEVEL, 0);
    choose(SLATE_PARAMETER_MOD_LFO_1_SHAPE, SLATE_PARAMETER_MOD_LFO_1_SHAPE_SQUARE);
    choose(SLATE_PARAMETER_MOD_LFO_1_RUN_MODE, SLATE_PARAMETER_MOD_LFO_1_RUN_MODE_RETRIGGER);
    f.edit(0, SLATE_PARAMETER_MOD_LFO_1_RATE, 20);
    choose(SLATE_PARAMETER_MOD_ROUTE_01_SOURCE, SLATE_PARAMETER_MOD_ROUTE_01_SOURCE_L1);
    choose(SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION, SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_FM4_LVL);
    f.edit(0, SLATE_PARAMETER_MOD_ROUTE_01_DEPTH, -1);
    const auto gated = play(operator_blocks + 6, blocks(0.2f));
    assert(gated.reopened && gated.lifecycle == VoiceLifecycle::quiescent);
}
}  // namespace
