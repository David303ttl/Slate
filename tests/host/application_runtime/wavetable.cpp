/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "application_runtime/support.h"

namespace {
SLATE_TEST(wavetable_panel_and_midi) {
    LivePresetFixture f;
    PresetPanel panel{f.app};
    auto& synthesis = f.synthesis;
    auto& kernel = KernelStateProbe::kernel(synthesis);
    constexpr auto wt = SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE_WAVETABLE;
    constexpr auto bank = SLATE_PARAMETER_ENGINE_WT_OSC1_BANK;
    constexpr uint8_t channel = 0;
    const auto sound = [&](uint8_t timbre, uint32_t parameter) {
        const auto* value = control_parameter(synthesis.active_controls(timbre)->view(), parameter);
        assert(value != nullptr);
        return *value;
    };
    const auto sweep = test::stepped_bank(1, true), shape = test::stepped_bank(7, true, 900),
               cycle = test::stepped_bank(15, false);
    auto single = cycle.view();
    single.source_frames = 12;
    const auto banks = [](const WavetableBank& first, const WavetableBank& second) {
        return test::resident_set({first, second});
    };
    assert(synthesis.engine_choice_available(wt));
    assert(select_engine(synthesis, 0, discrete(wt), true) == ControlStageStatus::bank_unresolved);
    render_application_audio(f.app);
    assert(select_engine(synthesis, 0, discrete(wt), true, &test::default_wavetable_set()) == ControlStageStatus::staged);
    assert(kernel.pending_engine(0) == EngineId::wavetable);
    assert(select_engine(synthesis, 1, discrete(wt), true, &test::default_wavetable_set()) != ControlStageStatus::staged);
    render_application_audio(f.app);
    assert(kernel.bound_engine(0) == EngineId::wavetable && kernel.bound_engine(1) == EngineId::subtractive);
    const auto& second_default = test::default_wavetable_set().banks[1];
    const auto first_bank = banks(sweep.view(), second_default), shape_bank = banks(shape.view(), second_default);
    assert(synthesis.set_parameter(0, bank, discrete(1), nullptr, nullptr, &first_bank) == ControlStageStatus::staged);
    render_application_audio(f.app);
    assert(slate::KernelStateProbe::handoff(synthesis).set_receive_channel(1, channel));
    constexpr auto vca = SLATE_PARAMETER_ENGINE_SUB_VELOCITY_VCA_DEPTH;
    constexpr auto vcf = SLATE_PARAMETER_ENGINE_SUB_VELOCITY_VCF_DEPTH;
    panel.press(SLATE_CONTROL_PERF);
    assert(panel.shows(1, " VCA% VCF% ALVL AFLT") && panel.shows(2, "  +0%  +0%  1.9  50%"));
    panel.turn(0, 25);
    panel.turn(1, -50);
    assert(panel.shows(2, " +25% -50%  1.9  50%"));
    render_application_audio(f.app);
    assert(std::fabs(sound(0, vca).continuous - .25f) < 1e-6f &&
           std::fabs(sound(0, vcf).continuous + .5f) < 1e-6f);
    assert(sound(1, vca).continuous == .5f && sound(1, vcf).continuous == 0);
    ApplicationRuntimeTestAccess::open_sound_editor(f.app);
    if (!panel.shows(0, "A WT  BANK")) panel.press(SLATE_CONTROL_SOUND);
    assert(panel.starts_with(0, "A WT  BANK") && panel.shows(1, " 1 W001            M") && panel.shows(2, " 2 W000            M"));
    panel.turn(0, 1);
    assert(panel.shows(1, ">1 W002             ") && sound(0, bank).discrete == 1 && !synthesis.pending_controls(0));
    panel.press(SLATE_CONTROL_MENU);
    assert(panel.shows(1, " 1 W001            M"));
    assert(synthesis.set_parameter(0, bank, discrete(7), nullptr, nullptr, &shape_bank) == ControlStageStatus::staged);
    assert(panel.shows(1, " 1 W007            M") && panel.shows(3, "BUSY"));
    render_application_audio(f.app);
    assert(sound(0, bank).discrete == 7);
    // A bank-only publication keeps the modulation program; the engine re-applies instead of re-evaluating.
    const auto program_generation = synthesis.active_controls(0)->modulation_generation;
    assert(synthesis.set_parameter(0, bank, discrete(1), nullptr, nullptr, &first_bank) == ControlStageStatus::staged);
    render_application_audio(f.app);
    assert(sound(0, bank).discrete == 1 && !synthesis.pending_controls(0));
    assert(synthesis.active_controls(0)->modulation_generation == program_generation);
    // A block that may admit notes holds a bank-only publication back one block; a mixed edit is not held.
    assert(synthesis.set_parameter(0, bank, discrete(7), nullptr, nullptr, &shape_bank) == ControlStageStatus::staged);
    feed_application_control(f.app, SLATE_MIDI_DIN, channel, SLATE_MIDI_CC_MOD_WHEEL, 0);
    render_application_audio(f.app);
    assert(sound(0, bank).discrete == 1 && synthesis.pending_controls(0));
    render_application_audio(f.app);
    assert(sound(0, bank).discrete == 7 && !synthesis.pending_controls(0));
    assert(synthesis.set_parameter(0, bank, discrete(1), nullptr, nullptr, &first_bank) == ControlStageStatus::staged);
    slate_parameter_value depth{};
    depth.continuous = .3f;
    assert(synthesis.set_parameter(0, vca, depth) == ControlStageStatus::staged);
    feed_application_control(f.app, SLATE_MIDI_DIN, channel, SLATE_MIDI_CC_MOD_WHEEL, 0);
    render_application_audio(f.app);
    assert(sound(0, bank).discrete == 1 && !synthesis.pending_controls(0));

    constexpr auto osc1_frame = SLATE_PARAMETER_ENGINE_WT_OSC1_FRAME;
    const auto single_bank = banks(single, second_default);
    assert(synthesis.set_parameter(0, osc1_frame, discrete(1)) == ControlStageStatus::unchanged);
    assert(synthesis.set_parameter(0, bank, discrete(15), nullptr, nullptr, &single_bank) == ControlStageStatus::staged);
    render_application_audio(f.app);
    panel.press(SLATE_CONTROL_SOUND);
    panel.press(SLATE_CONTROL_SOUND);
    panel.press(SLATE_CONTROL_MENU);
    assert(selected_bank_frames(engine_bank_fields(EngineId::wavetable), synthesis.active_controls(0)->prepared,
                                osc1_frame) == 12);

    constexpr auto attack = SLATE_PARAMETER_ENV_AMP_ATTACK_DURATION;
    for (const auto port : {SLATE_MIDI_DIN, SLATE_MIDI_USB}) {
        if (port == SLATE_MIDI_USB) {
            assert(select_engine(synthesis, 1, discrete(engine_choice(EngineId::acid)), true) ==
                   ControlStageStatus::staged);
            render_application_audio(f.app);
            assert(kernel.bound_engine(1) == EngineId::acid);
        }
        const uint8_t attack_wire = port == SLATE_MIDI_DIN ? 54 : 86;
        feed_application_control(f.app, port, channel, slate_parameters[attack].cc[0], attack_wire);
        drain_application_edits(f.app);
        render_application_audio(f.app);
        slate_parameter_value expected{};
        assert(slate_parameter_cc_value(attack, attack_wire, &expected));
        assert(sound(0, attack).continuous == expected.continuous &&
               sound(1, attack).continuous == expected.continuous);

        const uint8_t depth_wire = port == SLATE_MIDI_DIN ? 127 : 0;
        feed_application_control(f.app, port, channel, slate_parameters[vca].cc[0], depth_wire);
        send_application_nrpn(f.app, port, channel, application_nrpn_address(vcf), 8192,
                              SLATE_PARAMETER_MIDI_FINE_VALUE_BITS);
        drain_application_edits(f.app);
        render_application_audio(f.app);
        const auto vca_expected = depth_wire == 0 ? -1.0f : 1.0f;
        const auto vcf_expected = application_nrpn_value(vcf, 8192, SLATE_PARAMETER_MIDI_FINE_VALUE_BITS).continuous;
        assert(sound(0, vca).continuous == vca_expected && sound(0, vcf).continuous == vcf_expected);
        if (port == SLATE_MIDI_DIN)
            assert(sound(1, vca).continuous == vca_expected && sound(1, vcf).continuous == vcf_expected);
        else
            assert(control_parameter(synthesis.active_controls(1)->view(), vca) == nullptr &&
                   control_parameter(synthesis.active_controls(1)->view(), vcf) == nullptr);
        constexpr auto position = SLATE_PARAMETER_ENGINE_WT_OSC2_POSITION;
        const uint8_t morph = port == SLATE_MIDI_DIN ? 30 : 104;
        feed_application_control(f.app, port, channel, slate_parameters[position].cc[0], morph);
        drain_application_edits(f.app);
        render_application_audio(f.app);
        assert(slate_parameter_cc_value(position, morph, &expected));
        assert(sound(0, position).continuous == expected.continuous);
        constexpr uint16_t fine = 10231;
        send_application_nrpn(f.app, port, channel, application_nrpn_address(position), fine,
                              SLATE_PARAMETER_MIDI_FINE_VALUE_BITS);
        drain_application_edits(f.app);
        render_application_audio(f.app);
        assert(sound(0, position).continuous ==
               application_nrpn_value(position, fine, SLATE_PARAMETER_MIDI_FINE_VALUE_BITS).continuous);

    }

    const auto acid = discrete(SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE_ACID);
    assert(select_engine(synthesis, 0, acid, true) == ControlStageStatus::staged);
    render_application_audio(f.app);
    drain_application_edits(f.app);
    assert(kernel.bound_engine(0) == EngineId::acid && !synthesis.pending_controls(0));
}

SLATE_TEST(wavetable_articulation_and_tuned_pitch) {
    LivePresetFixture f;
    auto& runtime = f.synthesis;
    assert(select_engine(runtime, 0, discrete(engine_choice(EngineId::wavetable)), true,
                                 &test::default_wavetable_set()) == ControlStageStatus::staged);
    render_application_audio(f.app);
    f.edit(0, SLATE_PARAMETER_ENGINE_WT_OSC2_LEVEL, 1);
    f.edit(0, SLATE_PARAMETER_ENGINE_WT_ARTICULATION_PORTAMENTO_TIME, .001f);
    f.edit(0, SLATE_PARAMETER_ENGINE_SUB_VELOCITY_VCA_DEPTH, 1);
    f.edit(0, SLATE_PARAMETER_ENGINE_SUB_VELOCITY_VCF_DEPTH, 1);
    f.edit(0, SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF, .6f);
    constexpr auto pitch_time = SLATE_PARAMETER_ENGINE_WT_ARTICULATION_PORTAMENTO_TIME;
    constexpr auto osc1_tuning = SLATE_PARAMETER_ENGINE_WT_OSC1_TUNING;
    constexpr auto osc1_position = SLATE_PARAMETER_ENGINE_WT_OSC1_POSITION;
    const auto* active_before_edits = runtime.active_controls(0);
    const auto old_pitch_frames = active_before_edits->prepared.pitch.portamento_frames;
    const auto old_tuning = wavetable_prepared(active_before_edits->prepared).tuning[0];
    const auto old_tuning_value = control_parameter(active_before_edits->view(), osc1_tuning)->discrete;
    const auto old_time_value = control_parameter(active_before_edits->view(), pitch_time)->continuous;
    const auto old_position_value = control_parameter(active_before_edits->view(), osc1_position)->continuous;
    slate_parameter_value next_time{};
    next_time.continuous = .0011f;
    assert(runtime.set_parameter(0, pitch_time, next_time) == ControlStageStatus::staged);
    assert(runtime.pending_controls(0)->prepared.pitch.portamento_frames != old_pitch_frames);
    assert(runtime.set_parameter(0, osc1_tuning, discrete(12)) == ControlStageStatus::staged);
    slate_parameter_value next_position{};
    next_position.continuous = .25f;
    assert(runtime.set_parameter(0, osc1_position, next_position) == ControlStageStatus::staged);
    const auto* pending_edits = runtime.pending_controls(0);
    assert(runtime.active_controls(0) == active_before_edits);
    assert(control_parameter(active_before_edits->view(), osc1_tuning)->discrete == old_tuning_value);
    assert(wavetable_prepared(active_before_edits->prepared).tuning[0] == old_tuning);
    assert(control_parameter(pending_edits->view(), osc1_tuning)->discrete == 12);
    assert(control_parameter(pending_edits->view(), osc1_position)->continuous == .25f);
    assert(wavetable_prepared(pending_edits->prepared).tuning[0] != old_tuning);
    const auto* wavetable = ProductionEngineSet::find(EngineId::wavetable);
    assert(wavetable != nullptr);
    PreparedSoundControls reference_controls{};
    assert(prepare_sound_controls(pending_edits->view(), &active_before_edits->prepared,
                                  wavetable->operations->prepare_controls, reference_controls));
    const auto& staged = pending_edits->prepared;
    assert(staged.pitch.register_multiplier == reference_controls.pitch.register_multiplier &&
           staged.pitch.portamento_frames == reference_controls.pitch.portamento_frames &&
           staged.pitch.legato == reference_controls.pitch.legato &&
           staged.pitch.portamento_mode == reference_controls.pitch.portamento_mode &&
           staged.pitch.bend_range == reference_controls.pitch.bend_range);
    assert(wavetable_prepared(staged).tuning[0] == wavetable_prepared(reference_controls).tuning[0] &&
           wavetable_prepared(staged).tuning[1] == wavetable_prepared(reference_controls).tuning[1]);
    render_application_audio(f.app);
    assert(runtime.active_controls(0)->generation == pending_edits->generation);
    assert(control_parameter(runtime.active_controls(0)->view(), osc1_tuning)->discrete == 12);
    slate_parameter_value restore_time{};
    restore_time.continuous = old_time_value;
    slate_parameter_value restore_position{};
    restore_position.continuous = old_position_value;
    assert(runtime.set_parameter(0, pitch_time, restore_time) == ControlStageStatus::staged);
    assert(runtime.set_parameter(0, osc1_tuning, discrete(old_tuning_value)) == ControlStageStatus::staged);
    assert(runtime.set_parameter(0, osc1_position, restore_position) == ControlStageStatus::staged);
    render_application_audio(f.app);
    assert(control_parameter(runtime.active_controls(0)->view(), pitch_time)->continuous == old_time_value &&
           control_parameter(runtime.active_controls(0)->view(), osc1_tuning)->discrete == old_tuning_value &&
           control_parameter(runtime.active_controls(0)->view(), osc1_position)->continuous == old_position_value);
    const auto edit = [&](uint32_t parameter, int32_t value) {
        assert(runtime.set_parameter(0, parameter, discrete(value)) == ControlStageStatus::staged);
    };
    edit(SLATE_PARAMETER_ENGINE_WT_OSC1_TUNING, 24);
    edit(SLATE_PARAMETER_ENGINE_WT_OSC1_FINE_TUNING, 100);
    edit(SLATE_PARAMETER_ENGINE_WT_OSC2_TUNING, -24);
    edit(SLATE_PARAMETER_ENGINE_WT_OSC2_FINE_TUNING, -100);
    edit(SLATE_PARAMETER_ENGINE_WT_PITCH_BEND_RANGE, 24);
    edit(SLATE_PARAMETER_ENGINE_WT_ARTICULATION_PORTAMENTO_MODE, SLATE_PARAMETER_ENGINE_WT_ARTICULATION_PORTAMENTO_MODE_ON);
    render_application_audio(f.app);
    const auto& ops = WavetableEngine::operations;
    WavetableTimbre timbre{};
    WavetableVoice voice{};
    WavetableScratch scratch{};
    constexpr uint16_t frames = SLATE_AUDIO_BLOCK_FRAMES;
    const auto prepare = [&] (float bend) {
        assert(ops.prepare_block(&timbre, runtime.active_controls(0)->view(bend), frames, &scratch) ==
               EngineOpStatus::applied);
    };
    const auto action = [&](const EngineNoteAction& note, uint16_t offset) {
        assert(ops.apply_note_action(&voice, &timbre, note, {frames, offset}, &scratch) == EngineOpStatus::applied);
    };
    const auto render = [&](uint16_t offset, uint16_t length) {
        const auto remaining = timbre.velocity.gain.remaining;
        const auto* samples = ops.render_voice_block(&voice, &timbre, length, {frames, offset}, &scratch);
        assert(samples == scratch.mono && !voice.faulted);
        assert(timbre.velocity.gain.remaining == (length < remaining ? remaining - length : 0));
        for (uint16_t i = 0; i < length; ++i) assert(std::isfinite(samples[i]));
    };
    const auto note = [](uint8_t key, uint8_t velocity) {
        return EngineNoteAction{1, EngineActionKind::note_on, StepKind::none, SharedPitchService::from_key(key), velocity, 0, 0};
    };
    assert(ops.initialize_timbre(&timbre, {}, &scratch) == EngineOpStatus::applied);
    prepare(-1);
    assert(ops.initialize_voice(&voice, &timbre, {1, 1, 0}, {frames, 0}, &scratch) == EngineOpStatus::applied);
    action(note(0, 1), 0);
    render(0, frames);
    assert(std::fabs(timbre.velocity.gain.ramp.target - 1.0f / 127) < 1e-7f && timbre.velocity.cutoff_offset == -.5f);
    const float soft_cutoff = timbre.lowpass.cutoff_hz();
    const auto quiet_increment = scratch.tuned[0].increments[1];
    assert(quiet_increment > 0 && scratch.tuned[0].increments[0] > quiet_increment);
    prepare(-1);
    action(note(127, 127), 0);
    assert(timbre.velocity.gain.ramp.target == 1 && timbre.velocity.gain.remaining == frames);
    assert(timbre.pitch.remaining_frames() > frames && timbre.envelopes[SLATE_ENVELOPE_ROLE_AMP].elapsed == 0);
    render(0, frames);
    assert(timbre.velocity.cutoff_offset == .5f && timbre.lowpass.cutoff_hz() > soft_cutoff);
    assert(scratch.tuned[0].increments[1] > quiet_increment);
    prepare(1);
    render(0, frames);
    const uint32_t cap = static_cast<uint32_t>(.45 * 4294967296.0);
    const auto key = SharedPitchService::from_key(127);
    const double reference = key.reference_hz * std::exp2(-1.0 / 12) * 4294967296.0 /
                             (static_cast<double>(SLATE_CORE_CLOCK_HZ) / SLATE_AUDIO_FRAME_CYCLES);
    assert(scratch.tuned[frames - 1].increments[0] == cap);
    assert(std::fabs(scratch.tuned[frames - 1].increments[1] - reference) <= reference * 0.000002);
    assert(timbre.pitch.resolved_pitch().key == 127 && timbre.pitch.remaining_frames() == 0);

    edit(SLATE_PARAMETER_ENGINE_WT_ARTICULATION_TRANSITION, SLATE_PARAMETER_ENGINE_WT_ARTICULATION_TRANSITION_LEGATO);
    render_application_audio(f.app);
    prepare(1);
    const auto elapsed = timbre.envelopes[SLATE_ENVELOPE_ROLE_AMP].elapsed;
    action(note(112, 32), 0);
    assert(timbre.pitch.gate() && timbre.envelopes[SLATE_ENVELOPE_ROLE_AMP].elapsed == elapsed);
    render(0, 8);
    const auto tied_gain = timbre.velocity.gain.ramp.target;
    const auto tied_cutoff = timbre.velocity.cutoff_offset;
    action({1, EngineActionKind::step, StepKind::tie, {}, {}, 0, 0}, 8);
    assert(timbre.pitch.gate() && timbre.pitch.resolved_pitch().key == 112);
    render(8, 4);
    action({1, EngineActionKind::step, StepKind::rest, {}, {}, 0, 0}, 12);
    assert(timbre.velocity.gain.ramp.target == tied_gain && timbre.velocity.cutoff_offset == tied_cutoff);
    assert(ops.query_voice_lifecycle(&voice) == VoiceLifecycle::release_tail);
    render(12, 9);
    action(note(60, 127), 21);
    assert(ops.query_voice_lifecycle(&voice) == VoiceLifecycle::active &&
           timbre.envelopes[SLATE_ENVELOPE_ROLE_AMP].elapsed == 0);
    assert(timbre.velocity.gain.ramp.target == 1 && timbre.velocity.cutoff_offset == tied_cutoff);
    render(21, frames - 21);
    prepare(1);
    render(0, frames);
    assert(timbre.velocity.cutoff_offset == .5f && timbre.velocity.gain.remaining == 0);

    f.edit(0, SLATE_PARAMETER_ACCENT_FILTER, 1);
    f.edit(0, SLATE_PARAMETER_ENGINE_SUB_VELOCITY_VCA_DEPTH, 0);
    f.edit(0, SLATE_PARAMETER_ENGINE_SUB_VELOCITY_VCF_DEPTH, 0);
    f.edit(0, SLATE_PARAMETER_ENV_FILTER_ATTACK_DURATION, 0);
    f.edit(0, SLATE_PARAMETER_ENV_FILTER_DECAY_DURATION, 0);
    f.edit(0, SLATE_PARAMETER_ENV_FILTER_SUSTAIN_RAMP_TARGET, 1);
    f.edit(0, SLATE_PARAMETER_ENV_FILTER_AMOUNT, 0);
    f.edit(0, SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF, .25f);
    f.edit(0, SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_TRACK, 0);
    f.edit(0, SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_RESONANCE, 0);
    prepare(1);
    ops.set_accent_latch(&timbre, true);
    action({1, EngineActionKind::step, StepKind::note,
        SharedPitchService::from_key(60), NoteVelocity(100), static_cast<uint8_t>(accent), 0}, 0);
    assert(timbre.accented && timbre.velocity.gain.ramp.target == timbre.sound->accent_gain);
    render(0, frames);
    assert(timbre.envelopes[SLATE_ENVELOPE_ROLE_FILTER].value == 1 &&
           timbre.lowpass.cutoff_hz() == SLATE_PARAMETER_FILTER_CEILING_HZ);
    prepare(1);
    ops.set_accent_latch(&timbre, false);
    action(note(60, 100), 0);
    assert(!timbre.accented && timbre.velocity.gain.ramp.target == 1);
    render(0, frames);
    edit(SLATE_PARAMETER_ENGINE_WT_OSC2_TUNING, 0);
    edit(SLATE_PARAMETER_ENGINE_WT_OSC2_FINE_TUNING, 0);
    edit(SLATE_PARAMETER_ENGINE_WT_FM_RATIO, SLATE_PARAMETER_ENGINE_WT_FM_RATIO_RATIO_3_2);
    render_application_audio(f.app);
    prepare(0);
    action(note(36, 100), 0);
    render(0, frames);
    const auto check_ratio = [&](double expected) {
        const auto& increments = scratch.tuned[0].increments;
        assert(increments[0] > 0);
        const double observed = static_cast<double>(increments[1]) / increments[0];
        assert(std::abs(observed - expected) <= 2.0e-6);
    };
    check_ratio(1.5);
    edit(SLATE_PARAMETER_ENGINE_WT_OSC2_TUNING, 12);
    render_application_audio(f.app);
    prepare(0);
    render(0, frames);
    check_ratio(3);
    assert(ops.reset_voice(&voice, &timbre, &scratch) == EngineOpStatus::applied);
    assert(!timbre.accented);
}

SLATE_TEST(midi_velocity_accents_every_engine) {
    using namespace slate;
    LivePresetFixture f;
    const auto accented = [&](EngineId engine) {
        const void* state = KernelStateProbe::timbre_state(KernelStateProbe::kernel(f.synthesis), 0);
        switch (engine) {
        case EngineId::subtractive: return static_cast<const SubTimbre*>(state)->accented;
        case EngineId::wavetable: return static_cast<const WavetableTimbre*>(state)->accented;
        case EngineId::acid: return static_cast<const AcidTimbre*>(state)->accented;
        default: return static_cast<const FmTimbre*>(state)->accented;
        }
    };
    const auto play = [&](slate_midi_port port, uint8_t key, uint8_t velocity) {
        feed_application_note(f.app, port, SLATE_MIDI_CHANNEL_1_INDEX, key, velocity);
        render_application_audio(f.app);
    };
    uint8_t key = 48;
    for (const auto engine : {EngineId::subtractive, EngineId::wavetable, EngineId::acid, EngineId::fm}) {
        const auto status = select_engine(f.synthesis, 0, discrete(engine_choice(engine)), true,
                                                      &test::default_wavetable_set());
        assert(status == ControlStageStatus::staged || status == ControlStageStatus::unchanged);
        for (uint16_t block = 0; block <= binding_fade_frames; block += SLATE_AUDIO_BLOCK_FRAMES)
            render_application_audio(f.app);
        drain_application_edits(f.app);
        assert(f.synthesis.bound_engine(0) == engine);
        for (const auto port : {SLATE_MIDI_DIN, SLATE_MIDI_USB}) {
            play(port, ++key, 101);
            assert(accented(engine));
            play(port, ++key, 100);
            assert(!accented(engine));
            play(port, ++key, 127);
            assert(accented(engine));
        }
    }
}

SLATE_TEST(wavetable_routes_track_clamped_morph_range) {
    using namespace slate;
    constexpr uint16_t frames = SLATE_AUDIO_BLOCK_FRAMES;
    constexpr auto position = SLATE_PARAMETER_ENGINE_WT_OSC1_POSITION;
    const auto& engine = *ProductionEngineSet::find(EngineId::wavetable);
    const auto& layout = *engine.parameter_layout;
    slate_parameter_value values[SLATE_ENGINE_PARAMETER_WAVETABLE_COUNT]{};
    assert(generated_defaults(engine, values));
    values[SLATE_ENGINE_PARAMETER_WAVETABLE_ENGINE_WT_OSC1_POSITION].continuous = 0.05f;
    values[SLATE_ENGINE_PARAMETER_WAVETABLE_ENGINE_WT_OSC1_LEVEL].continuous = 1;
    values[SLATE_ENGINE_PARAMETER_WAVETABLE_ENGINE_WT_OSC2_LEVEL].continuous = 0;
    values[SLATE_ENGINE_PARAMETER_WAVETABLE_MOD_ROUTE_01_SOURCE].discrete = SLATE_PARAMETER_MOD_ROUTE_01_SOURCE_L1;
    values[SLATE_ENGINE_PARAMETER_WAVETABLE_MOD_ROUTE_01_DESTINATION].discrete =
        SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_WT1_POS;
    values[SLATE_ENGINE_PARAMETER_WAVETABLE_MOD_ROUTE_01_DEPTH].continuous = 0.35f;
    values[SLATE_ENGINE_PARAMETER_WAVETABLE_MOD_ROUTE_02_SOURCE].discrete = SLATE_PARAMETER_MOD_ROUTE_02_SOURCE_L2;
    values[SLATE_ENGINE_PARAMETER_WAVETABLE_MOD_ROUTE_02_DESTINATION].discrete =
        SLATE_PARAMETER_MOD_ROUTE_02_DESTINATION_WT1_POS;
    values[SLATE_ENGINE_PARAMETER_WAVETABLE_MOD_ROUTE_02_DEPTH].continuous = -0.15f;
    values[SLATE_ENGINE_PARAMETER_WAVETABLE_MOD_ROUTE_03_SOURCE].discrete = SLATE_PARAMETER_MOD_ROUTE_03_SOURCE_VEL;
    values[SLATE_ENGINE_PARAMETER_WAVETABLE_MOD_ROUTE_03_DESTINATION].discrete =
        SLATE_PARAMETER_MOD_ROUTE_03_DESTINATION_WT1_POS;
    values[SLATE_ENGINE_PARAMETER_WAVETABLE_MOD_ROUTE_03_DEPTH].continuous = 0.2f;

    ModulationProgram program{};
    assert(compile_modulation_program(engine.id, &layout, values, program));
    assert(program.route_count == 3 && program.destination_count == 1);
    float sources[SLATE_MODULATION_SOURCE_COUNT]{};
    sources[SLATE_MODULATION_SOURCE_VELOCITY] = 0.5f;
    for (const float source : {-1.0f, 0.0f, 1.0f}) {
        sources[SLATE_MODULATION_SOURCE_LFO_1] = source;
        sources[SLATE_MODULATION_SOURCE_LFO_2] = -source;
        ModulationValues effective{};
        assert(evaluate_modulation(program, sources, all_modulation_destinations_mask, effective));
        constexpr float upper = 0.65f;
        const float measured = modulation_value(effective, position, -1.0f);
        assert(std::fabs(measured - (source + 1) * 0.5f * upper) < 1e-6f);

        const uint16_t selected = static_cast<uint16_t>(position);
        const uint32_t mask = modulation_destination_mask(program, &selected, 1);
        assert(mask == 1u);
        ModulationValues partial{};
        assert(evaluate_modulation(program, sources, mask, partial));
        assert(partial.count == 1 && partial.native_values[0] == measured);
        ModulationValues unselected{};
        assert(evaluate_modulation(program, sources, 0u, unselected) && unselected.count == 0);
    }

    {
        ModulationProgram pair = program;
        pair.destinations[1] = pair.destinations[0];
        pair.destinations[1].parameter = static_cast<uint16_t>(slate_modulation_destination_parameters[0]);
        pair.destination_count = 2;
        pair.routes[pair.route_count - 1].destination = 1;
        float pair_sources[SLATE_MODULATION_SOURCE_COUNT]{};
        pair_sources[SLATE_MODULATION_SOURCE_LFO_1] = 1;
        ModulationValues merged{};
        assert(evaluate_modulation(pair, pair_sources, all_modulation_destinations_mask, merged));
        assert(merged.count == 2 && merged.present == 3u);
        const float untouched = merged.native_values[1];
        pair_sources[SLATE_MODULATION_SOURCE_LFO_1] = -1;
        assert(evaluate_modulation(pair, pair_sources, 1u, merged));
        assert(merged.present == 3u && merged.native_values[1] == untouched);
        assert(modulation_route_sources(pair, 2u) ==
               uint32_t{1} << pair.routes[pair.route_count - 1].source);
    }

    {
        ModulationRuntime a{}, b{};
        a.dirty = b.dirty = false;
        const EngineBlockContext frame_zero{frames, 0};
        const EngineBlockContext mid_block{frames, 9};
        const ModulationSourceControls controls{};
        for (uint32_t block = 0; block < 4; ++block) {
            begin_modulation_block(a, controls, 0, block * frames);
            begin_modulation_block(b, controls, 1, block * frames);
            assert(modulation_refresh_due(a, frame_zero) != modulation_refresh_due(b, frame_zero));
            assert(!modulation_refresh_due(a, mid_block));
        }
        a.dirty = true;
        assert(modulation_refresh_due(a, mid_block));
        a.dirty = false;
        // A new voice's articulation reset keeps the timbre's refresh schedule.
        a.sources.envelopes[0].value = 0.5f;
        reset_modulation_envelopes(a);
        assert(a.sources.envelopes[0].value == 0 && !modulation_refresh_due(a, mid_block));

        ModulationValues note{};
        note.count = program.destination_count;
        note.present = 1u;
        note.parameters[0] = program.destinations[0].parameter;
        note.native_values[0] = 0.25f;
        ModulationProgram unfed = program;
        unfed.note_fed_mask = 0;
        // Every destination evaluated at the note is adopted, whatever source feeds it.
        assert(adopt_note_modulation(a, unfed, note) && a.values.has(0));
        a.values = {};
        ModulationProgram fed = program;
        fed.note_fed_mask = 1u;
        assert(adopt_note_modulation(a, fed, note));
        assert(a.values.has(0) && a.values.native_values[0] == 0.25f && a.values.count == program.destination_count);
        assert(modulation_value(a.values, program.destinations[0].parameter, -1.0f) == 0.25f);
        float absent = -1.0f;
        assert(!find_modulation_value(ModulationValues{}, program.destinations[0].parameter, absent) && absent == -1.0f);
        assert(note_modulation_outputs(fed, 0) == (1u & ~fed.envelope_stage_mask));
        assert(note_modulation_outputs(fed, 1u) == 0u && note_modulation_outputs(unfed, 0) == 0u);
        assert(note_entry_action(EnvelopeActionKind::trigger) && note_entry_action(EnvelopeActionKind::slide) &&
               !note_entry_action(EnvelopeActionKind::release) && !note_entry_action(EnvelopeActionKind::tie));
    }

    for (uint32_t choice = 0; choice < SLATE_MODULATION_DESTINATION_COUNT; ++choice) {
        const uint16_t parameter = slate_modulation_destination_parameters[choice];
        const auto& descriptor = slate_parameters[parameter];
        assert(((descriptor.type == SLATE_PARAMETER_CONTINUOUS && descriptor.step == 0) ||
                descriptor.type == SLATE_PARAMETER_ENUM) && !descriptor.has_fixed_value);
        ModulationProgram law = program;
        law.route_count = 1;
        law.destination_count = 1;
        if (descriptor.midi_scope == SLATE_PARAMETER_MIDI_SCOPE_PERFORMANCE) continue;
        const uint8_t flags = descriptor.step != 0 ? modulation_destination_stepped : uint8_t{0};
        law.destinations[0] = {parameter, SLATE_MODULATION_DESTINATION_ADDITIVE, flags, 0};
        law.routes[0] = {SLATE_MODULATION_SOURCE_LFO_1, 0, 1, false};
        constexpr int sweep_steps = 64;
        for (int step = -sweep_steps; step <= sweep_steps; ++step) {
            float law_sources[SLATE_MODULATION_SOURCE_COUNT]{};
            law_sources[SLATE_MODULATION_SOURCE_LFO_1] = static_cast<float>(step) / (sweep_steps / 2);
            ModulationValues fast{};
            assert(evaluate_modulation(law, law_sources, all_modulation_destinations_mask, fast));
            float reference = 0;
            assert(slate_parameter_from_composition(parameter, law_sources[SLATE_MODULATION_SOURCE_LFO_1],
                                                    &reference));
            assert(fast.count == 1 && fast.native_values[0] == reference);
        }
    }

    values[SLATE_ENGINE_PARAMETER_WAVETABLE_MOD_ROUTE_02_DEPTH].continuous = 0;
    values[SLATE_ENGINE_PARAMETER_WAVETABLE_MOD_ROUTE_03_DEPTH].continuous = 0;
    values[SLATE_ENGINE_PARAMETER_WAVETABLE_MOD_LFO_1_SHAPE].discrete = SLATE_PARAMETER_MOD_LFO_1_SHAPE_SQUARE;
    const auto sweep = test::stepped_bank(0, true), cycle = test::stepped_bank(0, false);
    const auto render = [&](const test::ResidentBank& bank, float depth) {
        const auto banks = test::resident_set({bank.view(), sweep.view()});
        values[SLATE_ENGINE_PARAMETER_WAVETABLE_MOD_ROUTE_01_DEPTH].continuous = depth;
        ControlPublication publication;
        publication.initialize();
        assert(publication.stage(0, engine, values, layout.count, nullptr, nullptr, 0, &banks) == ControlStageStatus::staged);
        const auto input = publication.pending(0)->view();
        WavetableTimbre timbre{};
        WavetableVoice voice{};
        WavetableScratch scratch{};
        const auto& ops = WavetableEngine::operations;
        const EngineBlockContext block{frames, 0};
        assert(ops.initialize_timbre(&timbre, input, &scratch) == EngineOpStatus::applied);
        assert(ops.prepare_block(&timbre, input, frames, &scratch) == EngineOpStatus::applied);
        assert(ops.initialize_voice(&voice, &timbre, {1, 1, 0}, block, &scratch) == EngineOpStatus::applied);
        const EngineNoteAction note{1, EngineActionKind::note_on, StepKind::none,
            SharedPitchService::from_key(60), 127, 0, 0};
        assert(ops.apply_note_action(&voice, &timbre, note, block, &scratch) == EngineOpStatus::applied);
        assert(ops.render_voice_block(&voice, &timbre, frames, block, &scratch) != nullptr);
        assert(ops.prepare_block(&timbre, input, frames, &scratch) == EngineOpStatus::applied);
        const EngineBlockContext next_block{frames, 0, frames};
        const auto* rendered = ops.render_voice_block(&voice, &timbre, frames, next_block, &scratch);
        assert(rendered != nullptr);
        std::array<float, frames> result{};
        std::copy_n(rendered, frames, result.begin());
        return result;
    };
    assert(render(cycle, 0.35f) == render(cycle, 0));
    assert(render(sweep, 0.35f) != render(sweep, 0));
}

SLATE_TEST(source_control_destinations_reach_the_sources) {
    using namespace slate;
    const auto& engine = *ProductionEngineSet::find(EngineId::wavetable);
    const auto& layout = *engine.parameter_layout;
    slate_parameter_value values[SLATE_ENGINE_PARAMETER_WAVETABLE_COUNT]{};
    assert(generated_defaults(engine, values));
    values[SLATE_ENGINE_PARAMETER_WAVETABLE_MOD_ROUTE_01_SOURCE].discrete = SLATE_PARAMETER_MOD_ROUTE_01_SOURCE_L2;
    values[SLATE_ENGINE_PARAMETER_WAVETABLE_MOD_ROUTE_01_DESTINATION].discrete =
        SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_LFO1_AMT;
    values[SLATE_ENGINE_PARAMETER_WAVETABLE_MOD_ROUTE_01_DEPTH].continuous = -0.5f;
    values[SLATE_ENGINE_PARAMETER_WAVETABLE_MOD_ROUTE_02_SOURCE].discrete = SLATE_PARAMETER_MOD_ROUTE_02_SOURCE_L2;
    values[SLATE_ENGINE_PARAMETER_WAVETABLE_MOD_ROUTE_02_DESTINATION].discrete =
        SLATE_PARAMETER_MOD_ROUTE_02_DESTINATION_LFO1_RATE;
    values[SLATE_ENGINE_PARAMETER_WAVETABLE_MOD_ROUTE_02_DEPTH].continuous = 1.0f;
    ModulationProgram program{};
    assert(compile_modulation_program(engine.id, &layout, values, program));
    constexpr uint8_t rate_bit = 1u;
    constexpr uint8_t amount_bit = 1u << modulation_source_target_first_amount;
    assert(program.source_target_mask == (rate_bit | amount_bit));
    assert(program.destinations[program.source_targets[0]].parameter == SLATE_PARAMETER_MOD_LFO_1_RATE);

    ModulationSourceControls controls{};
    for (auto& lfo : controls.lfos) {
        lfo.shape = ModulationLfoShape::square;
        lfo.amount = 1.0f;
        lfo.rate_hz = 1.0f;
        lfo.division_ticks = 1;
    }
    ModulationRuntime runtime{};
    initialize_modulation_runtime(runtime, engine.id, 0);
    assert(update_modulation_runtime(runtime, program, controls, {}, {}));
    const auto& lfo = runtime.sources.lfos[0];
    assert(lfo.modulated_amount == 0.5f);
    assert(lfo.modulated_increment_q64 != 0);
    assert(modulation_value(runtime.values, SLATE_PARAMETER_MOD_LFO_1_RATE, 0.0f) ==
           slate_parameters[SLATE_PARAMETER_MOD_LFO_1_RATE].maximum);

    ModulationProgram empty{};
    assert(compile_modulation_program(engine.id, &layout, values, empty, nullptr, nullptr));
    empty.route_count = empty.destination_count = 0;
    empty.source_target_mask = 0;
    assert(update_modulation_runtime(runtime, empty, controls, {}, {}));
    assert(lfo.modulated_amount == modulation_amount_unmodulated && lfo.modulated_increment_q64 == 0);
}

SLATE_TEST(wavetable_late_note_retargets_level_after_phase_reset) {
    using namespace slate;
    constexpr uint16_t frames = SLATE_AUDIO_BLOCK_FRAMES;
    constexpr uint16_t late_frame = 21;
    const auto& engine = *ProductionEngineSet::find(EngineId::wavetable);
    const auto& layout = *engine.parameter_layout;
    slate_parameter_value values[SLATE_ENGINE_PARAMETER_WAVETABLE_COUNT]{};
    assert(generated_defaults(engine, values));
    const auto set_continuous = [&](uint32_t parameter, float value) {
        const uint16_t index = layout.local_indices[parameter];
        assert(index < layout.count);
        values[index].continuous = value;
    };
    set_continuous(SLATE_PARAMETER_ENGINE_WT_OSC1_LEVEL, 0);
    set_continuous(SLATE_PARAMETER_ENGINE_WT_OSC2_LEVEL, 0);
    set_continuous(SLATE_PARAMETER_ENV_AMP_ATTACK_DURATION, 0);
    set_continuous(SLATE_PARAMETER_ENV_AMP_DECAY_DURATION, 0);
    set_continuous(SLATE_PARAMETER_ENV_AMP_SUSTAIN_RAMP_TARGET, 1);
    values[layout.local_indices[SLATE_PARAMETER_MOD_ROUTE_01_SOURCE]].discrete =
        SLATE_PARAMETER_MOD_ROUTE_01_SOURCE_VEL;
    values[layout.local_indices[SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION]].discrete =
        SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_WT1_LEVEL;
    set_continuous(SLATE_PARAMETER_MOD_ROUTE_01_DEPTH, 0.8f);

    ControlPublication publication;
    publication.initialize();
    assert(publication.stage(0, engine, values, layout.count, nullptr, nullptr, 0,
                             &test::default_wavetable_set()) == ControlStageStatus::staged);
    const auto input = publication.pending(0)->view();
    const auto& operations = WavetableEngine::operations;
    WavetableTimbre timbre{};
    WavetableVoice voice{};
    WavetableScratch scratch{};
    assert(operations.initialize_timbre(&timbre, input, &scratch) == EngineOpStatus::applied);
    assert(operations.prepare_block(&timbre, input, frames, &scratch) == EngineOpStatus::applied);
    assert(operations.initialize_voice(&voice, &timbre, {1, 1, 0}, {frames, 0}, &scratch) ==
           EngineOpStatus::applied);
    const auto* silent = operations.render_voice_block(&voice, &timbre, late_frame,
        {frames, 0}, &scratch);
    assert(silent == scratch.mono && !voice.faulted);
    for (uint16_t frame = 0; frame < late_frame; ++frame) assert(silent[frame] == 0);

    const EngineNoteAction action{1, EngineActionKind::note_on, StepKind::none,
        SharedPitchService::from_key(60), NoteVelocity(127), 0, 0};
    assert(operations.apply_note_action(&voice, &timbre, action, {frames, late_frame}, &scratch) ==
           EngineOpStatus::applied);
    const auto* audible = operations.render_voice_block(&voice, &timbre,
        static_cast<uint16_t>(frames - late_frame), {frames, late_frame}, &scratch);
    assert(audible == scratch.mono && !voice.faulted);
    bool nonzero = false;
    for (uint16_t frame = 0; frame < frames - late_frame; ++frame)
        nonzero = nonzero || audible[frame] != 0;
    assert(nonzero);
}

/* The Wavetable sub oscillator prepares its octave shift and route, follows the VEL route to its level
 * and, routed Direct, bypasses a closed Character low-pass. */
SLATE_TEST(wavetable_sub_prepares_controls_and_bypasses_the_lowpass) {
    using namespace slate;
    constexpr uint16_t frames = SLATE_AUDIO_BLOCK_FRAMES;
    constexpr uint16_t settle_blocks = 24;
    constexpr uint16_t measured_blocks = 24;
    const auto& engine = *ProductionEngineSet::find(EngineId::wavetable);
    const auto& layout = *engine.parameter_layout;
    const auto block_energy = [&](bool direct, int32_t octave, bool velocity_route, bool& prepared_ok) {
        slate_parameter_value values[SLATE_ENGINE_PARAMETER_WAVETABLE_COUNT]{};
        assert(generated_defaults(engine, values));
        const auto set_continuous = [&](uint32_t parameter, float value) {
            values[layout.local_indices[parameter]].continuous = value;
        };
        const auto set_discrete = [&](uint32_t parameter, int32_t value) {
            values[layout.local_indices[parameter]].discrete = value;
        };
        set_continuous(SLATE_PARAMETER_ENGINE_WT_OSC1_LEVEL, 0);
        set_continuous(SLATE_PARAMETER_ENGINE_WT_OSC2_LEVEL, 0);
        set_continuous(SLATE_PARAMETER_ENGINE_WT_SUB_LEVEL, velocity_route ? 0 : 1);
        set_discrete(SLATE_PARAMETER_ENGINE_WT_SUB_OCTAVE, octave);
        set_discrete(SLATE_PARAMETER_ENGINE_WT_SUB_DIRECT, direct ? SLATE_PARAMETER_ENGINE_WT_SUB_DIRECT_ON :
                     SLATE_PARAMETER_ENGINE_WT_SUB_DIRECT_OFF);
        set_continuous(SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF, 0);
        set_continuous(SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_RESONANCE, 0);
        set_continuous(SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_TRACK, 0);
        set_continuous(SLATE_PARAMETER_ENGINE_SUB_VELOCITY_VCF_DEPTH, 0);
        set_continuous(SLATE_PARAMETER_ENV_FILTER_AMOUNT, 0);
        set_continuous(SLATE_PARAMETER_ENV_AMP_ATTACK_DURATION, 0);
        set_continuous(SLATE_PARAMETER_ENV_AMP_DECAY_DURATION, 0);
        set_continuous(SLATE_PARAMETER_ENV_AMP_SUSTAIN_RAMP_TARGET, 1);
        if (velocity_route) {
            set_discrete(SLATE_PARAMETER_MOD_ROUTE_01_SOURCE, SLATE_PARAMETER_MOD_ROUTE_01_SOURCE_VEL);
            set_discrete(SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION, SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_WT_SUB);
            set_continuous(SLATE_PARAMETER_MOD_ROUTE_01_DEPTH, 1);
        }
        ControlPublication publication;
        publication.initialize();
        assert(publication.stage(0, engine, values, layout.count, nullptr, nullptr, 0,
                             &test::default_wavetable_set()) == ControlStageStatus::staged);
        const auto& sub = wavetable_prepared(publication.pending(0)->prepared).source.sub;
        prepared_ok = sub.direct == direct && sub.octave_shift == SLATE_PARAMETER_ENGINE_WT_SUB_OCTAVE_OCT_0 - octave &&
            sub.shape == SLATE_PARAMETER_ENGINE_WT_SUB_SHAPE_SINE && sub.level == (velocity_route ? 0.0f : 1.0f);
        const auto input = publication.pending(0)->view();
        const auto& operations = WavetableEngine::operations;
        WavetableTimbre timbre{};
        WavetableVoice voice{};
        WavetableScratch scratch{};
        assert(operations.initialize_timbre(&timbre, input, &scratch) == EngineOpStatus::applied);
        assert(operations.prepare_block(&timbre, input, frames, &scratch) == EngineOpStatus::applied);
        assert(operations.initialize_voice(&voice, &timbre, {1, 1, 0}, {frames, 0}, &scratch) ==
               EngineOpStatus::applied);
        const EngineNoteAction action{1, EngineActionKind::note_on, StepKind::none,
            SharedPitchService::from_key(96), NoteVelocity(127), 0, 0};
        assert(operations.apply_note_action(&voice, &timbre, action, {frames, 0}, &scratch) ==
               EngineOpStatus::applied);
        double energy = 0;
        for (uint16_t block = 0; block < settle_blocks + measured_blocks; ++block) {
            if (block != 0)
                assert(operations.prepare_block(&timbre, input, frames, &scratch) == EngineOpStatus::applied);
            const auto* mono = operations.render_voice_block(&voice, &timbre, frames, {frames, 0}, &scratch);
            assert(mono == scratch.mono && !voice.faulted);
            if (block < settle_blocks) continue;
            for (uint16_t frame = 0; frame < frames; ++frame) energy += static_cast<double>(mono[frame]) * mono[frame];
        }
        return energy;
    };
    bool ok = false;
    const double filtered = block_energy(false, SLATE_PARAMETER_ENGINE_WT_SUB_OCTAVE_OCT_MINUS_1, false, ok);
    assert(ok && filtered > 0);
    const double direct = block_energy(true, SLATE_PARAMETER_ENGINE_WT_SUB_OCTAVE_OCT_MINUS_1, false, ok);
    assert(ok && direct > 16 * filtered);
    // The VEL route lifts a zero sub level, so the sub follows the generated modulation destination.
    const double routed = block_energy(true, SLATE_PARAMETER_ENGINE_WT_SUB_OCTAVE_OCT_MINUS_2, true, ok);
    assert(ok && routed > 0);
}

/* A note-entry route drives each oscillator's start phase, and a route on the OSC2 ratio steps the choice
 * from FREE through the authored one. */
SLATE_TEST(wavetable_matrix_sets_start_phase_and_ratio_at_note_entry) {
    using namespace slate;
    constexpr uint16_t frames = SLATE_AUDIO_BLOCK_FRAMES;
    constexpr uint8_t velocity = 64;
    constexpr uint8_t ratio_choices = 8;
    const auto& engine = *ProductionEngineSet::find(EngineId::wavetable);
    const auto& layout = *engine.parameter_layout;
    struct Note { std::array<float, frames> mono; uint8_t ratio; };
    const auto play = [&](float start_phase, uint32_t destination, float depth, int32_t ratio) {
        slate_parameter_value values[SLATE_ENGINE_PARAMETER_WAVETABLE_COUNT]{};
        assert(generated_defaults(engine, values));
        const auto set_continuous = [&](uint32_t parameter, float value) {
            values[layout.local_indices[parameter]].continuous = value;
        };
        const auto set_discrete = [&](uint32_t parameter, int32_t value) {
            values[layout.local_indices[parameter]].discrete = value;
        };
        set_continuous(SLATE_PARAMETER_ENGINE_WT_OSC1_LEVEL, 1);
        set_continuous(SLATE_PARAMETER_ENGINE_WT_OSC1_START_PHASE, start_phase);
        set_discrete(SLATE_PARAMETER_ENGINE_WT_FM_RATIO, ratio);
        set_continuous(SLATE_PARAMETER_ENV_AMP_ATTACK_DURATION, 0);
        set_continuous(SLATE_PARAMETER_ENV_AMP_DECAY_DURATION, 0);
        set_continuous(SLATE_PARAMETER_ENV_AMP_SUSTAIN_RAMP_TARGET, 1);
        if (depth != 0) {
            set_discrete(SLATE_PARAMETER_MOD_ROUTE_01_SOURCE, SLATE_PARAMETER_MOD_ROUTE_01_SOURCE_VEL);
            set_discrete(SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION, destination);
            set_continuous(SLATE_PARAMETER_MOD_ROUTE_01_DEPTH, depth);
        }
        ControlPublication publication;
        publication.initialize();
        assert(publication.stage(0, engine, values, layout.count, nullptr, nullptr, 0,
                             &test::default_wavetable_set()) == ControlStageStatus::staged);
        const auto input = publication.pending(0)->view();
        const auto& operations = WavetableEngine::operations;
        WavetableTimbre timbre{};
        WavetableVoice voice{};
        WavetableScratch scratch{};
        assert(operations.initialize_timbre(&timbre, input, &scratch) == EngineOpStatus::applied);
        assert(operations.prepare_block(&timbre, input, frames, &scratch) == EngineOpStatus::applied);
        assert(operations.initialize_voice(&voice, &timbre, {1, 1, 0}, {frames, 0}, &scratch) ==
               EngineOpStatus::applied);
        const EngineNoteAction action{1, EngineActionKind::note_on, StepKind::none,
            SharedPitchService::from_key(60), NoteVelocity(velocity), 0, 0};
        assert(operations.apply_note_action(&voice, &timbre, action, {frames, 0}, &scratch) ==
               EngineOpStatus::applied);
        const auto* mono = operations.render_voice_block(&voice, &timbre, frames, {frames, 0}, &scratch);
        assert(mono == scratch.mono && !voice.faulted);
        Note note{};
        for (uint16_t frame = 0; frame < frames; ++frame) note.mono[frame] = mono[frame];
        note.ratio = timbre.fm_ratio_mode;
        return note;
    };
    const float expected = NoteVelocity(velocity).shaped(velocity_curve_exponent(0));
    const auto routed = play(0, SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_WT1_PHASE, 1, 0);
    const auto authored = play(expected, 0, 0, 0);
    const auto unrouted = play(0, 0, 0, 0);
    assert(routed.mono == authored.mono && routed.mono != unrouted.mono);

    const int32_t one_to_one = SLATE_PARAMETER_ENGINE_WT_FM_RATIO_RATIO_1_1;
    const float full_step = 1.0f / ratio_choices;
    constexpr uint32_t ratio_route = SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_WT_RATIO;
    const float velocity_depth = 2 * full_step / expected;
    assert(play(0, ratio_route, velocity_depth, one_to_one).ratio == one_to_one + 2);
    assert(play(0, ratio_route, -velocity_depth, one_to_one).ratio == one_to_one - 2);
    assert(play(0, ratio_route, -1, one_to_one).ratio == SLATE_PARAMETER_ENGINE_WT_FM_RATIO_FREE);
    assert(play(0, ratio_route, 1, one_to_one).ratio == static_cast<uint8_t>(std::lround(one_to_one + expected * ratio_choices)));
    assert(play(0, ratio_route, 1, SLATE_PARAMETER_ENGINE_WT_FM_RATIO_RATIO_8_1).ratio ==
           SLATE_PARAMETER_ENGINE_WT_FM_RATIO_RATIO_8_1);
    assert(play(0, 0, 0, one_to_one).ratio == one_to_one);
}
}  // namespace
