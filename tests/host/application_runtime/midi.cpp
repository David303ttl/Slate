/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "application_runtime/support.h"

namespace {
SLATE_TEST(sends_sound_controls_through_normal_midi) {
    slate::SynthesisRuntime synthesis{};
    TestApplication application{synthesis};
    assert(application.initialize());
    const auto send = [&application, &synthesis](slate_midi_port port, uint8_t channel, uint8_t cc, uint8_t value) {
        auto& records = fake.midi_capture_records[port];
        const auto status = static_cast<uint8_t>(SLATE_MIDI_CONTROL | channel);
        if (port == SLATE_MIDI_DIN) {
            for (auto byte : {status, cc, value})
                assert(records.try_push({fake.current_time_us, fake.capture_generation[port], {byte}}));
        } else {
            constexpr uint8_t usb_cc_cin = 0x0b;
            assert(records.try_push({fake.current_time_us, fake.capture_generation[port], {usb_cc_cin, status, cc, value}}));
        }
        for (uint8_t slice = 0; slice <= SLATE_MIDI_PORT_COUNT * 3; ++slice)
            Access::service_midi(application);
        assert(records.size() == 0);
        // Each edit stages against published controls, so publish before the next one.
        slate::KernelStateProbe::kernel(synthesis).prepare_block(slate::KernelStateProbe::controls(synthesis), SLATE_AUDIO_BLOCK_FRAMES);
    };
    const auto active = [&synthesis](uint8_t timbre, uint32_t parameter) {
        const auto* value = slate::control_parameter(synthesis.active_controls(timbre)->view(), parameter);
        assert(value != nullptr);
        return *value;
    };
    constexpr auto transition = SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_TRANSITION;
    constexpr auto mode = SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_PORTAMENTO_MODE;
    constexpr auto glide = SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_PORTAMENTO_TIME;
    constexpr auto attack = SLATE_PARAMETER_ENV_AMP_ATTACK_DURATION;
    constexpr auto cutoff = SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF;
    const auto transition_cc = slate_parameters[transition].cc[0];
    const auto mode_cc = slate_parameters[mode].cc[0];
    const auto glide_cc = slate_parameters[glide].cc[0];
    const auto attack_cc = slate_parameters[attack].cc[0];
    const auto cutoff_cc = slate_parameters[cutoff].cc[0];

    send(SLATE_MIDI_DIN, SLATE_MIDI_CHANNEL_1_INDEX, transition_cc, 127);
    send(SLATE_MIDI_DIN, SLATE_MIDI_CHANNEL_1_INDEX, mode_cc, 127);
    send(SLATE_MIDI_DIN, SLATE_MIDI_CHANNEL_1_INDEX, glide_cc, 10);
    send(SLATE_MIDI_USB, SLATE_MIDI_CHANNEL_2_INDEX, attack_cc, 43);
    send(SLATE_MIDI_USB, SLATE_MIDI_CHANNEL_2_INDEX + 1u, transition_cc, 127);
    send(SLATE_MIDI_USB, SLATE_MIDI_CHANNEL_2_INDEX, cutoff_cc, 127);
    slate::KernelStateProbe::kernel(synthesis).prepare_block(slate::KernelStateProbe::controls(synthesis), SLATE_AUDIO_BLOCK_FRAMES);
    assert(active(0, transition).discrete == SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_TRANSITION_LEGATO);
    assert(active(0, mode).discrete == SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_PORTAMENTO_MODE_ON);
    assert(active(1, transition).discrete == SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_TRANSITION_RETRIGGER);
    float expected = 0;
    assert(slate_parameter_from_wire(glide, 10, SLATE_PARAMETER_MIDI_COARSE_VALUE_BITS, &expected));
    assert(active(0, glide).continuous == expected);
    slate_parameter_value expected_attack{};
    assert(slate_parameter_cc_route_value(attack, attack_cc, 43, &expected_attack));
    assert(active(1, attack).continuous == expected_attack.continuous);
    slate_parameter_value default_attack{};
    assert(slate_parameter_default(attack, SLATE_CONTEXT_SUB_NEUTRAL, &default_attack));
    assert(active(0, attack).continuous == default_attack.continuous);
    send(SLATE_MIDI_USB, SLATE_MIDI_CHANNEL_1_INDEX, mode_cc, 63);
    slate::KernelStateProbe::kernel(synthesis).prepare_block(slate::KernelStateProbe::controls(synthesis), SLATE_AUDIO_BLOCK_FRAMES);
    assert(active(0, mode).discrete == SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_PORTAMENTO_MODE_OFF);

    assert(slate::KernelStateProbe::handoff(synthesis).set_receive_channel(1, SLATE_MIDI_CHANNEL_1_INDEX));
    send(SLATE_MIDI_USB, SLATE_MIDI_CHANNEL_1_INDEX, transition_cc, 127);
    slate::KernelStateProbe::kernel(synthesis).prepare_block(slate::KernelStateProbe::controls(synthesis), SLATE_AUDIO_BLOCK_FRAMES);
    assert(active(1, transition).discrete == SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_TRANSITION_LEGATO);
}



SLATE_TEST(midi_groups_preserve_independent_controls_and_input) {
    constexpr auto sub = SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF;
    constexpr auto acid = SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF;
    const uint8_t cutoff_cc = slate_parameters[SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF].cc[0];
    constexpr uint8_t channel = StartupFixture::channel_a - 1;
    constexpr uint16_t cc = midi_group_bit(MidiGroup::cc);
    constexpr uint16_t parameter_cc = midi_group_bit(MidiGroup::parameter_cc);
    constexpr uint16_t notes = midi_group_bit(MidiGroup::notes);
    constexpr uint16_t sustain = midi_group_bit(MidiGroup::sustain);
    for (const auto port : {SLATE_MIDI_DIN, SLATE_MIDI_USB}) {
        StartupFixture f;
        f.finish();
        f.set(preset::din_rx.enable, 1);
        f.set(SLATE_PARAMETER_MIDI_RECEIVE_CHANNEL, StartupFixture::channel_a, 1);
        render_application_audio(f.app);
        const auto other = port == SLATE_MIDI_DIN ? SLATE_MIDI_USB : SLATE_MIDI_DIN;
        const auto groups = port == SLATE_MIDI_DIN ? preset::din_rx.groups : preset::usb_rx.groups;
        f.set(other == SLATE_MIDI_DIN ? preset::din_rx.groups : preset::usb_rx.groups, notes);
        const auto read = [&](uint8_t timbre, uint32_t parameter) {
            return control_parameter(f.synthesis.active_controls(timbre)->view(), parameter)->continuous;
        };
        const auto publish = [&] { drain_application_edits(f.app); render_application_audio(f.app); };
        const auto send_cc = [&](uint8_t control, uint8_t value) {
            feed_application_control(f.app, port, channel, control, value);
        };
        const auto send_nrpn = [&] {
            send_application_nrpn(f.app, port, channel, application_nrpn_address(sub), 65,
                                  SLATE_PARAMETER_MIDI_COARSE_VALUE_BITS);
        };
        f.set(groups, cc);
        const float initial_sub = read(1, sub), initial_acid = read(0, acid);
        send_cc(cutoff_cc, 24);
        publish();
        const float cc_sub = read(1, sub), cc_acid = read(0, acid);
        assert(cc_sub != initial_sub && cc_acid != initial_acid);
        send_nrpn();
        publish();
        assert(read(1, sub) == cc_sub && read(0, acid) == cc_acid);

        f.set(groups, parameter_cc);
        send_cc(cutoff_cc, 10);
        publish();
        assert(read(1, sub) == cc_sub && read(0, acid) == cc_acid);
        select_application_nrpn(f.app, port, channel, application_nrpn_address(sub));
        f.set(groups, 0);
        f.set(groups, parameter_cc);
        send_cc(SLATE_MIDI_CC_DATA_ENTRY_MSB, 50);
        publish();
        assert(read(1, sub) == cc_sub);
        send_nrpn();
        f.set(groups, cc);
        f.set(groups, parameter_cc);
        publish();
        assert(read(1, sub) == cc_sub);
        send_nrpn();
        publish();
        assert(read(1, sub) != cc_sub && read(0, acid) == read(1, sub));

        f.set(groups, notes | sustain);
        feed_application_note(f.app, other, channel, 53, 100);
        feed_application_note(f.app, port, channel, 60, 100);
        publish();
        send_cc(SLATE_MIDI_CC_SUSTAIN, 127);
        feed_application_note(f.app, other, channel, 53, 0);
        publish();
        assert(f.synthesis.input_metrics(1).held_count == 2);
        f.set(groups, notes);
        publish();
        assert(f.synthesis.input_metrics(1).held_count == 1);
        feed_application_note(f.app, other, channel, 55, 100);
        publish();
        send_cc(SLATE_MIDI_CC_ALL_SOUND_OFF, 0);
        publish();
        assert(f.synthesis.input_metrics(1).held_count == 1);
        assert(f.synthesis.input_metrics(1).selected_raw_key == 55);
        feed_application_note(f.app, port, channel, 67, 100);
        publish();
        f.set(groups, 0);
        publish();
        assert(f.synthesis.input_metrics(1).held_count == 1);
        assert(f.synthesis.input_metrics(1).selected_raw_key == 55);

        f.set(SLATE_PARAMETER_TRANSPORT_CLOCK_SOURCE,
              static_cast<int32_t>(port == SLATE_MIDI_DIN ? ClockSource::din : ClockSource::usb));
        const auto transport = midi_group_bit(MidiGroup::transport);
        const auto clock = midi_group_bit(MidiGroup::clock);
        f.set(groups, transport | clock);
        feed_application_realtime_at(f.app, port, SLATE_MIDI_START, fake.current_time_us);
        publish();
        assert(f.synthesis.transport().running());
        for (unsigned pulse = 0; pulse < 3; ++pulse) {
            fake.current_time_us += 20833;
            feed_application_realtime_at(f.app, port, SLATE_MIDI_CLOCK, fake.current_time_us);
            publish();
        }
        assert(f.synthesis.transport().state() == TransportState::playing);
        f.set(groups, transport);
        publish();
        assert(f.synthesis.transport().state() == TransportState::lost);
        f.set(groups, clock);
        publish();
        assert(f.synthesis.transport().state() == TransportState::stopped);
        assert(f.synthesis.input_metrics(1).held_count == 1);
    }
}

SLATE_TEST(engine_selection_fences_its_timbre_and_preserves_the_companion) {
    using namespace slate;
    reset_fixture();
    SynthesisRuntime synthesis{};
    TestApplication application{synthesis};
    assert(application.initialize());
    constexpr uint8_t a = 0;
    constexpr uint8_t b = 1;
    constexpr auto selector = SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE;
    constexpr auto waveform = SLATE_PARAMETER_ENGINE_ACID_OSC_WAVEFORM;
    constexpr auto saw_level = SLATE_PARAMETER_ENGINE_SUB_OSC_SAW_LEVEL;
    constexpr auto amp_attack = SLATE_PARAMETER_ENV_AMP_ATTACK_DURATION;
    const auto active = [&](uint8_t timbre, uint32_t parameter) {
        return control_parameter(synthesis.active_controls(timbre)->view(), parameter);
    };
    const auto send_choice = [&](slate_midi_port port, uint8_t channel, uint32_t parameter, uint32_t choice) {
        const auto& descriptor = slate_parameters[parameter];
        const auto code = descriptor.choices[choice].nrpn_code;
        const auto bits = descriptor.nrpn_value_bits;
        const uint16_t wire = bits == SLATE_PARAMETER_MIDI_FINE_VALUE_BITS ?
            static_cast<uint16_t>(code * SLATE_PARAMETER_NRPN_ADDRESS_RADIX) : code;
        send_application_nrpn(application, port, channel, application_nrpn_address(parameter), wire, bits);
    };
    const auto message = [&](uint8_t status, uint8_t key, uint8_t velocity) {
        assert(fake.midi_capture_records[SLATE_MIDI_USB].try_push({fake.current_time_us++,
            fake.capture_generation[SLATE_MIDI_USB], {static_cast<uint8_t>(status >> 4), status, key, velocity}}));
        for (uint8_t poll = 0; poll < SLATE_MIDI_PORT_COUNT; ++poll)
            ApplicationRuntimeTestAccess::service_midi_input(application);
    };
    const auto render = [&] {
        fake.current_time_us += audio_block_duration_us(SLATE_AUDIO_BLOCK_FRAMES);
        render_application_audio(application);
    };
    const auto settle = [&] {
        for (uint16_t frame = 0; frame <= binding_fade_frames; frame += SLATE_AUDIO_BLOCK_FRAMES) render();
        ApplicationRuntimeTestAccess::stage_engine_edit(application);
    };
    slate_parameter_value acid{};
    acid.discrete = SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE_ACID;
    slate_parameter_value sub{};
    sub.discrete = SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE_SUB;
    constexpr uint8_t key = 60;
    constexpr uint8_t accent_velocity = 100;
    message(SLATE_MIDI_NOTE_ON | SLATE_MIDI_CHANNEL_1_INDEX, key, accent_velocity);
    message(SLATE_MIDI_NOTE_ON | SLATE_MIDI_CHANNEL_2_INDEX, key, accent_velocity);
    render();
    const auto companion = KernelStateProbe::kernel(synthesis).primary_handle(a);
    const auto old = KernelStateProbe::kernel(synthesis).primary_handle(b);
    assert(companion.slot_incarnation != 0 && old.slot_incarnation != 0);
    send_choice(SLATE_MIDI_USB, SLATE_MIDI_CHANNEL_2_INDEX, selector, acid.discrete);
    drain_application_edits(application);
    assert(synthesis.binding_transition_pending(b));
    assert(select_engine(synthesis, b, sub, true) == ControlStageStatus::binding_successor_pending);
    settle();
    assert(synthesis.bound_engine(b) == EngineId::acid && !synthesis.gate_open(b));
    assert(select_engine(synthesis, b, acid, true) == ControlStageStatus::unchanged);
    assert(KernelStateProbe::kernel(synthesis).primary_handle(a).slot_incarnation == companion.slot_incarnation);
    assert(synthesis.sound_incarnation(b) != old.engine_generation);

    assert(slate::KernelStateProbe::handoff(synthesis).set_receive_channel(b, SLATE_MIDI_CHANNEL_1_INDEX));
    const auto attack_cc = slate_parameters[amp_attack].cc[0];
    constexpr uint8_t attack_wire = 90;
    feed_application_control(application, SLATE_MIDI_DIN, SLATE_MIDI_CHANNEL_1_INDEX, attack_cc, attack_wire);
    send_application_nrpn(application, SLATE_MIDI_USB, SLATE_MIDI_CHANNEL_1_INDEX,
        application_nrpn_address(saw_level), 0, slate_parameters[saw_level].nrpn_value_bits);
    send_choice(SLATE_MIDI_DIN, SLATE_MIDI_CHANNEL_1_INDEX, waveform, SLATE_PARAMETER_ENGINE_ACID_OSC_WAVEFORM_SQUARE);
    drain_application_edits(application);
    render();
    assert(active(a, saw_level)->continuous == 0.0f && active(b, saw_level) == nullptr);
    assert(active(a, waveform) == nullptr &&
        active(b, waveform)->discrete == SLATE_PARAMETER_ENGINE_ACID_OSC_WAVEFORM_SQUARE);
    slate_parameter_value attack{};
    assert(slate_parameter_cc_value(amp_attack, attack_wire, &attack));
    assert(active(a, amp_attack)->continuous == attack.continuous &&
           active(b, amp_attack)->continuous == attack.continuous);
    const auto cutoff_cc = slate_parameters[SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF].cc[0];
    for (const auto port : {SLATE_MIDI_DIN, SLATE_MIDI_USB}) {
        const uint8_t wire = port == SLATE_MIDI_DIN ? 127 : 0;
        feed_application_control(application, port, SLATE_MIDI_CHANNEL_1_INDEX, cutoff_cc, wire);
        drain_application_edits(application);
        render();
        const float expected = wire ? 1.0f : 0.0f;
        assert(active(a, SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF)->continuous == expected);
        assert(active(b, SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF)->continuous == expected);
    }
    assert(select_engine(synthesis, b, sub, false) == ControlStageStatus::confirmation_required);

    send_choice(SLATE_MIDI_USB, SLATE_MIDI_CHANNEL_1_INDEX, waveform, SLATE_PARAMETER_ENGINE_ACID_OSC_WAVEFORM_SQUARE);
    SoundPanel panel;
    ApplicationStatus display{};
    const auto press = [&](uint8_t button) {
        const auto action = panel.accept({0, SLATE_PANEL_BUTTON_EDGE, button, SLATE_PANEL_PRESSED, 0}, synthesis, {},
                                         ApplicationRuntimeTestAccess::panel_config(application));
        ApplicationRuntimeTestAccess::stage_engine_edit(application);
        if (button == SLATE_CONTROL_PERF) {
            assert(action == PanelAction::none);
            assert(panel.accept({0, SLATE_PANEL_BUTTON_EDGE, button, SLATE_PANEL_RELEASED, 0}, synthesis) ==
                   PanelAction::redraw);
        } else assert(action == PanelAction::redraw);
    };
    const auto check_row = [&](uint32_t row, const char* expected) {
        assert(std::strlen(expected) == SLATE_DISPLAY_COLUMNS);
        panel.render(display, synthesis);
        const char* cells = display.cells + row * SLATE_DISPLAY_COLUMNS;
        const bool matches = std::memcmp(cells, expected, SLATE_DISPLAY_COLUMNS) == 0;
        if (!matches) std::fprintf(stderr, "LCD row expected [%s], got [%.*s]\n",
                                   expected, static_cast<int>(SLATE_DISPLAY_COLUMNS), cells);
        assert(matches);
    };
    press(SLATE_CONTROL_TIMBRE);
    press(SLATE_CONTROL_PERF);
    check_row(0, "PERF DYNAMICS  B 1/5");
    check_row(1, " VCA% VCF% ALVL AFLT");
    check_row(2, "   --   --  1.9  50%");
    assert(panel.accept({0, SLATE_PANEL_BUTTON_EDGE, SLATE_CONTROL_PERF, SLATE_PANEL_PRESSED, 0}, synthesis) ==
           PanelAction::none);
    check_row(0, "PERF DYNAMICS  B 1/5");
    assert(panel.accept({0, SLATE_PANEL_BUTTON_EDGE, SLATE_CONTROL_SOUND, SLATE_PANEL_PRESSED, 0}, synthesis) ==
           PanelAction::redraw);
    check_row(0, "B ACD Low-pass   2/3");
    assert(panel.accept({0, SLATE_PANEL_BUTTON_EDGE, SLATE_CONTROL_PERF, SLATE_PANEL_RELEASED, 0}, synthesis) ==
           PanelAction::none);
    check_row(0, "B ACD Low-pass   2/3");
    press(SLATE_CONTROL_SOUND);
    check_row(0, "B ACD FILTER     3/3");
    check_row(1, "TYPE DRIV BASS DTYP ");
    press(SLATE_CONTROL_SOUND);
    check_row(0, "B ACD VOICE      1/3");
    check_row(1, "WAVE SLID           ");
    check_row(2, " SQR  66m           ");
    press(SLATE_CONTROL_SOUND);
    check_row(0, "B ACD Low-pass   2/3");
    check_row(1, "  CUT  RES TRK% ENV%");
    assert(panel.accept({0, SLATE_PANEL_BUTTON_EDGE, SLATE_CONTROL_PERF, SLATE_PANEL_PRESSED, 0}, synthesis) ==
           PanelAction::none);
    assert(panel.accept({0, SLATE_PANEL_BUTTON_EDGE, SLATE_CONTROL_ENV, SLATE_PANEL_PRESSED, 0}, synthesis) ==
           PanelAction::redraw);
    check_row(0, "B ACD FILT ENV   2/2");
    assert(panel.accept({0, SLATE_PANEL_BUTTON_EDGE, SLATE_CONTROL_PERF, SLATE_PANEL_RELEASED, 0}, synthesis) ==
           PanelAction::none);
    check_row(0, "B ACD FILT ENV   2/2");
    press(SLATE_CONTROL_ENV);
    check_row(0, "B ACD AMP ADSR   1/2");
    check_row(1, " ATK  DEC  SUS  REL ");
    press(SLATE_CONTROL_ENV);
    check_row(0, "B ACD FILT ENV   2/2");
    press(SLATE_CONTROL_ENV);
    check_row(0, "B ACD AMP ADSR   1/2");
    press(SLATE_CONTROL_PERF);
    check_row(0, "PERF DYNAMICS  B 1/5");
    press(SLATE_CONTROL_PERF);
    check_row(0, "PERF OUTPUT    B 2/5");
    check_row(1, " LEVL MUTE VCRV  ENG");
    check_row(2, "  0.0  OFF  +0% ACID");
    assert(panel.accept({0, SLATE_PANEL_ENCODER_DELTA, 3, -1, 0}, synthesis) == PanelAction::redraw);
    check_row(2, "  0.0  OFF  +0%  SUB");
    press(SLATE_CONTROL_MENU);
    assert(synthesis.bound_engine(b) == EngineId::acid && !synthesis.binding_transition_pending(b));
    check_row(2, "  0.0  OFF  +0% ACID");
    assert(panel.accept({0, SLATE_PANEL_ENCODER_DELTA, 3, -1, 0}, synthesis) == PanelAction::redraw);
    check_row(2, "  0.0  OFF  +0%  SUB");
    assert(synthesis.bound_engine(b) == EngineId::acid && !synthesis.binding_transition_pending(b));
    press(SLATE_CONTROL_PUSH);
    settle();
    assert(synthesis.bound_engine(b) == EngineId::subtractive);
    assert(panel.accept({0, SLATE_PANEL_ENCODER_DELTA, 3, 1, 0}, synthesis) == PanelAction::redraw);
    press(SLATE_CONTROL_PUSH);
    settle();
    drain_application_edits(application);
    render();
    assert(active(b, waveform)->discrete == SLATE_PARAMETER_ENGINE_ACID_OSC_WAVEFORM_SAW);
    assert(synthesis.gate_open(a));
}

SLATE_TEST(midi_nrpn_values_publish_through_sub_controls) {
    slate::SynthesisRuntime synthesis{};
    TestApplication application{synthesis};
    assert(application.initialize());
#if defined(SLATE_TIMING)
    Access::open_sound_editor(application);
#endif

    constexpr uint32_t saw = SLATE_PARAMETER_ENGINE_SUB_OSC_SAW_LEVEL;
    constexpr uint32_t attack = SLATE_PARAMETER_ENV_AMP_ATTACK_DURATION;
    const auto active_value = [&synthesis](uint8_t timbre, uint32_t parameter) {
        const auto* value = slate::control_parameter(synthesis.active_controls(timbre)->view(), parameter);
        assert(value != nullptr);
        return *value;
    };
    const auto same_value = [](const slate_parameter_descriptor& descriptor,
                               slate_parameter_value left, slate_parameter_value right) {
        return descriptor.type == SLATE_PARAMETER_CONTINUOUS ?
            left.continuous == right.continuous : left.discrete == right.discrete;
    };
    const auto is_utility_pair = [](uint32_t parameter) {
        return parameter == SLATE_PARAMETER_FILTER_UTILITY_BASE ||
               parameter == SLATE_PARAMETER_FILTER_UTILITY_WIDTH;
    };
    const uint16_t fine_maximum = static_cast<uint16_t>(
        (UINT16_C(1) << SLATE_PARAMETER_MIDI_FINE_VALUE_BITS) - 1u);
    const auto write_and_publish = [&](slate_midi_port port, uint8_t channel, uint8_t timbre,
                                       uint32_t parameter, uint16_t address, uint16_t wire,
                                       uint8_t bits) {
        const auto& descriptor = slate_parameters[parameter];
        const uint8_t other_timbre = static_cast<uint8_t>(timbre ^ 1u);
        const auto other_before = active_value(other_timbre, parameter);
        const auto target_before = active_value(timbre, parameter);
        const auto pending_before = Access::midi_edit_metrics(application).pending;
        const auto expected = application_nrpn_value(parameter, wire, bits);
        send_application_nrpn(application, port, channel, address, wire, bits);
        const uint32_t expected_admissions = bits == SLATE_PARAMETER_MIDI_FINE_VALUE_BITS &&
            !descriptor.nrpn_requires_fine ? 2u : 1u;
        assert(Access::midi_edit_metrics(application).pending ==
               pending_before + expected_admissions);
        drain_application_edits(application);

        const auto* pending = synthesis.pending_controls(timbre);
        if (pending == nullptr) {
            const auto actual = active_value(timbre, parameter);
            if (!is_utility_pair(parameter)) assert(same_value(descriptor, actual, expected));
            else {
                assert(same_value(descriptor, actual, target_before));
                const auto* active = synthesis.active_controls(timbre);
                assert(active->prepared.utility.matches({
                    active_value(timbre, SLATE_PARAMETER_FILTER_UTILITY_BASE).continuous,
                    active_value(timbre, SLATE_PARAMETER_FILTER_UTILITY_WIDTH).continuous}));
            }
            assert(same_value(descriptor, active_value(other_timbre, parameter), other_before));
            return;
        }
        const auto* pending_value = slate::control_parameter(pending->view(), parameter);
        assert(pending_value != nullptr && slate_parameter_validate(parameter, *pending_value));
        if (!is_utility_pair(parameter)) assert(same_value(descriptor, *pending_value, expected));
        else {
            const auto* base = slate::control_parameter(pending->view(), SLATE_PARAMETER_FILTER_UTILITY_BASE);
            const auto* width = slate::control_parameter(pending->view(), SLATE_PARAMETER_FILTER_UTILITY_WIDTH);
            assert(base != nullptr && width != nullptr && pending->prepared.utility.ready());
            assert(pending->prepared.utility.matches({base->continuous, width->continuous}));
        }

        slate::KernelStateProbe::kernel(synthesis).prepare_block(slate::KernelStateProbe::controls(synthesis), SLATE_AUDIO_BLOCK_FRAMES);
        const auto actual = active_value(timbre, parameter);
        if (!is_utility_pair(parameter)) assert(same_value(descriptor, actual, expected));
        else {
            const auto* active = synthesis.active_controls(timbre);
            assert(active->prepared.utility.matches({
                active_value(timbre, SLATE_PARAMETER_FILTER_UTILITY_BASE).continuous,
                active_value(timbre, SLATE_PARAMETER_FILTER_UTILITY_WIDTH).continuous}));
        }
        assert(same_value(descriptor, active_value(other_timbre, parameter), other_before));

        if (parameter == saw && timbre == 0 && wire == fine_maximum &&
            bits == SLATE_PARAMETER_MIDI_FINE_VALUE_BITS) {
            slate::ApplicationStatus panel{};
            Access::render_panel(application, panel);
            const char* const saw_label = panel.cells + SLATE_DISPLAY_COLUMNS;
            const char* const saw_display = panel.cells + 2 * SLATE_DISPLAY_COLUMNS;
            assert(std::memcmp(saw_label, " SAW", 4) == 0);
            assert(std::memcmp(saw_display, "100%", 4) == 0);
        }
    };

    uint32_t emitted_route_count = 0;
    uint32_t other_scope_route_count = 0;
    uint32_t emitted_address_count = 0;
    for (uint32_t parameter = 0; parameter < SLATE_PARAMETER_COUNT; ++parameter) {
        const auto& descriptor = slate_parameters[parameter];
        if (!descriptor.midi_nrpn) continue;
        if (descriptor.midi_scope != SLATE_PARAMETER_MIDI_SCOPE_TIMBRE ||
            parameter == SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE ||
            (descriptor.nrpn_engine_mask & SLATE_PARAMETER_ENGINE_SUB) == 0) {
            ++other_scope_route_count;
            continue;
        }
        ++emitted_route_count;
        assert(descriptor.nrpn_span != 0 &&
               (descriptor.nrpn_engine_mask & SLATE_PARAMETER_ENGINE_SUB) != 0);
        for (uint16_t index = 0; index < descriptor.nrpn_span; ++index) {
            const uint16_t address = static_cast<uint16_t>(descriptor.nrpn_address + index);
            assert(address < SLATE_PARAMETER_NRPN_NULL_ADDRESS);
            uint32_t bound_parameter = SLATE_PARAMETER_COUNT;
            uint16_t bound_index = UINT16_MAX;
            assert(slate_parameter_nrpn_binding(address, &bound_parameter, &bound_index));
            assert(bound_parameter == parameter && bound_index == index);
            ++emitted_address_count;

            const auto test_wire = [&](uint16_t wire, uint8_t bits) {
                write_and_publish(SLATE_MIDI_DIN, SLATE_MIDI_CHANNEL_1_INDEX, 0,
                                  parameter, address, wire, bits);
                write_and_publish(SLATE_MIDI_USB, SLATE_MIDI_CHANNEL_2_INDEX, 1,
                                  parameter, address, wire, bits);
            };
            if (descriptor.type == SLATE_PARAMETER_ENUM) {
                assert(descriptor.choices != nullptr && descriptor.choice_count != 0);
                for (size_t choice = 0; choice < descriptor.choice_count; ++choice) {
                    const uint8_t code = descriptor.choices[choice].nrpn_code;
                    assert(code != SLATE_PARAMETER_NRPN_UNASSIGNED_CHOICE_CODE);
                    const uint16_t wire = descriptor.nrpn_value_bits == SLATE_PARAMETER_MIDI_FINE_VALUE_BITS ?
                        static_cast<uint16_t>(code * SLATE_PARAMETER_NRPN_ADDRESS_RADIX) : code;
                    test_wire(wire, descriptor.nrpn_value_bits);
                }
            } else if (descriptor.type == SLATE_PARAMETER_BOOL) {
                for (uint16_t code = 0; code <= 1; ++code) {
                    const uint16_t wire = descriptor.nrpn_value_bits == SLATE_PARAMETER_MIDI_FINE_VALUE_BITS ?
                        static_cast<uint16_t>(code * SLATE_PARAMETER_NRPN_ADDRESS_RADIX) : code;
                    test_wire(wire, descriptor.nrpn_value_bits);
                }
            } else {
                if (!descriptor.nrpn_requires_fine &&
                    descriptor.nrpn_value_bits == SLATE_PARAMETER_MIDI_FINE_VALUE_BITS) {
                    test_wire(0, SLATE_PARAMETER_MIDI_COARSE_VALUE_BITS);
                    test_wire(SLATE_MIDI_DATA_MASK, SLATE_PARAMETER_MIDI_COARSE_VALUE_BITS);
                }
                const uint16_t maximum = descriptor.nrpn_value_bits == SLATE_PARAMETER_MIDI_FINE_VALUE_BITS ?
                    fine_maximum : SLATE_MIDI_DATA_MASK;
                test_wire(0, descriptor.nrpn_value_bits);
                test_wire(maximum, descriptor.nrpn_value_bits);
            }
        }
    }
    assert(emitted_route_count + other_scope_route_count == SLATE_PARAMETER_NRPN_BINDING_COUNT);
    assert(emitted_address_count >= emitted_route_count);

    const auto attack_cc = slate_parameters[attack].cc[0];
    select_application_nrpn(application, SLATE_MIDI_USB, SLATE_MIDI_CHANNEL_1_INDEX,
                             SLATE_PARAMETER_ENV_AMP_ATTACK_DURATION_NRPN_ADDRESS);
    feed_application_control(application, SLATE_MIDI_USB, SLATE_MIDI_CHANNEL_1_INDEX,
        SLATE_MIDI_CC_DATA_ENTRY_MSB, 55);
    feed_application_control(application, SLATE_MIDI_DIN, SLATE_MIDI_CHANNEL_1_INDEX, attack_cc, 96);
    feed_application_control(application, SLATE_MIDI_USB, SLATE_MIDI_CHANNEL_1_INDEX,
        SLATE_MIDI_CC_DATA_ENTRY_LSB, 100);
    drain_application_edits(application);
    const uint16_t interleaved_wire = static_cast<uint16_t>((55u << SLATE_PARAMETER_MIDI_COARSE_VALUE_BITS) | 100u);
    const auto interleaved_attack = application_nrpn_value(attack, interleaved_wire,
                                                           SLATE_PARAMETER_MIDI_FINE_VALUE_BITS);
    assert(pending_parameter(synthesis, 0, attack)->continuous == interleaved_attack.continuous);
    slate::KernelStateProbe::kernel(synthesis).prepare_block(slate::KernelStateProbe::controls(synthesis), SLATE_AUDIO_BLOCK_FRAMES);

    select_application_nrpn(application, SLATE_MIDI_DIN, SLATE_MIDI_CHANNEL_1_INDEX,
                             SLATE_PARAMETER_ENV_AMP_ATTACK_DURATION_NRPN_ADDRESS);
    feed_application_control(application, SLATE_MIDI_DIN, SLATE_MIDI_CHANNEL_1_INDEX,
        SLATE_MIDI_CC_DATA_ENTRY_MSB, 55);
    feed_application_control(application, SLATE_MIDI_DIN, SLATE_MIDI_CHANNEL_1_INDEX,
        SLATE_MIDI_CC_DATA_ENTRY_LSB, 100);
    feed_application_control(application, SLATE_MIDI_DIN, SLATE_MIDI_CHANNEL_1_INDEX, attack_cc, 24);
    drain_application_edits(application);
    slate_parameter_value cc_attack{};
    assert(slate_parameter_cc_value(attack, 24, &cc_attack));
    assert(pending_parameter(synthesis, 0, attack)->continuous == cc_attack.continuous);
    slate::KernelStateProbe::kernel(synthesis).prepare_block(slate::KernelStateProbe::controls(synthesis), SLATE_AUDIO_BLOCK_FRAMES);

    select_application_nrpn(application, SLATE_MIDI_DIN, SLATE_MIDI_CHANNEL_1_INDEX,
                             SLATE_PARAMETER_FILTER_UTILITY_BASE_NRPN_ADDRESS);
    feed_application_control(application, SLATE_MIDI_DIN, SLATE_MIDI_CHANNEL_1_INDEX,
        SLATE_MIDI_CC_DATA_ENTRY_MSB, 115);
    assert(synthesis.pending_controls(0) == nullptr);
    assert(Access::midi_edit_metrics(application).pending == 0);
    feed_application_control(application, SLATE_MIDI_DIN, SLATE_MIDI_CHANNEL_1_INDEX,
        SLATE_MIDI_CC_DATA_ENTRY_LSB, 25);
    drain_application_edits(application);
    const auto* utility_pending = synthesis.pending_controls(0);
    assert(utility_pending != nullptr && utility_pending->prepared.utility.ready());
    const auto* utility_base = slate::control_parameter(utility_pending->view(), SLATE_PARAMETER_FILTER_UTILITY_BASE);
    const auto* utility_width = slate::control_parameter(utility_pending->view(), SLATE_PARAMETER_FILTER_UTILITY_WIDTH);
    assert(utility_base != nullptr && utility_width != nullptr);
    assert(utility_width->continuous < 1.0f);
    assert(utility_pending->prepared.utility.matches({utility_base->continuous, utility_width->continuous}));
    slate::KernelStateProbe::kernel(synthesis).prepare_block(slate::KernelStateProbe::controls(synthesis), SLATE_AUDIO_BLOCK_FRAMES);
    const auto* utility_active = synthesis.active_controls(0);
    assert(utility_active->prepared.utility.matches({
        active_value(0, SLATE_PARAMETER_FILTER_UTILITY_BASE).continuous,
        active_value(0, SLATE_PARAMETER_FILTER_UTILITY_WIDTH).continuous}));

    assert(slate::KernelStateProbe::handoff(synthesis).set_receive_channel(1, SLATE_MIDI_CHANNEL_1_INDEX));
    send_application_nrpn(application, SLATE_MIDI_USB, SLATE_MIDI_CHANNEL_1_INDEX,
        SLATE_PARAMETER_ENGINE_SUB_OSC_SAW_LEVEL_NRPN_ADDRESS, 96,
        SLATE_PARAMETER_MIDI_COARSE_VALUE_BITS);
    drain_application_edits(application);
    const auto fanout_saw = application_nrpn_value(saw, 96, SLATE_PARAMETER_MIDI_COARSE_VALUE_BITS);
    slate::KernelStateProbe::kernel(synthesis).prepare_block(slate::KernelStateProbe::controls(synthesis), SLATE_AUDIO_BLOCK_FRAMES);
    assert(active_value(0, saw).continuous == fanout_saw.continuous);
    assert(active_value(1, saw).continuous == fanout_saw.continuous);
    assert(slate::KernelStateProbe::handoff(synthesis).set_receive_channel(1, SLATE_MIDI_CHANNEL_2_INDEX));

    send_application_nrpn(application, SLATE_MIDI_DIN, SLATE_MIDI_CHANNEL_1_INDEX,
        SLATE_PARAMETER_ENGINE_SUB_OSC_SAW_LEVEL_NRPN_ADDRESS, 16,
        SLATE_PARAMETER_MIDI_COARSE_VALUE_BITS);
    send_application_nrpn(application, SLATE_MIDI_USB, SLATE_MIDI_CHANNEL_2_INDEX,
        SLATE_PARAMETER_ENGINE_SUB_OSC_SAW_LEVEL_NRPN_ADDRESS, 112,
        SLATE_PARAMETER_MIDI_COARSE_VALUE_BITS);
    drain_application_edits(application);
    const auto saw_a = application_nrpn_value(saw, 16, SLATE_PARAMETER_MIDI_COARSE_VALUE_BITS);
    const auto saw_b = application_nrpn_value(saw, 112, SLATE_PARAMETER_MIDI_COARSE_VALUE_BITS);
    assert(saw_a.continuous != saw_b.continuous);
    assert(pending_parameter(synthesis, 0, saw)->continuous == saw_a.continuous);
    assert(pending_parameter(synthesis, 1, saw)->continuous == saw_b.continuous);
}

SLATE_TEST(stale_and_saturated_midi_edits_preserve_musical_input) {
    slate::SynthesisRuntime synthesis{};
    TestApplication application{synthesis};
    assert(application.initialize());
    constexpr uint32_t saw = SLATE_PARAMETER_ENGINE_SUB_OSC_SAW_LEVEL;
    constexpr uint16_t saw_address = SLATE_PARAMETER_ENGINE_SUB_OSC_SAW_LEVEL_NRPN_ADDRESS;
    constexpr uint32_t external_clock_interval_us = 25u * SLATE_MICROSECONDS_PER_MILLISECOND;

    send_application_nrpn(application, SLATE_MIDI_DIN, SLATE_MIDI_CHANNEL_1_INDEX,
        saw_address, 72, SLATE_PARAMETER_MIDI_COARSE_VALUE_BITS);
    assert(synthesis.pending_controls(0) == nullptr);
    assert(slate::KernelStateProbe::handoff(synthesis).set_receive_channel(0, SLATE_MIDI_CHANNEL_2_INDEX));
    assert(slate::KernelStateProbe::handoff(synthesis).set_receive_channel(0, SLATE_MIDI_CHANNEL_1_INDEX));
    drain_application_edits(application);
    assert(synthesis.pending_controls(0) == nullptr);

    select_application_nrpn(application, SLATE_MIDI_DIN, SLATE_MIDI_CHANNEL_1_INDEX, saw_address);
    for (uint32_t write = 0; write < slate::midi_edit_target_capacity + 4u; ++write)
        feed_application_control(application, SLATE_MIDI_DIN, SLATE_MIDI_CHANNEL_1_INDEX,
            SLATE_MIDI_CC_DATA_ENTRY_MSB, static_cast<uint8_t>(write));
    const auto saturated = Access::midi_edit_metrics(application);
    assert(saturated.pending == slate::midi_edit_target_capacity && saturated.dropped >= 4);

    auto& records = fake.midi_capture_records[SLATE_MIDI_DIN];
    const auto feed_din = [&application, &records](uint8_t byte) {
        assert(records.try_push({fake.current_time_us++, fake.capture_generation[SLATE_MIDI_DIN], {byte}}));
        for (uint8_t poll = 0; poll < SLATE_MIDI_PORT_COUNT; ++poll)
            Access::service_midi_input(application);
    };
    feed_din(static_cast<uint8_t>(SLATE_MIDI_NOTE_ON | SLATE_MIDI_CHANNEL_1_INDEX));
    feed_din(60);
    feed_din(100);
    slate_audio_frame audio[SLATE_AUDIO_BLOCK_FRAMES]{};
    Access::render_audio(application, audio, SLATE_AUDIO_BLOCK_FRAMES);
    assert(synthesis.gate_open(0));
    feed_din(static_cast<uint8_t>(SLATE_MIDI_NOTE_OFF | SLATE_MIDI_CHANNEL_1_INDEX));
    feed_din(60);
    feed_din(0);
    Access::render_audio(application, audio, SLATE_AUDIO_BLOCK_FRAMES);
    assert(!synthesis.gate_open(0));

    slate_parameter_value din_clock_source{};
    din_clock_source.discrete = SLATE_PARAMETER_TRANSPORT_CLOCK_SOURCE_DIN;
    assert(synthesis.set_transport_setting(SLATE_PARAMETER_TRANSPORT_CLOCK_SOURCE,
                                                   din_clock_source, fake.current_time_us));
    feed_din(SLATE_MIDI_START);
    Access::render_audio(application, audio, SLATE_AUDIO_BLOCK_FRAMES);
    assert(synthesis.transport().running());
    assert(synthesis.transport().state() == slate::TransportState::waiting);
    fake.current_time_us += external_clock_interval_us;
    feed_din(SLATE_MIDI_CLOCK);
    Access::render_audio(application, audio, SLATE_AUDIO_BLOCK_FRAMES);
    assert(synthesis.transport().state() == slate::TransportState::waiting);
    fake.current_time_us += external_clock_interval_us;
    feed_din(SLATE_MIDI_CLOCK);
    Access::render_audio(application, audio, SLATE_AUDIO_BLOCK_FRAMES);
    assert(synthesis.transport().state() == slate::TransportState::playing);
    feed_din(SLATE_MIDI_STOP);
    Access::render_audio(application, audio, SLATE_AUDIO_BLOCK_FRAMES);
    assert(!synthesis.transport().running());
    assert(synthesis.transport().state() == slate::TransportState::stopped);
    const auto still_saturated = Access::midi_edit_metrics(application);
    assert(still_saturated.pending == saturated.pending && still_saturated.dropped == saturated.dropped);

    drain_application_edits(application);
    const auto current = application_nrpn_value(saw, 3, SLATE_PARAMETER_MIDI_COARSE_VALUE_BITS);
    send_application_nrpn(application, SLATE_MIDI_DIN, SLATE_MIDI_CHANNEL_1_INDEX,
        saw_address, 3, SLATE_PARAMETER_MIDI_COARSE_VALUE_BITS);
    drain_application_edits(application);
    assert(pending_parameter(synthesis, 0, saw)->continuous == current.continuous);
    slate::KernelStateProbe::kernel(synthesis).prepare_block(slate::KernelStateProbe::controls(synthesis), SLATE_AUDIO_BLOCK_FRAMES);
    const auto* active = slate::control_parameter(synthesis.active_controls(0)->view(), saw);
    assert(active != nullptr && active->continuous == current.continuous);
}

SLATE_TEST(midi_linear_settings_use_generated_owner_routes) {
    using namespace slate;
    reset_fixture();
    SynthesisRuntime synthesis{};
    TestApplication application{synthesis};
    assert(application.initialize());

    slate_parameter_value clock_source{};
    clock_source.discrete = SLATE_PARAMETER_TRANSPORT_CLOCK_SOURCE_DIN;
    assert(synthesis.set_transport_setting(SLATE_PARAMETER_TRANSPORT_CLOCK_SOURCE,
                                                    clock_source, fake.current_time_us));

    struct SettingWrite {
        uint32_t parameter;
        uint16_t wire;
    };
    const SettingWrite timbre_writes[] = {
        {SLATE_PARAMETER_LINEAR_MODE, SLATE_PARAMETER_LINEAR_MODE_LINEAR},
        {SLATE_PARAMETER_LINEAR_DIVISION, SLATE_PARAMETER_LINEAR_DIVISION_FRACTION_1_16},
        {SLATE_PARAMETER_LINEAR_GATE_PERCENT, SLATE_MIDI_DATA_MASK},
        {SLATE_PARAMETER_LINEAR_LATCH, 1},
        {SLATE_PARAMETER_LINEAR_RECORD_ROOT, 84},
        {SLATE_PARAMETER_LINEAR_PLAYBACK_ROOT, 72}
    };
    for (const auto& write : timbre_writes) {
        const auto& descriptor = slate_parameters[write.parameter];
        assert(descriptor.midi_nrpn && descriptor.nrpn_span == 1);
        const slate_parameter_value expected = application_nrpn_value(
            write.parameter, write.wire, SLATE_PARAMETER_MIDI_COARSE_VALUE_BITS);
        const auto before_b = [&] {
            slate_parameter_value value{};
            assert(synthesis.sequencer().read_setting(1, write.parameter, value));
            return value.discrete;
        }();
        send_application_nrpn(application, SLATE_MIDI_DIN, SLATE_MIDI_CHANNEL_1_INDEX,
            application_nrpn_address(write.parameter), write.wire,
            SLATE_PARAMETER_MIDI_COARSE_VALUE_BITS);
        assert(ApplicationRuntimeTestAccess::performance_edit_metrics(application).pending == 1);
        render_application_audio(application);
        slate_parameter_value actual{};
        assert(synthesis.sequencer().read_setting(0, write.parameter, actual));
        assert(actual.discrete == expected.discrete);
        assert(synthesis.sequencer().read_setting(1, write.parameter, actual));
        assert(actual.discrete == before_b);
        assert(ApplicationRuntimeTestAccess::performance_edit_metrics(application).pending == 0);
    }

    slate_parameter_value mode{};
    assert(synthesis.sequencer().read_setting(1, SLATE_PARAMETER_LINEAR_MODE, mode));
    assert(mode.discrete == SLATE_PARAMETER_LINEAR_MODE_OFF);
    assert(slate::KernelStateProbe::handoff(synthesis).set_receive_channel(1, SLATE_MIDI_CHANNEL_1_INDEX));
    constexpr uint16_t shared_division = SLATE_PARAMETER_LINEAR_DIVISION_FRACTION_1_8;
    send_application_nrpn(application, SLATE_MIDI_DIN, SLATE_MIDI_CHANNEL_1_INDEX,
        application_nrpn_address(SLATE_PARAMETER_LINEAR_DIVISION), shared_division,
        SLATE_PARAMETER_MIDI_COARSE_VALUE_BITS);
    assert(ApplicationRuntimeTestAccess::performance_edit_metrics(application).pending == 1);
    render_application_audio(application);
    const auto expected_division = application_nrpn_value(SLATE_PARAMETER_LINEAR_DIVISION,
        shared_division, SLATE_PARAMETER_MIDI_COARSE_VALUE_BITS);
    slate_parameter_value division_a{}, division_b{};
    assert(synthesis.sequencer().read_setting(0, SLATE_PARAMETER_LINEAR_DIVISION, division_a));
    assert(synthesis.sequencer().read_setting(1, SLATE_PARAMETER_LINEAR_DIVISION, division_b));
    assert(division_a.discrete == expected_division.discrete &&
           division_b.discrete == expected_division.discrete);

    constexpr uint16_t tempo_wire = 127;
    send_application_nrpn(application, SLATE_MIDI_USB, SLATE_MIDI_CHANNEL_1_INDEX,
        application_nrpn_address(SLATE_PARAMETER_TRANSPORT_INTERNAL_TEMPO), tempo_wire,
        SLATE_PARAMETER_MIDI_COARSE_VALUE_BITS);
    assert(ApplicationRuntimeTestAccess::performance_edit_metrics(application).pending == 1);
    render_application_audio(application);
    slate_parameter_value tempo{};
    assert(synthesis.transport().read_setting(SLATE_PARAMETER_TRANSPORT_INTERNAL_TEMPO, tempo));
    assert(tempo.discrete == application_nrpn_value(SLATE_PARAMETER_TRANSPORT_INTERNAL_TEMPO,
        tempo_wire, SLATE_PARAMETER_MIDI_COARSE_VALUE_BITS).discrete);
    assert(synthesis.transport().source() == ClockSource::din);
}

SLATE_TEST(midi_indexed_edits_preserve_phrase_ownership_and_panel_drafts) {
    using namespace slate;
    reset_fixture();
    SynthesisRuntime synthesis{};
    TestApplication application{synthesis};
    assert(application.initialize());

    LinearPhrase phrase{};
    phrase.length = linear_phrase_capacity;
    for (uint8_t index = 0; index < phrase.length; ++index)
        phrase.steps[index] = SequencerRuntime::default_note();
    assert(slate::KernelStateProbe::handoff(synthesis).replace_linear_phrase(0, phrase));
    assert(slate::KernelStateProbe::handoff(synthesis).replace_linear_phrase(1, phrase));
    assert(slate::KernelStateProbe::handoff(synthesis).set_receive_channel(1, SLATE_MIDI_CHANNEL_1_INDEX));

    const auto send_indexed = [&](uint32_t parameter, uint16_t index, uint16_t wire, uint8_t bits) {
        send_application_nrpn(application, SLATE_MIDI_DIN, SLATE_MIDI_CHANNEL_1_INDEX,
            application_nrpn_address(parameter, index), wire, bits);
    };
    constexpr uint16_t first_step = 0;
    constexpr uint16_t last_step = SLATE_PARAMETER_LINEAR_STEP_INDEX_MAXIMUM - 1u;
    constexpr uint16_t maximum_offset = (UINT16_C(1) << SLATE_PARAMETER_MIDI_FINE_VALUE_BITS) - 1u;
    send_indexed(SLATE_PARAMETER_LINEAR_STEP_OFFSET, first_step, maximum_offset,
                 SLATE_PARAMETER_MIDI_FINE_VALUE_BITS);
    render_application_audio(application);
    const auto expected_offset = application_nrpn_value(SLATE_PARAMETER_LINEAR_STEP_OFFSET,
        maximum_offset, SLATE_PARAMETER_MIDI_FINE_VALUE_BITS);
    assert(synthesis.sequencer().accepted_phrase(0)->steps[first_step].offset == expected_offset.discrete);
    assert(synthesis.sequencer().accepted_phrase(1)->steps[first_step].offset == expected_offset.discrete);

    send_indexed(SLATE_PARAMETER_LINEAR_STEP_OFFSET, last_step, maximum_offset,
                 SLATE_PARAMETER_MIDI_FINE_VALUE_BITS);
    render_application_audio(application);
    assert(synthesis.sequencer().accepted_phrase(0)->steps[last_step].offset == expected_offset.discrete);
    assert(synthesis.sequencer().accepted_phrase(1)->steps[last_step].offset == expected_offset.discrete);

    constexpr uint16_t velocity_wire = 63;
    send_indexed(SLATE_PARAMETER_LINEAR_STEP_VELOCITY, last_step, velocity_wire,
                 SLATE_PARAMETER_MIDI_COARSE_VALUE_BITS);
    render_application_audio(application);
    const auto expected_velocity = application_nrpn_value(SLATE_PARAMETER_LINEAR_STEP_VELOCITY,
        velocity_wire, SLATE_PARAMETER_MIDI_COARSE_VALUE_BITS);
    assert(synthesis.sequencer().accepted_phrase(0)->steps[last_step].velocity == expected_velocity.discrete);
    assert(synthesis.sequencer().accepted_phrase(1)->steps[last_step].velocity == expected_velocity.discrete);

    send_indexed(SLATE_PARAMETER_LINEAR_STEP_KIND, last_step, SLATE_PARAMETER_LINEAR_STEP_KIND_REST,
                 SLATE_PARAMETER_MIDI_COARSE_VALUE_BITS);
    render_application_audio(application);
    const auto* phrase_a = synthesis.sequencer().accepted_phrase(0);
    const auto* phrase_b = synthesis.sequencer().accepted_phrase(1);
    assert(phrase_a->steps[last_step].kind == LinearStepKind::rest &&
           phrase_a->steps[last_step].offset == expected_offset.discrete &&
           phrase_a->steps[last_step].velocity == expected_velocity.discrete);
    assert(phrase_b->steps[last_step] == phrase_a->steps[last_step]);

    send_indexed(SLATE_PARAMETER_LINEAR_STEP_OFFSET, last_step, maximum_offset,
                 SLATE_PARAMETER_MIDI_FINE_VALUE_BITS);
    render_application_audio(application);
    const auto updated_offset = application_nrpn_value(SLATE_PARAMETER_LINEAR_STEP_OFFSET,
        maximum_offset, SLATE_PARAMETER_MIDI_FINE_VALUE_BITS);
    assert(synthesis.sequencer().accepted_phrase(0)->steps[last_step].kind == LinearStepKind::rest &&
           synthesis.sequencer().accepted_phrase(0)->steps[last_step].offset == updated_offset.discrete &&
           synthesis.sequencer().accepted_phrase(0)->steps[last_step].velocity == expected_velocity.discrete);

    LinearPhrase short_phrase{};
    short_phrase.length = 2;
    short_phrase.steps[0] = SequencerRuntime::default_note();
    short_phrase.steps[1] = SequencerRuntime::default_note();
    assert(slate::KernelStateProbe::handoff(synthesis).replace_linear_phrase(1, short_phrase));
    send_indexed(SLATE_PARAMETER_LINEAR_STEP_KIND, last_step, SLATE_PARAMETER_LINEAR_STEP_KIND_TIE,
                 SLATE_PARAMETER_MIDI_COARSE_VALUE_BITS);
    render_application_audio(application);
    assert(synthesis.sequencer().accepted_phrase(0)->steps[last_step].kind == LinearStepKind::tie &&
           synthesis.sequencer().accepted_phrase(0)->steps[last_step].offset == updated_offset.discrete &&
           synthesis.sequencer().accepted_phrase(0)->steps[last_step].velocity == expected_velocity.discrete);
    assert(synthesis.sequencer().accepted_phrase(1)->length == short_phrase.length);

    const LinearPhrase replacement = {{{LinearStepKind::note, -3, 81}}, 1};
    send_indexed(SLATE_PARAMETER_LINEAR_STEP_VELOCITY, first_step, 70,
                 SLATE_PARAMETER_MIDI_COARSE_VALUE_BITS);
    assert(slate::KernelStateProbe::handoff(synthesis).replace_linear_phrase(0, replacement));
    render_application_audio(application);
    assert(synthesis.sequencer().accepted_phrase(0)->steps[0] == replacement.steps[0]);
    const auto expected_pending_velocity = application_nrpn_value(SLATE_PARAMETER_LINEAR_STEP_VELOCITY,
        70, SLATE_PARAMETER_MIDI_COARSE_VALUE_BITS);
    assert(synthesis.sequencer().accepted_phrase(1)->steps[0].velocity ==
           expected_pending_velocity.discrete);

    slate_parameter_value linear_mode{};
    linear_mode.discrete = SLATE_PARAMETER_LINEAR_MODE_LINEAR;
    assert(synthesis.set_linear_setting(0, SLATE_PARAMETER_LINEAR_MODE, linear_mode));
    assert(synthesis.set_linear_setting(1, SLATE_PARAMETER_LINEAR_MODE, linear_mode));

    SoundPanel panel;
    PresetOperation operation{};
    PanelConfig config{};
    config.operation = &operation;
    const auto press = [&](uint8_t button) {
        return panel.accept({fake.current_time_us, SLATE_PANEL_BUTTON_EDGE, button, SLATE_PANEL_PRESSED, 0},
                            synthesis, {}, config);
    };
    const auto turn = [&](uint8_t encoder, int8_t steps = 1) {
        return panel.accept({fake.current_time_us, SLATE_PANEL_ENCODER_DELTA, encoder, steps, 0},
                            synthesis, {}, config);
    };
    for (uint8_t page = 0; page < 7; ++page)
        assert(press(SLATE_CONTROL_SEQ) == PanelAction::redraw);
    assert(turn(2, 5) == PanelAction::redraw);
    send_indexed(SLATE_PARAMETER_LINEAR_STEP_OFFSET, 0, 65,
                 SLATE_PARAMETER_MIDI_FINE_VALUE_BITS);
    render_application_audio(application);
    const auto conflicting_step = synthesis.sequencer().accepted_phrase(0)->steps[0];
    assert(press(SLATE_CONTROL_PUSH) == PanelAction::redraw);
    assert(synthesis.sequencer().accepted_phrase(0)->steps[0] == conflicting_step);
    ApplicationStatus display{};
    panel.render(display, synthesis, config);
    assert(std::memchr(display.cells, '!', SLATE_DISPLAY_COLUMNS) != nullptr);

    assert(press(SLATE_CONTROL_TIMBRE) == PanelAction::redraw);
    for (uint8_t page = 0; page < 6; ++page)
        assert(press(SLATE_CONTROL_SEQ) == PanelAction::redraw);
    assert(turn(0, 1) == PanelAction::redraw);
    assert(turn(2, 5) == PanelAction::redraw);
    send_indexed(SLATE_PARAMETER_LINEAR_STEP_VELOCITY, 0, 42,
                 SLATE_PARAMETER_MIDI_COARSE_VALUE_BITS);
    render_application_audio(application);
    const auto unrelated_velocity = application_nrpn_value(SLATE_PARAMETER_LINEAR_STEP_VELOCITY,
        42, SLATE_PARAMETER_MIDI_COARSE_VALUE_BITS);
    assert(press(SLATE_CONTROL_PUSH) == PanelAction::redraw);
    const auto* edited_b = synthesis.sequencer().accepted_phrase(1);
    assert(edited_b->steps[0].velocity == unrelated_velocity.discrete);
    assert(edited_b->steps[1].offset == 5);
}

SLATE_TEST(midi_indexed_acid_edits_capture_slot_identities) {
    using namespace slate;
    reset_fixture();
    SynthesisRuntime synthesis{};
    TestApplication application{synthesis};
    assert(application.initialize());
    assert(slate::KernelStateProbe::handoff(synthesis).set_receive_channel(1, SLATE_MIDI_CHANNEL_1_INDEX));

    constexpr uint16_t last_acid_cell =
        (acid_working_pattern_slot_count - 1u) * acid_pitch_position_capacity + acid_pitch_position_capacity - 1u;
    const auto send_indexed = [&](slate_midi_port port, uint32_t parameter, uint16_t index, uint16_t wire) {
        send_application_nrpn(application, port, SLATE_MIDI_CHANNEL_1_INDEX,
            application_nrpn_address(parameter, index), wire, SLATE_PARAMETER_MIDI_COARSE_VALUE_BITS);
    };
    send_indexed(SLATE_MIDI_DIN, SLATE_PARAMETER_ACID_PITCH_NOTE, last_acid_cell, 127);
    assert(ApplicationRuntimeTestAccess::performance_edit_metrics(application).pending == 1);
    render_application_audio(application);
    const auto expected_note = application_nrpn_value(SLATE_PARAMETER_ACID_PITCH_NOTE, 127,
        SLATE_PARAMETER_MIDI_COARSE_VALUE_BITS).discrete;
    for (uint8_t timbre = 0; timbre < timbre_count; ++timbre) {
        AcidPatternPayload pattern{};
        assert(synthesis.copy_acid_working_pattern(timbre, acid_working_pattern_slot_count - 1u, pattern));
        assert((pattern.pitch[acid_pitch_position_capacity - 1u] & acid_pitch_note_mask) == expected_note);
    }

    send_indexed(SLATE_MIDI_USB, SLATE_PARAMETER_ACID_LENGTH,
                 acid_working_pattern_slot_count - 1u, 127);
    render_application_audio(application);
    const auto expected_length = application_nrpn_value(SLATE_PARAMETER_ACID_LENGTH, 127,
        SLATE_PARAMETER_MIDI_COARSE_VALUE_BITS).discrete;
    for (uint8_t timbre = 0; timbre < timbre_count; ++timbre) {
        AcidPatternPayload pattern{};
        assert(synthesis.copy_acid_working_pattern(timbre, acid_working_pattern_slot_count - 1u, pattern));
        assert(pattern.length == expected_length);
    }

    const uint16_t batch_pitch_index =
        (acid_working_pattern_slot_count - 1u) * acid_pitch_position_capacity + 57u;
    send_indexed(SLATE_MIDI_DIN, SLATE_PARAMETER_ACID_PITCH_NOTE, batch_pitch_index, 31);
    assert(ApplicationRuntimeTestAccess::performance_edit_metrics(application).pending == 1);
    send_indexed(SLATE_MIDI_DIN, SLATE_PARAMETER_ACID_PITCH_NOTE, batch_pitch_index, 97);
    assert(ApplicationRuntimeTestAccess::performance_edit_metrics(application).pending == 2);
    send_indexed(SLATE_MIDI_DIN, SLATE_PARAMETER_ACID_PITCH_ACCENT, batch_pitch_index, 1);
    assert(ApplicationRuntimeTestAccess::performance_edit_metrics(application).pending == 3);
    render_application_audio(application);
    const auto batch_note = application_nrpn_value(SLATE_PARAMETER_ACID_PITCH_NOTE, 97,
        SLATE_PARAMETER_MIDI_COARSE_VALUE_BITS).discrete;
    const auto batch_accent = application_nrpn_value(SLATE_PARAMETER_ACID_PITCH_ACCENT, 1,
        SLATE_PARAMETER_MIDI_COARSE_VALUE_BITS).discrete;
    for (uint8_t timbre = 0; timbre < timbre_count; ++timbre) {
        AcidPatternPayload pattern{};
        assert(synthesis.copy_acid_working_pattern(timbre, acid_working_pattern_slot_count - 1u, pattern));
        assert((pattern.pitch[57] & acid_pitch_note_mask) == batch_note &&
               ((pattern.pitch[57] >> acid_pitch_accent_shift) & acid_pitch_boolean_mask) == batch_accent);
    }

    PatternRevision stale_b{};
    assert(synthesis.acid_slot_revision(1, acid_working_pattern_slot_count - 1u, stale_b));
    send_indexed(SLATE_MIDI_USB, SLATE_PARAMETER_ACID_PITCH_NOTE,
                 (acid_working_pattern_slot_count - 1u) * acid_pitch_position_capacity + 60u, 127);
    slate_parameter_value replacement{};
    replacement.discrete = 7;
    assert(synthesis.edit_acid_pattern_field(1, stale_b, 59u,
        SLATE_PARAMETER_ACID_PITCH_NOTE, replacement));
    render_application_audio(application);
    AcidPatternPayload pattern_a{}, pattern_b{};
    assert(synthesis.copy_acid_working_pattern(0, acid_working_pattern_slot_count - 1u, pattern_a));
    assert(synthesis.copy_acid_working_pattern(1, acid_working_pattern_slot_count - 1u, pattern_b));
    assert((pattern_a.pitch[60] & acid_pitch_note_mask) == expected_note);
    assert((pattern_b.pitch[59] & acid_pitch_note_mask) == replacement.discrete);
    assert((pattern_b.pitch[60] & acid_pitch_note_mask) == expected_note);

    PatternRevision before_load{};
    assert(synthesis.acid_slot_revision(1, acid_working_pattern_slot_count - 1u, before_load));
    AcidPatternPayload loaded{};
    assert(synthesis.copy_acid_working_pattern(1, acid_working_pattern_slot_count - 1u, loaded));
    loaded.pitch[62] = acid_pack_pitch(3, SLATE_PARAMETER_ACID_PITCH_OCTAVE_BASE, false, false);
    slate_parameter_value acid_mode{};
    acid_mode.discrete = SLATE_PARAMETER_LINEAR_MODE_ACID;
    assert(synthesis.set_linear_setting(1, SLATE_PARAMETER_LINEAR_MODE, acid_mode));
    preset::Candidate loaded_candidate{};
    assert(preset::initialize_candidate(loaded_candidate, preset::Kind::acid_pattern));
    loaded_candidate.pattern = loaded;
    send_indexed(SLATE_MIDI_USB, SLATE_PARAMETER_ACID_PITCH_NOTE,
                 (acid_working_pattern_slot_count - 1u) * acid_pitch_position_capacity + 61u, 110);
    assert(ApplicationRuntimeTestAccess::performance_edit_metrics(application).pending == 1);
    assert(synthesis.load_pattern(1, preset::Kind::acid_pattern, PatternLoadMode::replace_working,
        acid_working_pattern_slot_count - 1u, before_load, loaded_candidate) == PatternLaunchStatus::staged);
    AcidSlotIdentity after_load{};
    assert(synthesis.acid_slot_identity(1, acid_working_pattern_slot_count - 1u, after_load) &&
           after_load.incarnation != before_load.incarnation);
    render_application_audio(application);
    assert(synthesis.copy_acid_working_pattern(0, acid_working_pattern_slot_count - 1u, pattern_a));
    assert(synthesis.copy_acid_working_pattern(1, acid_working_pattern_slot_count - 1u, pattern_b));
    assert((pattern_a.pitch[61] & acid_pitch_note_mask) == application_nrpn_value(
               SLATE_PARAMETER_ACID_PITCH_NOTE, 110, SLATE_PARAMETER_MIDI_COARSE_VALUE_BITS).discrete);
    assert((pattern_b.pitch[61] & acid_pitch_note_mask) == (loaded.pitch[61] & acid_pitch_note_mask) &&
           pattern_b.pitch[62] == loaded.pitch[62]);
}

SLATE_TEST(midi_performance_edits_share_render_order_and_keep_musical_admission) {
    using namespace slate;
    const auto run_start_order = [](bool edit_before_start) {
        reset_fixture();
        SynthesisRuntime synthesis{};
        TestApplication application{synthesis};
        assert(application.initialize());
        LinearPhrase phrase{};
        phrase.length = 1;
        phrase.steps[0] = SequencerRuntime::default_note();
        assert(slate::KernelStateProbe::handoff(synthesis).replace_linear_phrase(0, phrase));
        slate_parameter_value clock_source{};
        clock_source.discrete = SLATE_PARAMETER_TRANSPORT_CLOCK_SOURCE_DIN;
        assert(synthesis.set_transport_setting(SLATE_PARAMETER_TRANSPORT_CLOCK_SOURCE,
                                                        clock_source, fake.current_time_us));
        const uint32_t due_us = fake.current_time_us + SLATE_MICROSECONDS_PER_MILLISECOND;
        if (edit_before_start) {
            send_application_nrpn(application, SLATE_MIDI_DIN, SLATE_MIDI_CHANNEL_1_INDEX,
                application_nrpn_address(SLATE_PARAMETER_LINEAR_STEP_OFFSET, 0), 63,
                SLATE_PARAMETER_MIDI_FINE_VALUE_BITS, due_us);
            feed_application_realtime_at(application, SLATE_MIDI_DIN, SLATE_MIDI_START, due_us);
        } else {
            feed_application_realtime_at(application, SLATE_MIDI_DIN, SLATE_MIDI_START, due_us);
            send_application_nrpn(application, SLATE_MIDI_DIN, SLATE_MIDI_CHANNEL_1_INDEX,
                application_nrpn_address(SLATE_PARAMETER_LINEAR_STEP_OFFSET, 0), 63,
                SLATE_PARAMETER_MIDI_FINE_VALUE_BITS, due_us);
        }
        fake.current_time_us = due_us;
        render_application_audio(application);
        const auto* accepted = synthesis.sequencer().accepted_phrase(0);
        assert(accepted != nullptr && accepted->steps[0].offset ==
            application_nrpn_value(SLATE_PARAMETER_LINEAR_STEP_OFFSET, 63,
                SLATE_PARAMETER_MIDI_FINE_VALUE_BITS).discrete);
        assert(synthesis.transport().running());
        assert(synthesis.sequencer().pending(0) == !edit_before_start);
        if (!edit_before_start) {
            SoundPanel panel;
            ApplicationStatus display{};
            for (uint8_t page = 0; page < 7; ++page)
                assert(panel.accept({fake.current_time_us, SLATE_PANEL_BUTTON_EDGE,
                    SLATE_CONTROL_SEQ, SLATE_PANEL_PRESSED, 0}, synthesis) == PanelAction::redraw);
            panel.render(display, synthesis);
            assert(std::strstr(display.cells + 3 * SLATE_DISPLAY_COLUMNS, "PEND") != nullptr);
        }
    };
    run_start_order(true);
    run_start_order(false);

    const auto run_stop_continue_order = [](bool is_continue, bool edit_before_command) {
        reset_fixture();
        SynthesisRuntime synthesis{};
        TestApplication application{synthesis};
        assert(application.initialize());
        LinearPhrase phrase{};
        phrase.length = 1;
        phrase.steps[0] = SequencerRuntime::default_note();
        assert(slate::KernelStateProbe::handoff(synthesis).replace_linear_phrase(0, phrase));
        slate_parameter_value clock_source{};
        clock_source.discrete = SLATE_PARAMETER_TRANSPORT_CLOCK_SOURCE_DIN;
        assert(synthesis.set_transport_setting(SLATE_PARAMETER_TRANSPORT_CLOCK_SOURCE,
                                                        clock_source, fake.current_time_us));
        feed_application_realtime_at(application, SLATE_MIDI_DIN, SLATE_MIDI_START, fake.current_time_us);
        render_application_audio(application);
        if (is_continue) {
            feed_application_realtime_at(application, SLATE_MIDI_DIN, SLATE_MIDI_STOP, fake.current_time_us);
            render_application_audio(application);
            assert(!synthesis.transport().running());
        }

        const uint8_t command = is_continue ? SLATE_MIDI_CONTINUE : SLATE_MIDI_STOP;
        const uint32_t due_us = fake.current_time_us + SLATE_MICROSECONDS_PER_MILLISECOND;
        const auto edit = [&] {
            send_application_nrpn(application, SLATE_MIDI_DIN, SLATE_MIDI_CHANNEL_1_INDEX,
                application_nrpn_address(SLATE_PARAMETER_LINEAR_STEP_OFFSET, 0), 127,
                SLATE_PARAMETER_MIDI_FINE_VALUE_BITS, due_us);
        };
        if (edit_before_command) {
            edit();
            feed_application_realtime_at(application, SLATE_MIDI_DIN, command, due_us);
        } else {
            feed_application_realtime_at(application, SLATE_MIDI_DIN, command, due_us);
            edit();
        }
        fake.current_time_us = due_us;
        render_application_audio(application);
        assert(synthesis.transport().running() == is_continue);
        assert(synthesis.sequencer().pending(0) ==
               (is_continue ? !edit_before_command : edit_before_command));
        assert(synthesis.sequencer().accepted_phrase(0)->steps[0].offset ==
            application_nrpn_value(SLATE_PARAMETER_LINEAR_STEP_OFFSET, 127,
                SLATE_PARAMETER_MIDI_FINE_VALUE_BITS).discrete);
    };
    run_stop_continue_order(false, true);
    run_stop_continue_order(false, false);
    run_stop_continue_order(true, true);
    run_stop_continue_order(true, false);

    reset_fixture();
    SynthesisRuntime synthesis{};
    TestApplication application{synthesis};
    assert(application.initialize());
    slate_parameter_value clock_source{};
    clock_source.discrete = SLATE_PARAMETER_TRANSPORT_CLOCK_SOURCE_DIN;
    assert(synthesis.set_transport_setting(SLATE_PARAMETER_TRANSPORT_CLOCK_SOURCE,
                                                    clock_source, fake.current_time_us));
    feed_application_realtime_at(application, SLATE_MIDI_DIN, SLATE_MIDI_START, fake.current_time_us);
    render_application_audio(application);
    assert(synthesis.transport().running());
    const auto select_division = [&] {
        select_application_nrpn(application, SLATE_MIDI_DIN, SLATE_MIDI_CHANNEL_1_INDEX,
                                application_nrpn_address(SLATE_PARAMETER_LINEAR_DIVISION));
    };
    select_division();
    for (uint8_t value = 0; value <= midi_performance_edit_capacity; ++value)
        feed_application_control(application, SLATE_MIDI_DIN, SLATE_MIDI_CHANNEL_1_INDEX,
            SLATE_MIDI_CC_DATA_ENTRY_MSB, value);
    const auto saturated = ApplicationRuntimeTestAccess::performance_edit_metrics(application);
    assert(saturated.pending == midi_performance_edit_capacity && saturated.dropped == 1);

    auto& records = fake.midi_capture_records[SLATE_MIDI_DIN];
    const auto feed_din = [&application, &records](uint8_t byte) {
        assert(records.try_push({fake.current_time_us++, fake.capture_generation[SLATE_MIDI_DIN], {byte}}));
        for (uint8_t poll = 0; poll < SLATE_MIDI_PORT_COUNT; ++poll)
            ApplicationRuntimeTestAccess::service_midi_input(application);
    };
    feed_din(static_cast<uint8_t>(SLATE_MIDI_NOTE_ON | SLATE_MIDI_CHANNEL_1_INDEX));
    feed_din(60);
    feed_din(100);
    feed_din(SLATE_MIDI_STOP);
    render_application_audio(application);
    assert(synthesis.gate_open(0));
    assert(!synthesis.transport().running());
    assert(ApplicationRuntimeTestAccess::performance_edit_metrics(application).pending == 0);
    feed_din(static_cast<uint8_t>(SLATE_MIDI_NOTE_OFF | SLATE_MIDI_CHANNEL_1_INDEX));
    feed_din(60);
    feed_din(0);
    render_application_audio(application);
    assert(!synthesis.gate_open(0));

    feed_application_control(application, SLATE_MIDI_DIN, SLATE_MIDI_CHANNEL_1_INDEX,
        SLATE_MIDI_CC_DATA_ENTRY_MSB, 7);
    assert(ApplicationRuntimeTestAccess::performance_edit_metrics(application).pending == 1);
}

SLATE_TEST(midi_and_preset_write_recover_independently) {
    LivePresetFixture fixture;
    auto& app = fixture.app;
    const auto din = SLATE_MIDI_DIN, usb = SLATE_MIDI_USB;
    slate_parameter_value source{};
    source.discrete = SLATE_PARAMETER_MIDI_DIN_TX_THRU_SOURCE_USB;
    assert(app.set_config_setting(0, SLATE_PARAMETER_MIDI_DIN_TX_THRU_SOURCE, source, fake.current_time_us));
    source.discrete = SLATE_PARAMETER_MIDI_USB_TX_THRU_SOURCE_DIN;
    assert(app.set_config_setting(0, SLATE_PARAMETER_MIDI_USB_TX_THRU_SOURCE, source, fake.current_time_us));
    fixture.start_save(Kind::program, 0, 1);
    fixture.await([&] { return fixture.disk.writes != 0; });
    fixture.disk.wait = true;
    const auto pending = fixture.disk.command;
    assert(pending.identity != 0);

    constexpr uint8_t din_channel = 5, usb_channel = 6;
    const auto cutoff_cc = slate_parameters[SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF].cc[0];
    feed_application_control(app, din, din_channel, cutoff_cc, 99);
    feed_application_control(app, usb, usb_channel, cutoff_cc, 50);
    settle_public(app, 10);
    assert((fake.usb_output == std::vector<uint8_t>{11, 0xb5, cutoff_cc, 99}));
    assert((fake.din_output == std::vector<uint8_t>{0xb6, cutoff_cc, 50}));

    const auto din_generation = fake.capture_generation[din];
    slate_midi_capture_reset(usb);
    fake.usb_output.clear();
    fake.din_output.clear();
    fixture.step();
    for (uint8_t port = 0; port < SLATE_MIDI_PORT_COUNT; ++port) Access::service_midi_input(app);
    render_application_audio(app);
    feed_public_wire(app, usb, public_request({1, 0, Command::identify, Target::device}, {}));
    settle_public(app);
    const auto identify = decode_public_reply(usb);
    const auto capabilities = identify_capabilities();
    assert(identify.size() == identify_reply_bytes + 1u && identify[0] == static_cast<uint8_t>(Status::ok) &&
           std::equal(capabilities.begin(), capabilities.end(), identify.begin() + 1));
    assert(fake.din_output.empty() && fake.capture_generation[din] == din_generation);
    assert(fixture.disk.command.identity == pending.identity && fixture.disk.command.epoch == pending.epoch);
    fixture.disk.wait = false;
    fixture.run(FatStatus::saved);
    fixture.start_load(Kind::program, 0, 1);
    fixture.run(FatStatus::loaded);
}

SLATE_TEST(thru_preserves_wire_messages_and_closes_filtered_notes) {
    SynthesisRuntime synthesis{};
    TestApplication app{synthesis};
    assert(app.initialize());
    slate_parameter_value value{};
    value.discrete = SLATE_PARAMETER_MIDI_USB_TX_THRU_SOURCE_DIN;
    assert(app.set_config_setting(0, SLATE_PARAMETER_MIDI_USB_TX_THRU_SOURCE, value, fake.current_time_us));
    value.discrete = 0;
    assert(app.set_config_setting(0, SLATE_PARAMETER_MIDI_USB_RX, value, fake.current_time_us));
    value.discrete = preset::midi_group_all & ~midi_group_bit(MidiGroup::cc);
    assert(app.set_config_setting(0, SLATE_PARAMETER_MIDI_USB_TX_GROUPS, value, fake.current_time_us));
    ++fake.current_time_us;
    constexpr auto channel = 5;
    const auto cutoff_cc = slate_parameters[SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF].cc[0];
    feed_application_note(app, SLATE_MIDI_DIN, channel, 60, 100);
    feed_application_control(app, SLATE_MIDI_DIN, channel, SLATE_MIDI_CC_SUSTAIN, 127);
    feed_application_control(app, SLATE_MIDI_DIN, channel, SLATE_MIDI_CC_ALL_NOTES_OFF, 0);
    feed_application_control(app, SLATE_MIDI_DIN, channel + 1, SLATE_MIDI_CC_ALL_NOTES_OFF, 0);
    feed_application_control(app, SLATE_MIDI_DIN, channel, cutoff_cc, 99);
    feed_application_control(app, SLATE_MIDI_DIN, channel, SLATE_MIDI_CC_RESET_ALL_CONTROLLERS, 0);
    feed_application_note(app, SLATE_MIDI_DIN, channel, 60, 0);
    feed_public_wire(app, SLATE_MIDI_DIN, {0xf0, 0x41, 0xf7});
    settle_public(app, 10);
    const std::vector<uint8_t> expected{9, 0x95, 60, 100, 11, 0xb5, SLATE_MIDI_CC_SUSTAIN, 127,
                                        11, 0xb5, SLATE_MIDI_CC_ALL_NOTES_OFF, 0,
                                        11, 0xb5, SLATE_MIDI_CC_SUSTAIN, 0, 9, 0x95, 60, 0};
    assert(fake.usb_output == expected && fake.din_output.empty());
}

SLATE_TEST(reserved_controllers_do_not_feed_modulation_sources) {
    LivePresetFixture f;
    constexpr auto slot_a = SLATE_PARAMETER_MIDI_SOURCE_CC_A;
    constexpr auto usb_groups = SLATE_PARAMETER_MIDI_USB_RX_GROUPS;
    const auto set_config = [&](uint32_t parameter, int32_t value) {
        slate_parameter_value native{};
        native.discrete = value;
        assert(f.app.set_config_setting(0, parameter, native, fake.current_time_us++));
        render_application_audio(f.app);
    };
    const auto energy = [&] {
        slate_audio_frame audio[SLATE_AUDIO_BLOCK_FRAMES]{};
        double sum = 0.0;
        for (int block = 0; block < 4; ++block) {
            ApplicationRuntimeTestAccess::render_audio(f.app, audio, SLATE_AUDIO_BLOCK_FRAMES);
            for (const auto& frame : audio) {
                const double sample = static_cast<double>(frame.left) - static_cast<double>(SLATE_AUDIO_SILENCE);
                sum += sample * sample;
            }
        }
        return sum;
    };
    const auto send_cc = [&](uint8_t cc, uint8_t value) {
        feed_application_control(f.app, SLATE_MIDI_USB, 0, cc, value);
        drain_application_edits(f.app);
        for (int block = 0; block < 4; ++block) render_application_audio(f.app);
    };

    const auto edit_choice = [&](uint32_t parameter, int32_t value) {
        slate_parameter_value authored{};
        authored.discrete = value;
        const auto status = f.synthesis.set_parameter(0, parameter, authored);
        assert(status == ControlStageStatus::staged || status == ControlStageStatus::unchanged);
        render_application_audio(f.app);
    };

    f.edit(0, SLATE_PARAMETER_ENV_AMP_ATTACK_DURATION, 0.0f);
    f.edit(0, SLATE_PARAMETER_ENV_AMP_SUSTAIN_RAMP_TARGET, 1.0f);
    edit_choice(SLATE_PARAMETER_MOD_ROUTE_01_SOURCE, SLATE_PARAMETER_MOD_ROUTE_01_SOURCE_CCA);
    edit_choice(SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION, SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_TIMBRE_LVL);
    f.edit(0, SLATE_PARAMETER_MOD_ROUTE_01_DEPTH, -1.0f);
    feed_application_note(f.app, SLATE_MIDI_USB, 0, 69, 100);
    for (int block = 0; block < 6; ++block) render_application_audio(f.app);
    const double resting = energy();
    assert(resting > 0.0);

    const uint8_t reserved[] = {
        SLATE_MIDI_CC_BANK_SELECT_MSB, SLATE_MIDI_CC_BANK_SELECT_LSB, SLATE_MIDI_CC_SUSTAIN,
        SLATE_MIDI_CC_DATA_ENTRY_MSB, SLATE_MIDI_CC_DATA_ENTRY_LSB,
        SLATE_MIDI_CC_DATA_INCREMENT, SLATE_MIDI_CC_DATA_DECREMENT,
        SLATE_MIDI_CC_NRPN_LSB, SLATE_MIDI_CC_NRPN_MSB,
        SLATE_MIDI_CC_RPN_LSB, SLATE_MIDI_CC_RPN_MSB,
        slate_parameters[SLATE_PARAMETER_MOD_LFO_1_RATE].cc[0],
        slate_parameters[SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF].cc[0]
    };
    const auto& slot_a_descriptor = slate_parameters[slot_a];
    assert(slot_a_descriptor.type == SLATE_PARAMETER_ENUM &&
           slot_a_descriptor.choice_count == SLATE_MODULATION_ELIGIBLE_CC_COUNT);
    // Out-of-range choices and invalid stored CONFIG.SLT CC tokens are rejected.
    slate_parameter_value invalid{};
    invalid.discrete = -1;
    assert(!f.app.set_config_setting(0, slot_a, invalid, fake.current_time_us++));
    invalid.discrete = static_cast<int32_t>(SLATE_MODULATION_ELIGIBLE_CC_COUNT);
    assert(!f.app.set_config_setting(0, slot_a, invalid, fake.current_time_us++));
    for (const char* token : {"CC0", "CC32", "CC64", "CC74", "CC120"}) {
        slate_parameter_value decoded{};
        assert(!preset::decode_scalar(slot_a, preset::ScalarCodec::enum_token,
                                      reinterpret_cast<const uint8_t*>(token),
                                      static_cast<uint8_t>(std::strlen(token)), decoded));
    }
    for (const uint8_t cc : reserved) {
        assert(!slate_parameter_cc_eligible_modulation(cc));
        assert(slate_parameter_modulation_cc_choice(cc) == SLATE_MODULATION_ELIGIBLE_CC_COUNT);
        send_cc(cc, 127);
        assert(energy() > resting * 0.5);
    }

    /* Bank Select LSB stays consumed even when Program is enabled and CC is disabled. */
    set_config(usb_groups, static_cast<int32_t>(midi_group_bit(preset::MidiGroup::program)));
    send_cc(SLATE_MIDI_CC_BANK_SELECT_LSB, 127);
    assert(energy() > resting * 0.5);

    /* Eligible controllers (including CC1/CC2/CC11 and defaults CC16-19) remain selectable and feed modulation. */
    set_config(usb_groups, static_cast<int32_t>(preset::midi_group_all));
    for (const uint8_t cc : {uint8_t{1}, uint8_t{2}, uint8_t{11}}) {
        assert(slate_parameter_cc_eligible_modulation(cc));
        set_config(slot_a, slate_parameter_modulation_cc_choice(cc));
    }
    /* A controller the active engine binds edits that parameter and leaves the source at rest; one bound only by
     * other engines feeds the source. */
    assert(f.synthesis.bound_engine(0) == EngineId::subtractive);
    const auto sub_bound = slate_parameters[SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_PORTAMENTO_TIME].cc[0];
    const auto other_bound = slate_parameters[SLATE_PARAMETER_ENGINE_KICK_BODY_WAVE].cc[0];
    assert(slate_parameter_cc_binding(SLATE_PARAMETER_ENGINE_SUB, other_bound) == SLATE_PARAMETER_COUNT);
    for (const uint8_t cc : {sub_bound, other_bound}) assert(slate_parameter_cc_eligible_modulation(cc));
    set_config(slot_a, slate_parameter_modulation_cc_choice(sub_bound));
    send_cc(sub_bound, 127);
    assert(energy() > resting * 0.5);
    set_config(slot_a, slate_parameter_modulation_cc_choice(other_bound));
    send_cc(other_bound, 127);
    assert(energy() < resting * 0.01);
    send_cc(other_bound, 0);
    assert(energy() > resting * 0.5);

    set_config(slot_a, SLATE_PARAMETER_MIDI_SOURCE_CC_A_DEFAULT_STARTUP);
    send_cc(slate_modulation_eligible_ccs[SLATE_PARAMETER_MIDI_SOURCE_CC_A_DEFAULT_STARTUP], 127);
    assert(energy() < resting * 0.01);
}
}  // namespace
