/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "host_test.h"
#include "sub_pitch_test_support.h"
#include "direct_midi_owner.h"
#include <cstring>
#include <new>

namespace slate {
struct KernelStateProbe {
    template<class Registry> static void* timbre_state(BasicSynthesisKernel<Registry>& kernel, uint8_t timbre) {
        return kernel.timbres_[timbre].active_state();
    }
    template<class Registry> static void* voice_state(BasicSynthesisKernel<Registry>& kernel, uint8_t slot) {
        return kernel.slots_[slot].data();
    }
};
}

namespace {
using namespace slate;
using namespace sub_pitch_test;

struct PitchVoice {
    uint32_t phase_history;
    uint32_t rendered_frames;
    bool released;
};
struct PitchTimbre {
    ArticulatedPitch pitch;
    PreparedEnvelopeControls controls;
    EnvelopeState envelopes[SLATE_ENVELOPE_ROLE_MOD1];
    uint32_t increments[block_frames];
    uint32_t prepare_count;
    bool latch;
};
struct PitchScratch {
    uint32_t increments[block_frames];
    float amplitude[block_frames];
};

EngineOpStatus initialize_timbre(void* state, const PreparedControls&, void*) {
    new (state) PitchTimbre{};
    return EngineOpStatus::applied;
}
EngineOpStatus reset_timbre(void* state, void*) {
    *static_cast<PitchTimbre*>(state) = {};
    return EngineOpStatus::applied;
}
EngineOpStatus initialize_voice(void* voice, void*, const VoiceInitializationContext&,
    const EngineBlockContext&, void*) {
    new (voice) PitchVoice{};
    return EngineOpStatus::applied;
}
EngineOpStatus reset_voice(void* voice, void*, void*) {
    *static_cast<PitchVoice*>(voice) = {};
    return EngineOpStatus::applied;
}
void set_accent(void* timbre, bool accent_value) {
    auto& state = *static_cast<PitchTimbre*>(timbre);
    state.latch = accent_value;
}
EngineOpStatus apply(void* voice, void* timbre, const EngineNoteAction& action,
    const EngineBlockContext& block, void*) {
    auto& state = *static_cast<PitchTimbre*>(timbre);
    EnvelopeActionKind kind = EnvelopeActionKind::unchanged;
    const auto result = state.pitch.apply_action(action, block, kind);
    if (result != EngineOpStatus::applied) return result;
    for (uint8_t role = 0; role < SLATE_ENVELOPE_ROLE_MOD1; ++role)
        apply_envelope_action(state.envelopes[role], state.controls.roles[role], kind);
    static_cast<PitchVoice*>(voice)->released = !state.pitch.gate();
    return EngineOpStatus::applied;
}
EngineOpStatus prepare(void* timbre, const PreparedControls& controls, uint16_t frames, void*) {
    auto& state = *static_cast<PitchTimbre*>(timbre);
    PreparedEnvelopeControls candidate{};
    if (!prepare_envelope_controls(generated_parameter_layout_for_engine(EngineId::subtractive),
            controls.values, controls.value_count, controls.generation, &candidate)) return EngineOpStatus::rejected;
    const auto result = state.pitch.prepare_block(controls, frames);
    if (result != EngineOpStatus::applied) return result;
    state.controls = candidate;
    ++state.prepare_count;
    return result;
}
const float* render(void* member, void* timbre, uint16_t frames,
                    const EngineBlockContext& block, void* scratch) {
    auto& state = *static_cast<PitchTimbre*>(timbre);
    auto& work = *static_cast<PitchScratch*>(scratch);
    PhaseIncrementSpan trajectory{};
    assert(state.pitch.prepare_span(trajectory, frames, block));
    auto cursor = trajectory.cursor();
    for (uint16_t i = 0; i < frames; ++i)
        work.increments[i] = trajectory.next(i, cursor);
    for (uint16_t i = 0; i < frames; ++i) state.increments[block.frame_offset+i] = work.increments[i];
    auto& voice = *static_cast<PitchVoice*>(member);
    for (uint16_t i = 0; i < frames; ++i) work.amplitude[i] = 1;
    AmplifierGain gain{};
    gain.reset(1);
    apply_amplifier_block(state.envelopes[SLATE_ENVELOPE_ROLE_AMP],
                         state.controls.roles[SLATE_ENVELOPE_ROLE_AMP], work.amplitude, frames, gain);
    advance_filter_envelope(state.envelopes[SLATE_ENVELOPE_ROLE_FILTER],
                            state.controls.roles[SLATE_ENVELOPE_ROLE_FILTER], frames);
    for (uint16_t i = 0; i < frames; ++i) {
        voice.phase_history += work.increments[i];
        ++voice.rendered_frames;
    }
    return work.amplitude;
}
VoiceLifecycle lifecycle(const void* voice) {
    return static_cast<const PitchVoice*>(voice)->released ? VoiceLifecycle::release_tail : VoiceLifecycle::active;
}

struct PitchEngine : EngineDeclaration<EngineId::subtractive, PitchVoice, PitchTimbre, PitchScratch> {
    inline static constexpr EngineCapabilities capabilities{true, true};
    inline static constexpr EngineRuntimeOps operations{initialize_timbre, reset_timbre, initialize_voice,
        reset_voice, set_accent, apply, prepare, render, lifecycle, prepare_fixture_controls};
    inline static constexpr const slate_engine_parameter_layout* parameter_layout =
        &slate_engine_parameter_layouts[SLATE_ENGINE_PARAMETER_ENGINE_SUB];
};
using Registry = EngineSet<PitchEngine>;
using Kernel = BasicSynthesisKernel<Registry>;
PitchTimbre& state(Kernel& kernel, uint8_t timbre = 0) {
    return *static_cast<PitchTimbre*>(KernelStateProbe::timbre_state(kernel, timbre));
}
PitchVoice& voice(Kernel& kernel, PhysicalVoiceHandle handle) {
    return *static_cast<PitchVoice*>(KernelStateProbe::voice_state(kernel, handle.slot_index));
}

void initialize(Kernel& kernel, ControlPublication& publication, ControlsFixture& fixture) {
    kernel.initialize();
    publication.initialize();
    for (uint8_t timbre = 0; timbre < 2; ++timbre) {
        assert(kernel.request_binding(timbre, EngineId::subtractive) == CoreStatus::applied);
        assert(publication.stage(timbre, *Registry::find(EngineId::subtractive), fixture.values,
            SLATE_ENGINE_PARAMETER_SUB_COUNT) == ControlStageStatus::staged);
    }
    kernel.prepare_block(publication, block_frames);
}
void span(Kernel& kernel, uint16_t start = 0, uint16_t frames = block_frames) {
    float output[block_frames]{};
    render_mono_for_test(kernel, output, frames, {block_frames, start});
}

slate_midi_event midi(uint8_t port, uint8_t channel, uint8_t kind, uint16_t payload,
    uint64_t sequence, uint32_t capture = 1000) {
    return {1, capture, sequence, payload, port, channel, kind, 0, 0};
}
std::array<float, timbre_count> bends(DirectMidiInputOwner& owner) {
    owner.adopt_expression();
    return {owner.pitch_bend(0).normalized, owner.pitch_bend(1).normalized};
}

void test_input_to_pitch() {
    for (const bool shared : {false, true}) for (const uint8_t port : {SLATE_MIDI_DIN, SLATE_MIDI_USB}) {
        ControlsFixture controls;
        controls.range(24);
        DirectMidiInputOwner owner{};
        owner.initialize();
        DirectInputTransition transition{};
        if (shared) assert(owner.set_receive_channel(1, 0, transition));
        Kernel kernel{};
        ControlPublication publication{};
        initialize(kernel, publication, controls);
        for (uint8_t t = 0; t < 2; ++t)
            assert(kernel.admit_note(t, {note(69), 0}, block_frames).status == CoreStatus::applied);
        span(kernel);
        uint64_t sequence = 0;
        for (const uint16_t raw : {0, 8192, 16383}) {
            (void)owner.accept(midi(port, 0, SLATE_MIDI_PITCH, raw, ++sequence), 1000);
            const auto active = bends(owner);
            kernel.prepare_block(publication, block_frames, active);
            span(kernel);
            const float normalized = raw == 0 ? -1.0f : raw == 8192 ? 0.0f : 1.0f;
            assert(state(kernel, 0).pitch.increment() == expected_increment(
                69, SLATE_PARAMETER_ENGINE_SUB_OSC_REGISTER_REGISTER_8, normalized, 24));
            assert(state(kernel, 1).pitch.increment() == expected_increment(
                69, SLATE_PARAMETER_ENGINE_SUB_OSC_REGISTER_REGISTER_8, shared ? normalized : 0, 24));
            for (uint8_t t = 0; t < 2; ++t) {
                assert(state(kernel, t).pitch.resolved_pitch().key == 69);
                assert(state(kernel, t).pitch.resolved_pitch().key_norm == SharedPitchService::key_norm(69));
            }
        }
        // An older other-port bend is never a fallback after source recovery.
        const auto other = static_cast<uint8_t>(port == SLATE_MIDI_DIN ? SLATE_MIDI_USB : SLATE_MIDI_DIN);
        (void)owner.accept(midi(other, 0, SLATE_MIDI_PITCH, 0, ++sequence), 1001);
        (void)owner.accept(midi(port, 0, SLATE_MIDI_PITCH, 16383, ++sequence), 1002);
        owner.adopt_expression();
        owner.recover_port(port);
        kernel.prepare_block(publication, block_frames, bends(owner));
        span(kernel);
        assert(state(kernel).pitch.increment() == expected_increment(
            69, SLATE_PARAMETER_ENGINE_SUB_OSC_REGISTER_REGISTER_8, 0, 24));
        assert(owner.set_receive_channel(0, 2, transition));
        (void)owner.accept(midi(other, 0, SLATE_MIDI_PITCH, 0, ++sequence), 1003);
        kernel.prepare_block(publication, block_frames, bends(owner));
        span(kernel);
        assert(state(kernel).pitch.increment() == expected_increment(
            69, SLATE_PARAMETER_ENGINE_SUB_OSC_REGISTER_REGISTER_8, 0, 24));
        (void)owner.accept(midi(other, 2, SLATE_MIDI_PITCH, 0, ++sequence), 1004);
        kernel.prepare_block(publication, block_frames, bends(owner));
        span(kernel);
        assert(state(kernel).pitch.increment() == expected_increment(
            69, SLATE_PARAMETER_ENGINE_SUB_OSC_REGISTER_REGISTER_8, -1, 24));
    }
}

void test_scale_identity_and_lifecycle() {
    for (const uint16_t offset : {0, 1, 31}) {
        ControlsFixture controls;
        controls.ordinary(SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_PORTAMENTO_MODE_ON,
            SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_TRANSITION_LEGATO);
        controls.time_frames(100);
        controls.reg(SLATE_PARAMETER_ENGINE_SUB_OSC_REGISTER_REGISTER_2);
        controls.range(24);
        Kernel kernel{};
        ControlPublication publication{};
        initialize(kernel, publication, controls);
        if (offset != 0) span(kernel, 0, offset);
        DirectMidiInputOwner owner{};
        owner.initialize();
        SharedPitchService pitch{};
        pitch.initialize();
        assert(pitch.set_shape(0, {0, 0, 0, SLATE_PARAMETER_PITCH_SCALE_MAJOR}));
        const auto selected = owner.accept(midi(SLATE_MIDI_USB, 0, SLATE_MIDI_NOTE_ON,
            static_cast<uint16_t>((100u << 7) | 61), 1), 1000).timbres[0].selection;
        ResolvedPitch shaped{};
        assert(selected.valid && pitch.resolve(0, selected.raw_key, shaped) && shaped.key == 60);
        auto action = note(shaped.key);
        const auto first = kernel.admit_note(0, {action, offset}, block_frames);
        assert(first.status == CoreStatus::applied);
        assert(state(kernel).pitch.increment() == expected_increment(
            60, SLATE_PARAMETER_ENGINE_SUB_OSC_REGISTER_REGISTER_2, 0, 24));
        span(kernel, offset, static_cast<uint16_t>(block_frames-offset));
        assert(state(kernel).increments[offset] == expected_increment(
            60, SLATE_PARAMETER_ENGINE_SUB_OSC_REGISTER_REGISTER_2, 0, 24));
        const auto history = voice(kernel, first.handle).phase_history;
        const auto rendered = voice(kernel, first.handle).rendered_frames;
        kernel.prepare_block(publication, block_frames, {1, 0});
        for (const auto& env : state(kernel).envelopes) assert(env.elapsed != 0);
        action = note(127, true, slide | gate_continuous | accent);
        const auto second = kernel.admit_note(0, {action, 0}, block_frames);
        assert(second.status == CoreStatus::applied && second.handle.slot_index == first.handle.slot_index);
        assert(voice(kernel, second.handle).phase_history == history && voice(kernel, second.handle).rendered_frames == rendered);
        assert(state(kernel).latch && state(kernel).pitch.resolved_pitch().key == 127);
        assert(state(kernel).pitch.resolved_pitch().key_norm == 1);
        assert(state(kernel).pitch.target_increment() == expected_phase_increment_limit);
        for (const auto& env : state(kernel).envelopes) assert(env.elapsed != 0);
        assert(kernel.apply_to_handle(0, first.handle, {release(), 0}, block_frames).status == CoreStatus::stale_physical_voice_handle);
        span(kernel, 0, 7);
        const auto held = state(kernel).pitch.increment();
        assert(kernel.apply_to_handle(0, second.handle, {release(), 7}, block_frames).status == CoreStatus::applied);
        for (const auto& env : state(kernel).envelopes) assert(env.stage == EnvelopeStage::release);
        assert(!state(kernel).pitch.gate() && state(kernel).pitch.remaining_frames() == 0);
        span(kernel, 7, 25);
        kernel.prepare_block(publication, block_frames, {-1, 1});
        span(kernel);
        assert(state(kernel).pitch.increment() == held);
        assert(state(kernel).pitch.resolved_pitch().key == 127);
        assert(state(kernel, 1).pitch.resolved_pitch().key_norm == 0);
        assert(state(kernel).prepare_count == 3); // Event splits did not prepare another block.
        // A physical raw-key release survives a pitch-shape edit independently of DSP clamping.
        assert(pitch.set_shape(0, {0, 0, 2, SLATE_PARAMETER_PITCH_SCALE_MAJOR}));
        const auto released = owner.accept(midi(SLATE_MIDI_USB, 0, SLATE_MIDI_NOTE_OFF, 61, 2), 1001);
        assert(released.timbres[0].selection_changed && !released.timbres[0].selection.valid);
    }
}

void test_independent_controls_and_envelope_actions() {
    for (const bool legato : {false, true}) {
        ControlsFixture a, b;
        a.ordinary(SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_PORTAMENTO_MODE_AUTO,
            legato ? SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_TRANSITION_LEGATO :
            SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_TRANSITION_RETRIGGER);
        a.time_frames(83);
        a.reg(SLATE_PARAMETER_ENGINE_SUB_OSC_REGISTER_REGISTER_16);
        a.range(0);
        b.reg(SLATE_PARAMETER_ENGINE_SUB_OSC_REGISTER_REGISTER_2);
        b.range(24);
        Kernel kernel{};
        ControlPublication publication{};
        initialize(kernel, publication, a);
        assert(publication.stage(1, *Registry::find(EngineId::subtractive), b.values,
            SLATE_ENGINE_PARAMETER_SUB_COUNT) == ControlStageStatus::staged);
        kernel.prepare_block(publication, block_frames, {-1, 1});
        auto first = kernel.admit_note(0, {note(60), 0}, block_frames);
        const auto companion = kernel.admit_note(1, {note(69), 0}, block_frames);
        assert(first.status == CoreStatus::applied && companion.status == CoreStatus::applied);
        assert(state(kernel).pitch.increment() == expected_increment(
            60, SLATE_PARAMETER_ENGINE_SUB_OSC_REGISTER_REGISTER_16, -1, 0));
        assert(state(kernel, 1).pitch.increment() == expected_increment(
            69, SLATE_PARAMETER_ENGINE_SUB_OSC_REGISTER_REGISTER_2, 1, 24));
        span(kernel, 0, 10);
        const auto history = voice(kernel, first.handle).phase_history;
        const auto successor = kernel.admit_note(0, {note(72), 10}, block_frames);
        assert(successor.status == CoreStatus::applied);
        assert(voice(kernel, successor.handle).phase_history == history);
        for (const auto& env : state(kernel).envelopes)
            assert(env.elapsed == (legato ? 10u : 0u));
        assert(state(kernel).pitch.remaining_frames() == (legato ? 83u : 0u));
        assert(state(kernel, 1).pitch.resolved_pitch().key == 69);
        span(kernel, 10, 22);
        const auto companion_before = state(kernel, 1).pitch.increment();
        kernel.prepare_block(publication, block_frames, {NAN, 0});
        assert(state(kernel).prepare_count == 2 && state(kernel, 1).prepare_count == 3);
        span(kernel);
        assert(state(kernel, 1).pitch.increment() != companion_before);
        kernel.prepare_block(publication, block_frames, {0, 0});
        span(kernel);
        assert(state(kernel).prepare_count == 3 && state(kernel, 1).prepare_count == 4);
    }
}

void test_cleanup_before_preparation() {
    for (const uint8_t released : {0, 1}) for (const bool channel_change : {false, true})
        for (const bool rest : {false, true}) {
        const auto companion = static_cast<uint8_t>(1 - released);
        ControlsFixture controls;
        controls.ordinary(SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_PORTAMENTO_MODE_ON);
        controls.time_frames(100);
        controls.values[SLATE_ENGINE_PARAMETER_SUB_ENV_AMP_ATTACK_DURATION].continuous = 0;
        controls.values[SLATE_ENGINE_PARAMETER_SUB_ENV_AMP_RELEASE_DURATION].continuous = 0.1f;
        DirectMidiInputOwner owner{};
        owner.initialize();
        Kernel kernel{};
        ControlPublication publication{};
        initialize(kernel, publication, controls);
        const auto selected = owner.accept(midi(SLATE_MIDI_USB, released, SLATE_MIDI_NOTE_ON,
            static_cast<uint16_t>((100u << 7) | 60), 1), 1000).timbres[released].selection;
        const auto other = owner.accept(midi(SLATE_MIDI_DIN, companion, SLATE_MIDI_NOTE_ON,
            static_cast<uint16_t>((100u << 7) | 69), 2), 1000).timbres[companion].selection;
        assert(selected.valid && other.valid);
        const auto first = kernel.admit_note(released, {note(selected.raw_key, rest), 0}, block_frames);
        const auto unaffected = kernel.admit_note(companion, {note(other.raw_key), 0}, block_frames);
        assert(first.status == CoreStatus::applied && unaffected.status == CoreStatus::applied);
        span(kernel);
        kernel.prepare_block(publication, block_frames);
        const auto changed = owner.accept(midi(SLATE_MIDI_USB, released, SLATE_MIDI_NOTE_ON,
            static_cast<uint16_t>((100u << 7) | 72), 3), 1000).timbres[released].selection;
        assert(changed.valid && changed.raw_key == 72);
        const auto current = kernel.admit_note(released,
            {note(changed.raw_key, rest, rest ? slide | gate_continuous : 0), 0}, block_frames);
        assert(current.status == CoreStatus::applied);
        span(kernel);
        auto& target = state(kernel, released);
        auto& tail = voice(kernel, current.handle);
        const auto held = target.pitch.increment();
        const auto history = tail.phase_history;
        const auto rendered = tail.rendered_frames;
        const auto other_history = voice(kernel, unaffected.handle).phase_history;
        const auto other_increment = state(kernel, companion).pitch.increment();
        const auto amplitude = target.envelopes[SLATE_ENVELOPE_ROLE_AMP].value;
        assert(target.pitch.remaining_frames() == 100 - block_frames && amplitude > 0);
        DirectInputTransition cleanup{};
        if (channel_change) assert(owner.set_receive_channel(released, 2, cleanup));
        else cleanup = owner.recover_port(SLATE_MIDI_USB).timbres[released];
        assert(cleanup.selection_changed && !cleanup.selection.valid);
        assert(owner.metrics(companion).has_selection);
        // Recovery and channel changes release before the next block is prepared.
        const auto result = kernel.apply_to_handle(released, current.handle, {release(rest), 0}, block_frames);
        assert(result.status == CoreStatus::applied && result.engine_status == EngineOpStatus::applied);
        assert(kernel.member_count(released) == 1 && lifecycle(&tail) == VoiceLifecycle::release_tail);
        assert(!target.pitch.gate() && target.pitch.remaining_frames() == 0);
        assert(target.pitch.increment() == held && target.pitch.target_increment() == held);
        assert(target.envelopes[SLATE_ENVELOPE_ROLE_AMP].stage == EnvelopeStage::release);
        assert(kernel.primary_handle(released).slot_incarnation == (rest ? current.handle.slot_incarnation : 0));
        // Stopped output may repeat cleanup without any preparation or rendering.
        assert(!owner.recover_port(SLATE_MIDI_USB).timbres[released].selection_changed);
        assert(kernel.apply_to_handle(released, current.handle, {release(rest), 0}, block_frames).status ==
            (rest ? CoreStatus::applied : CoreStatus::stale_physical_voice_handle));
        assert(kernel.apply_to_handle(released, first.handle, {release(), 0}, block_frames).status ==
            CoreStatus::stale_physical_voice_handle);
        assert(target.prepare_count == 2 && state(kernel, companion).prepare_count == 2);
        assert(tail.phase_history == history && tail.rendered_frames == rendered);
        assert(target.envelopes[SLATE_ENVELOPE_ROLE_AMP].value == amplitude);
        assert(target.envelopes[SLATE_ENVELOPE_ROLE_AMP].elapsed == 0);
        assert(kernel.member_count(companion) == 1 && state(kernel, companion).pitch.gate());
        assert(kernel.primary_handle(companion).slot_incarnation == unaffected.handle.slot_incarnation);
        assert(voice(kernel, unaffected.handle).phase_history == other_history);
        kernel.prepare_block(publication, block_frames, bends(owner));
        span(kernel);
        assert(target.prepare_count == 3 && state(kernel, companion).prepare_count == 3);
        assert(kernel.member_count(released) == 1 && lifecycle(&tail) == VoiceLifecycle::release_tail);
        assert(tail.rendered_frames == rendered + block_frames);
        assert(tail.phase_history == history + held * block_frames);
        for (const auto increment : target.increments) assert(increment == held);
        assert(target.envelopes[SLATE_ENVELOPE_ROLE_AMP].value > 0 &&
            target.envelopes[SLATE_ENVELOPE_ROLE_AMP].value < amplitude);
        assert(target.envelopes[SLATE_ENVELOPE_ROLE_AMP].elapsed == block_frames);
        assert(state(kernel, companion).pitch.increment() == other_increment);
        assert(voice(kernel, unaffected.handle).phase_history == other_history + other_increment * block_frames);
        assert(kernel.primary_handle(companion).slot_incarnation == unaffected.handle.slot_incarnation);
    }
}
}

SLATE_TEST(test_sub_pitch_kernel) {
    test_input_to_pitch();
    test_scale_identity_and_lifecycle();
    test_independent_controls_and_envelope_actions();
    test_cleanup_before_preparation();
}
