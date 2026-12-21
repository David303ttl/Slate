/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "application_runtime/support.h"

namespace {
SLATE_TEST(wavetable_fade_public_readback_and_save) {
    BankFixture f;
    auto& synthesis = f.synthesis;
    auto& controls = slate::KernelStateProbe::controls(synthesis);
    auto& kernel = KernelStateProbe::kernel(synthesis);
    constexpr auto bank = SLATE_PARAMETER_ENGINE_WT_OSC1_BANK;
    constexpr auto bank2 = SLATE_PARAMETER_ENGINE_WT_OSC2_BANK;
    constexpr auto port = SLATE_MIDI_USB;
    constexpr uint8_t timbre = 0;
    constexpr uint16_t frames = SLATE_AUDIO_BLOCK_FRAMES;
    assert(select_engine(synthesis, timbre, discrete(engine_choice(EngineId::wavetable)), true) ==
           ControlStageStatus::bank_unresolved);
    const auto origin = BankFile::single(12, 1), shape = BankFile::single(8, 2), sweep = BankFile::morph(3);
    f.wave(1, origin);
    f.wave(7, shape);
    f.wave(15, sweep);
    f.store(1, wt_program({1, 2}, {15, 1}));
    f.load(Kind::program, timbre, 1);
    // Live edits bring their own resident banks.
    const auto shape_cycle = test::stepped_bank(7, false), long_sweep = test::stepped_bank(15, true, 500);
    auto shape_view = shape_cycle.view();
    shape_view.source_frame = 2;
    shape_view.source_frames = 8;
    const auto first_shape = test::resident_set({shape_view, f.bank(timbre, 1)});
    const auto both_changed = test::resident_set({shape_view, long_sweep.view()});
    const auto first_sweep = test::resident_set({long_sweep.view(), long_sweep.view()});
    f.edit(timbre, SLATE_PARAMETER_ENGINE_WT_OSC2_LEVEL, .75f);
    f.edit(timbre, SLATE_PARAMETER_ENGINE_WT_OSC1_POSITION, .25f);
    f.edit(timbre, SLATE_PARAMETER_ENGINE_WT_OSC2_POSITION, .6f);
    constexpr auto vca = SLATE_PARAMETER_ENGINE_SUB_VELOCITY_VCA_DEPTH;
    constexpr auto vcf = SLATE_PARAMETER_ENGINE_SUB_VELOCITY_VCF_DEPTH;
    f.edit(timbre, vca, -.5f);
    f.edit(timbre, vcf, .75f);
    constexpr auto frame = SLATE_PARAMETER_ENGINE_WT_OSC1_FRAME;
    float samples[frames]{};
    const uint32_t generation = kernel.bound_generation(timbre);
    kernel.prepare_block(controls, frames);
    const auto note = kernel.admit_note(timbre, {{generation, EngineActionKind::note_on, StepKind::none,
        SharedPitchService::from_key(63), 100, 0, 0}, 0}, frames);
    assert(note.status == CoreStatus::applied);
    render_mono_for_test(kernel, samples, frames, {frames, 0});
    assert(synthesis.set_parameter(timbre, bank, discrete(7), nullptr, nullptr, &first_shape) ==
           ControlStageStatus::staged);
    assert(synthesis.set_parameter(timbre, bank, discrete(15), nullptr, nullptr, &first_sweep) ==
           ControlStageStatus::bank_busy);
    assert(synthesis.set_parameter(timbre, bank, discrete(7)) == ControlStageStatus::unchanged);
    assert(synthesis.set_parameter(timbre, bank, discrete(2)) == ControlStageStatus::bank_unresolved);
    assert(wavetable_prepared(controls.pending(timbre)->prepared).source.oscillators[0].bank.number == 7 &&
           wavetable_prepared(controls.active(timbre)->prepared).source.oscillators[0].bank.number == 1);
    kernel.prepare_block(controls, frames);
    constexpr uint16_t split = 9;
    render_mono_for_test(kernel, samples, split, {frames, 0});
    assert(kernel.bank_transition_active(timbre, 0));
    assert(wavetable_prepared(controls.active(timbre)->prepared).source.oscillators[0].bank.number == 7);
    assert(synthesis.set_parameter(timbre, bank, discrete(7)) == ControlStageStatus::unchanged);
    constexpr auto phase_warp = SLATE_PARAMETER_ENGINE_WT_OSC1_PHASE_WARP;
    slate_parameter_value warp{};
    warp.continuous = .4f;
    assert(synthesis.set_parameter(timbre, phase_warp, warp) == ControlStageStatus::staged);
    assert(synthesis.set_parameter(timbre, SLATE_PARAMETER_MOD_ROUTE_01_SOURCE,
        discrete(SLATE_PARAMETER_MOD_ROUTE_01_SOURCE_L1)) == ControlStageStatus::staged);
    assert(synthesis.set_parameter(timbre, SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION,
        discrete(SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_WT1_WARP)) == ControlStageStatus::staged);
    slate_parameter_value route_depth{};
    route_depth.continuous = .25f;
    assert(synthesis.set_parameter(timbre, SLATE_PARAMETER_MOD_ROUTE_01_DEPTH, route_depth) ==
           ControlStageStatus::staged);
    assert(synthesis.set_parameter(timbre, bank2, discrete(15), nullptr, nullptr, &both_changed) ==
           ControlStageStatus::staged);
    const auto* coalesced = controls.pending(timbre);
    assert(coalesced->values[SLATE_ENGINE_PARAMETER_WAVETABLE_ENGINE_WT_OSC1_PHASE_WARP].continuous == .4f);
    assert(wavetable_prepared(coalesced->prepared).source.oscillators[0].phase_warp == .4f);
    assert(wavetable_prepared(coalesced->prepared).source.oscillators[1].bank.pcm == long_sweep.view().pcm);
    assert(coalesced->modulation.route_count == 1 && coalesced->modulation.destination_count == 1);
    assert(coalesced->modulation.destinations[0].parameter == phase_warp &&
           coalesced->modulation.routes[0].depth == .25f);

    const auto exchange = [&](Message message, const std::vector<uint8_t>& body, Status status,
                              std::vector<uint8_t> payload = {}, bool render = false) {
        fake.usb_output.clear();
        feed_public_wire(f.app, port, public_request(message, body));
        settle_public(f.app, 275, render);
        message.command = static_cast<Command>(static_cast<uint8_t>(message.command) | 0x40);
        payload.insert(payload.begin(), static_cast<uint8_t>(status));
        assert(response(port) == public_request(message, payload));
    };
    const uint16_t address = application_nrpn_address(bank);
    const std::vector<uint8_t> field{static_cast<uint8_t>(address), static_cast<uint8_t>(address >> 8)};
    exchange({1, 0, Command::parameter_read, Target::a}, field, Status::ok, read_payload({2, 4, 7, 0, 0, 0}));
    const auto session = public_session(f.app, port);
    // Unpublished controls keep a sound write out: BUSY without consuming the mutation.
    const uint16_t tuning = application_nrpn_address(SLATE_PARAMETER_ENGINE_WT_OSC1_TUNING);
    const auto request = write_body(session, tuning, {2, 4, 5, 0, 0, 0}, kernel.bound_generation(timbre));
    const Message write{2, 0, Command::parameter_write, Target::a};
    exchange(write, request, Status::busy);

    slate_parameter_value position{};
    position.continuous = .75f;
    assert(synthesis.set_parameter(timbre, SLATE_PARAMETER_ENGINE_WT_OSC2_POSITION, position) ==
           ControlStageStatus::staged);
    const auto released = kernel.apply_to_handle(timbre, note.handle, {{generation, EngineActionKind::note_off,
        StepKind::none, {}, {}, 0, 0}, split}, frames);
    assert(released.status == CoreStatus::applied && kernel.bank_transition_active(timbre, 0));
    f.start_save(Kind::program, timbre, 1);
    const auto& snapshot = Access::preset_candidate(f.app).sounds[0];
    assert(snapshot.values[SLATE_ENGINE_PARAMETER_WAVETABLE_ENGINE_WT_OSC1_BANK].discrete == 7);
    render_mono_for_test(kernel, samples + split, frames - split, {frames, split});
    assert(!kernel.bank_transition_active(timbre, 0) && kernel.member_count(timbre) == 1);
    f.run(FatStatus::saved);
    render_application_audio(f.app);
    assert(control_parameter(controls.active(timbre)->view(), SLATE_PARAMETER_ENGINE_WT_OSC2_POSITION)->continuous ==
           position.continuous);
    const auto* adopted = controls.active(timbre);
    assert(control_parameter(adopted->view(), phase_warp)->continuous == .4f);
    assert(wavetable_prepared(adopted->prepared).source.oscillators[0].phase_warp == .4f);
    assert(wavetable_prepared(adopted->prepared).source.oscillators[1].bank.number == 15);
    assert(adopted->modulation.route_count == 1 && adopted->modulation.destination_count == 1 &&
           adopted->modulation.destinations[0].parameter == phase_warp);
    // Admitted once publication is idle, the write answers after its own publication: one round trip.
    exchange(write, request, Status::ok, {0, 2, 4, 5, 0, 0, 0}, true);
    exchange(write, request, Status::ok, {0, 2, 4, 5, 0, 0, 0}, true);
    assert(f.value(timbre, SLATE_PARAMETER_ENGINE_WT_OSC1_TUNING) == 5);
    assert(synthesis.set_parameter(timbre, bank, discrete(15), nullptr, nullptr, &first_sweep) ==
           ControlStageStatus::staged);
    render_application_audio(f.app);
    assert(synthesis.set_parameter(timbre, frame, discrete(1)) == ControlStageStatus::staged);
    render_application_audio(f.app);

    f.load(Kind::program, timbre, 1);
    assert(shape.resident(f.bank(timbre, 0), 2) && sweep.resident(f.bank(timbre, 1)));
    assert(control_parameter(controls.active(timbre)->view(), frame)->discrete == 2);

    preset::Codec codec{};
    assert(codec.begin_write({Kind::program, preset::Frame::portable, 0}, Access::preset_candidate(f.app)) ==
           preset::Result::working);
    while (!codec.prepare(preset::codec_slice_bytes)) assert(codec.result() == preset::Result::working);
    std::vector<uint8_t> portable(codec.encoded_size());
    assert(codec.write(portable.data(), portable.size()) == portable.size() && portable.size() > chunk_bytes);
    const std::vector<uint8_t> length{static_cast<uint8_t>(portable.size()), static_cast<uint8_t>(portable.size() >> 8), 0, 0};
    exchange({3, 0, Command::export_begin, Target::a}, session_body(session), Status::busy);
    exchange({3, 0, Command::export_begin, Target::a}, session_body(session), Status::ok, length);
    uint16_t sequence = 1;
    for (size_t offset = 0; offset < portable.size(); offset += chunk_bytes, ++sequence) {
        const auto end = std::min(portable.size(), offset + chunk_bytes);
        exchange({3, sequence, Command::export_chunk, Target::a}, session_body(session), Status::ok,
                 {portable.begin() + offset, portable.begin() + end});
    }
    assert(select_engine(synthesis, timbre, discrete(engine_choice(EngineId::subtractive)), true) ==
           ControlStageStatus::staged);
    render_application_audio(f.app);
    assert(kernel.bound_engine(timbre) == EngineId::subtractive);
    // The A/B import names the sound it replaces; a stale pair is rejected before any transfer.
    auto stale = sound_import_body(session, synthesis, 1, static_cast<uint32_t>(portable.size()));
    stale[import_begin_sound_request_expected_sound_revision_offset] ^= 1u;
    exchange({4, 0, Command::import_begin, Target::b}, stale, Status::rejected);
    exchange({5, 0, Command::import_begin, Target::b},
             sound_import_body(session, synthesis, 1, static_cast<uint32_t>(portable.size())), Status::ok);
    sequence = 1;
    for (size_t offset = 0; offset < portable.size(); offset += chunk_bytes, ++sequence) {
        const auto end = std::min(portable.size(), offset + chunk_bytes);
        exchange({5, sequence, Command::import_chunk, Target::b},
                 session_body(session, {portable.begin() + offset, portable.begin() + end}), Status::ok);
    }
    const Message commit{5, sequence, Command::import_commit, Target::b};
    exchange(commit, session_body(session), Status::busy, {}, true);
    f.run(FatStatus::loaded);
    f.settle();
    exchange(commit, session_body(session), Status::ok, {}, true);
    // A lost commit acknowledgement is replayed from the terminal receipt.
    exchange(commit, session_body(session), Status::ok, {}, true);
    assert(shape.resident(f.bank(1, 0), 2) && sweep.resident(f.bank(1, 1)));
    assert(control_parameter(controls.active(1)->view(), frame)->discrete == 2);
    assert(control_parameter(controls.active(1)->view(), vca)->continuous == -.5f);
    assert(control_parameter(controls.active(1)->view(), vcf)->continuous == .75f);

    // An import resolves its banks on the key, so it fails without one and the sound stays.
    f.remove_key();
    const auto* playing = controls.active(1);
    exchange({6, 0, Command::import_begin, Target::b},
             sound_import_body(session, synthesis, 1, static_cast<uint32_t>(portable.size())), Status::ok);
    sequence = 1;
    for (size_t offset = 0; offset < portable.size(); offset += chunk_bytes, ++sequence) {
        const auto end = std::min(portable.size(), offset + chunk_bytes);
        exchange({6, sequence, Command::import_chunk, Target::b},
                 session_body(session, {portable.begin() + offset, portable.begin() + end}), Status::ok);
    }
    const Message refused{6, sequence, Command::import_commit, Target::b};
    const auto first_reply = transact_public(f.app, port, refused, session_body(session));
    assert(static_cast<Status>(first_reply.at(0)) == Status::confirm);  // The first import is not saved yet.
    PresetPanel{f.app}.press(SLATE_CONTROL_PUSH);
    f.run(FatStatus::absent);
    exchange(refused, session_body(session), Status::rejected, {}, true);
    assert(controls.active(1) == playing && shape.resident(f.bank(1, 0), 2));
}

// A ROM DFU reset needs a fresh token from the same source and still waits for stopped audio.
SLATE_TEST(public_rom_dfu_requires_a_fresh_token) {
    SynthesisRuntime synthesis{};
    TestApplication app{synthesis};
    assert(app.initialize());
    fake.current_time_us += 4000000;
    Access::service_preset(app);
    const auto din = SLATE_MIDI_DIN, usb = SLATE_MIDI_USB;
    uint16_t transaction = 0;
    const auto transact = [&](slate_midi_port port, Target target, const std::vector<uint8_t>& body) {
        fake.din_output.clear();
        fake.usb_output.clear();
        feed_public_wire(app, port, public_request({++transaction, 0, Command::rom_dfu, target}, body));
        settle_public(app, 275, false);
        return decode_public_reply(port);
    };
    const auto token = [&](slate_midi_port port) {
        auto reply = transact(port, Target::device, {});
        assert(reply.size() == reset_token_bytes + 1u && reply[0] == static_cast<uint8_t>(Status::ok));
        reply.erase(reply.begin());
        return reply;
    };
    const auto rejected = [&](slate_midi_port port, const std::vector<uint8_t>& body) {
        assert(transact(port, Target::device, body) == std::vector<uint8_t>{static_cast<uint8_t>(Status::rejected)});
        assert(fake.reset_command == SLATE_RESET_NONE && fake.audio_output_state != SLATE_AUDIO_STOPPING);
    };
    assert(transact(usb, Target::a, {}) == std::vector<uint8_t>{static_cast<uint8_t>(Status::unsupported)});
    assert(transact(usb, Target::device, {1}) == std::vector<uint8_t>{static_cast<uint8_t>(Status::invalid)});
    rejected(usb, std::vector<uint8_t>(reset_token_bytes));
    rejected(din, token(usb));
    auto wrong = token(usb);
    const auto issued = wrong;
    wrong[0] ^= 1;
    rejected(usb, wrong);
    rejected(usb, issued);
    const auto expiring = token(usb);
    fake.current_time_us += reset_token_timeout_us;
    rejected(usb, expiring);
    const auto valid = token(usb);
    fake.audio_stop_ready = false;
    fake.din_output.clear();
    fake.usb_output.clear();
    feed_public_wire(app, usb, public_request({++transaction, 0, Command::rom_dfu, Target::device}, valid));
    settle_public(app, 275, false);
    assert(response(usb).empty() && fake.reset_command == SLATE_RESET_NONE && fake.audio_output_state == SLATE_AUDIO_STOPPING);
    Access::foreground(app);
    assert(fake.reset_command == SLATE_RESET_NONE);
    fake.audio_stop_ready = true;
    Access::foreground(app);
    assert(fake.reset_command == SLATE_RESET_ROM_DFU && fake.audio_output_state == SLATE_AUDIO_STOPPED);
}

// Public panel reads the 20x4 display and dispatches panel events over USB only, waking the screensaver.
SLATE_TEST(public_panel_reads_and_dispatches_usb_only) {
    SynthesisRuntime synthesis{};
    TestApplication app{synthesis};
    assert(app.initialize());
    fake.current_time_us += 4000000;
    Access::service_preset(app);
    Access::foreground(app);
    uint16_t transaction = 0;
    const auto transact = [&](slate_midi_port port, Target target, const std::vector<uint8_t>& body,
                              uint16_t sequence = 0) {
        fake.din_output.clear();
        fake.usb_output.clear();
        feed_public_wire(app, port, public_request({++transaction, sequence, Command::panel, target}, body));
        settle_public(app, 275, false);
        return decode_public_reply(port);
    };
    const auto status = [](Status value) { return std::vector<uint8_t>{static_cast<uint8_t>(value)}; };
    assert(transact(SLATE_MIDI_DIN, Target::device, {}) == status(Status::unsupported));
    assert(transact(SLATE_MIDI_DIN, Target::device,
                    {SLATE_PANEL_BUTTON_EDGE, SLATE_CONTROL_MENU, SLATE_PANEL_PRESSED}) == status(Status::unsupported));
    assert(transact(SLATE_MIDI_USB, Target::a, {}) == status(Status::unsupported));
    assert(transact(SLATE_MIDI_USB, Target::device, {}, 1) == status(Status::sequence));
    assert(transact(SLATE_MIDI_USB, Target::device, {0}) == status(Status::invalid));
    assert(transact(SLATE_MIDI_USB, Target::device, {SLATE_PANEL_ENCODER_DELTA, 0, 0}) == status(Status::invalid));
    assert(transact(SLATE_MIDI_USB, Target::device,
                    {SLATE_PANEL_ENCODER_DELTA, SLATE_PANEL_ENCODERS, 1}) == status(Status::invalid));
    assert(transact(SLATE_MIDI_USB, Target::device,
                    {SLATE_PANEL_BUTTON_EDGE, SLATE_CONTROL_MENU, 2}) == status(Status::invalid));
    assert(transact(SLATE_MIDI_USB, Target::device,
                    {SLATE_PANEL_BUTTON_EDGE, SLATE_PANEL_BUTTONS, SLATE_PANEL_PRESSED}) == status(Status::invalid));
    const auto initial = transact(SLATE_MIDI_USB, Target::device, {});
    assert(initial.size() == panel_reply_bytes + 1u && initial[0] == static_cast<uint8_t>(Status::ok));
    Access::service_display(app);
    assert(std::memcmp(initial.data() + 1, fake.displayed_cells, panel_reply_bytes) == 0);
    // Enter TOOLS through a USB panel button event and verify a negative signed encoder delta turns the cursor.
    const auto press = transact(SLATE_MIDI_USB, Target::device,
                                {SLATE_PANEL_BUTTON_EDGE, SLATE_CONTROL_MENU, SLATE_PANEL_PRESSED});
    assert(press.size() == panel_reply_bytes + 1u && press[0] == static_cast<uint8_t>(Status::ok));
    Access::foreground(app);
    const auto tools = transact(SLATE_MIDI_USB, Target::device, {});
    assert(tools.size() == panel_reply_bytes + 1u && tools[0] == static_cast<uint8_t>(Status::ok));
    assert(std::memcmp(tools.data() + 1, "TOOLS", 5) == 0);
    const auto turn = transact(SLATE_MIDI_USB, Target::device,
                               {SLATE_PANEL_ENCODER_DELTA, 0, static_cast<uint8_t>(-1)});
    assert(turn.size() == panel_reply_bytes + 1u && turn[0] == static_cast<uint8_t>(Status::ok));
    Access::foreground(app);
    const auto turned = transact(SLATE_MIDI_USB, Target::device, {});
    assert(turned != tools);
    // A full panel queue refuses the event and keeps the queued ones.
    uint32_t queued = 0;
    while (Access::submit_panel(app, {fake.current_time_us, SLATE_PANEL_BUTTON_EDGE, SLATE_CONTROL_MENU, SLATE_PANEL_RELEASED, 0})) ++queued;
    assert(queued != 0);
    fake.din_output.clear();
    fake.usb_output.clear();
    feed_public_wire(app, SLATE_MIDI_USB, public_request({++transaction, 0, Command::panel, Target::device},
                                                         {SLATE_PANEL_ENCODER_DELTA, 0, 1}));
    settle_public(app, 275, false);
    assert(decode_public_reply(SLATE_MIDI_USB) == status(Status::busy));
    assert(Access::drain_panel(app) == SLATE_PANEL_EVENT_CAPACITY);
}

// Public reboot requires USB, a fresh matching-command token, idle storage, and stopped audio before reset.
SLATE_TEST(public_reboot_requires_usb_fresh_token_and_idle_storage) {
    LivePresetFixture fixture;
    auto& app = fixture.app;
    const auto din = SLATE_MIDI_DIN, usb = SLATE_MIDI_USB;
    uint16_t transaction = 0;
    const auto transact = [&](slate_midi_port port, Command command, Target target,
                              const std::vector<uint8_t>& body, uint16_t sequence = 0) {
        fake.din_output.clear();
        fake.usb_output.clear();
        feed_public_wire(app, port, public_request({++transaction, sequence, command, target}, body));
        settle_public(app, 275, false);
        return decode_public_reply(port);
    };
    const auto status = [](Status value) { return std::vector<uint8_t>{static_cast<uint8_t>(value)}; };
    const auto token = [&](Command command) {
        auto reply = transact(usb, command, Target::device, {});
        assert(reply.size() == reset_token_bytes + 1u && reply[0] == static_cast<uint8_t>(Status::ok));
        reply.erase(reply.begin());
        return reply;
    };
    assert(transact(din, Command::reboot, Target::device, {}) == status(Status::unsupported));
    assert(transact(usb, Command::reboot, Target::a, {}) == status(Status::unsupported));
    assert(transact(usb, Command::reboot, Target::device, {}, 1) == status(Status::sequence));
    assert(transact(usb, Command::reboot, Target::device, {1}) == status(Status::invalid));
    // A token issued for ROM DFU cannot be spent on reboot, and vice versa.
    assert(transact(usb, Command::reboot, Target::device, token(Command::rom_dfu)) == status(Status::rejected));
    assert(transact(usb, Command::rom_dfu, Target::device, token(Command::reboot)) == status(Status::rejected));
    const auto expiring = token(Command::reboot);
    fake.current_time_us += reset_token_timeout_us;
    assert(transact(usb, Command::reboot, Target::device, expiring) == status(Status::rejected));
    // Active storage rejects reboot as busy before issuing or spending a token.
    fixture.start_save(Kind::program, 0, 1);
    fixture.await([&] { return fixture.disk.writes != 0; });
    fixture.disk.wait = true;
    assert(transact(usb, Command::reboot, Target::device, {}) == status(Status::busy));
    fixture.disk.wait = false;
    fixture.run(FatStatus::saved);
    const auto valid = token(Command::reboot);
    fake.audio_stop_ready = false;
    fake.din_output.clear();
    fake.usb_output.clear();
    feed_public_wire(app, usb, public_request({++transaction, 0, Command::reboot, Target::device}, valid));
    settle_public(app, 275, false);
    assert(response(usb).empty() && fake.platform_resets == 0 && fake.audio_output_state == SLATE_AUDIO_STOPPING);
    Access::foreground(app);
    assert(fake.platform_resets == 0);
    fake.audio_stop_ready = true;
    fake.trap_platform_reset = true;
    assert(fake.platform_reset_boundary.run([&] { Access::foreground(app); }));
    fake.trap_platform_reset = false;
    assert(fake.platform_resets == 1 && fake.reset_command == SLATE_RESET_NONE && fake.audio_output_state == SLATE_AUDIO_STOPPED);
}

// The USB Audio setting is readable and selectable through the public device command like the panel.
SLATE_TEST(public_usb_audio_reads_and_selects_the_setting) {
    SynthesisRuntime synthesis{};
    TestApplication app{synthesis};
    assert(app.initialize());
    fake.current_time_us += 4000000;
    Access::service_preset(app);
    uint16_t transaction = 0;
    const auto transact = [&](Target target, const std::vector<uint8_t>& body) {
        fake.usb_output.clear();
        feed_public_wire(app, SLATE_MIDI_USB, public_request({++transaction, 0, Command::usb_audio, target}, body));
        settle_public(app, 275, false);
        return decode_public_reply(SLATE_MIDI_USB);
    };
    const auto status = [](Status value) { return std::vector<uint8_t>{static_cast<uint8_t>(value)}; };
    const auto mode = [](uint8_t enabled) {
        return std::vector<uint8_t>{static_cast<uint8_t>(Status::ok), enabled, 0, 0};
    };
    assert(transact(Target::device, {}) == mode(0) && !fake.usb_audio_mode.enabled);
    assert(transact(Target::device, {1}) == mode(1) && fake.usb_audio_mode.enabled);
    assert(transact(Target::device, {}) == mode(1));
    assert(transact(Target::device, {0}) == mode(0) && !fake.usb_audio_mode.enabled);
    assert(transact(Target::device, {2}) == status(Status::invalid) && !fake.usb_audio_mode.enabled);
    assert(transact(Target::a, {}) == status(Status::unsupported));
}

SLATE_TEST(public_sysex_uses_the_live_owners) {
    SynthesisRuntime synthesis{};
    TestApplication app{synthesis};
    assert(app.initialize());
    fake.current_time_us += 4000000;
    Access::service_preset(app);
    assert(!Access::startup_active(app));
    const auto din = SLATE_MIDI_DIN, usb = SLATE_MIDI_USB;
    const auto exchange = [&](slate_midi_port port, Message command, std::vector<uint8_t> data,
                              Status status, std::vector<uint8_t> result = {}) {
        fake.din_output.clear();
        fake.usb_output.clear();
        feed_public_wire(app, port, public_request(command, data));
        settle_public(app);
        command.command = static_cast<Command>(static_cast<uint8_t>(command.command) | 0x40);
        result.insert(result.begin(), static_cast<uint8_t>(status));
        assert(response(port) == public_request(command, result));
        assert(response(port == din ? usb : din).empty());
    };
    const std::vector<uint8_t> identify{0xf0, 0x7d, 2, 1, 1, 1, 0, 1, 0, 0, 0, 0, 0, 0x29, 0x65, 3, 0xf7};
    assert(public_request({1, 0, Command::identify, Target::device}, {}) == identify);
    auto damaged = identify;
    damaged[damaged.size() - 2] ^= 1;
    feed_public_wire(app, din, damaged);
    settle_public(app);
    assert(fake.din_output.empty() && fake.usb_output.empty());
    // Each source has its own session; identify reports it after the generated capabilities.
    uint32_t sessions[SLATE_MIDI_PORT_COUNT]{};
    for (auto port : {din, usb}) {
        const auto reply = transact_public(app, port, {1, 0, Command::identify, Target::device}, {});
        const auto capabilities = identify_capabilities();
        assert(reply[0] == static_cast<uint8_t>(Status::ok) && reply.size() == identify_reply_bytes + 1u &&
               std::equal(capabilities.begin(), capabilities.end(), reply.begin() + 1));
        sessions[port] = le32(reply.data() + 1 + identify_reply_session_generation_offset);
        assert(sessions[port] != 0 && public_session(app, port) == sessions[port]);
    }
    assert(sessions[din] != sessions[usb]);
    const auto session_of = [&sessions](slate_midi_port port) { return sessions[port]; };

    const auto tempo_address = SLATE_PARAMETER_TRANSPORT_INTERNAL_TEMPO_NRPN_ADDRESS;
    const std::vector<uint8_t> tempo{static_cast<uint8_t>(tempo_address), tempo_address >> 8};
    auto tempo_write = write_body(session_of(din), tempo_address, {2, 4, 135, 0, 0, 0});
    const Message write{2, 0, Command::parameter_write, Target::shared};
    const auto editor = midi_group_bit(MidiGroup::editor);
    slate_parameter_value groups{};
    groups.discrete = preset::midi_group_all & ~editor;
    assert(app.set_config_setting(0, SLATE_PARAMETER_MIDI_DIN_TX_GROUPS, groups, fake.current_time_us));
    fake.din_output.clear();
    feed_public_wire(app, din, public_request(write, tempo_write));
    settle_public(app);
    assert(fake.din_output.empty());
    exchange(usb, {2, 0, Command::parameter_read, Target::shared}, tempo, Status::ok,
             read_payload({2, 4, 120, 0, 0, 0}));
    groups.discrete = preset::midi_group_all;
    assert(app.set_config_setting(0, SLATE_PARAMETER_MIDI_DIN_TX_GROUPS, groups, fake.current_time_us));
    exchange(din, write, tempo_write, Status::ok, {0, 2, 4, 135, 0, 0, 0});
    exchange(din, write, tempo_write, Status::ok, {0, 2, 4, 135, 0, 0, 0});
    ++tempo_write[parameter_write_request_value_offset];
    exchange(din, write, tempo_write, Status::sequence);
    // A prior or foreign session never reaches the owner.
    exchange(din, {3, 0, Command::parameter_write, Target::shared},
             write_body(session_of(usb), tempo_address, {2, 4, 136, 0, 0, 0}), Status::sequence);

    preset::Candidate candidate{};
    assert(preset::initialize_candidate(candidate, Kind::program, EngineId::acid));
    auto& sound = candidate.sounds[0];
    sound.values[SLATE_ENGINE_PARAMETER_ACID_MOD_ROUTE_08_SOURCE].discrete =
        SLATE_PARAMETER_MOD_ROUTE_08_SOURCE_SEQ;
    sound.values[SLATE_ENGINE_PARAMETER_ACID_MOD_ROUTE_08_DESTINATION].discrete =
        SLATE_PARAMETER_MOD_ROUTE_08_DESTINATION_LP_CUTOFF;
    sound.values[SLATE_ENGINE_PARAMETER_ACID_MOD_ROUTE_08_DEPTH].continuous = 0.21f;
    sound.values[SLATE_ENGINE_PARAMETER_ACID_MOD_SEQUENCE_STEP_16].continuous = -0.54f;
    preset::Codec codec{};
    assert(codec.begin_write({Kind::program, preset::Frame::portable, 0}, candidate) == preset::Result::working);
    while (!codec.prepare(32)) assert(codec.result() == preset::Result::working);
    std::vector<uint8_t> program(codec.encoded_size());
    assert(codec.write(program.data(), program.size()) == program.size() && program.size() > chunk_bytes);
    const std::vector<uint8_t> length{static_cast<uint8_t>(program.size()),
                                      static_cast<uint8_t>(program.size() >> 8), 0, 0};
    std::vector<std::vector<uint8_t>> chunks;
    for (size_t offset = 0; offset < program.size(); offset += chunk_bytes)
        chunks.emplace_back(program.begin() + offset,
                            program.begin() + std::min(program.size(), offset + chunk_bytes));
    const uint16_t commit_sequence = static_cast<uint16_t>(chunks.size() + 1);
    const auto import_chunks = [&](slate_midi_port port, uint16_t transaction, Target target) {
        uint16_t sequence = 1;
        for (const auto& chunk : chunks) {
            const Message request{transaction, sequence++, Command::import_chunk, target};
            exchange(port, request, session_body(session_of(port), chunk), Status::ok);
            exchange(port, request, session_body(session_of(port), chunk), Status::ok);
        }
    };
    const auto object_length = static_cast<uint32_t>(program.size());
    exchange(usb, {3, 0, Command::import_begin, Target::b}, sound_import_body(session_of(usb), synthesis, 1, object_length),
             Status::ok);
    import_chunks(usb, 3, Target::b);
    exchange(usb, {3, commit_sequence, Command::import_commit, Target::b}, session_body(session_of(usb)), Status::busy);
    assert(synthesis.bound_engine(0) == EngineId::subtractive && synthesis.bound_engine(1) == EngineId::acid);
    const auto generation = synthesis.active_controls(1)->generation;
    exchange(usb, {3, commit_sequence, Command::import_commit, Target::b}, session_body(session_of(usb)), Status::ok);
    exchange(usb, {3, commit_sequence, Command::import_commit, Target::b}, session_body(session_of(usb)), Status::ok);
    assert(generation == synthesis.active_controls(1)->generation);
    exchange(din, {4, 0, Command::export_begin, Target::b}, session_body(session_of(din)), Status::busy);
    exchange(din, {4, 0, Command::export_begin, Target::b}, session_body(session_of(din)), Status::ok, length);
    uint16_t sequence = 1;
    for (const auto& chunk : chunks) {
        const Message request{4, sequence++, Command::export_chunk, Target::b};
        exchange(din, request, session_body(session_of(din)), Status::ok, chunk);
        exchange(din, request, session_body(session_of(din)), Status::ok, chunk);
    }

    assert(slate::KernelStateProbe::handoff(synthesis).set_receive_channel(1, SLATE_MIDI_CHANNEL_1_INDEX));
    feed_application_control(app, din, SLATE_MIDI_CHANNEL_1_INDEX,
                             slate_parameters[SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF].cc[0], 50);
    drain_application_edits(app);
    render_application_audio(app);
    const auto address = [](uint16_t parameter) {
        const auto nrpn = slate_parameters[parameter].nrpn_address;
        return std::vector<uint8_t>{static_cast<uint8_t>(nrpn), static_cast<uint8_t>(nrpn >> 8)};
    };
    const auto scalar = [](float value) {
        std::vector<uint8_t> encoded{1, 4, 0, 0, 0, 0};
        std::memcpy(encoded.data() + 2, &value, sizeof(value));
        return encoded;
    };
    constexpr auto sub_cutoff = SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF;
    constexpr auto acid_cutoff = SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF;
    constexpr auto sub_only = SLATE_PARAMETER_ENGINE_SUB_OSC_SAW_LEVEL;
    const auto cutoff = [&](uint8_t timbre, uint32_t parameter) {
        return scalar(control_parameter(synthesis.active_controls(timbre)->view(), parameter)->continuous);
    };
    const auto acid_before = cutoff(1, acid_cutoff);
    const auto unreadable = read_payload({0, 0});
    exchange(usb, {4, 0, Command::parameter_read, Target::a}, address(sub_cutoff), Status::ok,
             read_payload(cutoff(0, sub_cutoff)));
    exchange(usb, {4, 0, Command::parameter_read, Target::b}, address(sub_only), Status::ok, unreadable);
    exchange(usb, {4, 0, Command::parameter_read, Target::b}, address(acid_cutoff), Status::ok,
             read_payload(acid_before));
    const auto cutoff_value = scalar(slate_parameters[sub_cutoff].minimum);
    const auto cutoff_address = slate_parameters[sub_cutoff].nrpn_address;
    const auto cutoff_write = write_body(session_of(usb), cutoff_address, cutoff_value,
                                         synthesis.sound_incarnation(0));
    // A staged sound field answers once its publication lands: one round trip.
    auto written = cutoff_value;
    written.insert(written.begin(), 0);
    exchange(usb, {4, 0, Command::parameter_write, Target::a}, cutoff_write, Status::ok, written);
    exchange(usb, {4, 0, Command::parameter_write, Target::a}, cutoff_write, Status::ok, written);
    exchange(usb, {5, 0, Command::parameter_read, Target::b}, address(acid_cutoff), Status::ok,
             read_payload(acid_before));

    exchange(din, {5, 0, Command::import_begin, Target::a}, sound_import_body(session_of(din), synthesis, 0, object_length),
             Status::ok);
    import_chunks(din, 5, Target::a);
    const Message revoked{5, commit_sequence, Command::import_commit, Target::a};
    feed_public_wire(app, din, public_request(revoked, session_body(session_of(din))));
    Access::service_public(app);
    Access::service_public(app);
    groups.discrete = preset::midi_group_all & ~midi_group_bit(MidiGroup::presets);
    assert(app.set_config_setting(0, SLATE_PARAMETER_MIDI_DIN_TX_GROUPS, groups, fake.current_time_us));
    groups.discrete = preset::midi_group_all;
    assert(app.set_config_setting(0, SLATE_PARAMETER_MIDI_DIN_TX_GROUPS, groups, ++fake.current_time_us));
    settle_public(app);
    exchange(din, revoked, session_body(session_of(din)), Status::cancelled);
    assert(synthesis.bound_engine(0) == EngineId::subtractive);

    const auto expired = sound_import_body(session_of(usb), synthesis, 0, object_length);
    exchange(usb, {6, 0, Command::import_begin, Target::a}, expired, Status::ok);
    fake.current_time_us += idle_timeout_us + 1;
    settle_public(app);
    exchange(usb, {6, 1, Command::import_chunk, Target::a}, session_body(session_of(usb), chunks.front()),
             Status::sequence);
    exchange(usb, {6, 0, Command::import_begin, Target::a}, expired, Status::sequence);

    constexpr auto mute = SLATE_PARAMETER_OUTPUT_TIMBRE_MUTE;
    assert(slate::KernelStateProbe::handoff(synthesis).set_receive_channel(1, SLATE_MIDI_CHANNEL_1_INDEX + 1));
    const auto& binding = slate_parameters[mute];
    const std::vector<uint8_t> off{2, 4, 0, 0, 0, 0}, on{2, 4, 1, 0, 0, 0};
    send_application_nrpn(app, usb, SLATE_MIDI_CHANNEL_1_INDEX, binding.nrpn_address,
                          1, binding.nrpn_value_bits);
    render_application_audio(app);
    exchange(usb, {7, 0, Command::parameter_read, Target::a}, address(mute), Status::ok,
             read_payload(on));
    exchange(usb, {7, 0, Command::parameter_read, Target::b}, address(mute), Status::ok, read_payload(off));
    auto unmuted = off;
    unmuted.insert(unmuted.begin(), 0);
    exchange(usb, {8, 0, Command::parameter_write, Target::a}, write_body(session_of(usb), binding.nrpn_address, off),
             Status::ok, unmuted);
    assert(!synthesis.timbre_muted(0));

    uint16_t transaction = 9;
    for (const auto parameter : {SLATE_PARAMETER_MOD_ROUTE_08_DEPTH, SLATE_PARAMETER_MOD_SEQUENCE_STEP_16}) {
        const auto& field = slate_parameters[parameter];
        constexpr uint16_t wire = 12631;
        send_application_nrpn(app, usb, SLATE_MIDI_CHANNEL_1_INDEX, field.nrpn_address, wire, field.nrpn_value_bits);
        drain_application_edits(app);
        render_application_audio(app);
        const auto authored = application_nrpn_value(parameter, wire, field.nrpn_value_bits);
        exchange(usb, {transaction++, 0, Command::parameter_read, Target::a}, address(parameter), Status::ok,
                 read_payload(scalar(authored.continuous)));
    }

    auto addresses = address(acid_cutoff);
    const auto unread = address(sub_only);
    addresses.insert(addresses.end(), unread.begin(), unread.end());
    std::vector<uint8_t> values{2};
    const auto acid_value = cutoff(1, acid_cutoff);
    values.insert(values.end(), acid_value.begin(), acid_value.end());
    values.insert(values.end(), {0, 0});
    exchange(usb, {transaction, 0, Command::parameter_read, Target::b}, addresses, Status::ok, values);
    exchange(din, {transaction, 0, Command::parameter_read, Target::b}, addresses, Status::ok, values);
    exchange(usb, {transaction, 0, Command::parameter_read, Target::b}, {}, Status::invalid);
    exchange(usb, {transaction, 0, Command::parameter_read, Target::b}, {addresses.front()}, Status::invalid);
    std::vector<uint8_t> many;
    for (unsigned i = 0; i < parameter_read_max_count; ++i) {
        const auto one = address(acid_cutoff);
        many.insert(many.end(), one.begin(), one.end());
    }
    const auto page = transact_public(app, usb, {transaction, 0, Command::parameter_read, Target::b}, many);
    const size_t entries = page[1 + parameter_read_reply_count_offset];
    assert(page[0] == static_cast<uint8_t>(Status::ok) && entries > 0 && entries < parameter_read_max_count);
    assert(page.size() == 1u + parameter_read_reply_entries_offset + entries * acid_value.size());
    many.insert(many.end(), unread.begin(), unread.end());
    exchange(usb, {transaction, 0, Command::parameter_read, Target::b}, many, Status::invalid);
}

// Sessions, receipts, guards and the USB-only editor scalars, over both USB cables and DIN.
SLATE_TEST(public_sessions_guards_and_editor_scalars) {
    SynthesisRuntime synthesis{};
    TestApplication app{synthesis};
    assert(app.initialize());
    fake.current_time_us += 4000000;
    Access::service_preset(app);
    assert(!Access::startup_active(app));
    const auto din = SLATE_MIDI_DIN, usb = SLATE_MIDI_USB;
    constexpr uint8_t editor_cable = SLATE_MIDI_USB_CABLE_EDITOR;
    const auto status = [](const std::vector<uint8_t>& reply) { return static_cast<Status>(reply.at(0)); };
    const auto continuous = [](float value) {
        std::vector<uint8_t> encoded{1, 4, 0, 0, 0, 0};
        std::memcpy(encoded.data() + 2, &value, sizeof(value));
        return encoded;
    };
    const auto discrete_scalar = [](int32_t value) {
        return std::vector<uint8_t>{2, 4, static_cast<uint8_t>(value), static_cast<uint8_t>(value >> 8),
                                    static_cast<uint8_t>(value >> 16), static_cast<uint8_t>(value >> 24)};
    };
    // codec, length and value as the generated scalar codec encodes a discrete or enum setting.
    const auto setting = [](uint32_t parameter, int32_t value) {
        slate_parameter_value encoded{};
        encoded.discrete = value;
        const auto codec = preset::scalar_codec(slate_parameters[parameter].type);
        uint8_t bytes[SLATE_PARAMETER_MIDI_PUBLIC_SCALAR_MAX_BYTES]{};
        const auto size = preset::encode_scalar(parameter, codec, encoded, bytes);
        std::vector<uint8_t> scalar{static_cast<uint8_t>(codec), size};
        scalar.insert(scalar.end(), bytes, bytes + size);
        return scalar;
    };
    const auto address = [](uint16_t value) {
        return std::vector<uint8_t>{static_cast<uint8_t>(value), static_cast<uint8_t>(value >> 8)};
    };
    const auto live = [&](uint16_t transaction) {
        const auto reply = transact_public(app, usb, {transaction, 0, Command::live_status, Target::device}, {}, 275,
                                           editor_cable, true);
        assert(status(reply) == Status::ok && reply.size() == live_status_reply_bytes + 1u);
        return std::vector<uint8_t>(reply.begin() + 1, reply.end());
    };
    const auto timbre_field = [](const std::vector<uint8_t>& status_body, uint8_t timbre, uint16_t field) {
        return le32(status_body.data() + live_status_reply_timbre_offset + timbre * live_status_timbre_bytes + field);
    };

    // Cable 1 is its own session; its replies carry cable 1 and cable 0 stays silent.
    const auto musical = public_session(app, usb);
    auto session = public_session(app, usb, editor_cable);
    assert(session != musical && !fake.usb_output.empty());
    for (size_t packet = 0; packet < fake.usb_output.size(); packet += 4) assert((fake.usb_output[packet] >> 4) == editor_cable);
    assert(std::memcmp(transact_public(app, usb, {1, 0, Command::identify, Target::device}, {}, 275, editor_cable, true)
                           .data() + 1 + identify_reply_catalog_sha256_offset,
                       slate::editor_catalog::sha256, sizeof(slate::editor_catalog::sha256)) == 0);

    // Reads reuse correlation IDs beyond the 14-bit range and never consume the mutation sequence.
    const auto tempo = static_cast<uint16_t>(SLATE_PARAMETER_TRANSPORT_INTERNAL_TEMPO_NRPN_ADDRESS);
    constexpr uint32_t reads = 16383u + 16u;
    for (uint32_t read = 0; read < reads; ++read) {
        const auto reply = transact_public(app, usb, {static_cast<uint16_t>(1u + read % 16383u), 0,
                                                     Command::parameter_read, Target::shared}, address(tempo), 24,
                                           editor_cable, true);
        assert(status(reply) == Status::ok);
    }
    const Message tempo_write{1, 0, Command::parameter_write, Target::shared};
    const auto tempo_body = write_body(session, tempo, discrete_scalar(130));
    assert((transact_public(app, usb, tempo_write, tempo_body, 275, editor_cable, true) ==
            std::vector<uint8_t>{0, 0, 2, 4, 130, 0, 0, 0}));
    // A retransmitted write returns its receipt without publishing again.
    assert((transact_public(app, usb, tempo_write, tempo_body, 275, editor_cable, true) ==
            std::vector<uint8_t>{0, 0, 2, 4, 130, 0, 0, 0}));

    // Renewal rotates only on the current generation, replays idempotently and restarts the mutation sequence.
    const Message renew{2, 0, Command::session_renew, Target::device};
    auto renewed = transact_public(app, usb, renew, session_body(session), 275, editor_cable, true);
    assert(status(renewed) == Status::ok && renewed.size() == session_renew_reply_bytes + 1u);
    const auto next = le32(renewed.data() + 1);
    assert(next != 0 && next != session);
    assert(transact_public(app, usb, renew, session_body(session), 275, editor_cable, true) == renewed);
    assert(status(transact_public(app, usb, {3, 0, Command::session_renew, Target::device}, session_body(session), 275,
                                  editor_cable, true)) == Status::rejected);
    assert(status(transact_public(app, usb, {4, 0, Command::parameter_write, Target::shared},
                                  write_body(session, tempo, discrete_scalar(131)), 275, editor_cable, true)) ==
           Status::sequence);
    assert(public_session(app, usb, editor_cable) == next);
    session = next;
    assert(status(transact_public(app, usb, {1, 0, Command::parameter_write, Target::shared},
                                  write_body(session, tempo, discrete_scalar(131)), 275, editor_cable, true)) == Status::ok);
    assert(status(transact_public(app, din, {5, 0, Command::session_renew, Target::device},
                                  session_body(public_session(app, din)))) == Status::unsupported);

    // Generation rollover past 0xFFFFFFFF and zero-input fallback produce distinct nonzero tokens.
    const auto rolled_token = slate::public_sysex::next_token(275u, UINT32_MAX);
    assert(rolled_token != 0 && rolled_token != session);
    const auto fallback_token = slate::public_sysex::next_token(fake.current_time_us, fake.current_time_us - 0x9E3779B9u);
    assert(fallback_token == 0x9E3779B9u);
    const auto wrapped = transact_public(app, usb, {2, 0, Command::session_renew, Target::device},
                                         session_body(session), 275, editor_cable, true);
    assert(status(wrapped) == Status::ok && wrapped.size() == session_renew_reply_bytes + 1u);
    const auto rolled = le32(wrapped.data() + 1);
    assert(rolled != 0 && rolled != session);
    assert(status(transact_public(app, usb, {3, 0, Command::parameter_write, Target::shared},
                                  write_body(session, tempo, discrete_scalar(132)), 275, editor_cable, true)) ==
           Status::sequence);
    session = rolled;
    const auto fallback_reply = transact_public(app, usb, {1, 0, Command::session_renew, Target::device},
                                                session_body(session), 275, editor_cable, true);
    assert(status(fallback_reply) == Status::ok);
    const auto fallback_session = le32(fallback_reply.data() + 1);
    assert(fallback_session != 0 && fallback_session != session);
    session = fallback_session;

    // sound_incarnation follows whole-sound replacement only; sound_revision follows every publication.
    const auto before = live(6);
    const auto incarnation = timbre_field(before, 0, live_status_timbre_sound_incarnation_offset);
    const auto revision = timbre_field(before, 0, live_status_timbre_sound_revision_offset);
    assert(incarnation == synthesis.sound_incarnation(0) &&
           le32(before.data() + live_status_header_session_generation_offset) == session);
    constexpr auto cutoff = SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF;
    const auto cutoff_address = slate_parameters[cutoff].nrpn_address;
    const auto cutoff_value = continuous(slate_parameters[cutoff].minimum);
    auto written = cutoff_value;
    written.insert(written.begin(), 0);
    assert(transact_public(app, usb, {2, 0, Command::parameter_write, Target::a},
                           write_body(session, cutoff_address, cutoff_value, incarnation), 275, editor_cable, true) ==
           (std::vector<uint8_t>{0, 0, 1, 4, cutoff_value[2], cutoff_value[3], cutoff_value[4], cutoff_value[5]}));
    const auto after_edit = live(7);
    assert(timbre_field(after_edit, 0, live_status_timbre_sound_incarnation_offset) == incarnation &&
           timbre_field(after_edit, 0, live_status_timbre_sound_revision_offset) != revision);

    // A coupled Utility edit publishes both fields in one round trip and reports the companion change.
    constexpr auto base = SLATE_PARAMETER_FILTER_UTILITY_BASE;
    const auto base_value = continuous(slate_parameters[base].maximum);
    const auto coupled = transact_public(app, usb, {3, 0, Command::parameter_write, Target::a},
                                         write_body(session, slate_parameters[base].nrpn_address, base_value,
                                                    incarnation), 275, editor_cable, true);
    assert(status(coupled) == Status::ok && coupled.size() == parameter_write_reply_value_offset + 1u + 4u &&
           coupled[1 + parameter_write_reply_flags_offset] == parameter_write_reply_coupled_changed_mask);

    // An engine switch replaces the sound: interactive guards fail, unguarded automation continues.
    assert(select_engine(synthesis, 0, discrete(engine_choice(EngineId::acid)), true) ==
           ControlStageStatus::staged);
    render_application_audio(app);
    const auto switched = live(8);
    const auto replaced = timbre_field(switched, 0, live_status_timbre_sound_incarnation_offset);
    assert(replaced != incarnation && switched[live_status_reply_timbre_offset + live_status_timbre_active_engine_offset] ==
           static_cast<uint8_t>(EngineId::acid));
    assert(status(transact_public(app, usb, {4, 0, Command::parameter_write, Target::a},
                                  write_body(session, cutoff_address, cutoff_value, incarnation), 275, editor_cable, true)) ==
           Status::rejected);
    const auto saw = SLATE_PARAMETER_ENGINE_SUB_OSC_SAW_LEVEL;
    assert(status(transact_public(app, usb, {5, 0, Command::parameter_write, Target::a},
                                  write_body(session, slate_parameters[saw].nrpn_address, continuous(.5f), replaced),
                                  275, editor_cable)) == Status::unsupported);
    assert((transact_public(app, usb, {6, 0, Command::parameter_write, Target::a},
                            write_body(session, slate_parameters[saw].nrpn_address, continuous(.5f)), 275,
                            editor_cable, true) == std::vector<uint8_t>{0, 0, 1, 0}));
    assert(transact_public(app, usb, {7, 0, Command::parameter_write, Target::a},
                           write_body(session, cutoff_address, cutoff_value), 275, editor_cable, true) ==
           (std::vector<uint8_t>{0, 0, 1, 4, cutoff_value[2], cutoff_value[3], cutoff_value[4], cutoff_value[5]}));

    // The editor scalar band is USB-only, scoped and guarded by the configuration revision; NRPN cannot reach it.
    uint32_t parameter = 0;
    uint16_t index = 0;
    assert(!slate_parameter_nrpn_binding(public_scalar_first, &parameter, &index));
    const auto output_mode = address(static_cast<uint16_t>(public_scalar_first));
    auto unreadable = read_payload({0, 0});
    unreadable.insert(unreadable.begin(), static_cast<uint8_t>(Status::ok));
    assert(transact_public(app, din, {9, 0, Command::parameter_read, Target::device}, output_mode) == unreadable);
    assert(transact_public(app, usb, {9, 0, Command::parameter_read, Target::a}, output_mode, 275,
                           editor_cable, true) == unreadable);
    auto mix = read_payload(setting(SLATE_PARAMETER_OUTPUT_MODE, SLATE_PARAMETER_OUTPUT_MODE_MIX));
    mix.insert(mix.begin(), static_cast<uint8_t>(Status::ok));
    assert(transact_public(app, usb, {9, 0, Command::parameter_read, Target::device}, output_mode, 275,
                           editor_cable, true) == mix);
    const auto split = setting(SLATE_PARAMETER_OUTPUT_MODE, SLATE_PARAMETER_OUTPUT_MODE_SPLIT);
    auto split_reply = split;
    split_reply.insert(split_reply.begin(), {static_cast<uint8_t>(Status::ok), 0});
    const auto config = le32(live(10).data() + live_status_header_config_revision_offset);
    assert(status(transact_public(app, usb, {8, 0, Command::parameter_write, Target::device},
                                  write_body(session, public_scalar_first, split, config + 1u), 275, editor_cable, true)) ==
           Status::rejected);
    assert(transact_public(app, usb, {9, 0, Command::parameter_write, Target::device},
                           write_body(session, public_scalar_first, split, config), 275, editor_cable, true) ==
           split_reply);
    assert(synthesis.output_split() &&
           le32(live(11).data() + live_status_header_config_revision_offset) == config + 1u);
    const auto scalar_address = [](uint32_t parameter) {
        for (const auto& entry : slate::editor_catalog::scalars)
            if (entry.parameter == parameter) return entry.address;
        assert(false && "missing public editor scalar");
        return uint16_t{0};
    };
    const auto receive_channel = address(scalar_address(SLATE_PARAMETER_MIDI_RECEIVE_CHANNEL));
    assert(status(transact_public(app, usb, {12, 0, Command::parameter_read, Target::b}, receive_channel, 275,
                                  editor_cable, true)) == Status::ok);
    const auto pattern_receive_address = scalar_address(SLATE_PARAMETER_MIDI_PATTERN_RECEIVE);
    assert(status(transact_public(app, usb, {90, 0, Command::parameter_write, Target::a},
                                  write_body(session, pattern_receive_address,
                                             setting(SLATE_PARAMETER_MIDI_PATTERN_RECEIVE, 1)), 275,
                                  editor_cable, true)) == Status::ok);
    slate_parameter_value pattern_receive{};
    assert(app.read_config_setting(0, SLATE_PARAMETER_MIDI_PATTERN_RECEIVE, pattern_receive) && pattern_receive.discrete == 1);
    assert(app.read_config_setting(1, SLATE_PARAMETER_MIDI_PATTERN_RECEIVE, pattern_receive) && pattern_receive.discrete == 0);
    assert(transact_public(app, usb, {91, 0, Command::parameter_read, Target::device},
                           address(pattern_receive_address), 275, editor_cable, true) == unreadable);
    assert(transact_public(app, usb, {12, 0, Command::parameter_read, Target::a},
                           address(static_cast<uint16_t>(public_scalar_first + slate::editor_catalog::scalar_count)),
                           275, editor_cable, true) == unreadable);

    // Turning USB receive off over SysEx silences both cables until the panel restores it.
    const auto usb_rx = scalar_address(SLATE_PARAMETER_MIDI_USB_RX);
    fake.usb_output.clear();
    feed_public_wire(app, usb, public_request({92, 0, Command::parameter_write, Target::device},
                                              write_body(session, usb_rx, setting(SLATE_PARAMETER_MIDI_USB_RX, 0))), editor_cable);
    settle_public(app);
    assert(fake.usb_output.empty());
    feed_public_wire(app, usb, public_request({93, 0, Command::identify, Target::device}, {}), editor_cable);
    settle_public(app);
    assert(fake.usb_output.empty());
    slate_parameter_value enabled{};
    enabled.discrete = 1;
    assert(app.set_config_setting(0, SLATE_PARAMETER_MIDI_USB_RX, enabled, ++fake.current_time_us));
    settle_public(app, 4, true);  // the audio handoff acknowledges the receive recovery
    assert(public_session(app, usb, editor_cable) != 0 && public_session(app, usb) != 0);
}

SLATE_TEST(public_euclidean_step_velocity_nrpn_and_readback) {
    SynthesisRuntime synthesis{};
    TestApplication app{synthesis};
    assert(app.initialize());
    fake.current_time_us += 4000000;
    Access::service_preset(app);
    assert(!Access::startup_active(app));
    const auto usb = SLATE_MIDI_USB;
    constexpr uint8_t editor_cable = SLATE_MIDI_USB_CABLE_EDITOR;
    const auto status = [](const std::vector<uint8_t>& reply) { return static_cast<Status>(reply.at(0)); };
    const auto address = [](uint16_t value) {
        return std::vector<uint8_t>{static_cast<uint8_t>(value), static_cast<uint8_t>(value >> 8)};
    };
    const auto scalar = [](int32_t value) {
        slate_parameter_value encoded{};
        encoded.discrete = value;
        const auto codec = preset::scalar_codec(slate_parameters[SLATE_PARAMETER_EUCLIDEAN_STEP_VELOCITY].type);
        uint8_t bytes[SLATE_PARAMETER_MIDI_PUBLIC_SCALAR_MAX_BYTES]{};
        const auto size = preset::encode_scalar(SLATE_PARAMETER_EUCLIDEAN_STEP_VELOCITY, codec, encoded, bytes);
        std::vector<uint8_t> result{static_cast<uint8_t>(codec), size};
        result.insert(result.end(), bytes, bytes + size);
        return result;
    };
    constexpr uint16_t index = 40;
    const auto parameter_address = application_nrpn_address(SLATE_PARAMETER_EUCLIDEAN_STEP_VELOCITY, index);
    assert(slate::KernelStateProbe::handoff(synthesis).set_receive_channel(1, SLATE_MIDI_CHANNEL_1_INDEX));

    // An NRPN indexed write reaches both timbres on the shared receive channel.
    constexpr uint16_t wire = 117;
    const auto expected = application_nrpn_value(SLATE_PARAMETER_EUCLIDEAN_STEP_VELOCITY, wire,
                                                 SLATE_PARAMETER_MIDI_COARSE_VALUE_BITS);
    send_application_nrpn(app, SLATE_MIDI_DIN, SLATE_MIDI_CHANNEL_1_INDEX, parameter_address, wire,
                          SLATE_PARAMETER_MIDI_COARSE_VALUE_BITS);
    render_application_audio(app);
    EuclideanSettings a_settings{}, b_settings{};
    assert(synthesis.sequencer().euclidean_settings(0, a_settings) &&
           synthesis.sequencer().euclidean_settings(1, b_settings));
    assert(a_settings.velocities[index] == expected.discrete && b_settings.velocities[index] == expected.discrete);

    // Public editor indexed readback returns the generated scalar for each timbre.
    for (const auto target : {Target::a, Target::b}) {
        const auto reply = transact_public(app, usb, {1, 0, Command::parameter_read, target},
            address(parameter_address), 275, editor_cable, true);
        constexpr size_t record = 1u + parameter_read_reply_entries_offset;
        assert(status(reply) == Status::ok &&
               reply.size() == record + scalar_record_value_offset + sizeof(uint32_t));
        slate_parameter_value value{};
        assert(preset::decode_scalar(SLATE_PARAMETER_EUCLIDEAN_STEP_VELOCITY,
            static_cast<preset::ScalarCodec>(reply[record + scalar_record_codec_offset]),
            reply.data() + record + scalar_record_value_offset,
            reply[record + scalar_record_length_offset], value));
        assert(value.discrete == expected.discrete);
    }

    // A public editor indexed write edits one timbre and answers with the stored value.
    const auto session = public_session(app, usb, editor_cable);
    constexpr int32_t target_value = 57;
    const auto written = transact_public(app, usb, {2, 0, Command::parameter_write, Target::b},
        write_body(session, parameter_address, scalar(target_value)), 275, editor_cable, true);
    assert(status(written) == Status::ok &&
           written.size() == 1u + parameter_write_reply_value_offset + sizeof(uint32_t));
    slate_parameter_value written_reply{};
    assert(synthesis.sequencer().euclidean_settings(0, a_settings) &&
           synthesis.sequencer().euclidean_settings(1, b_settings));
    assert(a_settings.velocities[index] == expected.discrete && b_settings.velocities[index] == target_value);
    const auto reread = transact_public(app, usb, {3, 0, Command::parameter_read, Target::b},
        address(parameter_address), 275, editor_cable, true);
    assert(status(reread) == Status::ok);
    constexpr size_t record = 1u + parameter_read_reply_entries_offset;
    assert(preset::decode_scalar(SLATE_PARAMETER_EUCLIDEAN_STEP_VELOCITY,
        static_cast<preset::ScalarCodec>(reread[record + scalar_record_codec_offset]),
        reread.data() + record + scalar_record_value_offset,
        reread[record + scalar_record_length_offset], written_reply));
    assert(written_reply.discrete == target_value);
}

SLATE_TEST(public_assets_and_sequencer_actions) {
    using namespace wavetable_format;
    const auto status = [](const std::vector<uint8_t>& reply) { return static_cast<Status>(reply.at(0)); };
    const auto continuous = [](float value) {
        std::vector<uint8_t> encoded{1, 4, 0, 0, 0, 0};
        std::memcpy(encoded.data() + 2, &value, sizeof(value));
        return encoded;
    };
    const auto seq_body = [](uint32_t session, SequencerAction action, uint8_t timbre, uint8_t index,
                             uint32_t expected_identity) {
        std::vector<uint8_t> body(sequencer_action_request_bytes, 0);
        for (uint8_t i = 0; i < 4; ++i) {
            body[sequencer_action_request_session_generation_offset + i] = static_cast<uint8_t>(session >> (8 * i));
            body[sequencer_action_request_expected_phrase_identity_offset + i] =
                static_cast<uint8_t>(expected_identity >> (8 * i));
        }
        body[sequencer_action_request_action_offset] = static_cast<uint8_t>(action);
        body[sequencer_action_request_timbre_offset] = timbre;
        body[sequencer_action_request_index_offset] = index;
        return body;
    };
    const auto din = SLATE_MIDI_DIN, usb = SLATE_MIDI_USB;
    constexpr uint8_t editor_cable = SLATE_MIDI_USB_CABLE_EDITOR;

    // Local Program recall invalidates guarded interactive parameter_write while unguarded continues.
    {
        LivePresetFixture fixture;
        auto& app = fixture.app;
        auto& disk = fixture.disk;
        const auto session = public_session(app, usb, editor_cable);
        const auto before_live = transact_public(app, usb, {1, 0, Command::live_status, Target::device}, {}, 275,
                                                 editor_cable, true);
        const auto incarnation = le32(before_live.data() + 1 + live_status_reply_timbre_offset +
                                      live_status_timbre_sound_incarnation_offset);
        assert(app.save_preset(preset::Kind::program, 0, {0, 1}) == FatStatus::pending);
        for (int step = 0; step < 5000 && app.musical_preset_status() == FatStatus::pending; ++step) {
            fake.current_time_us += 100;
            Access::preset_step(app, disk);
        }
        assert(app.musical_preset_status() == FatStatus::saved);
        assert(app.recall_musical_preset(preset::Kind::program, 0, {0, 1}, fake.current_time_us, true) == FatStatus::pending);
        for (int step = 0; step < 5000 && app.musical_preset_status() == FatStatus::pending; ++step) {
            fake.current_time_us += 100;
            Access::preset_step(app, disk);
            render_application_audio(app);
        }
        assert(app.musical_preset_status() == FatStatus::loaded);
        const auto after_live = transact_public(app, usb, {2, 0, Command::live_status, Target::device}, {}, 275,
                                                editor_cable, true);
        const auto recalled_incarnation = le32(after_live.data() + 1 + live_status_reply_timbre_offset +
                                               live_status_timbre_sound_incarnation_offset);
        assert(recalled_incarnation != incarnation);
        constexpr auto cutoff = SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF;
        const auto cutoff_addr = slate_parameters[cutoff].nrpn_address;
        const auto cutoff_val = continuous(slate_parameters[cutoff].minimum);
        assert(status(transact_public(app, usb, {1, 0, Command::parameter_write, Target::a},
                                      write_body(session, cutoff_addr, cutoff_val, incarnation), 275, editor_cable,
                                      true)) == Status::rejected);
        assert(status(transact_public(app, usb, {2, 0, Command::parameter_write, Target::a},
                                      write_body(session, cutoff_addr, cutoff_val, 0), 275, editor_cable, true)) ==
               Status::ok);
    }

    // Extended sequencer_action (capture, empty-phrase finish/cancel, transport, note_rearm).
    {
        reset_fixture();
        SynthesisRuntime synthesis{};
        TestApplication app{synthesis};
        assert(app.initialize());
        fake.current_time_us += 4000000;
        Access::service_preset(app);
        assert(!Access::startup_active(app));
        auto& handoff = slate::KernelStateProbe::handoff(synthesis);
        const auto session = public_session(app, usb, editor_cable);
        const auto din_session = public_session(app, din);
        const auto live = [&](uint16_t tx) {
            const auto reply = transact_public(app, usb, {tx, 0, Command::live_status, Target::device}, {}, 275,
                                               editor_cable, true);
            assert(status(reply) == Status::ok && reply.size() == 1u + live_status_reply_bytes);
            return std::vector<uint8_t>(reply.begin() + 1, reply.end());
        };

        // Put timbre 0 into LINEAR mode.
        slate_parameter_value mode{};
        mode.discrete = SLATE_PARAMETER_LINEAR_MODE_LINEAR;
        assert(handoff.set_linear_setting(0, SLATE_PARAMETER_LINEAR_MODE, mode));

        // USB-only sequencer actions rejected over DIN.
        assert(status(transact_public(app, din, {1, 0, Command::sequencer_action, Target::shared},
                                      seq_body(din_session, SequencerAction::capture_arm, 0, 0, 0))) ==
               Status::unsupported);
        assert(status(transact_public(app, din, {2, 0, Command::sequencer_action, Target::shared},
                                      seq_body(din_session, SequencerAction::transport_start, capture_owner_none, 0, 0))) ==
               Status::unsupported);
        assert(status(transact_public(app, din, {3, 0, Command::sequencer_action, Target::shared},
                                      seq_body(din_session, SequencerAction::note_rearm, 0, 0, 0))) ==
               Status::unsupported);

        // Capture arm -> empty-phrase finish rejected (stays armed) -> cancel clears capture.
        uint16_t tx = 1;
        assert(status(transact_public(app, usb, {tx++, 0, Command::sequencer_action, Target::shared},
                                      seq_body(session, SequencerAction::capture_arm, 0, 0, 0), 275, editor_cable,
                                      true)) == Status::ok);
        auto snap = live(10);
        assert(snap[live_status_header_capture_owner_offset] == 0 &&
               snap[live_status_header_capture_flags_offset] == live_status_capture_armed_mask &&
               snap[live_status_header_capture_length_offset] == 0);
        assert(status(transact_public(app, usb, {tx++, 0, Command::sequencer_action, Target::shared},
                                      seq_body(session, SequencerAction::capture_finish, 0, 0, 0), 275, editor_cable,
                                      true)) == Status::rejected);
        snap = live(11);
        assert(snap[live_status_header_capture_owner_offset] == 0 &&
               (snap[live_status_header_capture_flags_offset] & live_status_capture_armed_mask) != 0);
        assert(status(transact_public(app, usb, {tx++, 0, Command::sequencer_action, Target::shared},
                                      seq_body(session, SequencerAction::capture_cancel, 0, 0, 0), 275, editor_cable,
                                      true)) == Status::ok);
        snap = live(12);
        assert(snap[live_status_header_capture_owner_offset] == capture_owner_none &&
               snap[live_status_header_capture_flags_offset] == 0 &&
               snap[live_status_header_capture_length_offset] == 0);

        // Arm -> rest -> tie -> finish creates a 2-step phrase and advances phrase_identity.
        const auto id_before = handoff.sequencer().phrase_identity(0);
        assert(status(transact_public(app, usb, {tx++, 0, Command::sequencer_action, Target::shared},
                                      seq_body(session, SequencerAction::capture_arm, 0, 0, id_before), 275,
                                      editor_cable, true)) == Status::ok);
        assert(status(transact_public(app, usb, {tx++, 0, Command::sequencer_action, Target::shared},
                                      seq_body(session, SequencerAction::capture_rest, 0, 0, id_before), 275,
                                      editor_cable, true)) == Status::ok);
        assert(status(transact_public(app, usb, {tx++, 0, Command::sequencer_action, Target::shared},
                                      seq_body(session, SequencerAction::capture_tie, 0, 0, id_before), 275,
                                      editor_cable, true)) == Status::ok);
        snap = live(13);
        assert(snap[live_status_header_capture_length_offset] == 2);
        const auto finished = transact_public(app, usb, {tx++, 0, Command::sequencer_action, Target::shared},
                                              seq_body(session, SequencerAction::capture_finish, 0, 0, id_before), 275,
                                              editor_cable, true);
        assert(status(finished) == Status::ok && finished.size() == 1u + sequencer_action_reply_bytes &&
               le32(finished.data() + 1) != id_before && handoff.sequencer().accepted_phrase(0)->length == 2);

        // Transport start/stop/continue and note_rearm.
        assert(status(transact_public(app, usb, {tx++, 0, Command::sequencer_action, Target::shared},
                                      seq_body(session, SequencerAction::transport_start, capture_owner_none, 0, 0),
                                      275, editor_cable, true)) == Status::ok);
        assert(handoff.transport().running() && live(14)[live_status_header_transport_state_offset] ==
               static_cast<uint8_t>(TransportState::playing));
        assert(status(transact_public(app, usb, {tx++, 0, Command::sequencer_action, Target::shared},
                                      seq_body(session, SequencerAction::transport_stop, capture_owner_none, 0, 0),
                                      275, editor_cable, true)) == Status::ok);
        assert(!handoff.transport().running() && live(15)[live_status_header_transport_state_offset] ==
               static_cast<uint8_t>(TransportState::stopped));
        assert(status(transact_public(app, usb, {tx++, 0, Command::sequencer_action, Target::shared},
                                      seq_body(session, SequencerAction::transport_continue, capture_owner_none, 0, 0),
                                      275, editor_cable, true)) == Status::ok);
        assert(handoff.transport().running());
        assert(status(transact_public(app, usb, {tx++, 0, Command::sequencer_action, Target::shared},
                                      seq_body(session, SequencerAction::transport_stop, capture_owner_none, 0, 0),
                                      275, editor_cable, true)) == Status::ok);
        // note_rearm rejected in CLOCK trigger mode, accepted in NOTE trigger mode.
        assert(status(transact_public(app, usb, {tx++, 0, Command::sequencer_action, Target::shared},
                                      seq_body(session, SequencerAction::note_rearm, 0, 0, 0), 275, editor_cable,
                                      true)) == Status::rejected);
        slate_parameter_value trigger{};
        trigger.discrete = SLATE_PARAMETER_SEQUENCER_TRIGGER_NOTE;
        assert(handoff.set_linear_setting(0, SLATE_PARAMETER_SEQUENCER_TRIGGER, trigger));
        assert(status(transact_public(app, usb, {tx++, 0, Command::sequencer_action, Target::shared},
                                      seq_body(session, SequencerAction::note_rearm, 0, 0, 0), 275, editor_cable,
                                      true)) == Status::ok);
    }
}

SLATE_TEST(public_library_catalog_audition_and_confirmations) {
    LivePresetFixture fixture;
    auto& app = fixture.app;
    auto& synthesis = fixture.synthesis;
    auto& handoff = slate::KernelStateProbe::handoff(synthesis);
    auto& disk = fixture.disk;
    disk.install(Kind::acid_pattern, 1, {}, true);
    disk.install(Kind::acid_pattern, 2, {}, true);
    disk.install_project(1, {}, true);
    const auto din = SLATE_MIDI_DIN, usb = SLATE_MIDI_USB;
    constexpr uint8_t cable = SLATE_MIDI_USB_CABLE_EDITOR;
    const auto status_of = [](const std::vector<uint8_t>& r) { return static_cast<Status>(r.at(0)); };
    const auto append_le32 = [](std::vector<uint8_t>& b, uint32_t v) {
        for (uint8_t i = 0; i < 4; ++i, v >>= 8) b.push_back(static_cast<uint8_t>(v));
    };
    const auto append_name = [](std::vector<uint8_t>& b, const char* s, uint8_t width) {
        const size_t n = std::strlen(s);
        assert(n <= width);
        for (uint8_t i = 0; i < width; ++i) b.push_back(i < n ? static_cast<uint8_t>(s[i]) : 0u);
    };
    const auto step_all = [&] {
        fake.current_time_us += 100;
        Access::preset_step(app, disk);
        Access::refill_audio(app);
        Access::service_midi_input(app);
        Access::service_public(app);
        Access::service_tx(app);
        if (fake.audio_output_state == SLATE_AUDIO_RUNNING) render_application_audio(app);
    };
    const auto send_once = [&](slate_midi_port port, Message msg, const std::vector<uint8_t>& body,
                               uint8_t use_cable = SLATE_MIDI_USB_CABLE_EDITOR) {
        fake.din_output.clear();
        fake.usb_output.clear();
        feed_public_wire(app, port, public_request(msg, body), use_cable);
        for (int i = 0; i < 400; ++i) {
            step_all();
            const auto wire = response(port);
            if (!wire.empty() && wire.back() == 0xf7) break;
        }
        return decode_public_reply(port);
    };
    const auto poll_op = [&](Message msg, const std::vector<uint8_t>& body) {
        for (int attempt = 0; attempt < 2000; ++attempt) {
            const auto reply = send_once(usb, msg, body);
            if (status_of(reply) != Status::busy) return reply;
            for (int k = 0; k < 20; ++k) step_all();
        }
        assert(false && "public op timed out");
        return std::vector<uint8_t>{};
    };
    const auto live = [&](uint16_t tx) {
        const auto r = send_once(usb, {tx, 0, Command::live_status, Target::device}, {});
        assert(status_of(r) == Status::ok && r.size() == 1u + live_status_reply_bytes);
        return std::vector<uint8_t>(r.begin() + 1, r.end());
    };
    const auto sound_guard_of = [&](uint8_t timbre, uint16_t tx) {
        const auto s = live(tx);
        const auto base = live_status_reply_timbre_offset + timbre * live_status_timbre_bytes;
        return std::make_pair(le32(s.data() + base + live_status_timbre_sound_incarnation_offset),
                              le32(s.data() + base + live_status_timbre_sound_revision_offset));
    };
    const auto sound_name_of = [&](uint8_t timbre, uint16_t tx) {
        const auto s = live(tx);
        const auto base = live_status_reply_timbre_offset + timbre * live_status_timbre_bytes +
                          live_status_timbre_sound_name_offset;
        std::string name;
        for (uint8_t i = 0; i < preset::program_name_bytes && s[base + i] != 0; ++i)
            name.push_back(static_cast<char>(s[base + i]));
        return name;
    };
    const auto confirm_body = [&](uint32_t sess, uint32_t token, ConfirmDecision decision) {
        std::vector<uint8_t> b;
        append_le32(b, sess);
        append_le32(b, token);
        b.push_back(static_cast<uint8_t>(decision));
        return b;
    };
    const auto prog_body = [&](uint32_t sess, ProgramAction act, uint8_t proj, uint32_t epoch, uint8_t slot,
                               uint32_t inc, uint32_t rev, const char* name = nullptr, uint8_t bank = 0) {
        std::vector<uint8_t> b;
        append_le32(b, sess);
        b.push_back(library_program_kind);
        b.push_back(static_cast<uint8_t>(act));
        b.push_back(proj);
        append_le32(b, epoch);
        b.push_back(bank);
        b.push_back(slot);
        append_le32(b, inc);
        append_le32(b, rev);
        if (name != nullptr) append_name(b, name, preset::program_name_bytes);
        return b;
    };
    const auto proj_body = [&](uint32_t sess, ProjectAction act, uint8_t proj, uint32_t epoch, uint8_t target_proj) {
        std::vector<uint8_t> b;
        append_le32(b, sess);
        b.push_back(library_project_kind);
        b.push_back(static_cast<uint8_t>(act));
        b.push_back(proj);
        append_le32(b, epoch);
        b.push_back(target_proj);
        return b;
    };
    const auto pat_body = [&](uint32_t sess, Kind kind, LibraryPatternAction act, uint8_t proj, uint32_t epoch,
                              uint8_t timbre, PatternRevision rev, uint8_t slot = 0, const char* name = nullptr,
                              uint8_t bank = 0) {
        std::vector<uint8_t> b;
        append_le32(b, sess);
        b.push_back(static_cast<uint8_t>(kind));
        b.push_back(static_cast<uint8_t>(act));
        b.push_back(proj);
        append_le32(b, epoch);
        b.push_back(static_cast<uint8_t>(kind));
        b.push_back(timbre);
        b.push_back(static_cast<uint8_t>(rev.slot + 1u));
        append_le32(b, rev.incarnation);
        append_le32(b, rev.revision);
        if (slot != 0) {
            b.push_back(bank);
            b.push_back(slot);
        }
        if (name != nullptr) append_name(b, name, acid_pattern_name_capacity);
        return b;
    };
    const auto cat_body = [&](uint8_t kind, uint8_t start, uint8_t count, uint8_t proj, uint32_t epoch,
                              uint8_t bank = 0) {
        std::vector<uint8_t> b{kind, bank, start, count, proj};
        append_le32(b, epoch);
        return b;
    };
    const auto continuous = [](float value) {
        std::vector<uint8_t> encoded{1, 4, 0, 0, 0, 0};
        std::memcpy(encoded.data() + 2, &value, sizeof(value));
        return encoded;
    };
    const auto enum_scalar = [](uint32_t parameter, int32_t value) {
        slate_parameter_value encoded{};
        encoded.discrete = value;
        const auto codec = preset::scalar_codec(slate_parameters[parameter].type);
        uint8_t bytes[SLATE_PARAMETER_MIDI_PUBLIC_SCALAR_MAX_BYTES]{};
        const auto size = preset::encode_scalar(parameter, codec, encoded, bytes);
        std::vector<uint8_t> scalar{static_cast<uint8_t>(codec), size};
        scalar.insert(scalar.end(), bytes, bytes + size);
        return scalar;
    };

    auto session = public_session(app, usb, cable);
    const auto din_session = public_session(app, din);
    const auto epoch = le32(live(1).data() + live_status_header_media_epoch_offset);
    assert(epoch != 0);
    uint16_t tx = 1;

    // 1. Program SAVE (20 B name + sound_names_ update), overwrite confirmation, RENAME, catalog_list (no audition), LOAD.
    auto [inc0, rev0] = sound_guard_of(0, 2);
    assert(status_of(poll_op({tx++, 0, Command::library_action, Target::a},
                             prog_body(session, ProgramAction::save, 0, epoch, 1, inc0, rev0, "TwentyCharacterProg1"))) ==
           Status::ok);
    assert(sound_name_of(0, 3) == "TwentyCharacterProg1");

    // Save again onto occupied slot 1 -> overwrite_slot confirmation -> confirm_decision(confirm).
    std::tie(inc0, rev0) = sound_guard_of(0, 4);
    const auto overwrite = poll_op({tx++, 0, Command::library_action, Target::a},
                                   prog_body(session, ProgramAction::save, 0, epoch, 1, inc0, rev0, "UpdatedProgSlotOne01"));
    assert(status_of(overwrite) == Status::confirm && overwrite.size() == 1u + confirm_bytes &&
           overwrite[1 + confirm_reason_offset] == static_cast<uint8_t>(ConfirmReason::overwrite_slot) &&
           overwrite[1 + confirm_slot_or_project_offset] == 1);
    const auto overwrite_token = le32(overwrite.data() + 1 + confirm_confirm_token_offset);
    assert(le32(live(5).data() + live_status_header_pending_confirm_token_offset) == overwrite_token);
    assert(status_of(poll_op({tx++, 0, Command::confirm_decision, Target::a},
                             confirm_body(session, overwrite_token, ConfirmDecision::confirm))) == Status::ok);
    assert(sound_name_of(0, 6) == "UpdatedProgSlotOne01");

    // Save slot 2 as Acid for audition switch testing.
    assert(select_engine(synthesis, 0, discrete(engine_choice(EngineId::acid)), true) == ControlStageStatus::staged);
    render_application_audio(app);
    std::tie(inc0, rev0) = sound_guard_of(0, 7);
    assert(status_of(poll_op({tx++, 0, Command::library_action, Target::a},
                             prog_body(session, ProgramAction::save, 0, epoch, 2, inc0, rev0, "AcidAuditionSlotTwo2"))) ==
           Status::ok);

    // Rename slot 1 to a new 20-byte name without altering live working name.
    assert(status_of(poll_op({tx++, 0, Command::library_action, Target::a},
                             prog_body(session, ProgramAction::rename, 0, epoch, 1, 0, 0, "RenamedTwentyChar001"))) ==
           Status::ok);
    assert(sound_name_of(0, 8) == "AcidAuditionSlotTwo2");

    // Catalog reads expose Program metadata without audition.
    const auto prog_cat = poll_op({tx++, 0, Command::catalog_list, Target::device},
                                  cat_body(library_program_kind, 1, 2, 0, epoch));
    assert(status_of(prog_cat) == Status::ok &&
           prog_cat.size() == 1u + catalog_header_bytes + 2u * catalog_program_entry_bytes);
    assert(prog_cat[1 + catalog_header_returned_count_offset] == 2 &&
           prog_cat[1 + catalog_header_media_error_offset] == 0);
    const auto* e0 = prog_cat.data() + 1 + catalog_header_bytes;
    const auto* e1 = e0 + catalog_program_entry_bytes;
    assert(e0[catalog_program_entry_category_offset] == 0);
    assert(e0[0] == 1 && (e0[1] & catalog_slot_occupied_mask) != 0 &&
           (e0[1] & catalog_program_engine_mask) == static_cast<uint8_t>(EngineId::subtractive) &&
           std::memcmp(e0 + 2, "RenamedTwentyChar001", 20) == 0);
    assert(e1[0] == 2 && (e1[1] & catalog_slot_occupied_mask) != 0 &&
           (e1[1] & catalog_program_engine_mask) == static_cast<uint8_t>(EngineId::acid) &&
           std::memcmp(e1 + 2, "AcidAuditionSlotTwo2", 20) == 0);
    assert(synthesis.bound_engine(0) == EngineId::acid); // zero audition side effect

    // 2. Owner-scoped editor audition: direct slot switch, cancel, keep, auto-restore on session_renew & media swap.
    assert(!Access::panel(app).browsing_presets());
    std::tie(inc0, rev0) = sound_guard_of(0, 9);
    assert(status_of(poll_op({tx++, 0, Command::library_action, Target::a},
                             prog_body(session, ProgramAction::audition, 0, epoch, 1, inc0, rev0))) == Status::ok);
    auto snap = live(10);
    assert(synthesis.bound_engine(0) == EngineId::subtractive &&
           (snap[live_status_reply_timbre_offset + live_status_timbre_state_flags_offset] &
            (live_status_state_audition_mask | live_status_state_editor_audition_mask)) ==
               (live_status_state_audition_mask | live_status_state_editor_audition_mask) &&
           sound_name_of(0, 11) == "RenamedTwentyChar001");
    // Direct slot switch from slot 1 to slot 2 without prior cancel.
    assert(status_of(poll_op({tx++, 0, Command::library_action, Target::a},
                             prog_body(session, ProgramAction::audition, 0, epoch, 2, 0, 0))) == Status::ok);
    assert(synthesis.bound_engine(0) == EngineId::acid && sound_name_of(0, 12) == "AcidAuditionSlotTwo2");
    // Cancel restores original pre-audition sound and name.
    assert(status_of(poll_op({tx++, 0, Command::library_action, Target::a},
                             prog_body(session, ProgramAction::audition_cancel, 0, epoch, 2, 0, 0))) == Status::ok);
    assert(synthesis.bound_engine(0) == EngineId::acid && sound_name_of(0, 13) == "AcidAuditionSlotTwo2" &&
           (live(14)[live_status_reply_timbre_offset + live_status_timbre_state_flags_offset] &
            live_status_state_audition_mask) == 0);
    // Audition slot 1 -> session_renew auto-restores pre-audition Acid sound!
    std::tie(inc0, rev0) = sound_guard_of(0, 15);
    assert(status_of(poll_op({tx++, 0, Command::library_action, Target::a},
                             prog_body(session, ProgramAction::audition, 0, epoch, 1, inc0, rev0))) == Status::ok);
    assert(synthesis.bound_engine(0) == EngineId::subtractive);
    const auto renewed = send_once(usb, {tx++, 0, Command::session_renew, Target::device}, session_body(session));
    assert(status_of(renewed) == Status::ok);
    session = le32(renewed.data() + 1);
    tx = 1;
    for (int k = 0; k < 200 && synthesis.bound_engine(0) != EngineId::acid; ++k) step_all();
    assert(synthesis.bound_engine(0) == EngineId::acid &&
           (live(16)[live_status_reply_timbre_offset + live_status_timbre_state_flags_offset] &
            live_status_state_audition_mask) == 0);
    // Audition slot 1 -> AUDITION_KEEP commits Subtractive and sound_name.
    std::tie(inc0, rev0) = sound_guard_of(0, 17);
    assert(status_of(poll_op({tx++, 0, Command::library_action, Target::a},
                             prog_body(session, ProgramAction::audition, 0, epoch, 1, inc0, rev0))) == Status::ok);
    assert(status_of(poll_op({tx++, 0, Command::library_action, Target::a},
                             prog_body(session, ProgramAction::audition_keep, 0, epoch, 1, 0, 0))) == Status::ok);
    assert(synthesis.bound_engine(0) == EngineId::subtractive &&
           sound_name_of(0, 18) == "RenamedTwentyChar001" &&
           (live(19)[live_status_reply_timbre_offset + live_status_timbre_state_flags_offset] &
            live_status_state_audition_mask) == 0);

    // Program banks: SAVE creates the bank, its catalog and occupancy name it, and LOAD and its confirmation address it.
    const auto address_of = [&](uint16_t live_tx) {
        const auto s = live(live_tx);
        const auto* row = s.data() + live_status_reply_timbre_offset;
        return preset::CatalogAddress{row[live_status_timbre_program_bank_offset],
                                      row[live_status_timbre_program_slot_offset]};
    };
    assert((address_of(30) == preset::CatalogAddress{0, 1}));
    std::tie(inc0, rev0) = sound_guard_of(0, 31);
    assert(status_of(poll_op({tx++, 0, Command::library_action, Target::a},
                             prog_body(session, ProgramAction::save, 0, epoch, 7, inc0, rev0, "Bank Three", 3))) ==
           Status::ok);
    assert((address_of(32) == preset::CatalogAddress{3, 7}) && sound_name_of(0, 33) == "Bank Three");
    std::vector<uint8_t> banks_request{library_program_kind, 0};
    append_le32(banks_request, epoch);
    const auto bank_map = poll_op({tx++, 0, Command::catalog_list, Target::device}, banks_request);
    assert(status_of(bank_map) == Status::ok && bank_map.size() == 1u + catalog_banks_reply_bytes &&
           bank_map[1 + catalog_header_returned_count_offset] == 2 &&
           bank_map[1 + catalog_banks_reply_bitmap_offset] == 0x09);
    const auto bank_cat = poll_op({tx++, 0, Command::catalog_list, Target::device},
                                  cat_body(library_program_kind, 7, 1, 0, epoch, 3));
    assert(status_of(bank_cat) == Status::ok && bank_cat[1 + catalog_header_bank_offset] == 3 &&
           std::memcmp(bank_cat.data() + 1 + catalog_header_bytes + catalog_program_entry_name_offset, "Bank Three", 10) == 0);
    const auto prog_tail = poll_op({tx++, 0, Command::catalog_list, Target::device},
                                   cat_body(library_program_kind, preset::slot_max - 1u, 4, 0, epoch));
    assert(status_of(prog_tail) == Status::ok &&
           prog_tail[1 + catalog_header_returned_count_offset] == 2 &&
           prog_tail.size() == 1u + catalog_header_bytes + 2u * catalog_program_entry_bytes &&
           prog_tail[1 + catalog_header_bytes + catalog_program_entry_slot_offset] == preset::slot_max - 1u &&
           prog_tail[1 + catalog_header_bytes + catalog_program_entry_bytes + catalog_program_entry_slot_offset] ==
               preset::slot_max);
    const auto proj_tail = poll_op({tx++, 0, Command::catalog_list, Target::device},
                                   cat_body(library_project_kind, preset::project_count - 2u, 4, 0, epoch));
    assert(status_of(proj_tail) == Status::ok &&
           proj_tail[1 + catalog_header_returned_count_offset] == 2 &&
           proj_tail.size() == 1u + catalog_header_bytes + 2u * catalog_project_entry_bytes &&
           proj_tail[1 + catalog_header_bytes + catalog_project_entry_project_offset] == preset::project_count - 2u &&
           proj_tail[1 + catalog_header_bytes + catalog_project_entry_bytes + catalog_project_entry_project_offset] ==
               preset::project_count - 1u);
    std::tie(inc0, rev0) = sound_guard_of(0, 34);
    const auto bank_overwrite = poll_op({tx++, 0, Command::library_action, Target::a},
                                        prog_body(session, ProgramAction::save, 0, epoch, 7, inc0, rev0, "Cancelled", 3));
    assert(status_of(bank_overwrite) == Status::confirm && bank_overwrite[1 + confirm_bank_offset] == 3 &&
           bank_overwrite[1 + confirm_slot_or_project_offset] == 7);
    assert(status_of(poll_op({tx++, 0, Command::confirm_decision, Target::a},
                             confirm_body(session, le32(bank_overwrite.data() + 1), ConfirmDecision::cancel))) ==
           Status::cancelled);
    // A cancelled audition leaves the address; a kept one takes the heard address.
    for (const auto finish : {ProgramAction::audition_cancel, ProgramAction::audition_keep}) {
        std::tie(inc0, rev0) = sound_guard_of(0, 35);
        assert(status_of(poll_op({tx++, 0, Command::library_action, Target::a},
                                 prog_body(session, ProgramAction::audition, 0, epoch, 1, inc0, rev0))) == Status::ok);
        assert((address_of(36) == preset::CatalogAddress{3, 7}));
        assert(status_of(poll_op({tx++, 0, Command::library_action, Target::a},
                                 prog_body(session, finish, 0, epoch, 1, 0, 0))) == Status::ok);
        const bool kept = finish == ProgramAction::audition_keep;
        assert((address_of(37) == (kept ? preset::CatalogAddress{0, 1} : preset::CatalogAddress{3, 7})));
    }
    assert(status_of(poll_op({tx++, 0, Command::library_action, Target::a},
                             prog_body(session, ProgramAction::load, 0, epoch, 1, inc0, rev0, nullptr,
                                       preset::bank_count))) == Status::invalid);

    // Dirty Program LOAD requires discard_sound confirmation.
    constexpr auto cutoff = SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF;
    assert(status_of(send_once(usb, {tx++, 0, Command::parameter_write, Target::a},
                               write_body(session, slate_parameters[cutoff].nrpn_address,
                                          continuous(slate_parameters[cutoff].minimum)))) == Status::ok);
    std::tie(inc0, rev0) = sound_guard_of(0, 20);
    const auto load_confirm = poll_op({tx++, 0, Command::library_action, Target::a},
                                      prog_body(session, ProgramAction::load, 0, epoch, 2, inc0, rev0));
    assert(status_of(load_confirm) == Status::confirm &&
           load_confirm[1 + confirm_reason_offset] == static_cast<uint8_t>(ConfirmReason::discard_sound));
    assert(status_of(poll_op({tx++, 0, Command::confirm_decision, Target::a},
                             confirm_body(session, le32(load_confirm.data() + 1), ConfirmDecision::confirm))) ==
           Status::ok);
    assert(synthesis.bound_engine(0) == EngineId::acid && sound_name_of(0, 21) == "AcidAuditionSlotTwo2");

    // 3. Engine-switch parameter_write confirmation, panel-edit invalidation, and panel-held BUSY.
    assert(status_of(send_once(usb, {tx++, 0, Command::parameter_write, Target::a},
                               write_body(session, slate_parameters[cutoff].nrpn_address,
                                          continuous(slate_parameters[cutoff].maximum)))) == Status::ok);
    const auto eng_addr = slate_parameters[SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE].nrpn_address;
    const auto eng_sub = enum_scalar(SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE, engine_choice(EngineId::subtractive));
    const auto eng_confirm = send_once(usb, {tx++, 0, Command::parameter_write, Target::a},
                                       write_body(session, eng_addr, eng_sub));
    assert(status_of(eng_confirm) == Status::confirm && eng_confirm.size() == 1u + confirm_bytes &&
           eng_confirm[1 + confirm_reason_offset] == static_cast<uint8_t>(ConfirmReason::discard_sound));
    const auto eng_token = le32(eng_confirm.data() + 1 + confirm_confirm_token_offset);
    assert(le32(live(22).data() + live_status_header_pending_confirm_token_offset) == eng_token);
    // Panel edit immediately invalidates the confirm_token!
    if (Access::panel(app).show_status()) {
        Access::panel_event(app, {++fake.current_time_us, SLATE_PANEL_BUTTON_EDGE, SLATE_CONTROL_SOUND, SLATE_PANEL_PRESSED, 0});
        Access::panel_event(app, {++fake.current_time_us, SLATE_PANEL_BUTTON_EDGE, SLATE_CONTROL_SOUND, SLATE_PANEL_RELEASED, 0});
    }
    Access::panel_event(app, {++fake.current_time_us, SLATE_PANEL_ENCODER_DELTA, 0, 1, 0});
    render_application_audio(app);
    assert(le32(live(23).data() + live_status_header_pending_confirm_token_offset) == 0);
    assert(status_of(send_once(usb, {tx++, 0, Command::confirm_decision, Target::a},
                               confirm_body(session, eng_token, ConfirmDecision::confirm))) == Status::rejected);
    // Re-request engine-switch -> confirm_decision(confirm) stages Subtractive switch.
    const auto eng_confirm2 = send_once(usb, {tx++, 0, Command::parameter_write, Target::a},
                                        write_body(session, eng_addr, eng_sub));
    assert(status_of(eng_confirm2) == Status::confirm);
    assert(status_of(poll_op({tx++, 0, Command::confirm_decision, Target::a},
                             confirm_body(session, le32(eng_confirm2.data() + 1), ConfirmDecision::confirm))) ==
           Status::ok);
    assert(synthesis.bound_engine(0) == EngineId::subtractive);

    // Panel-held confirmation (TOOLS -> Recovery) returns BUSY to conflicting confirmable SysEx ops.
    Access::panel_event(app, {++fake.current_time_us, SLATE_PANEL_BUTTON_EDGE, SLATE_CONTROL_MENU, SLATE_PANEL_PRESSED, 0});
    Access::panel_event(app, {++fake.current_time_us, SLATE_PANEL_BUTTON_EDGE, SLATE_CONTROL_MENU, SLATE_PANEL_RELEASED, 0});
    Access::panel_event(app, {++fake.current_time_us, SLATE_PANEL_ENCODER_DELTA, 0, 1, 0});
    Access::panel_event(app, {++fake.current_time_us, SLATE_PANEL_BUTTON_EDGE, SLATE_CONTROL_PUSH, SLATE_PANEL_PRESSED, 0});
    Access::panel_event(app, {++fake.current_time_us, SLATE_PANEL_BUTTON_EDGE, SLATE_CONTROL_PUSH, SLATE_PANEL_RELEASED, 0});
    assert(Access::panel(app).confirming());
    std::tie(inc0, rev0) = sound_guard_of(0, 24);
    assert(status_of(send_once(usb, {tx++, 0, Command::library_action, Target::a},
                               prog_body(session, ProgramAction::load, 0, epoch, 1, inc0, rev0))) == Status::busy);
    Access::panel_event(app, {++fake.current_time_us, SLATE_PANEL_BUTTON_EDGE, SLATE_CONTROL_MENU, SLATE_PANEL_PRESSED, 0});
    Access::panel_event(app, {++fake.current_time_us, SLATE_PANEL_BUTTON_EDGE, SLATE_CONTROL_MENU, SLATE_PANEL_RELEASED, 0});
    Access::panel_event(app, {++fake.current_time_us, SLATE_PANEL_BUTTON_EDGE, SLATE_CONTROL_SOUND, SLATE_PANEL_PRESSED, 0});
    Access::panel_event(app, {++fake.current_time_us, SLATE_PANEL_BUTTON_EDGE, SLATE_CONTROL_SOUND, SLATE_PANEL_RELEASED, 0});
    assert(!Access::panel(app).confirming());

    // 4. Pattern preview/load/save/save_as/rename/erase (15 B names), catalog_list(pattern), & ACID launch.
    PatternRevision acid_rev{};
    assert(handoff.acid_slot_revision(0, 0, acid_rev));
    assert(status_of(poll_op({tx++, 0, Command::library_action, Target::pattern},
                             pat_body(session, Kind::acid_pattern, LibraryPatternAction::save_as, 0, epoch, 0, acid_rev,
                                      1, "FifteenCharPat1"))) == Status::ok);
    const auto pat_cat = poll_op({tx++, 0, Command::catalog_list, Target::device},
                                 cat_body(static_cast<uint8_t>(Kind::acid_pattern), 1, 2, 0, epoch));
    assert(status_of(pat_cat) == Status::ok &&
           pat_cat.size() == 1u + catalog_header_bytes + 2u * catalog_pattern_entry_bytes);
    const auto* pe0 = pat_cat.data() + 1 + catalog_header_bytes;
    assert(pe0[0] == 1 && (pe0[1] & catalog_slot_occupied_mask) != 0 &&
           std::memcmp(pe0 + 2, "FifteenCharPat1", 15) == 0);
    const auto pat_tail = poll_op({tx++, 0, Command::catalog_list, Target::device},
                                  cat_body(static_cast<uint8_t>(Kind::acid_pattern), preset::slot_max, 4, 0, epoch));
    assert(status_of(pat_tail) == Status::ok &&
           pat_tail[1 + catalog_header_returned_count_offset] == 1 &&
           pat_tail.size() == 1u + catalog_header_bytes + catalog_pattern_entry_bytes &&
           pat_tail[1 + catalog_header_bytes + catalog_pattern_entry_slot_offset] == preset::slot_max);
    // Preview occupied slot 1 -> ok, empty slot 2 -> rejected.
    assert(status_of(poll_op({tx++, 0, Command::library_action, Target::pattern},
                             pat_body(session, Kind::acid_pattern, LibraryPatternAction::preview, 0, epoch, 0, acid_rev,
                                      1))) == Status::ok);
    assert(status_of(poll_op({tx++, 0, Command::library_action, Target::pattern},
                             pat_body(session, Kind::acid_pattern, LibraryPatternAction::preview, 0, epoch, 0, acid_rev,
                                      2))) == Status::rejected);
    // Linked SAVE after edit.
    AcidPatternPayload pat{};
    assert(handoff.copy_acid_working_pattern(0, 0, pat));
    pat.length = 12;
    assert(handoff.set_acid_working_pattern(0, acid_rev, pat));
    assert(handoff.acid_slot_revision(0, 0, acid_rev));
    assert(status_of(poll_op({tx++, 0, Command::library_action, Target::pattern},
                             pat_body(session, Kind::acid_pattern, LibraryPatternAction::save, 0, epoch, 0,
                                      acid_rev))) == Status::ok);
    // RENAME slot 1 -> confirm -> catalog_list reflects new 15-char name.
    const auto pat_ren = poll_op({tx++, 0, Command::library_action, Target::pattern},
                                 pat_body(session, Kind::acid_pattern, LibraryPatternAction::rename, 0, epoch, 0,
                                          acid_rev, 1, "RenamedPatName1"));
    assert(status_of(pat_ren) == Status::confirm);
    assert(status_of(poll_op({tx++, 0, Command::confirm_decision, Target::pattern},
                             confirm_body(session, le32(pat_ren.data() + 1), ConfirmDecision::confirm))) == Status::ok);
    const auto pat_cat2 = poll_op({tx++, 0, Command::catalog_list, Target::device},
                                  cat_body(static_cast<uint8_t>(Kind::acid_pattern), 1, 1, 0, epoch));
    assert(std::memcmp(pat_cat2.data() + 1 + catalog_header_bytes + 2, "RenamedPatName1", 15) == 0);
    // LOAD onto dirty slot 1 -> confirm -> ok.
    slate_parameter_value acid_mode{};
    acid_mode.discrete = SLATE_PARAMETER_LINEAR_MODE_ACID;
    assert(handoff.set_linear_setting(0, SLATE_PARAMETER_LINEAR_MODE, acid_mode));
    assert(handoff.acid_slot_revision(0, 1, acid_rev));
    const auto pat_load = poll_op({tx++, 0, Command::library_action, Target::pattern},
                                  pat_body(session, Kind::acid_pattern, LibraryPatternAction::load, 0, epoch, 0,
                                           acid_rev, 1));
    assert(status_of(pat_load) == Status::confirm);
    assert(status_of(poll_op({tx++, 0, Command::confirm_decision, Target::pattern},
                             confirm_body(session, le32(pat_load.data() + 1), ConfirmDecision::confirm))) == Status::ok);
    // ERASE slot 1 -> confirm -> slot 1 empty.
    const auto pat_erase = poll_op({tx++, 0, Command::library_action, Target::pattern},
                                   pat_body(session, Kind::acid_pattern, LibraryPatternAction::erase, 0, epoch, 0,
                                            acid_rev, 1));
    assert(status_of(pat_erase) == Status::confirm);
    assert(status_of(poll_op({tx++, 0, Command::confirm_decision, Target::pattern},
                             confirm_body(session, le32(pat_erase.data() + 1), ConfirmDecision::confirm))) ==
           Status::ok);
    const auto pat_cat3 = poll_op({tx++, 0, Command::catalog_list, Target::device},
                                  cat_body(static_cast<uint8_t>(Kind::acid_pattern), 1, 1, 0, epoch));
    assert((pat_cat3[1 + catalog_header_bytes + 1] & catalog_slot_occupied_mask) == 0);
    // ACID launch (queue/requeue/cancel_queue/clear) over DIN and USB; USB-only erase rejected on DIN.
    handoff.command_transport(TransportCommand::start);
    assert(handoff.acid_slot_revision(0, 1, acid_rev));
    assert(status_of(send_once(din, {1, 0, Command::library_action, Target::pattern},
                               pat_body(din_session, Kind::acid_pattern, LibraryPatternAction::erase, 0, epoch, 0,
                                        acid_rev, 1), 0)) == Status::unsupported);
    assert(status_of(send_once(din, {1, 0, Command::library_action, Target::pattern},
                               pat_body(din_session, Kind::acid_pattern, LibraryPatternAction::queue, 0,
                                        epoch, 0, acid_rev), 0)) == Status::staged);
    PatternRevision acid_rev2{};
    assert(handoff.acid_slot_revision(0, 2, acid_rev2));
    assert(status_of(send_once(din, {2, 0, Command::library_action, Target::pattern},
                               pat_body(din_session, Kind::acid_pattern, LibraryPatternAction::requeue, 0,
                                        epoch, 0, acid_rev2), 0)) == Status::staged);
    assert(status_of(send_once(din, {3, 0, Command::library_action, Target::pattern},
                               pat_body(din_session, Kind::acid_pattern, LibraryPatternAction::cancel_queue, 0, epoch,
                                        0, acid_rev2), 0)) == Status::ok);
    handoff.command_transport(TransportCommand::stop);
    assert(handoff.acid_slot_revision(0, 0, acid_rev));
    assert(status_of(send_once(usb, {tx++, 0, Command::library_action, Target::pattern},
                               pat_body(session, Kind::acid_pattern, LibraryPatternAction::clear, 0, epoch, 0,
                                        acid_rev))) == Status::ok);
    assert(handoff.acid_slot_revision(0, 0, acid_rev));
    assert(status_of(send_once(usb, {tx++, 0, Command::library_action, Target::pattern},
                               pat_body(session, Kind::acid_pattern, LibraryPatternAction::return_to_working, 0,
                                        epoch, 0, acid_rev))) == Status::ok);

    // 5. Project SAVE, catalog_list(project), Project LOAD with discard confirm/cancel, Project INIT and
    // media-swap confirm invalidation.
    const auto project_request = [&](ProjectAction action, uint8_t proj, uint8_t target_project) {
        return poll_op({tx++, 0, Command::library_action, Target::device},
                       proj_body(session, action, proj, epoch, target_project));
    };
    const auto discard_request = [&](uint8_t proj, uint8_t target_project) {
        const auto reply = project_request(ProjectAction::load, proj, target_project);
        assert(status_of(reply) == Status::confirm &&
               reply[1 + confirm_reason_offset] == static_cast<uint8_t>(ConfirmReason::discard_project));
        return le32(reply.data() + 1);
    };
    const auto decide = [&](uint32_t token, ConfirmDecision decision) {
        return status_of(poll_op({tx++, 0, Command::confirm_decision, Target::device},
                                 confirm_body(session, token, decision)));
    };
    const auto edit_level = [&](float level) { fixture.edit(0, SLATE_PARAMETER_OUTPUT_TIMBRE_LEVEL, level); };
    const auto level = [&] { return fixture.sound(0, SLATE_PARAMETER_OUTPUT_TIMBRE_LEVEL); };
    edit_level(-11);
    const auto saved_project = project_request(ProjectAction::save, 0, 0);
    assert(status_of(saved_project) == Status::ok || (status_of(saved_project) == Status::confirm &&
           decide(le32(saved_project.data() + 1), ConfirmDecision::confirm) == Status::ok));
    edit_level(-13);
    const auto second_project = project_request(ProjectAction::save, 0, 1);
    assert(status_of(second_project) == Status::ok || (status_of(second_project) == Status::confirm &&
           decide(le32(second_project.data() + 1), ConfirmDecision::confirm) == Status::ok));
    assert(Access::active_project(app) == 1);
    edit_level(-15);
    assert(decide(discard_request(1, 0), ConfirmDecision::cancel) == Status::cancelled && level() == -15);
    assert(decide(discard_request(1, 0), ConfirmDecision::confirm) == Status::ok);
    assert(Access::active_project(app) == 0 && level() == -11 && !app.musical_preset_dirty(Kind::project));
    const auto proj_cat = poll_op({tx++, 0, Command::catalog_list, Target::device},
                                  cat_body(library_project_kind, 0, 2, 0, epoch));
    assert(status_of(proj_cat) == Status::ok &&
           proj_cat.size() == 1u + catalog_header_bytes + 2u * catalog_project_entry_bytes);
    const uint8_t p0_flags = proj_cat[1 + catalog_header_bytes + catalog_project_entry_flags_offset];
    const uint8_t p1_flags = proj_cat[1 + catalog_header_bytes + catalog_project_entry_bytes +
                                      catalog_project_entry_flags_offset];
    assert(p0_flags == catalog_project_project_mask && p1_flags == catalog_project_project_mask);

    assert(status_of(project_request(ProjectAction::load, 0, 1)) == Status::ok && level() == -13);

    // Media swap invalidates a pending confirmation token immediately.
    edit_level(-17);
    const auto swap_token = discard_request(1, 0);
    disk.media.epoch += 1u;
    for (int k = 0; k < 20; ++k) step_all();
    assert(le32(live(25).data() + live_status_header_pending_confirm_token_offset) == 0);
    assert(status_of(send_once(usb, {tx++, 0, Command::confirm_decision, Target::device},
                               confirm_body(session, swap_token, ConfirmDecision::confirm))) == Status::rejected);

    // Project INIT resets active project to INIT cleanly.
    const auto epoch2 = le32(live(26).data() + live_status_header_media_epoch_offset);
    const auto init = poll_op({tx++, 0, Command::library_action, Target::device},
                              proj_body(session, ProjectAction::init, 1, epoch2, 0));
    assert(status_of(init) == Status::confirm && decide(le32(init.data() + 1), ConfirmDecision::confirm) == Status::ok);
    assert(Access::active_project(app) == 0 && sound_name_of(0, 27) == "INIT");

    // 6. device_action (0x16): PANIC, SAVE_CONFIG (+ receipt replay), ENTER_MAINTENANCE confirm/cancel & no-reply reset.
    const auto dev_body = [&](uint32_t sess, uint8_t act) {
        std::vector<uint8_t> b;
        append_le32(b, sess);
        b.push_back(act);
        return b;
    };
    assert(status_of(send_once(din, {4, 0, Command::device_action, Target::device},
                               dev_body(din_session, static_cast<uint8_t>(DeviceAction::panic)), 0)) ==
           Status::unsupported);
    assert(status_of(send_once(usb, {tx, 0, Command::device_action, Target::device}, dev_body(session, 99))) ==
           Status::invalid);
    assert(status_of(send_once(usb, {tx++, 0, Command::device_action, Target::device},
                               dev_body(session, static_cast<uint8_t>(DeviceAction::panic)))) == Status::ok);
    const auto save_cfg_tx = tx++;
    const auto save_cfg_payload = dev_body(session, static_cast<uint8_t>(DeviceAction::save_config));
    assert(status_of(poll_op({save_cfg_tx, 0, Command::device_action, Target::device}, save_cfg_payload)) == Status::ok);
    assert(status_of(send_once(usb, {save_cfg_tx, 0, Command::device_action, Target::device}, save_cfg_payload)) ==
           Status::ok);
    const auto maint1 = send_once(usb, {tx++, 0, Command::device_action, Target::device},
                                  dev_body(session, static_cast<uint8_t>(DeviceAction::enter_maintenance)));
    assert(status_of(maint1) == Status::confirm && maint1.size() == 1u + confirm_bytes &&
           maint1[1 + confirm_reason_offset] == static_cast<uint8_t>(ConfirmReason::enter_maintenance));
    assert(status_of(send_once(usb, {tx++, 0, Command::confirm_decision, Target::device},
                               confirm_body(session, le32(maint1.data() + 1), ConfirmDecision::cancel))) ==
           Status::cancelled);
    assert(fake.reset_command == SLATE_RESET_NONE);
    const auto maint2 = send_once(usb, {tx++, 0, Command::device_action, Target::device},
                                  dev_body(session, static_cast<uint8_t>(DeviceAction::enter_maintenance)));
    assert(status_of(maint2) == Status::confirm);
    fake.usb_output.clear();
    feed_public_wire(app, usb, public_request({tx++, 0, Command::confirm_decision, Target::device},
                                              confirm_body(session, le32(maint2.data() + 1), ConfirmDecision::confirm)),
                     cable);
    settle_public(app, 275, false);
    for (int i = 0; i < 64 && fake.reset_command == SLATE_RESET_NONE; ++i) {
        fake.current_time_us += 100;
        Access::foreground(app);
    }
    assert(fake.usb_output.empty() && fake.reset_command == SLATE_RESET_MAINTENANCE && fake.audio_output_state == SLATE_AUDIO_STOPPED);
}

SLATE_TEST(public_pattern_and_sequencer_commands_preserve_owner_boundaries) {
    LivePresetFixture fixture;
    auto& app = fixture.app;
    auto& synthesis = fixture.synthesis;
    auto& handoff = slate::KernelStateProbe::handoff(synthesis);
    const auto din = SLATE_MIDI_DIN, usb = SLATE_MIDI_USB;
    const auto transact = [&](slate_midi_port port, Message command, const std::vector<uint8_t>& body) {
        fake.din_output.clear();
        fake.usb_output.clear();
        feed_public_wire(app, port, public_request(command, body));
        settle_public(app);
        return decode_public_reply(port);
    };
    const auto exchange = [&](slate_midi_port port, Message command, const std::vector<uint8_t>& body,
                              Status status, const std::vector<uint8_t>& result = {}) {
        auto decoded = transact(port, command, body);
        std::vector<uint8_t> expected{static_cast<uint8_t>(status)};
        expected.insert(expected.end(), result.begin(), result.end());
        if (decoded != expected)
            std::fprintf(stderr, "public exchange tx=%u seq=%u command=%u target=%u expected=%u/%zu got=%u/%zu\n",
                command.transaction, command.sequence, static_cast<unsigned>(command.command),
                static_cast<unsigned>(command.target), static_cast<unsigned>(status), expected.size(),
                decoded.empty() ? 0u : static_cast<unsigned>(decoded[0]), decoded.size());
        assert(decoded == expected);
        return decoded;
    };
    const auto append_le = [](std::vector<uint8_t>& bytes, uint32_t value, uint8_t count) {
        for (uint8_t index = 0; index < count; ++index, value >>= 8)
            bytes.push_back(static_cast<uint8_t>(value));
    };
    const auto read_le = [](const uint8_t* bytes, uint8_t count) {
        uint32_t value = 0;
        for (uint8_t index = 0; index < count; ++index)
            value |= static_cast<uint32_t>(bytes[index]) << (index * 8u);
        return value;
    };
    // A portable record: SLPO, format 1, kind, reserved zero, payload length and CRC-32 over the first 12 bytes and the payload.
    const auto portable_record = [&](uint8_t kind, const std::vector<uint8_t>& payload) {
        std::vector<uint8_t> record{'S', 'L', 'P', 'O', 1, 0, kind, 0};
        append_le(record, static_cast<uint32_t>(payload.size()), sizeof(uint32_t));
        record.insert(record.end(), payload.begin(), payload.end());
        uint32_t crc = 0xFFFFFFFFu;
        for (size_t index = 0; index < record.size(); ++index) {
            crc ^= record[index];
            for (uint8_t bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ (crc & 1u ? 0xEDB88320u : 0u);
        }
        std::vector<uint8_t> crc_bytes;
        append_le(crc_bytes, ~crc, sizeof(uint32_t));
        record.insert(record.begin() + 12, crc_bytes.begin(), crc_bytes.end());
        return record;
    };
    const auto pattern_identity = [&](uint8_t timbre, PatternRevision revision,
                                      uint8_t kind = static_cast<uint8_t>(Kind::acid_pattern)) {
        assert(revision.valid);
        std::vector<uint8_t> body(pattern_identity_bytes, 0);
        body[pattern_identity_kind_offset] = kind;
        body[pattern_identity_timbre_offset] = timbre;
        body[pattern_identity_slot_offset] = static_cast<uint8_t>(revision.slot + 1u);
        for (uint8_t index = 0; index < sizeof(uint32_t); ++index) {
            body[pattern_identity_incarnation_offset + index] = static_cast<uint8_t>(revision.incarnation >> (index * 8u));
            body[pattern_identity_revision_offset + index] = static_cast<uint8_t>(revision.revision >> (index * 8u));
        }
        return body;
    };

    assert(synthesis.bound_engine(0) == EngineId::subtractive);
    constexpr auto acid_note = SLATE_PARAMETER_ACID_PITCH_NOTE;
    constexpr auto acid_length = SLATE_PARAMETER_ACID_LENGTH;
    constexpr uint16_t last_acid_cell =
        (acid_working_pattern_slot_count - 1u) * acid_pitch_position_capacity + acid_pitch_position_capacity - 1u;
    const auto public_scalar = [&](uint32_t parameter, int32_t discrete_value) {
        slate_parameter_value value{};
        value.discrete = discrete_value;
        const auto codec = preset::scalar_codec(slate_parameters[parameter].type);
        uint8_t encoded[sizeof(uint32_t)]{};
        const auto length = preset::encode_scalar(parameter, codec, value, encoded);
        assert(length == sizeof(encoded));
        std::vector<uint8_t> body{static_cast<uint8_t>(codec), length};
        body.insert(body.end(), encoded, encoded + length);
        return body;
    };
    const auto public_address = [](uint32_t parameter, uint16_t index) {
        const auto address = application_nrpn_address(parameter, index);
        return std::vector<uint8_t>{static_cast<uint8_t>(address), static_cast<uint8_t>(address >> 8)};
    };
    const auto din_session = public_session(app, din), usb_session = public_session(app, usb);
    const auto write_acid = [&](uint16_t transaction, uint32_t parameter, uint16_t index, int32_t value) {
        const auto scalar = public_scalar(parameter, value);
        auto written = scalar;
        written.insert(written.begin(), 0);
        exchange(din, {transaction, 0, Command::parameter_write, Target::a},
                 write_body(din_session, application_nrpn_address(parameter, index), scalar), Status::ok, written);
        exchange(din, {static_cast<uint16_t>(transaction + 1u), 0, Command::parameter_read, Target::a},
                 public_address(parameter, index), Status::ok, read_payload(scalar));
    };
    write_acid(1, acid_note, last_acid_cell, 4);
    write_acid(3, SLATE_PARAMETER_ACID_ROOT, 0, 52);
    assert(handoff.acid_resident(0)->authored_root == 52);
    assert(select_engine(synthesis, 0, discrete(engine_choice(EngineId::wavetable)), true,
                                   &test::default_wavetable_set()) ==
           ControlStageStatus::staged);
    render_application_audio(app);
    assert(synthesis.bound_engine(0) == EngineId::wavetable);
    write_acid(5, acid_note, last_acid_cell, 9);
    write_acid(7, acid_length, acid_working_pattern_slot_count - 1u, 23);

    fixture.disk.install(Kind::acid_pattern, 7, {}, true);
    PatternRevision revision{};
    assert(handoff.acid_slot_revision(0, 0, revision));
    AcidPatternPayload pattern{};
    assert(handoff.copy_acid_working_pattern(0, 0, pattern));
    pattern.pitch[0] = acid_pack_pitch(5, 2, true, false);
    assert(handoff.set_acid_working_pattern(0, revision, pattern));
    assert(ApplicationRuntimeTestAccess::save_pattern_as(app, Kind::acid_pattern, 0, 0, pattern_catalog(7), "PUBLIC", fake.current_time_us, false) == FatStatus::pending);
    fixture.run(FatStatus::saved);
    PresetLifecycle::PatternSourceStatus source{};
    assert(ApplicationRuntimeTestAccess::pattern_source_status(app, Kind::acid_pattern, 0, 0, source) && source.linked && !source.dirty);
    assert(handoff.acid_slot_revision(0, 0, revision));
    const auto identity = pattern_identity(0, revision);
    const auto* resident = handoff.acid_resident(0);
    assert(resident != nullptr);
    const AcidPatternPayload active_before = resident->active_pattern();
    const auto catalog_writes = fixture.disk.writes;

    exchange(usb, {1, 0, Command::export_begin, Target::pattern}, session_body(usb_session, identity), Status::busy);
    std::vector<uint8_t> expected_payload;
    for (uint16_t index = 0; index < acid_pattern_payload_bytes; ++index)
        expected_payload.push_back(acid_pattern_byte(pattern, index));
    const auto exported_record = portable_record(static_cast<uint8_t>(Kind::acid_pattern), expected_payload);
    assert(exported_record.size() == preset::acid_pattern_portable_max_bytes);
    std::vector<uint8_t> export_size;
    append_le(export_size, static_cast<uint32_t>(exported_record.size()), sizeof(uint32_t));
    exchange(usb, {1, 0, Command::export_begin, Target::pattern}, session_body(usb_session, identity), Status::ok, export_size);
    exchange(usb, {1, 1, Command::export_chunk, Target::pattern}, session_body(usb_session), Status::ok, exported_record);

    const auto status_reply = transact(usb, {2, 0, Command::pattern_status, Target::pattern},
                                       {static_cast<uint8_t>(Kind::acid_pattern), 0, 1});
    assert(status_reply[0] == static_cast<uint8_t>(Status::ok) &&
           status_reply.size() == pattern_status_reply_bytes + 1u);
    const auto* status_body = status_reply.data() + 1;
    assert(status_body[pattern_selector_kind_offset] == static_cast<uint8_t>(Kind::acid_pattern) &&
           status_body[pattern_selector_timbre_offset] == 0 && status_body[pattern_selector_slot_offset] == 1);
    const auto working_entry = pattern_status_reply_working_offset;
    assert(read_le(status_body + working_entry, sizeof(uint32_t)) == revision.incarnation &&
           read_le(status_body + working_entry + sizeof(uint32_t), sizeof(uint32_t)) == revision.revision);

    auto imported_payload = expected_payload;
    const auto old_note = static_cast<uint8_t>(imported_payload[0] & acid_pitch_note_mask);
    const auto new_note = static_cast<uint8_t>((old_note + 1u) % 13u);
    imported_payload[0] = static_cast<uint8_t>((imported_payload[0] & ~acid_pitch_note_mask) | new_note);
    const auto imported_record = portable_record(static_cast<uint8_t>(Kind::acid_pattern), imported_payload);
    slate_parameter_value mode{};
    mode.discrete = SLATE_PARAMETER_LINEAR_MODE_ACID;
    assert(handoff.set_linear_setting(0, SLATE_PARAMETER_LINEAR_MODE, mode));
    auto import_body = session_body(usb_session, identity);
    append_le(import_body, static_cast<uint32_t>(imported_record.size()), sizeof(uint32_t));
    exchange(usb, {3, 0, Command::import_begin, Target::pattern}, import_body, Status::ok);
    exchange(usb, {3, 1, Command::import_chunk, Target::pattern}, session_body(usb_session, imported_record), Status::ok);
    const Message import_commit{3, 2, Command::import_commit, Target::pattern};
    exchange(usb, import_commit, session_body(usb_session), Status::ok);
    exchange(usb, import_commit, session_body(usb_session), Status::ok);
    assert(handoff.acid_slot_revision(0, 0, revision));
    assert(handoff.copy_acid_working_pattern(0, 0, pattern));
    assert((pattern.pitch[0] & acid_pitch_note_mask) == new_note);
    assert(ApplicationRuntimeTestAccess::pattern_source_status(app, Kind::acid_pattern, 0, 0, source) && !source.linked);
    assert(fixture.disk.writes == catalog_writes);
    const auto& imported_active = resident->active_pattern();
    assert(std::memcmp(&imported_active, &active_before, sizeof(active_before)) != 0 &&
           (imported_active.pitch[0] & acid_pitch_note_mask) == new_note);
    assert(!handoff.active_library_source(0).valid);

    exchange(usb, {4, 0, Command::export_begin, Target::pattern}, session_body(usb_session, identity), Status::rejected);
    assert(handoff.acid_slot_revision(0, 0, revision));
    const auto current_identity_after_clear = pattern_identity(0, revision);
    auto cancel_body = session_body(usb_session, current_identity_after_clear);
    append_le(cancel_body, static_cast<uint32_t>(imported_record.size()), sizeof(uint32_t));
    exchange(usb, {7, 0, Command::import_begin, Target::pattern}, cancel_body, Status::ok);
    exchange(usb, {7, 0, Command::abort, Target::pattern}, session_body(usb_session), Status::ok);
    exchange(usb, {7, 1, Command::import_chunk, Target::pattern}, session_body(usb_session, imported_record),
             Status::sequence);
    exchange(usb, {8, 0, Command::import_begin, Target::pattern}, cancel_body, Status::ok);
    fake.current_time_us += idle_timeout_us + 1u;
    settle_public(app);
    exchange(usb, {8, 1, Command::import_chunk, Target::pattern}, session_body(usb_session, imported_record),
             Status::sequence);
    for (const auto length : {preset::portable_header_bytes - 1u, preset::acid_pattern_portable_max_bytes + 1u}) {
        auto invalid_length = session_body(usb_session, current_identity_after_clear);
        append_le(invalid_length, length, sizeof(uint32_t));
        exchange(usb, {9, 0, Command::import_begin, Target::pattern}, invalid_length, Status::invalid);
    }

    LinearPhrase phrase{};
    phrase.length = 1;
    phrase.steps[0] = SequencerRuntime::default_note();
    assert(handoff.replace_linear_phrase(0, phrase));
    mode.discrete = SLATE_PARAMETER_LINEAR_MODE_LINEAR;
    assert(handoff.set_linear_setting(0, SLATE_PARAMETER_LINEAR_MODE, mode));
    const auto phrase_identity = handoff.sequencer().phrase_identity(0);
    std::vector<uint8_t> sequencer_action_body(sequencer_action_request_bytes, 0);
    sequencer_action_body[sequencer_action_request_action_offset] =
        static_cast<uint8_t>(SequencerAction::insert_after);
    sequencer_action_body[sequencer_action_request_timbre_offset] = 0;
    sequencer_action_body[sequencer_action_request_index_offset] = 0;
    for (uint8_t index = 0; index < sizeof(uint32_t); ++index) {
        sequencer_action_body[sequencer_action_request_session_generation_offset + index] =
            static_cast<uint8_t>(usb_session >> (index * 8u));
        sequencer_action_body[sequencer_action_request_expected_phrase_identity_offset + index] =
            static_cast<uint8_t>(phrase_identity >> (index * 8u));
    }
    const Message structure_message{10, 0, Command::sequencer_action, Target::shared};
    const auto structure_reply = transact(usb, structure_message, sequencer_action_body);
    assert(structure_reply.size() == sizeof(uint32_t) + 1u &&
           structure_reply[0] == static_cast<uint8_t>(Status::ok));
    const auto new_phrase_identity = read_le(structure_reply.data() + 1, sizeof(uint32_t));
    assert(new_phrase_identity != phrase_identity && handoff.sequencer().accepted_phrase(0)->length == 2);
    exchange(usb, structure_message, sequencer_action_body, Status::ok,
             std::vector<uint8_t>(structure_reply.begin() + 1, structure_reply.end()));
    exchange(usb, {11, 0, Command::sequencer_action, Target::shared}, sequencer_action_body, Status::rejected);
    assert(handoff.sequencer().accepted_phrase(0)->length == 2 &&
           handoff.sequencer().phrase_identity(0) == new_phrase_identity);
    auto din_transport = sequencer_action_body;
    for (uint8_t index = 0; index < sizeof(uint32_t); ++index)
        din_transport[sequencer_action_request_session_generation_offset + index] =
            static_cast<uint8_t>(din_session >> (index * 8u));
    din_transport[sequencer_action_request_action_offset] =
        static_cast<uint8_t>(SequencerAction::transport_start);
    exchange(din, {12, 0, Command::sequencer_action, Target::shared}, din_transport, Status::unsupported);

    // Library actions and portable transfer address every non-ACID Pattern kind through one identity.
    const auto read_working = [&](Kind kind) {
        const auto reply = transact(usb, {20, 0, Command::pattern_status, Target::pattern},
                                    {static_cast<uint8_t>(kind), 0, 1});
        assert(reply[0] == static_cast<uint8_t>(Status::ok) && reply.size() == pattern_status_reply_bytes + 1u);
        const auto* body = reply.data() + 1;
        assert(body[pattern_status_reply_selector_offset + pattern_selector_kind_offset] ==
               static_cast<uint8_t>(kind));
        // Launch state belongs to the ACID resident slots.
        for (uint16_t offset = pattern_status_reply_playing_offset; offset < pattern_status_reply_working_offset;
             ++offset)
            assert(offset == pattern_status_reply_job_offset || body[offset] == 0);
        return PatternRevision{
            read_le(body + pattern_status_reply_working_offset + pattern_working_incarnation_offset, sizeof(uint32_t)),
            read_le(body + pattern_status_reply_working_offset + pattern_working_revision_offset, sizeof(uint32_t)),
            0, true};
    };
    uint16_t sysex_id = 21;
    for (const auto& layout : preset::pattern_kinds) {
        const auto kind = static_cast<Kind>(layout.kind);
        if (kind == Kind::acid_pattern) continue;
        mode.discrete = kind == Kind::linear_pattern ? SLATE_PARAMETER_LINEAR_MODE_LINEAR :
                                                       SLATE_PARAMETER_LINEAR_MODE_EUCLIDEAN_DIRECT;
        assert(handoff.set_linear_setting(0, SLATE_PARAMETER_LINEAR_MODE, mode));
        const auto working = read_working(kind);
        assert(ApplicationRuntimeTestAccess::save_pattern_as(app, kind, 0, 0, pattern_catalog(3), "BY SYSEX", fake.current_time_us, false) ==
               FatStatus::pending);
        fixture.run(FatStatus::saved);
        assert(ApplicationRuntimeTestAccess::pattern_source_status(app, kind, 0, 0, source) && source.linked && !source.dirty &&
               source.catalog == pattern_catalog(3));
        const auto after = read_working(kind);
        assert(after.incarnation == working.incarnation && after.revision == working.revision);
        // Every kind exports one portable record and imports it back, which clears the source relation.
        const auto transfer_identity = pattern_identity(0, working, static_cast<uint8_t>(kind));
        const auto export_id = sysex_id++;
        exchange(usb, {export_id, 0, Command::export_begin, Target::pattern},
                 session_body(usb_session, transfer_identity), Status::busy);
        const auto begin_reply = transact(usb, {export_id, 0, Command::export_begin, Target::pattern},
                                          session_body(usb_session, transfer_identity));
        assert(begin_reply[0] == static_cast<uint8_t>(Status::ok) && begin_reply.size() == sizeof(uint32_t) + 1u);
        const auto record_size = read_le(begin_reply.data() + 1, sizeof(uint32_t));
        assert(record_size > preset::portable_header_bytes && record_size <= preset::portable_max_bytes(kind));
        std::vector<uint8_t> record;
        for (uint16_t sequence = 1; record.size() < record_size; ++sequence) {
            const auto chunk_reply = transact(usb, {export_id, sequence, Command::export_chunk, Target::pattern},
                                              session_body(usb_session));
            assert(chunk_reply[0] == static_cast<uint8_t>(Status::ok));
            record.insert(record.end(), chunk_reply.begin() + 1, chunk_reply.end());
        }
        assert(record.size() == record_size);
        assert(std::memcmp(record.data(), "SLPO", 4) == 0 && record[6] == static_cast<uint8_t>(kind));
        auto import_request = session_body(usb_session, transfer_identity);
        append_le(import_request, record_size, sizeof(uint32_t));
        const auto import_id = sysex_id++;
        exchange(usb, {import_id, 0, Command::import_begin, Target::pattern}, import_request, Status::ok);
        uint16_t import_sequence = 0;
        for (size_t offset = 0; offset < record.size(); offset += chunk_bytes)
            exchange(usb, {import_id, ++import_sequence, Command::import_chunk, Target::pattern},
                     session_body(usb_session, std::vector<uint8_t>(
                         record.begin() + offset, record.begin() + std::min<size_t>(offset + chunk_bytes, record.size()))),
                     Status::ok);
        exchange(usb, {import_id, static_cast<uint16_t>(import_sequence + 1u), Command::import_commit,
                       Target::pattern}, session_body(usb_session), Status::ok);
        assert(!(ApplicationRuntimeTestAccess::pattern_source_status(app, kind, 0, 0, source) && source.linked));
        assert(!handoff.active_library_source(0).valid);
        // Another kind's record is not this resident's.
        auto foreign = record;
        foreign[6] = static_cast<uint8_t>(kind == Kind::linear_pattern ? Kind::euclidean_pattern : Kind::linear_pattern);
        PatternRevision after_import = read_working(kind);
        auto foreign_request = session_body(usb_session, pattern_identity(0, after_import, static_cast<uint8_t>(kind)));
        append_le(foreign_request, record_size, sizeof(uint32_t));
        const auto foreign_id = sysex_id++;
        exchange(usb, {foreign_id, 0, Command::import_begin, Target::pattern}, foreign_request, Status::ok);
        foreign.resize(std::min<size_t>(foreign.size(), chunk_bytes));
        exchange(usb, {foreign_id, 1, Command::import_chunk, Target::pattern}, session_body(usb_session, foreign),
                 Status::invalid);
    }
    // A LINEAR phrase with no cells has no portable record: the export is rejected instead of staying busy.
    const auto empty_status = transact(usb, {sysex_id++, 0, Command::pattern_status, Target::pattern},
                                       {static_cast<uint8_t>(Kind::linear_pattern), 1, 1});
    assert(empty_status[0] == static_cast<uint8_t>(Status::ok));
    const PatternRevision empty_working{
        read_le(empty_status.data() + 1 + pattern_status_reply_working_offset + pattern_working_incarnation_offset,
                sizeof(uint32_t)),
        read_le(empty_status.data() + 1 + pattern_status_reply_working_offset + pattern_working_revision_offset,
                sizeof(uint32_t)), 0, true};
    const auto empty_identity = pattern_identity(1, empty_working, static_cast<uint8_t>(Kind::linear_pattern));
    const auto empty_id = sysex_id++;
    exchange(usb, {empty_id, 0, Command::export_begin, Target::pattern}, session_body(usb_session, empty_identity),
             Status::busy);
    exchange(usb, {empty_id, 0, Command::export_begin, Target::pattern}, session_body(usb_session, empty_identity),
             Status::rejected);
    // A damaged record fails at its final byte and leaves the resident unchanged.
    assert(handoff.acid_slot_revision(0, 0, revision));
    auto damaged_record = imported_record;
    damaged_record.back() ^= 1;
    auto damaged_request = session_body(usb_session, pattern_identity(0, revision));
    append_le(damaged_request, static_cast<uint32_t>(damaged_record.size()), sizeof(uint32_t));
    const auto damaged_id = sysex_id++;
    exchange(usb, {damaged_id, 0, Command::import_begin, Target::pattern}, damaged_request, Status::ok);
    exchange(usb, {damaged_id, 1, Command::import_chunk, Target::pattern}, session_body(usb_session, damaged_record),
             Status::invalid);
    exchange(usb, {damaged_id, 2, Command::import_commit, Target::pattern}, session_body(usb_session),
             Status::sequence);
    // A kind byte outside the table is malformed.
    for (const uint8_t kind : {uint8_t{0}, static_cast<uint8_t>(Kind::config),
                               static_cast<uint8_t>(preset::euclidean_pattern_record_kind + 1)})
        exchange(usb, {sysex_id++, 0, Command::pattern_status, Target::pattern}, {kind, 0, 1}, Status::invalid);
    exchange(usb, {sysex_id++, 0, Command::pattern_status, Target::pattern},
             {static_cast<uint8_t>(Kind::linear_pattern), 0, 2}, Status::invalid);
    const auto identify = transact(usb, {sysex_id++, 0, Command::identify, Target::device}, {});
    assert(identify[0] == static_cast<uint8_t>(Status::ok) &&
           identify.size() >= identify_reply_pattern_kind_mask_offset + sizeof(uint32_t) + 1u &&
           read_le(identify.data() + 1 + identify_reply_pattern_kind_mask_offset, sizeof(uint32_t)) ==
               preset::pattern_kind_mask());
}

SLATE_TEST(public_midi_direct_contract) {
    using namespace slate;
    using namespace slate::public_sysex;
    PublicMidi public_midi{};
    const Source editor{7u, SLATE_MIDI_USB, SLATE_MIDI_USB_CABLE_EDITOR};
    auto& s = public_midi.session(editor, 1000u);
    const auto initial_gen = s.session_generation;
    assert(s.generation == 7u && initial_gen != 0);
    assert(public_midi.session_current(editor, initial_gen));
    assert(!public_midi.session_current(editor, initial_gen ^ 1u));
    assert(!public_midi.session_current({8u, SLATE_MIDI_USB, SLATE_MIDI_USB_CABLE_EDITOR}, initial_gen));

    assert(PublicMidi::admits(s, 1u));
    public_midi.advance_transaction(s, 5u);
    assert(!PublicMidi::admits(s, 5u) && PublicMidi::admits(s, 6u));

    Request req{{6u, 0u, Command::identify, Target::device}, editor, {}, 0u, false};
    Reply rep{};
    rep.append_le(0x12345678u, sizeof(uint32_t));
    public_midi.commit(s, req, rep, 1500u, editor_group);
    assert(!PublicMidi::admits(s, 6u) && PublicMidi::admits(s, 7u));

    Reply replayed{};
    assert(public_midi.replay_terminal_reply(public_midi.session_at(editor), req, replayed, 1500u));
    assert(replayed.status == Status::ok && replayed.size == sizeof(uint32_t));
    assert(!public_midi.replay_terminal_reply(public_midi.session_at(editor),
        Request{{7u, 0u, Command::identify, Target::device}, editor, {}, 0u, false}, replayed, 1500u));
    assert(public_midi.replay_terminal_reply(public_midi.session_at(editor), req, replayed,
        1500u + receipt_timeout_us) && replayed.status == Status::sequence);

    public_midi.renew(s, 2000u);
    assert(s.session_generation != 0 && s.session_generation != initial_gen);
    assert(PublicMidi::admits(s, 1u));

    public_midi.discard_stale_sessions(SLATE_MIDI_USB, 8u);
    assert(!public_midi.session_current(editor, s.session_generation));
}
}  // namespace
