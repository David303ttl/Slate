/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "block_handoff/support.h"

namespace {
SLATE_TEST(test_mix_split_output_transition_and_channel_isolation) {
    slate::BlockHandoff handoff{};
    handoff.initialize();
    slate::PreparedGain master{};
    assert(slate::prepare_output_gain(SLATE_PARAMETER_OUTPUT_MASTER_GAIN,
        SLATE_PARAMETER_OUTPUT_MASTER_GAIN_DEFAULT_STARTUP, master));
    const auto convert = [&](float sample) {
        slate::OutputSafety safety{};
        safety.initialize();
        return safety.convert(sample * master.amplitude);
    };
    slate_audio_frame output[SLATE_AUDIO_BLOCK_FRAMES]{};
    slate::BlockHandoffTestAccess::fill_output_samples(handoff, 0.25f, 0.5f);
    slate::BlockHandoffTestAccess::convert_output(handoff, output);
    const auto mixed = convert(0.75f);
    for (const auto& frame : output) assert(frame.left == mixed && frame.right == mixed);

    handoff.set_output_split(true);
    slate::BlockHandoffTestAccess::prepare_output_mode(handoff);
    slate::BlockHandoffTestAccess::convert_output(handoff, output);
    const float first_mix = 1.0f - 1.0f / SLATE_AUDIO_BLOCK_FRAMES;
    assert(output[0].left == convert(0.25f + 0.5f * first_mix));
    assert(output[0].right == convert(0.5f + 0.25f * first_mix));
    assert(output[SLATE_AUDIO_BLOCK_FRAMES - 1].left == convert(0.25f));
    assert(output[SLATE_AUDIO_BLOCK_FRAMES - 1].right == convert(0.5f));

    slate::BlockHandoffTestAccess::prepare_output_mode(handoff);
    slate::BlockHandoffTestAccess::fill_output_samples(handoff, 0.25f,
        std::numeric_limits<float>::quiet_NaN());
    slate::BlockHandoffTestAccess::convert_output(handoff, output);
    for (const auto& frame : output) {
        assert(frame.left == convert(0.25f));
        assert(frame.right == SLATE_AUDIO_SILENCE);
    }
    assert(handoff.output_safety_counters().non_finite_samples == SLATE_AUDIO_BLOCK_FRAMES);

    handoff.set_output_split(false);
    slate::BlockHandoffTestAccess::prepare_output_mode(handoff);
    slate::BlockHandoffTestAccess::fill_output_samples(handoff, 0.25f, 0.5f);
    slate::BlockHandoffTestAccess::convert_output(handoff, output);
    const float reverse_mix = 1.0f / SLATE_AUDIO_BLOCK_FRAMES;
    assert(output[0].left == convert(0.25f + 0.5f * reverse_mix));
    assert(output[0].right == convert(0.5f + 0.25f * reverse_mix));
    assert(output[SLATE_AUDIO_BLOCK_FRAMES - 1].left == mixed &&
           output[SLATE_AUDIO_BLOCK_FRAMES - 1].right == mixed);
}

SLATE_TEST(test_mute_is_a_revisioned_performance_setting) {
    slate::SynthesisKernel kernel{};
    kernel.initialize();
    slate::ControlPublication controls{};
    controls.initialize();
    slate::BlockHandoff handoff{};
    handoff.initialize();
    const auto before = handoff.musical_revision(kernel, controls);
    slate_parameter_value mute{};
    assert(handoff.read_performance_setting(0, SLATE_PARAMETER_OUTPUT_TIMBRE_MUTE, mute));
    assert(mute.discrete == SLATE_PARAMETER_OUTPUT_TIMBRE_MUTE_DEFAULT_A);

    slate_parameter_value enabled{};
    enabled.discrete = 1;
    assert(handoff.set_linear_setting(0, SLATE_PARAMETER_OUTPUT_TIMBRE_MUTE, enabled));
    assert(handoff.read_performance_setting(0, SLATE_PARAMETER_OUTPUT_TIMBRE_MUTE, mute));
    assert(mute.discrete == 1 && handoff.timbre_muted(0));
    const auto enabled_revision = handoff.musical_revision(kernel, controls);
    assert(enabled_revision.mute_revision[0] == before.mute_revision[0] + 1u);
    assert(!before.matches(enabled_revision, 1u, true));

    slate::preset::Candidate candidate{};
    assert(handoff.capture_project_timbre(candidate, 0, 0));
    bool saved_mute = false;
    for (const auto& field : slate::preset::project_timbre)
        if (field.parameter == SLATE_PARAMETER_OUTPUT_TIMBRE_MUTE) {
            assert(candidate.project_part[0][field.index].discrete == 1);
            saved_mute = true;
        }
    assert(saved_mute);

    assert(handoff.set_linear_setting(0, SLATE_PARAMETER_OUTPUT_TIMBRE_MUTE, {}));
    const auto disabled_revision = handoff.musical_revision(kernel, controls);
    assert(disabled_revision.mute_revision[0] == before.mute_revision[0] + 2u);
    assert(!before.matches(disabled_revision, 1u, true));
}

SLATE_TEST(test_modulation_step_keeps_one_render_span) {
    constexpr uint32_t step_ticks = 24;
    constexpr uint16_t trigger_frame = 9;
    for (const bool retrigger : {false, true}) {
        LinearRenderFixture live;
        live.block();
        const auto& engine = *ProductionEngineSet::find(EngineId::subtractive);
        const auto stage = [&](uint32_t parameter, slate_parameter_value value) {
            const auto status = live.controls.stage_parameter(0, engine, parameter, value);
            assert(status == ControlStageStatus::staged || status == ControlStageStatus::unchanged);
        };
        const auto select = [&](uint32_t parameter, int32_t choice) {
            slate_parameter_value value{};
            value.discrete = choice;
            stage(parameter, value);
        };
        select(SLATE_PARAMETER_MOD_ROUTE_01_SOURCE, SLATE_PARAMETER_MOD_ROUTE_01_SOURCE_SEQ);
        select(SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION, SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_SUB_PW);
        select(SLATE_PARAMETER_MOD_SEQUENCE_LENGTH, 2);
        select(SLATE_PARAMETER_MOD_SEQUENCE_DIVISION, SLATE_PARAMETER_MOD_SEQUENCE_DIVISION_FRACTION_1_32);
        select(SLATE_PARAMETER_MOD_SEQUENCE_PLAYBACK, retrigger
            ? SLATE_PARAMETER_MOD_SEQUENCE_PLAYBACK_RETRIGGER : SLATE_PARAMETER_MOD_SEQUENCE_PLAYBACK_LOOP);
        stage(SLATE_PARAMETER_MOD_ROUTE_01_DEPTH, {0.25f});
        stage(SLATE_PARAMETER_MOD_SEQUENCE_STEP_01, {-0.75f});
        stage(SLATE_PARAMETER_MOD_SEQUENCE_STEP_02, {0.5f});
        live.start();
        usb_note(live.midi, 60, live.timestamp(live.handoff.next_sample() + trigger_frame));
        live.block();
        assert(live.articulation(0) != 0);

        const auto step = live.sample(step_ticks) + (retrigger ? trigger_frame : 0);
        live.before(step);
        const auto offset = static_cast<uint16_t>(step - live.handoff.next_sample());
        assert(offset > 0 && offset < SLATE_AUDIO_BLOCK_FRAMES);
        const uint16_t expected_offsets[] = {0};
        RenderSpanTrace trace{&live.handoff, 0, 0, expected_offsets, 1};
        live.handoff.set_test_observer(&trace, observe_render_span);
        live.block();
        assert(trace.count == 1 && trace.next_offset == SLATE_AUDIO_BLOCK_FRAMES);
        live.handoff.set_test_observer(nullptr, nullptr);

        live.handoff.command_transport(TransportCommand::stop);
        live.before(step + live.sample(step_ticks) - live.origin_sample);
        const uint16_t stopped_offsets[] = {0};
        trace = {&live.handoff, 0, 0, stopped_offsets, 1};
        live.handoff.set_test_observer(&trace, observe_render_span);
        live.block();
        assert(trace.count == 1);
    }
}

/* A SEQ route to Timbre Level at this depth attenuates by value * sequence_probe_decibels, so the
 * ratio against the same scenario at zero depth recovers the sequence value from the audio. */
constexpr float sequence_probe_depth = -0.25f;

constexpr float sequence_probe_decibels = 18.0f;

constexpr uint32_t sequence_probe_blocks = 4;

constexpr uint8_t sequence_probe_key = 96;

constexpr uint32_t sequence_no_event = UINT32_MAX;

constexpr float sequence_step_tolerance = 0.03f;

constexpr float sequence_glide_tolerance = 0.08f;

struct SequenceScenario {
    int32_t division = SLATE_PARAMETER_MOD_SEQUENCE_DIVISION_FRACTION_1_32;
    int32_t playback = SLATE_PARAMETER_MOD_SEQUENCE_PLAYBACK_LOOP;
    int32_t transition = SLATE_PARAMETER_MOD_SEQUENCE_TRANSITION_HOLD;
    bool start_transport = true;
    uint32_t note_tick = 0;
    uint32_t second_note_tick = sequence_no_event;
    uint32_t stop_tick = sequence_no_event;
    uint32_t division_edit_tick = sequence_no_event;
    int32_t edited_division = 0;
};

/* Two steps, 0 then 1. Probe ticks and event ticks ascend. */
void sequence_levels(const SequenceScenario& scenario, float depth, const uint32_t* ticks,
                     uint8_t count, float* levels) {
    LinearRenderFixture live;
    live.block();
    const auto& engine = *ProductionEngineSet::find(EngineId::subtractive);
    const auto stage = [&](uint32_t parameter, slate_parameter_value value) {
        const auto status = live.controls.stage_parameter(0, engine, parameter, value);
        assert(status == ControlStageStatus::staged || status == ControlStageStatus::unchanged);
    };
    const auto select = [&](uint32_t parameter, int32_t choice) {
        slate_parameter_value value{};
        value.discrete = choice;
        stage(parameter, value);
    };
    select(SLATE_PARAMETER_MOD_ROUTE_01_SOURCE, SLATE_PARAMETER_MOD_ROUTE_01_SOURCE_SEQ);
    select(SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION, SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_TIMBRE_LVL);
    stage(SLATE_PARAMETER_MOD_ROUTE_01_DEPTH, {depth});
    select(SLATE_PARAMETER_MOD_SEQUENCE_LENGTH, 2);
    select(SLATE_PARAMETER_MOD_SEQUENCE_DIVISION, scenario.division);
    select(SLATE_PARAMETER_MOD_SEQUENCE_PLAYBACK, scenario.playback);
    select(SLATE_PARAMETER_MOD_SEQUENCE_TRANSITION, scenario.transition);
    stage(SLATE_PARAMETER_MOD_SEQUENCE_STEP_01, {0.0f});
    stage(SLATE_PARAMETER_MOD_SEQUENCE_STEP_02, {1.0f});
    live.block();
    if (scenario.start_transport) live.start();
    else live.origin_sample = live.handoff.next_sample();

    bool played = false, replayed = false, stopped = false, edited = false;
    const auto events_through = [&](uint32_t tick) {
        if (!played && scenario.note_tick <= tick) {
            live.before(live.sample(scenario.note_tick));
            usb_note(live.midi, sequence_probe_key, live.now());
            played = true;
        }
        if (!replayed && scenario.second_note_tick <= tick) {
            live.before(live.sample(scenario.second_note_tick) - SLATE_AUDIO_BLOCK_FRAMES);
            usb_note_off(live.midi, sequence_probe_key, live.now());
            live.block();
            usb_note(live.midi, sequence_probe_key, live.now());
            replayed = true;
        }
        if (!stopped && scenario.stop_tick <= tick) {
            live.before(live.sample(scenario.stop_tick));
            live.handoff.command_transport(TransportCommand::stop);
            stopped = true;
        }
        if (!edited && scenario.division_edit_tick <= tick) {
            live.before(live.sample(scenario.division_edit_tick));
            select(SLATE_PARAMETER_MOD_SEQUENCE_DIVISION, scenario.edited_division);
            edited = true;
        }
    };
    for (uint8_t probe = 0; probe < count; ++probe) {
        events_through(ticks[probe]);
        live.before(live.sample(ticks[probe]) - SLATE_AUDIO_BLOCK_FRAMES * (sequence_probe_blocks / 2));
        float magnitude = 0.0f;
        for (uint32_t block = 0; block < sequence_probe_blocks; ++block) {
            live.block();
            for (const auto& frame : live.audio)
                magnitude += std::fabs(static_cast<float>(frame.left) - static_cast<float>(SLATE_AUDIO_SILENCE));
        }
        levels[probe] = magnitude;
    }
}

template <uint8_t Count>
void assert_sequence_values(const char* name, const SequenceScenario& scenario, const uint32_t (&ticks)[Count],
                            const float (&expected)[Count], float tolerance) {
    float reference[Count]{}, modulated[Count]{};
    sequence_levels(scenario, 0.0f, ticks, Count, reference);
    sequence_levels(scenario, sequence_probe_depth, ticks, Count, modulated);
    for (uint8_t probe = 0; probe < Count; ++probe) {
        assert(reference[probe] > 0 && modulated[probe] > 0);
        const float value = -20.0f * std::log10(modulated[probe] / reference[probe]) / sequence_probe_decibels;
        if (std::fabs(value - expected[probe]) > tolerance) {
            std::printf("%s tick %u: value %.3f, expected %.3f\n", name, static_cast<unsigned>(ticks[probe]),
                        static_cast<double>(value), static_cast<double>(expected[probe]));
            assert(false);
        }
    }
}

SLATE_TEST(test_modulation_sequence_rate_sets_the_step_length) {
    struct Rate { int32_t choice; uint32_t step_ticks; };
#define SEQUENCE_RATE(fraction, ticks) {SLATE_PARAMETER_MOD_SEQUENCE_DIVISION_FRACTION_##fraction, ticks}
    constexpr Rate rates[]{
        SEQUENCE_RATE(16_1, 12288), SEQUENCE_RATE(8_1, 6144), SEQUENCE_RATE(4_1, 3072),
        SEQUENCE_RATE(2_1, 1536), SEQUENCE_RATE(1_1, 768), SEQUENCE_RATE(1_2, 384), SEQUENCE_RATE(1_4, 192),
        SEQUENCE_RATE(1_8, 96), SEQUENCE_RATE(1_16, 48), SEQUENCE_RATE(1_32, 24), SEQUENCE_RATE(3_2, 1152),
        SEQUENCE_RATE(3_4, 576), SEQUENCE_RATE(3_8, 288), SEQUENCE_RATE(3_16, 144), SEQUENCE_RATE(3_32, 72),
        SEQUENCE_RATE(3_64, 36), SEQUENCE_RATE(2_3, 512), SEQUENCE_RATE(1_3, 256), SEQUENCE_RATE(1_6, 128),
        SEQUENCE_RATE(1_12, 64), SEQUENCE_RATE(1_24, 32)};
#undef SEQUENCE_RATE
    static_assert(sizeof(rates) / sizeof(rates[0]) == SLATE_MODULATION_DIVISION_COUNT);
    constexpr uint32_t before_edge = 4, after_edge = 4;
    for (const auto& rate : rates) {
        SequenceScenario scenario{};
        scenario.division = rate.choice;
        const uint32_t ticks[]{rate.step_ticks - before_edge, rate.step_ticks + after_edge,
                               2 * rate.step_ticks - before_edge, 2 * rate.step_ticks + after_edge};
        assert_sequence_values("RATE", scenario, ticks, {0.0f, 1.0f, 1.0f, 0.0f}, sequence_step_tolerance);
    }
    SequenceScenario edited{};
    edited.division_edit_tick = 60;
    edited.edited_division = SLATE_PARAMETER_MOD_SEQUENCE_DIVISION_FRACTION_1_16;
    assert_sequence_values("RATE edit", edited, {36u, 84u, 120u, 156u}, {1.0f, 1.0f, 0.0f, 1.0f},
                           sequence_step_tolerance);
}

SLATE_TEST(test_modulation_sequence_play_modes) {
    /* The note enters in the second grid step. */
    SequenceScenario scenario{};
    scenario.note_tick = 30;
    assert_sequence_values("LOOP", scenario, {42u, 60u, 84u, 108u}, {1.0f, 0.0f, 1.0f, 0.0f},
                           sequence_step_tolerance);
    scenario.playback = SLATE_PARAMETER_MOD_SEQUENCE_PLAYBACK_RETRIGGER;
    assert_sequence_values("RETRIG", scenario, {42u, 66u, 90u, 114u}, {0.0f, 1.0f, 0.0f, 1.0f},
                           sequence_step_tolerance);
    scenario.second_note_tick = 126;
    assert_sequence_values("RETRIG again", scenario, {66u, 114u, 138u, 162u}, {1.0f, 1.0f, 0.0f, 1.0f},
                           sequence_step_tolerance);
    scenario.second_note_tick = sequence_no_event;
    scenario.playback = SLATE_PARAMETER_MOD_SEQUENCE_PLAYBACK_ONE_SHOT;
    assert_sequence_values("ONE SHOT", scenario, {42u, 66u, 90u, 114u}, {0.0f, 1.0f, 1.0f, 1.0f},
                           sequence_step_tolerance);
    scenario.second_note_tick = 126;
    assert_sequence_values("ONE SHOT again", scenario, {66u, 114u, 138u, 162u}, {1.0f, 1.0f, 0.0f, 1.0f},
                           sequence_step_tolerance);
}

SLATE_TEST(test_modulation_sequence_move_and_stopped_transport) {
    SequenceScenario scenario{};
    assert_sequence_values("HOLD", scenario, {6u, 18u, 30u, 42u}, {0.0f, 0.0f, 1.0f, 1.0f},
                           sequence_step_tolerance);
    scenario.transition = SLATE_PARAMETER_MOD_SEQUENCE_TRANSITION_GLIDE;
    assert_sequence_values("GLIDE", scenario, {6u, 12u, 18u, 30u, 36u, 42u},
                           {0.25f, 0.5f, 0.75f, 0.75f, 0.5f, 0.25f}, sequence_glide_tolerance);
    scenario.playback = SLATE_PARAMETER_MOD_SEQUENCE_PLAYBACK_ONE_SHOT;
    assert_sequence_values("GLIDE ONE SHOT", scenario, {12u, 36u, 60u}, {0.5f, 1.0f, 1.0f},
                           sequence_glide_tolerance);

    SequenceScenario stopped{};
    stopped.stop_tick = 36;
    assert_sequence_values("STOP", stopped, {30u, 60u, 84u, 108u}, {1.0f, 1.0f, 1.0f, 1.0f},
                           sequence_step_tolerance);
    stopped.playback = SLATE_PARAMETER_MOD_SEQUENCE_PLAYBACK_RETRIGGER;
    assert_sequence_values("STOP RETRIG", stopped, {30u, 60u, 84u, 108u}, {1.0f, 0.0f, 1.0f, 0.0f},
                           sequence_step_tolerance);
    stopped.playback = SLATE_PARAMETER_MOD_SEQUENCE_PLAYBACK_ONE_SHOT;
    assert_sequence_values("STOP ONE SHOT", stopped, {12u, 30u, 60u, 84u}, {0.0f, 1.0f, 1.0f, 1.0f},
                           sequence_step_tolerance);
    SequenceScenario never_started{};
    never_started.start_transport = false;
    assert_sequence_values("no START LOOP", never_started, {12u, 36u, 60u}, {0.0f, 0.0f, 0.0f},
                           sequence_step_tolerance);
    never_started.playback = SLATE_PARAMETER_MOD_SEQUENCE_PLAYBACK_RETRIGGER;
    assert_sequence_values("no START RETRIG", never_started, {12u, 36u, 60u}, {0.0f, 1.0f, 0.0f},
                           sequence_step_tolerance);
    never_started.playback = SLATE_PARAMETER_MOD_SEQUENCE_PLAYBACK_ONE_SHOT;
    assert_sequence_values("no START ONE SHOT", never_started, {12u, 36u, 60u}, {0.0f, 1.0f, 1.0f},
                           sequence_step_tolerance);
}

SLATE_TEST(test_controller_routes_follow_midi_controllers) {
    constexpr uint8_t settle_blocks = 8;
    constexpr uint8_t note_key = 60;
    constexpr uint8_t no_controller = UINT8_MAX;
    const auto output_magnitude = [&](int32_t source, uint8_t controller, uint8_t value) {
        LinearRenderFixture live;
        live.block();
        const auto& engine = *ProductionEngineSet::find(EngineId::subtractive);
        const auto stage = [&](uint32_t parameter, slate_parameter_value setting) {
            const auto status = live.controls.stage_parameter(0, engine, parameter, setting);
            assert(status == ControlStageStatus::staged || status == ControlStageStatus::unchanged);
        };
        slate_parameter_value choice{};
        choice.discrete = source;
        stage(SLATE_PARAMETER_MOD_ROUTE_01_SOURCE, choice);
        choice.discrete = SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_TIMBRE_LVL;
        stage(SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION, choice);
        stage(SLATE_PARAMETER_MOD_ROUTE_01_DEPTH, {-1.0f});
        if (controller != no_controller) live.usb_cc(controller, value);
        usb_note(live.midi, note_key, live.now());
        for (uint8_t block = 0; block < settle_blocks; ++block) live.block();
        uint64_t magnitude = 0;
        for (const auto& frame : live.audio)
            magnitude += frame.left > SLATE_AUDIO_SILENCE ? frame.left - SLATE_AUDIO_SILENCE
                                                          : SLATE_AUDIO_SILENCE - frame.left;
        return magnitude;
    };
    const auto resting = output_magnitude(SLATE_PARAMETER_MOD_ROUTE_01_SOURCE_MW, no_controller, 0);
    assert(resting != 0);
    assert(output_magnitude(SLATE_PARAMETER_MOD_ROUTE_01_SOURCE_MW, SLATE_MIDI_CC_MOD_WHEEL, 0) == resting);
    assert(output_magnitude(SLATE_PARAMETER_MOD_ROUTE_01_SOURCE_MW, SLATE_MIDI_CC_MOD_WHEEL, 127) < resting / 4);
    assert(output_magnitude(SLATE_PARAMETER_MOD_ROUTE_01_SOURCE_MW, SLATE_MIDI_CC_BREATH, 127) == resting);
    assert(output_magnitude(SLATE_PARAMETER_MOD_ROUTE_01_SOURCE_CCA,
                            slate_modulation_eligible_ccs[SLATE_PARAMETER_MIDI_SOURCE_CC_A_DEFAULT_STARTUP], 127) <
           resting / 4);
}

SLATE_TEST(test_silence_preserves_late_note_output) {
    LinearRenderFixture live;
    assert(live.handoff.set_master_gain_decibels(-6.0f));
    live.block();
    assert(!live.audible());

    constexpr uint16_t note_frame = SLATE_AUDIO_BLOCK_FRAMES / 2;
    usb_note(live.midi, 60, live.timestamp(live.handoff.next_sample() + note_frame));
    live.block();
    assert(live.admissions() == 1 && live.audible());
    for (uint16_t frame = 0; frame < note_frame; ++frame) {
        assert(live.audio[frame].left == SLATE_AUDIO_SILENCE);
        assert(live.audio[frame].right == SLATE_AUDIO_SILENCE);
    }
}

SLATE_TEST(test_grouped_recall_fences_before_publication) {
    for (uint8_t sounding = 0; sounding < timbre_count; ++sounding) {
        LinearRenderFixture live;
        const auto idle = static_cast<uint8_t>(timbre_count - 1 - sounding);
        const LinearStep note{LinearStepKind::note, 3, 96};
        const LinearPhrase phrase{{note}, 1};
        live.enable(sounding);
        assert(live.handoff.replace_linear_phrase(sounding, phrase));
        live.start();
        live.block();
        const auto held = live.kernel.primary_handle(sounding);
        assert(held.slot_incarnation && live.handoff.gate_open(sounding));
        assert(live.handoff.edit_linear_step(sounding, 0,
            {LinearStepKind::rest, SLATE_PARAMETER_LINEAR_STEP_OFFSET_DEFAULT_A,
             SLATE_PARAMETER_LINEAR_STEP_VELOCITY_DEFAULT_A}));

        preset::Candidate next{};
        for (uint8_t timbre = 0; timbre < timbre_count; ++timbre) {
            for (uint8_t slot = 0; slot < preset::acid_working_slot_count; ++slot)
                assert(initialize_acid_pattern(next.acid_working_patterns[timbre][slot]));
        }
        next.phrases[idle] = phrase;
        for (uint8_t timbre = 0; timbre < timbre_count; ++timbre) {
            for (const auto& field : preset::project_timbre) {
                assert(slate_parameter_default(field.parameter, timbre,
                                               &next.project_part[timbre][field.index]));
                (void)live.handoff.sequencer().read_setting(timbre, field.parameter,
                                                         next.project_part[timbre][field.index]);
            }
        }
        for (const auto& field : preset::project_timbre) {
            if (field.parameter == SLATE_PARAMETER_LINEAR_MODE)
                next.project_part[idle][field.index].discrete = SLATE_PARAMETER_LINEAR_MODE_LINEAR;
            if (field.parameter == SLATE_PARAMETER_LINEAR_PLAYBACK_ROOT)
                next.project_part[idle][field.index].discrete = 62;
        }
        next.project_common[preset::project_shared[0].index].discrete = 147;
        const auto& acid = *ProductionEngineSet::find(EngineId::acid);
        slate_parameter_value values[SLATE_ENGINE_PARAMETER_MAX_COUNT]{};
        assert(generated_defaults(acid, values));
        auto revision = live.handoff.musical_revision(live.kernel, live.controls);
        for (uint8_t timbre = 0; timbre < timbre_count; ++timbre) {
            assert(live.kernel.stage_replacement(timbre, acid.id, values, acid.parameter_layout->count,
                                                  live.controls) == CoreStatus::applied);
            assert(live.kernel.prepare_binding_transition(timbre, live.controls) == CoreStatus::applied);
        }
        assert(live.kernel.primary_handle(sounding).slot_incarnation == held.slot_incarnation);
        assert(live.handoff.begin_project_candidate_adoption(next));
        live.block();
        assert(live.handoff.project_candidate_fenced(next));
        for (uint8_t payload = 0; payload < acid_adoption_payload_count; ++payload)
            assert(live.handoff.stage_project_payload(next, payload));
        assert(live.handoff.project_candidate_staged(next));
        live.handoff.queue_replacement(next, true, revision);
        for (uint16_t frames = 0; frames < binding_fade_frames; frames += SLATE_AUDIO_BLOCK_FRAMES) {
            live.block();
            assert(live.handoff.replacement_status() == ReplacementStatus::fading);
            assert(live.kernel.bound_engine(0) == EngineId::subtractive &&
                   live.kernel.bound_engine(1) == EngineId::subtractive);
            assert(live.handoff.sequencer().length(sounding) == 1 && live.handoff.sequencer().length(idle) == 0);
            assert(!live.handoff.transport().running());
            assert(!live.handoff.gate_open(sounding));
        }
        live.block();
        assert(live.handoff.replacement_status() == ReplacementStatus::adopted);
        assert(live.kernel.bound_engine(0) == EngineId::acid && live.kernel.bound_engine(1) == EngineId::acid);
        assert(live.handoff.sequencer().length(sounding) == 0 && live.handoff.sequencer().length(idle) == 1);
        assert(!live.handoff.sequencer().pending(sounding) && !live.handoff.transport().running());
        assert(!live.handoff.gate_open(sounding) && !live.handoff.gate_open(idle));
        live.start();
        live.block();
        assert(live.handoff.gate_open(idle) && live.key() == 65);
        BlockHandoffTestAccess::release_captured(live.handoff, live.kernel, sounding, held);
        assert(live.handoff.gate_open(idle));
    }
}
}  // namespace
