/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "host_test.h"
#include "synthesis_runtime.h"
#include "control_test_support.h"
#include "audio_producer.h"
#include "audio_block_timing.h"
#include "clock.h"
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#if defined(SLATE_TIMING)
#include "timing_profile.h"
#include "timing.h"
#endif
#include "audio_test_support.h"

namespace slate {
struct KernelStateProbe {
    static BlockHandoff& handoff(SynthesisRuntime& runtime) { return runtime; }
    static ControlPublication& controls(SynthesisRuntime& runtime) { return runtime.controls; }
    static SynthesisKernel& kernel(SynthesisRuntime& runtime) { return runtime.kernel_; }
    static SubTimbre& timbre(SynthesisKernel& kernel, uint8_t index = 0) {
        return *static_cast<SubTimbre*>(kernel.timbres_[index].active_state());
    }
};
}
namespace {
using namespace slate;
constexpr uint16_t frames = SLATE_AUDIO_BLOCK_FRAMES;
uint32_t now_us = 1000;
uint32_t cycle_counter;

struct Fixture {
    SynthesisRuntime synthesis{};
    MidiService midi{};
    AudioProducer producer{};
    slate_audio_frame output[frames]{};
    bool close_publication = false;
    FILE* capture;
    explicit Fixture(FILE* samples = nullptr) : capture(samples) {
        slate_midi_capture_init();
        initialize_midi(midi);
        assert(synthesis.initialize());
        initialize_audio_producer(producer);
        connect_audio_block(producer, this, render);
        slate_audio_ring_reset(0);
    }
    SynthesisKernel& kernel() { return KernelStateProbe::kernel(synthesis); }
    SubTimbre& state(uint8_t timbre = 0) { return KernelStateProbe::timbre(kernel(), timbre); }
    static void render(void* context, slate_audio_frame* output, uint16_t count, bool& silent) {
        auto& fixture = *static_cast<Fixture*>(context);
        fixture.synthesis.render_audio(fixture.midi, output, count, now_us, nullptr, &silent);
        if (fixture.close_publication) slate_audio_ring_close();
    }
    void block() {
        assert(produce_audio_block(producer));
        for (auto& frame : output) assert(test_audio_consume(&frame));
        if (capture != nullptr) assert(std::fwrite(output, sizeof(output), 1, capture) == 1);
        now_us += audio_block_duration_us(frames);
    }
    void midi_event(uint8_t status, uint8_t key, uint8_t value, uint16_t offset = 0,
                    slate_midi_port port = SLATE_MIDI_USB) {
        const uint32_t capture_us = now_us +
            (offset * SLATE_AUDIO_FRAME_CYCLES + SLATE_CORE_CLOCK_HZ / 1000000 - 1) /
            (SLATE_CORE_CLOCK_HZ / 1000000);
        if (port == SLATE_MIDI_USB) {
            const uint8_t packet[4] = {static_cast<uint8_t>(status >> 4), status, key, value};
            slate_midi_capture_usb(packet, 1, capture_us);
        } else {
            slate_midi_capture_din(status, capture_us);
            slate_midi_capture_din(key, capture_us);
            slate_midi_capture_din(value, capture_us);
        }
        for (uint8_t pass = 0; pass < SLATE_MIDI_PORT_COUNT * 3; ++pass) service_midi(midi, capture_us);
    }
    void edit(uint8_t timbre, uint16_t index, slate_parameter_value value) {
        slate_parameter_value values[SLATE_ENGINE_PARAMETER_SUB_COUNT];
        const auto* active = synthesis.active_controls(timbre);
        std::memcpy(values, active->values, sizeof(values));
        values[index] = value;
        assert(slate::KernelStateProbe::controls(synthesis).stage(timbre, *compiled_engine(EngineId::subtractive), values,
            SLATE_ENGINE_PARAMETER_SUB_COUNT) == ControlStageStatus::staged);
    }
    CoreResult note(uint8_t key, uint16_t offset = 0, uint8_t timbre = 0,
                    uint8_t flags = 0, bool semantic = false) {
        return kernel().admit_note(timbre, {{synthesis.sound_incarnation(timbre),
            semantic ? EngineActionKind::step : EngineActionKind::note_on,
            semantic ? StepKind::note : StepKind::none,
            SharedPitchService::from_key(key), 100, flags, 0}, offset}, frames);
    }
    CoreResult action(PhysicalVoiceHandle handle, uint16_t offset = 0,
                      StepKind semantic = StepKind::none) {
        return kernel().apply_to_handle(handle.timbre_id, handle,
            {{handle.engine_generation, semantic == StepKind::none ? EngineActionKind::note_off :
                EngineActionKind::step, semantic, {}, 0, 0, 0}, offset}, frames);
    }
    void boundary() { kernel().prepare_block(slate::KernelStateProbe::controls(synthesis), frames); }
    void span(uint16_t offset = 0, uint16_t count = frames) {
        float samples[frames];
        render_mono_for_test(kernel(), samples, count, {frames, offset});
    }
};
bool audible(const slate_audio_frame (&output)[frames]) {
    for (const auto frame : output)
        if (frame.left != SLATE_AUDIO_SILENCE || frame.right != SLATE_AUDIO_SILENCE) return true;
    return false;
}

constexpr uint32_t vca_depth = SLATE_PARAMETER_ENGINE_SUB_VELOCITY_VCA_DEPTH;
constexpr uint32_t vcf_depth = SLATE_PARAMETER_ENGINE_SUB_VELOCITY_VCF_DEPTH;
constexpr uint8_t velocity_cases[] = {1, 32, 64, 100, 127};
constexpr uint8_t velocity_test_key = 84;

void velocity_patch(Fixture& fixture, float vca, float vcf, uint8_t timbre = 0) {
    const auto set = [&](uint32_t parameter, float value) {
        const auto status = fixture.synthesis.set_parameter(timbre, parameter, {value});
        assert(status == ControlStageStatus::staged || status == ControlStageStatus::unchanged);
    };
    set(vca_depth, vca);
    set(vcf_depth, vcf);
    set(SLATE_PARAMETER_ACCENT_LEVEL, 0);
    set(SLATE_PARAMETER_ACCENT_FILTER, 0);
    set(SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF, 0.5f);
    set(SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_TRACK, 0);
    set(SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_RESONANCE, 0);
    set(SLATE_PARAMETER_ENV_FILTER_AMOUNT, 0);
    set(SLATE_PARAMETER_ENV_AMP_ATTACK_DURATION, 0);
    set(SLATE_PARAMETER_ENV_AMP_DECAY_DURATION, 0);
}

double velocity_note_energy(uint8_t velocity, float vca, float vcf) {
    Fixture fixture;
    velocity_patch(fixture, vca, vcf);
    fixture.midi_event(0x90, velocity_test_key, velocity);
    double energy = 0;
    for (int block = 0; block < 128; ++block) {
        fixture.block();
        if (block < 64) continue;
        for (const auto& frame : fixture.output) {
            const double centered = static_cast<double>(frame.left) - SLATE_AUDIO_SILENCE;
            energy += centered * centered;
        }
    }
    const double expected = (velocity - 1) / 126.0;
    assert(std::fabs(fixture.state().velocity.note - expected) < 1e-7);
    return energy;
}

/* The Direct sub bypasses a closed Character low-pass; the filtered sub is attenuated by it. */
double sub_lane_energy(bool direct) {
    Fixture fixture;
    const auto set = [&](uint32_t parameter, slate_parameter_value value) {
        const auto status = fixture.synthesis.set_parameter(0, parameter, value);
        assert(status == ControlStageStatus::staged || status == ControlStageStatus::unchanged);
    };
    set(SLATE_PARAMETER_ENGINE_SUB_OSC_SAW_LEVEL, {0.0f});
    set(SLATE_PARAMETER_ENGINE_SUB_OSC_PULSE_LEVEL, {0.0f});
    set(SLATE_PARAMETER_ENGINE_SUB_OSC_NOISE_LEVEL, {0.0f});
    set(SLATE_PARAMETER_ENGINE_SUB_OSC_SUB_LEVEL, {1.0f});
    set(SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF, {0.0f});
    set(SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_RESONANCE, {0.0f});
    set(SLATE_PARAMETER_ENV_FILTER_AMOUNT, {0.0f});
    set(SLATE_PARAMETER_ENV_AMP_ATTACK_DURATION, {0.0f});
    set(SLATE_PARAMETER_ENV_AMP_DECAY_DURATION, {0.0f});
    slate_parameter_value route{};
    route.discrete = direct ? SLATE_PARAMETER_ENGINE_SUB_OSC_SUB_DIRECT_ON : SLATE_PARAMETER_ENGINE_SUB_OSC_SUB_DIRECT_OFF;
    set(SLATE_PARAMETER_ENGINE_SUB_OSC_SUB_DIRECT, route);
    fixture.midi_event(0x90, velocity_test_key, 100);
    double energy = 0;
    for (int block = 0; block < 64; ++block) {
        fixture.block();
        if (block < 32) continue;
        for (const auto& frame : fixture.output) {
            const double centered = static_cast<double>(frame.left) - SLATE_AUDIO_SILENCE;
            energy += centered * centered;
        }
    }
    return energy;
}

SLATE_TEST(sub_direct_bypasses_the_lowpass) {
    const double filtered = sub_lane_energy(false);
    const double direct = sub_lane_energy(true);
    assert(filtered > 0 && direct > 16 * filtered);
}

SLATE_TEST(velocity_curve_shapes_between_fixed_endpoints) {
    const float soft = velocity_curve_exponent(-1), linear = velocity_curve_exponent(0), hard = velocity_curve_exponent(1);
    assert(linear == 1 && std::fabs(soft - 0.25f) < 1e-6f && std::fabs(hard - 4.0f) < 1e-5f);
    for (const float exponent : {soft, linear, hard})
        assert(NoteVelocity{1}.shaped(exponent) == 0 && NoteVelocity{127}.shaped(exponent) == 1);
    const float half = NoteVelocity{64}.shaped(linear);
    assert(half == 0.5f);
    assert(std::fabs(NoteVelocity{64}.shaped(soft) - std::pow(0.5f, 0.25f)) < 1e-5f);
    assert(std::fabs(NoteVelocity{64}.shaped(hard) - 0.0625f) < 1e-5f);
    assert(NoteVelocity{32}.shaped(soft) > NoteVelocity{32}.shaped(linear) &&
           NoteVelocity{32}.shaped(linear) > NoteVelocity{32}.shaped(hard));
    // Accent follows the raw value, whatever the curve.
    assert(NoteVelocity{101}.accents() && !NoteVelocity{100}.accents());
}

SLATE_TEST(velocity_destination_response) {
    assert(!NoteVelocity{0}.valid_note_on() && !NoteVelocity{128}.valid_note_on());
    assert(NoteVelocity{1}.shaped(1) == 0 && NoteVelocity{127}.shaped(1) == 1);
    const auto neutral = velocity_note_energy(64, 0, 0);
    const auto open = velocity_note_energy(127, 0, 1);
    double previous_positive = 0;
    double previous_negative = open * 2;
    for (const auto value : velocity_cases) {
        assert(velocity_note_energy(value, 0, 0) == neutral);
        const double normalized = (value - 1) / 126.0;
        for (const float depth : {-1.0f, 1.0f}) {
            const double response = depth > 0 ? normalized : 1 - normalized;
            const double expected = (1 + 126 * response) / 127;
            const double gain = std::sqrt(velocity_note_energy(value, depth, 0) / neutral);
            assert(std::fabs(gain - expected) < 0.01);
        }
        const double positive = velocity_note_energy(value, 0, 1);
        const double negative = velocity_note_energy(value, 0, -1);
        assert(positive > previous_positive && negative < previous_negative);
        previous_positive = positive;
        previous_negative = negative;
    }
    assert(previous_positive == open && previous_positive > neutral * 2);
    assert(previous_negative < neutral / 2);
    assert(velocity_note_energy(64, 0, 1) == neutral);
}

float sub_native_accent_cutoff(float amount) {
    Fixture fixture;
    const auto set = [&](uint32_t parameter, float value) {
        const auto status = fixture.synthesis.set_parameter(0, parameter, {value});
        assert(status == ControlStageStatus::staged || status == ControlStageStatus::unchanged);
    };
    set(SLATE_PARAMETER_ACCENT_FILTER, amount);
    set(SLATE_PARAMETER_ENGINE_SUB_VELOCITY_VCA_DEPTH, 0);
    set(SLATE_PARAMETER_ENGINE_SUB_VELOCITY_VCF_DEPTH, 0);
    set(SLATE_PARAMETER_ENV_AMP_ATTACK_DURATION, 0);
    set(SLATE_PARAMETER_ENV_FILTER_ATTACK_DURATION, 0);
    set(SLATE_PARAMETER_ENV_FILTER_DECAY_DURATION, 0);
    set(SLATE_PARAMETER_ENV_FILTER_SUSTAIN_RAMP_TARGET, 1);
    set(SLATE_PARAMETER_ENV_FILTER_AMOUNT, 0);
    set(SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF, .25f);
    set(SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_TRACK, 0);
    set(SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_RESONANCE, 0);
    fixture.boundary();
    const auto result = fixture.note(60, 0, 0, accent, true);
    assert(result.status == CoreStatus::applied);
    assert(fixture.state().accented);
    assert(fixture.state().velocity.gain.ramp.target == fixture.state().sound->accent_gain);
    fixture.span();
    assert(fixture.state().envelopes[SLATE_ENVELOPE_ROLE_FILTER].value == 1);
    const float cutoff = fixture.state().lowpass.cutoff_hz();

    fixture.boundary();
    const auto direct = fixture.note(64);
    assert(direct.status == CoreStatus::applied && !fixture.state().accented);
    assert(fixture.state().velocity.gain.ramp.target == 1);
    fixture.kernel().silence_members();
    assert(!fixture.state().accented);
    return cutoff;
}

SLATE_TEST(accent_applies_to_sub) {
    const float neutral_cutoff = sub_native_accent_cutoff(0);
    const float accented_cutoff = sub_native_accent_cutoff(1);
    assert(accented_cutoff > neutral_cutoff);
}

SLATE_TEST(velocity_gain_preparation_reuses_unchanged_depth) {
    VelocityResponse response{};
    response.note = 0.5f;
    response.prepare_gain(0.5f);
    assert(response.has_gain && response.gain.ramp.target == velocity_gain(0.5f, 0.5f));

    const auto initial = response.gain;
    response.prepare_gain(0.5f);
    assert(response.gain.ramp.previous == initial.ramp.previous &&
           response.gain.ramp.target == initial.ramp.target &&
           response.gain.remaining == initial.remaining);

    response.accept_note(EnvelopeActionKind::trigger, NoteVelocity{127}, 1, 0.5f);
    assert(response.note == 1 && response.gain.ramp.target == 1);
    const auto retargeted = response.gain;
    response.prepare_gain(0.5f);
    assert(response.gain.ramp.previous == retargeted.ramp.previous &&
           response.gain.ramp.target == retargeted.ramp.target &&
           response.gain.remaining == retargeted.remaining);

    response.prepare_gain(-0.5f);
    assert(response.gain.ramp.target == velocity_gain(1, -0.5f));
}

SLATE_TEST(velocity_input_equivalence_and_tie) {
    for (const auto velocity : velocity_cases) {
        slate_audio_frame expected[4][frames]{};
        for (uint32_t input = 0; input <= SLATE_MIDI_PORT_COUNT; ++input) {
            Fixture fixture;
            velocity_patch(fixture, 1, -0.5f);
            auto& handoff = slate::KernelStateProbe::handoff(fixture.synthesis);
            if (input == SLATE_MIDI_PORT_COUNT) {
                slate_parameter_value setting{};
                setting.discrete = SLATE_PARAMETER_LINEAR_MODE_LINEAR;
                assert(handoff.set_linear_setting(0, SLATE_PARAMETER_LINEAR_MODE, setting));
                setting.discrete = velocity_test_key;
                assert(handoff.set_linear_setting(0, SLATE_PARAMETER_LINEAR_PLAYBACK_ROOT, setting));
                setting.discrete = SLATE_PARAMETER_LINEAR_DIVISION_FRACTION_1_96;
                assert(handoff.set_linear_setting(0, SLATE_PARAMETER_LINEAR_DIVISION, setting));
                assert(handoff.replace_linear_phrase(0, {{{LinearStepKind::note, 0, velocity},
                    {LinearStepKind::tie, 0, 100}, {LinearStepKind::rest, 0, 100}}, 3}));
                handoff.command_transport(TransportCommand::start);
            } else {
                fixture.midi_event(0x90, velocity_test_key, velocity, 0, static_cast<slate_midi_port>(input));
            }
            for (auto& block : expected) {
                fixture.block();
                if (input == SLATE_MIDI_DIN) std::memcpy(block, fixture.output, sizeof(block));
                else assert(std::memcmp(block, fixture.output, sizeof(block)) == 0);
            }
            if (input != SLATE_MIDI_PORT_COUNT) continue;
            const auto handle = fixture.kernel().primary_handle(0);
            const auto& response = fixture.state().velocity;
            const float gain = response.gain.ramp.target;
            const float cutoff = response.cutoff_offset;
            for (int block = 0; block < 64 && handoff.sequencer().position(0) == 1; ++block) fixture.block();
            assert(handoff.sequencer().position(0) == 2 && handoff.gate_open(0));
            assert(fixture.kernel().primary_handle(0).slot_incarnation == handle.slot_incarnation);
            assert(response.gain.ramp.target == gain && response.cutoff_offset == cutoff);
            for (int block = 0; block < 64 && handoff.sequencer().position(0) == 2; ++block) fixture.block();
            assert(handoff.sequencer().position(0) == 3 && !handoff.gate_open(0));
            assert(response.gain.ramp.target == gain && response.cutoff_offset == cutoff);
        }
    }
}

SLATE_TEST(velocity_connected_retrigger_and_release) {
    for (const auto transition : {SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_TRANSITION_RETRIGGER,
                                  SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_TRANSITION_LEGATO}) {
        Fixture fixture;
        for (uint8_t timbre = 0; timbre < timbre_count; ++timbre) {
            const bool first = timbre == 0;
            const auto set = [&](uint32_t parameter, slate_parameter_value value) {
                const auto status = fixture.synthesis.set_parameter(timbre, parameter, value);
                assert(status == ControlStageStatus::staged || status == ControlStageStatus::unchanged);
            };
            set(vca_depth, {first ? 1.0f : -1.0f});
            set(vcf_depth, {first ? 1.0f : -1.0f});
            set(SLATE_PARAMETER_ACCENT_LEVEL, {0.0f});
            slate_parameter_value value{};
            value.discrete = transition;
            set(SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_TRANSITION, value);
        }
        fixture.midi_event(0x90, 60, 1);
        fixture.midi_event(0x91, 60, 32);
        fixture.block();
        fixture.block();
        auto& a = fixture.state();
        const auto& b = fixture.state(1);
        const auto& amp = a.envelopes[SLATE_ENVELOPE_ROLE_AMP];
        const auto elapsed = amp.elapsed;
        const float old_cutoff = a.velocity.cutoff_offset;
        const float b_gain = b.velocity.gain.ramp.target;
        const float b_cutoff = b.velocity.cutoff_offset;
        fixture.midi_event(0x90, 64, 127, frames - 1);
        fixture.block();
        assert(a.velocity.note == 1 && a.velocity.gain.ramp.target == 1 && a.velocity.gain.remaining == frames - 1);
        assert(a.velocity.cutoff_offset == old_cutoff);
        assert(amp.elapsed == (transition == SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_TRANSITION_LEGATO
            ? elapsed + frames : 1));
        fixture.block();
        assert(a.velocity.gain.remaining == 0 && a.velocity.cutoff_offset > old_cutoff);
        assert(b.velocity.note == NoteVelocity{32}.shaped(1));
        assert(b.velocity.gain.ramp.target == b_gain && b.velocity.cutoff_offset == b_cutoff);
        fixture.midi_event(0x90, 60, 0);
        fixture.midi_event(0x90, 64, 0);
        fixture.block();
        assert(!fixture.synthesis.gate_open(0) && fixture.synthesis.gate_open(1));
        assert(amp.stage == EnvelopeStage::release && a.velocity.note == 1 && a.velocity.gain.ramp.target == 1);
        assert(a.velocity.cutoff_offset > old_cutoff);
    }
}

SLATE_TEST(startup_and_midi_offsets) {
    for (const auto port : {SLATE_MIDI_DIN, SLATE_MIDI_USB}) for (const uint16_t offset : {0, 1, 31}) {
        Fixture fixture;
        for (uint8_t timbre = 0; timbre < timbre_count; ++timbre) {
            assert(fixture.kernel().bound_engine(timbre) == EngineId::subtractive);
            const auto* active = fixture.synthesis.active_controls(timbre);
            for (uint16_t index = 0; index < SubEngine::parameter_layout->count; ++index) {
                slate_parameter_value expected{};
                assert(slate_parameter_default(static_cast<uint32_t>(SubEngine::parameter_layout->parameters[index] -
                    slate_parameters), SLATE_CONTEXT_SUB_NEUTRAL, &expected));
                assert(std::memcmp(&active->values[index], &expected, sizeof(expected)) == 0);
            }
        }
        fixture.block(); assert(!audible(fixture.output));
        fixture.midi_event(0x90, 60, 100, offset, port);
        fixture.block();
        if (fixture.kernel().member_count(0) != 1)
            std::fprintf(stderr, "MIDI admission port %u offset %u: events %u held %u rejected %u\n",
                static_cast<unsigned>(port), offset, slate::KernelStateProbe::handoff(fixture.synthesis).input_count(),
                fixture.synthesis.input_metrics(0).held_count,
                fixture.synthesis.input_metrics(0).rejection_count);
        assert(fixture.kernel().member_count(0) == 1 && fixture.kernel().member_count(1) == 0);
        for (uint16_t frame = 0; frame < offset; ++frame)
            assert(fixture.output[frame].left == SLATE_AUDIO_SILENCE);
        const auto& voice = *fixture.state().voice;
        assert(voice.source.phase_word() == fixture.state().pitch.increment() * (frames - offset));
        fixture.block(); assert(audible(fixture.output));
        fixture.midi_event(0x91, 72, 100);
        const auto phase = fixture.state().voice->source.phase_word();
        fixture.block();
        assert(fixture.kernel().member_count(0) == 1 && fixture.kernel().member_count(1) == 1);
        assert(fixture.state().voice->source.phase_word() == phase + fixture.state().pitch.increment() * frames);
        assert(fixture.state(1).pitch.resolved_pitch().key == 72 && fixture.state().pitch.resolved_pitch().key == 60);
    }
}
SLATE_TEST(articulation_and_reuse) {
    Fixture fixture;
    slate_parameter_value transition{};
    transition.discrete = SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_TRANSITION_LEGATO;
    fixture.edit(0, SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_ARTICULATION_TRANSITION, transition);
    fixture.boundary();
    auto first = fixture.note(60);
    assert(first.status == CoreStatus::applied);
    assert(fixture.state().voice->source.noise_word() == 0x6D2B79F5);
    fixture.span(0, 1);
    const auto source = fixture.state().voice->source;
    const auto amp = fixture.state().envelopes[SLATE_ENVELOPE_ROLE_AMP];
    auto second = fixture.note(67, 1);
    assert(second.status == CoreStatus::applied && second.handle.slot_index == first.handle.slot_index);
    assert(std::memcmp(&source, &fixture.state().voice->source, sizeof(source)) == 0);
    assert(std::memcmp(&amp, &fixture.state().envelopes[SLATE_ENVELOPE_ROLE_AMP], sizeof(amp)) == 0);
    assert(fixture.action(first.handle, 1).status == CoreStatus::stale_physical_voice_handle);
    fixture.span(1, 30);
    const float release_start = fixture.state().envelopes[SLATE_ENVELOPE_ROLE_AMP].value;
    assert(fixture.action(second.handle, 31).status == CoreStatus::applied);
    assert(fixture.state().envelopes[SLATE_ENVELOPE_ROLE_AMP].value == release_start);
    auto reentry = fixture.note(48, 31);
    assert(reentry.status == CoreStatus::applied && reentry.handle.slot_index == first.handle.slot_index);
    assert(fixture.action(second.handle, 31).status == CoreStatus::stale_physical_voice_handle);
    for (const auto& role : fixture.state().envelopes)
        assert(role.stage == EnvelopeStage::attack && role.value == 0 && role.elapsed == 0);
    fixture.span(31, 1);
    fixture.boundary(); fixture.span();
}
SLATE_TEST(channel_mode_cleanup_and_new_note_admission) {
    Fixture fixture;
    fixture.midi_event(SLATE_MIDI_NOTE_ON, 60, 100);
    fixture.block();
    const auto sustained = fixture.kernel().primary_handle(0);
    assert(sustained.slot_incarnation != 0);

    fixture.midi_event(SLATE_MIDI_CONTROL, SLATE_MIDI_CC_SUSTAIN, 127);
    fixture.block();
    fixture.midi_event(SLATE_MIDI_CONTROL, SLATE_MIDI_CC_ALL_NOTES_OFF, 0);
    fixture.block();
    assert(fixture.synthesis.input_metrics(0).held_count == 1);
    assert(fixture.state().pitch.gate());
    fixture.midi_event(SLATE_MIDI_CONTROL, SLATE_MIDI_CC_SUSTAIN, 0);
    fixture.block();
    assert(fixture.synthesis.input_metrics(0).held_count == 0);
    assert(!fixture.state().pitch.gate());

    fixture.midi_event(SLATE_MIDI_NOTE_ON, 62, 100);
    fixture.block();
    fixture.midi_event(SLATE_MIDI_NOTE_ON, 65, 100, 0, SLATE_MIDI_DIN);
    fixture.block();
    fixture.midi_event(SLATE_MIDI_CONTROL, SLATE_MIDI_CC_SUSTAIN, 127, 0,
                       SLATE_MIDI_DIN);
    fixture.block();
    const auto din_owner = fixture.kernel().primary_handle(0);
    assert(fixture.synthesis.input_metrics(0).selected_raw_key == 65);
    fixture.midi_event(SLATE_MIDI_CONTROL, SLATE_MIDI_CC_ALL_SOUND_OFF, 0, 0,
                       SLATE_MIDI_DIN);
    fixture.block();
    const auto fallback = fixture.kernel().primary_handle(0);
    assert(fixture.synthesis.input_metrics(0).held_count == 1);
    assert(fixture.synthesis.input_metrics(0).selected_raw_key == 62);
    assert(fallback.slot_incarnation != din_owner.slot_incarnation && fixture.state().pitch.gate());

    fixture.midi_event(SLATE_MIDI_NOTE_ON, 67, 100, 0, SLATE_MIDI_DIN);
    fixture.block();
    assert(fixture.synthesis.input_metrics(0).selected_raw_key == 67);
    assert(fixture.synthesis.input_metrics(1).held_count == 0);
    const auto output = fixture.synthesis.output_safety_counters();
    assert(output.non_finite_samples == 0 && output.clipped_samples == 0 &&
           output.conversion_saturations == 0);
}
SLATE_TEST(short_release_and_failure_cleanup) {
    for (const uint16_t offset : {0, 1, 31}) {
        Fixture fixture;
        fixture.edit(0, SLATE_ENGINE_PARAMETER_SUB_ENV_AMP_RELEASE_DURATION, {0});
        fixture.boundary();
        auto first = fixture.note(60);
        assert(first.status == CoreStatus::applied);
        fixture.span(); fixture.boundary();
        if (offset != 0) fixture.span(0, offset);
        auto retrigger = fixture.note(64, offset);
        assert(retrigger.status == CoreStatus::applied);
        assert(fixture.action(retrigger.handle, offset).status == CoreStatus::applied);
        fixture.span(offset, 1);
        fixture.kernel().reconcile_lifecycle();
        assert(fixture.kernel().member_count(0) == 1);
        if (offset != 31) fixture.span(offset + 1, 31 - offset);
        if (offset != 0) { fixture.boundary(); fixture.span(0, offset); }
        fixture.kernel().reconcile_lifecycle();
        assert(fixture.kernel().member_count(0) == 0 && fixture.state().voice == nullptr);
        if (offset != 0) {
            auto fresh = fixture.note(69, offset);
            assert(fresh.status == CoreStatus::applied && fixture.state().voice->source.phase_word() == 0);
            fixture.span(offset, frames - offset);
            assert(fixture.action(fresh.handle).status == CoreStatus::applied);
            fixture.boundary(); fixture.span(); fixture.kernel().reconcile_lifecycle();
        }
        fixture.boundary();
        auto fresh = fixture.note(69);
        assert(fresh.status == CoreStatus::applied && fixture.state().voice->source.phase_word() == 0);
        fixture.span(); fixture.boundary();
        fixture.state().voice->faulted = true;
        fixture.kernel().reconcile_lifecycle();
        assert(fixture.kernel().member_count(0) == 0);
        assert(fixture.note(72).status == CoreStatus::applied);
        fixture.span();
    }
}
SLATE_TEST(publication_failure_and_recovery) {
    Fixture fixture;
    fixture.midi_event(0x90, 60, 100);
    fixture.close_publication = true;
    assert(!produce_audio_block(fixture.producer));
    const auto handle = fixture.kernel().primary_handle(0);
    const auto phase = fixture.state().voice->source.phase_word();
    assert(handle.slot_incarnation != 0);
    fixture.close_publication = false;
    slate_audio_ring_reset(0);
    fixture.block();
    assert(fixture.kernel().primary_handle(0).slot_incarnation == handle.slot_incarnation);
    assert(fixture.state().voice->source.phase_word() == phase + fixture.state().pitch.increment() * frames);
    fixture.midi_event(0x91, 72, 100); fixture.block();
    slate_midi_capture_reset(SLATE_MIDI_USB);
    fixture.synthesis.service_recovery_without_render(fixture.midi, now_us);
    assert(!fixture.state().pitch.gate() && !fixture.state(1).pitch.gate());
    fixture.block();
}
SLATE_TEST(source_recovery_and_output_restart) {
    Fixture fixture;
    fixture.midi_event(0x90, 60, 100); fixture.block();
    fixture.midi_event(0x91, 72, 100, 0, SLATE_MIDI_DIN); fixture.block();
    const auto companion = fixture.kernel().primary_handle(1);
    slate_midi_capture_reset(SLATE_MIDI_USB);
    fixture.synthesis.service_recovery_without_render(fixture.midi, now_us);
    assert(!fixture.state().pitch.gate() && fixture.state(1).pitch.gate());
    assert(start_audio_session(fixture.producer));
    slate_audio_frame consumed{};
    while (test_audio_consume(&consumed)) {}
    assert(fixture.kernel().primary_handle(1).slot_incarnation == companion.slot_incarnation);
    const auto phase = fixture.state(1).voice->source.phase_word();
    fixture.block();
    assert(fixture.state(1).voice->source.phase_word() == phase + fixture.state(1).pitch.increment() * frames);
    const auto controls = *fixture.state(1).sound;
    const auto modulation_controls = fixture.state(1).modulated_source;
    fixture.boundary();
    fixture.state(1).modulation.dirty = false;
    fixture.state(1).modulated_source.reset();
    fixture.span(1, frames - 1);
    assert(fixture.state(1).voice->faulted);
    fixture.kernel().reconcile_lifecycle();
    assert(fixture.kernel().member_count(1) == 0);
    *const_cast<PreparedSoundControls*>(fixture.state(1).sound) = controls;
    fixture.state(1).modulated_source = modulation_controls;
    fixture.boundary();
    assert(fixture.note(64, 0, 1).status == CoreStatus::applied);
    fixture.span();
    fixture.boundary();
}
void coincident_input_and_full_source_mix(FILE* capture) {
    Fixture fixture{capture};
    for (uint8_t timbre = 0; timbre < timbre_count; ++timbre) {
        slate_parameter_value values[SLATE_ENGINE_PARAMETER_SUB_COUNT];
        std::memcpy(values, fixture.synthesis.active_controls(timbre)->values, sizeof(values));
        values[SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_OSC_SAW_LEVEL].continuous = .25f;
        values[SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_OSC_PULSE_LEVEL].continuous = .25f;
        values[SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_OSC_SUB_LEVEL].continuous = .25f;
        values[SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_OSC_NOISE_LEVEL].continuous = .25f;
        values[SLATE_ENGINE_PARAMETER_SUB_FILTER_UTILITY_BASE].continuous = .2f;
        values[SLATE_ENGINE_PARAMETER_SUB_FILTER_UTILITY_WIDTH].continuous = .8f;
        values[SLATE_ENGINE_PARAMETER_SUB_FILTER_SYNTHESIS_LOWPASS_CUTOFF].continuous = .5f;
        values[SLATE_ENGINE_PARAMETER_SUB_FILTER_SYNTHESIS_LOWPASS_RESONANCE].continuous = .5f;
        values[SLATE_ENGINE_PARAMETER_SUB_ENV_FILTER_AMOUNT].continuous = .12f;
        values[SLATE_ENGINE_PARAMETER_SUB_MOD_ROUTE_01_SOURCE].discrete =
            SLATE_PARAMETER_MOD_ROUTE_01_SOURCE_L1;
        values[SLATE_ENGINE_PARAMETER_SUB_MOD_ROUTE_01_DESTINATION].discrete = timbre == 0
            ? SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_SUB_PW
            : SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_LP_CUTOFF;
        values[SLATE_ENGINE_PARAMETER_SUB_MOD_ROUTE_01_DEPTH].continuous = .2f;
        values[SLATE_ENGINE_PARAMETER_SUB_MOD_LFO_1_RATE].continuous = 20.0f;
        values[SLATE_ENGINE_PARAMETER_SUB_MOD_LFO_1_SHAPE].discrete =
            SLATE_PARAMETER_MOD_LFO_1_SHAPE_TRIANGLE;
        assert(slate::KernelStateProbe::controls(fixture.synthesis).stage(timbre, *compiled_engine(EngineId::subtractive),
            values, SLATE_ENGINE_PARAMETER_SUB_COUNT) == ControlStageStatus::staged);
    }
    fixture.midi_event(0x90, 60, 100);
    fixture.midi_event(0x91, 72, 100, 0, SLATE_MIDI_DIN);
    fixture.block();
    const auto old_a = fixture.kernel().primary_handle(0);
    const auto old_b = fixture.kernel().primary_handle(1);
    assert(old_a.slot_incarnation != 0 && old_b.slot_incarnation != 0);
    for (uint16_t block = 0; block < 48; ++block) fixture.block();
    assert(audible(fixture.output));
    assert(fixture.state().pwm_active && fixture.state(1).cutoff_modulation != 0);

    fixture.midi_event(0xb0, SLATE_MIDI_CC_SUSTAIN, 127, 0);
    fixture.midi_event(0x80, 60, 0, 4);
    fixture.midi_event(0x81, 72, 0, 4, SLATE_MIDI_DIN);
    fixture.midi_event(0x90, 67, 100, 4);
    fixture.midi_event(0x91, 76, 100, 4, SLATE_MIDI_DIN);
    fixture.midi_event(0xb0, SLATE_MIDI_CC_SUSTAIN, 0, 9);
    fixture.block();
    assert(slate::KernelStateProbe::handoff(fixture.synthesis).input_count() == 6);
    assert(fixture.state().pitch.gate() && fixture.state(1).pitch.gate());
    assert(fixture.state().pitch.resolved_pitch().key == 67);
    assert(fixture.state(1).pitch.resolved_pitch().key == 76);
    for (uint8_t timbre = 0; timbre < timbre_count; ++timbre) {
        const auto metrics = fixture.synthesis.input_metrics(timbre);
        assert(metrics.held_count == 1 && metrics.rejection_count == 0 && metrics.input_loss_count == 0);
    }
    assert(fixture.action(old_a).status == CoreStatus::stale_physical_voice_handle);
    assert(fixture.action(old_b).status == CoreStatus::stale_physical_voice_handle);
    fixture.midi_event(0x80, 67, 0, 31);
    fixture.block();
    assert(!fixture.state().pitch.gate() && fixture.state(1).pitch.gate());
    const auto output = fixture.synthesis.output_safety_counters();
    assert(output.non_finite_samples == 0 && output.clipped_samples == 0 && output.conversion_saturations == 0);
}

SLATE_TEST(modulation_route_targets_follow_source_state) {
    Fixture fixture;
    const auto phase = fixture.state().modulation.sources.lfos[0].phase_accumulator;
    fixture.block();
    assert(fixture.state().modulation.sources.lfos[0].phase_accumulator == phase &&
           !fixture.state().pwm_active);

    const auto stage = [&](int32_t destination,
                           int32_t source = SLATE_PARAMETER_MOD_ROUTE_01_SOURCE_L1) {
        slate_parameter_value values[SLATE_ENGINE_PARAMETER_SUB_COUNT];
        std::memcpy(values, fixture.synthesis.active_controls(0)->values, sizeof(values));
        values[SLATE_ENGINE_PARAMETER_SUB_MOD_ROUTE_01_SOURCE].discrete = source;
        values[SLATE_ENGINE_PARAMETER_SUB_MOD_ROUTE_01_DESTINATION].discrete = destination;
        values[SLATE_ENGINE_PARAMETER_SUB_MOD_ROUTE_01_DEPTH].continuous = 0.25f;
        values[SLATE_ENGINE_PARAMETER_SUB_MOD_LFO_1_RATE].continuous = 20;
        values[SLATE_ENGINE_PARAMETER_SUB_MOD_LFO_1_SHAPE].discrete =
            SLATE_PARAMETER_MOD_LFO_1_SHAPE_TRIANGLE;
        assert(slate::KernelStateProbe::controls(fixture.synthesis).stage(0, *compiled_engine(EngineId::subtractive), values,
            SLATE_ENGINE_PARAMETER_SUB_COUNT) == ControlStageStatus::staged);
    };
    fixture.block();
    // Timbres A and B take alternate full-refresh blocks.
    for (uint8_t block = 0; block < 2; ++block) {
        assert(fixture.state(0).modulation.refresh_due != fixture.state(1).modulation.refresh_due);
        fixture.block();
    }
    stage(SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_SUB_PW);
    fixture.block();
    fixture.midi_event(0x90, 60, 100);
    fixture.block();
    float effective_width = 0;
    assert(find_modulation_value(fixture.state().modulation.values,
        SLATE_PARAMETER_ENGINE_SUB_OSC_PULSE_WIDTH, effective_width));
    fixture.block();
    assert(fixture.state().pwm_active && !fixture.state(1).pwm_active);
    assert(find_modulation_value(fixture.state().modulation.values,
        SLATE_PARAMETER_ENGINE_SUB_OSC_PULSE_WIDTH, effective_width));
    SubSourceSpan span;
    const auto increment = PhaseIncrementSpan::constant(1);
    assert(fixture.state().modulated_source.prepare_span(increment, 1, {frames, frames - 1}, span));
    float expected_duty = 0;
    assert(slate_parameter_to_physical(SLATE_PARAMETER_ENGINE_SUB_OSC_PULSE_WIDTH,
        effective_width, &expected_duty));
    assert(std::fabs(span.duty_at(0) - expected_duty) < 1e-6f);

    stage(SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_LP_CUTOFF,
          SLATE_PARAMETER_MOD_ROUTE_01_SOURCE_VEL);
    fixture.block();
    const auto unrouted_phase = fixture.state().modulation.sources.lfos[0].phase_accumulator;
    assert(std::fabs(fixture.state().cutoff_modulation) > 0.1f);
    assert(fixture.state().pwm_active);
    fixture.block();
    stage(SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_SUB_SAW,
          SLATE_PARAMETER_MOD_ROUTE_01_SOURCE_VEL);
    fixture.block();
    assert(!fixture.state().pwm_active);
    float effective_saw = 0;
    assert(find_modulation_value(fixture.state().modulation.values,
        SLATE_PARAMETER_ENGINE_SUB_OSC_SAW_LEVEL, effective_saw) && effective_saw > 0);
    const auto first_source = [&] {
        SubSourceSpan level_span;
        assert(fixture.state().modulated_source.prepare_span(increment, 1, {frames, 0}, level_span));
        return level_span.frame(increment, 0).gains.saw;
    };
    assert(first_source() > 0);
    stage(SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_NONE);
    fixture.block();
    assert(fixture.state().modulation.values.count == 0);
    assert(fixture.state().cutoff_modulation == 0);
    assert(!fixture.state().pwm_active);
    assert(fixture.state().modulation.sources.lfos[0].phase_accumulator == unrouted_phase);
}

void musical_capture(uint32_t group, FILE* capture) {
    Fixture fixture{capture};
    assert(slate::KernelStateProbe::handoff(fixture.synthesis).set_receive_channel(1, 0));
#if defined(SLATE_TIMING)
    timing_profile_initialize(true);
    assert(timing_profile_arm(0, group));
#else
    (void)group;
#endif
    fixture.block();
    fixture.midi_event(0x90, 60, 100, 0);
    fixture.midi_event(0x80, 60, 0, 1);
    fixture.midi_event(0x90, 67, 80, 1);
    fixture.midi_event(0x90, 72, 100, 31);
    fixture.block();
#if defined(SLATE_TIMING)
    const auto& window = timing_profile_window();
    assert(window.blocks == 1 && window.peak.context.events == 4 && window.peak.context.segments == 3);
#endif
    fixture.block();
#if defined(SLATE_TIMING)
    assert(window.blocks == 2 && window.peak.context.events == 4);
    for (uint32_t scope = SLATE_TIMING_A_PITCH_SPAN; scope <= SLATE_TIMING_B_ENVELOPE_VCA; ++scope) {
        assert(window.scopes[scope].invocations == ((group & profile_group_dsp) ? 4u : 0u));
        assert(window.scopes[scope].processed_frames == ((group & profile_group_dsp) ? 64u : 0u));
    }
    assert(window.maximum_deferred_event_age_us == 0);
#endif
    for (uint16_t block = 0; block < 20; ++block) fixture.block();
    fixture.edit(0, SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_OSC_PULSE_LEVEL, {.75f}); fixture.block();
    fixture.edit(0, SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_OSC_PULSE_WIDTH, {.1f}); fixture.block();
    fixture.edit(1, SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_OSC_NOISE_LEVEL, {.25f}); fixture.block();
    fixture.edit(1, SLATE_ENGINE_PARAMETER_SUB_FILTER_UTILITY_WIDTH, {.5f}); fixture.block();
    fixture.midi_event(0x80, 60, 0); fixture.midi_event(0x80, 67, 0); fixture.midi_event(0x80, 72, 0);
    for (uint16_t block = 0; block < 100; ++block) fixture.block();
}
}
extern "C" uint32_t slate_platform_time_us(void) { return now_us; }
extern "C" uint32_t slate_platform_interrupt_save(void) { return 0; }
extern "C" void slate_platform_interrupt_restore(uint32_t) {}
extern "C" int slate_platform_audio_init(void) { slate_audio_ring_reset(0); return 1; }
extern "C" int slate_platform_audio_start(void) { return 1; }
extern "C" uint32_t slate_platform_cycles_now(void) { return ++cycle_counter; }
#if defined(SLATE_TIMING)
SLATE_TEST(filter_faults_count_state_resets) {
    const auto before = timing_filter_resets();
    UtilityFilterPrepared prepared;
    assert(prepared.prepare({0.4f, 0.4f}));
    UtilityFilter utility;
    assert(utility.initialize(prepared));
    float invalid[frames];
    for (auto& sample : invalid) sample = NAN;
    assert(utility.render(invalid, invalid, frames));
    assert(utility.faults() == frames && timing_filter_resets() - before == frames);
    assert(utility.initialize(prepared) && utility.faults() == 0);
    assert(timing_filter_resets() - before == frames);
    SynthesisFilterPrepared lowpass_controls;
    assert(lowpass_controls.prepare({1, 1}));
    SynthesisFilter lowpass;
    assert(lowpass.initialize(lowpass_controls));
    for (auto& sample : invalid) sample = INFINITY;
    assert(lowpass.render(invalid, invalid, frames));
    assert(lowpass.faults() == frames && timing_filter_resets() - before == 2 * frames);
}
#endif

// Musical DAC samples that the normal and timing builds must reproduce identically.
SLATE_TEST(profile_parity_capture) {
#if defined(SLATE_TIMING)
    const char* path = "build/host-tests/sub-runtime-timing.bin";
#else
    const char* path = "build/host-tests/sub-runtime-normal.bin";
#endif
    FILE* const capture = std::fopen(path, "wb"); assert(capture != nullptr);
    coincident_input_and_full_source_mix(capture);
    for (const uint32_t groups : {0u, 1u, 2u, 7u}) musical_capture(groups, capture);
    assert(std::fclose(capture) == 0);
}
