/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "host_test.h"
#include "sub_source_test_support.h"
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
using namespace sub_source_test;
struct Voice {
    SubSource source;
    bool released;
};
struct Timbre {
    ArticulatedPitch pitch;
    SubSourceControls controls;
    float mixer[block_frames];
    uint32_t increments[block_frames];
    uint32_t preparations;
    uint32_t fresh_bindings;
    VoiceInitializationContext last_binding;
};
struct Scratch {
    PhaseIncrementSpan pitch;
    SubSourceSpan span;
    float mixer[block_frames];
};
EngineOpStatus initialize_timbre(void* memory, const PreparedControls&, void*) {
    new (memory) Timbre{};
    return EngineOpStatus::applied;
}
EngineOpStatus reset_timbre(void* memory, void*) {
    *static_cast<Timbre*>(memory) = {};
    return EngineOpStatus::applied;
}
EngineOpStatus initialize_voice(void* memory, void* timbre_memory, const VoiceInitializationContext& identity,
    const EngineBlockContext&, void*) {
    auto& timbre = *static_cast<Timbre*>(timbre_memory);
    auto& voice = *new (memory) Voice{};
    if (!voice.source.initialize(identity, timbre.controls)) return EngineOpStatus::rejected;
    ++timbre.fresh_bindings;
    timbre.last_binding = identity;
    return EngineOpStatus::applied;
}
EngineOpStatus reset_voice(void* memory, void*, void*) {
    *static_cast<Voice*>(memory) = {};
    return EngineOpStatus::applied;
}
void set_accent(void*, bool) {}
EngineOpStatus apply(void* voice_memory, void* timbre_memory, const EngineNoteAction& action,
    const EngineBlockContext& block, void*) {
    auto& state = *static_cast<Timbre*>(timbre_memory);
    EnvelopeActionKind kind{};
    const auto result = state.pitch.apply_action(action, block, kind);
    if (result == EngineOpStatus::applied) static_cast<Voice*>(voice_memory)->released = !state.pitch.gate();
    return result;
}
EngineOpStatus prepare_block(void* memory, const PreparedControls& input, uint16_t frames, void*) {
    auto& timbre = *static_cast<Timbre*>(memory);
    auto pitch = timbre.pitch;
    auto controls = timbre.controls;
    if (pitch.prepare_block(input, frames) != EngineOpStatus::applied || !controls.prepare_block(input, frames))
        return EngineOpStatus::rejected;
    timbre.pitch = pitch;
    timbre.controls = controls;
    ++timbre.preparations;
    return EngineOpStatus::applied;
}
const float* render_timbre(void* member, void* memory, uint16_t frames,
                           const EngineBlockContext& block, void* scratch_memory) {
    auto& timbre = *static_cast<Timbre*>(memory);
    auto& scratch = *static_cast<Scratch*>(scratch_memory);
    assert(timbre.pitch.prepare_span(scratch.pitch, frames, block));
    auto& voice = *static_cast<Voice*>(member);
    assert(timbre.controls.prepare_span(scratch.pitch, frames, block, scratch.span));
    assert(voice.source.render(scratch.span, scratch.pitch, richest_row, scratch.mixer));
    for (uint16_t i = 0; i < frames; ++i) {
        timbre.mixer[block.frame_offset + i] = scratch.mixer[i];
        timbre.increments[block.frame_offset + i] = scratch.span.frame(scratch.pitch, i).increment;
    }
    return scratch.mixer;
}
VoiceLifecycle lifecycle(const void* memory) {
    return static_cast<const Voice*>(memory)->released ? VoiceLifecycle::release_tail : VoiceLifecycle::active;
}
struct SourceEngine : EngineDeclaration<EngineId::subtractive, Voice, Timbre, Scratch> {
    inline static constexpr EngineCapabilities capabilities{true, true};
    inline static constexpr EngineRuntimeOps operations{initialize_timbre, reset_timbre, initialize_voice,
        reset_voice, set_accent, apply, prepare_block, render_timbre, lifecycle, prepare_fixture_controls};
    inline static constexpr const slate_engine_parameter_layout* parameter_layout =
        &slate_engine_parameter_layouts[SLATE_ENGINE_PARAMETER_ENGINE_SUB];
};
using Registry = EngineSet<SourceEngine>;
using Kernel = BasicSynthesisKernel<Registry>;
Timbre& state(Kernel& kernel, uint8_t timbre = 0) {
    return *static_cast<Timbre*>(KernelStateProbe::timbre_state(kernel, timbre));
}
Voice& member(Kernel& kernel, PhysicalVoiceHandle handle) {
    return *static_cast<Voice*>(KernelStateProbe::voice_state(kernel, handle.slot_index));
}
void publish(Kernel& kernel, ControlPublication& publication, Fixture& a, Fixture& b) {
    for (uint8_t timbre = 0; timbre < 2; ++timbre) {
        const auto& fixture = timbre == 0 ? a : b;
        const auto result = publication.stage(timbre, *Registry::find(EngineId::subtractive),
            fixture.values, SLATE_ENGINE_PARAMETER_SUB_COUNT);
        assert(result == ControlStageStatus::staged || result == ControlStageStatus::unchanged);
    }
    kernel.prepare_block(publication, block_frames);
}
void initialize(Kernel& kernel, ControlPublication& publication, Fixture& a, Fixture& b) {
    kernel.initialize(); publication.initialize();
    for (uint8_t timbre = 0; timbre < 2; ++timbre)
        assert(kernel.request_binding(timbre, EngineId::subtractive) == CoreStatus::applied);
    publish(kernel, publication, a, b);
}
void render_span(Kernel& kernel, uint16_t offset = 0, uint16_t frames = block_frames) {
    float output[block_frames];
    render_mono_for_test(kernel, output, frames, {block_frames, offset});
}

void admission_ramp_positions() {
    for (const uint16_t admission : {uint16_t(0), uint16_t(1), uint16_t(31)}) {
        Kernel kernel;
        ControlPublication publication;
        Fixture a, b;
        a.gains(0, 0, 0, 0);
        initialize(kernel, publication, a, b);
        // A complete silent block consumes its timbre ramp without a member.
        a.gains(0, 0.5f, 0, 0.5f); a.width(1);
        publish(kernel, publication, a, b);
        render_span(kernel);
        a.gains(0, 1, 0, 1); a.width(0);
        publish(kernel, publication, a, b);
        if (admission != 0) render_span(kernel, 0, admission);
        const uint32_t prepared_before = state(kernel).preparations;
        const auto admitted = kernel.admit_note(0, {note(127), admission}, block_frames);
        assert(admitted.status == CoreStatus::applied);
        assert(member(kernel, admitted.handle).source.noise_word() == 0x6D2B79F5);
        render_span(kernel, admission, 1);
        const uint32_t increment = state(kernel).increments[admission];
        assert(increment == expected_increment(127, 1, 0, 2));
        const auto lanes = reference(0, 0, 0x6D2B79F5,
            expected_duty(expected_ramp(1, 0, admission)), 0);
        const float gain = expected_ramp(0.5f, 1, admission);
        close(state(kernel).mixer[admission], reference_mix(lanes, {0, gain, 0, gain}));
        assert(state(kernel).preparations == prepared_before && state(kernel).fresh_bindings == 1);
        assert(member(kernel, admitted.handle).source.phase_word() == increment);
        if (admission != 31) render_span(kernel, admission + 1, 31 - admission);
        publish(kernel, publication, a, b);
        render_span(kernel);
        assert(state(kernel).preparations == prepared_before + 1 && state(kernel).fresh_bindings == 1);
    }
}

void retained_binding_and_independence() {
    Kernel kernel;
    ControlPublication publication;
    Fixture a, b;
    a.gains(0, 0, 0, 1); b.gains(0, 0, 0, 1);
    initialize(kernel, publication, a, b);
    const auto first = kernel.admit_note(0, {note(60), 0}, block_frames);
    const auto second = kernel.admit_note(1, {note(72), 0}, block_frames);
    assert(first.status == CoreStatus::applied && second.status == CoreStatus::applied);
    assert(first.handle.slot_index != second.handle.slot_index);
    const auto& context = state(kernel, 1).last_binding;
    assert(member(kernel, second.handle).source.noise_word() ==
        (0x6D2B79F5u ^ static_cast<uint32_t>(context.slot_incarnation) ^
         (context.slot_index * 0x9E3779B9u) ^ context.engine_generation));
    render_span(kernel, 0, 7);
    const auto before = member(kernel, first.handle).source;
    const auto companion = member(kernel, second.handle).source;
    const auto retained = kernel.admit_note(0, {note(67), 7}, block_frames);
    assert(retained.status == CoreStatus::applied && retained.handle.slot_index == first.handle.slot_index);
    assert(retained.handle.slot_incarnation != first.handle.slot_incarnation);
    assert(unchanged(member(kernel, retained.handle).source, before));
    assert(unchanged(member(kernel, second.handle).source, companion));
    assert(state(kernel).fresh_bindings == 1);
    render_span(kernel, 7, 9);
    const auto release_history = member(kernel, retained.handle).source;
    assert(kernel.apply_to_handle(0, retained.handle, {release(), 16}, block_frames).status == CoreStatus::applied);
    assert(unchanged(member(kernel, retained.handle).source, release_history));
    render_span(kernel, 16, 16);
    uint32_t expected = release_history.noise_word();
    for (uint16_t i = 0; i < 16; ++i) expected = next_noise(expected);
    assert(member(kernel, retained.handle).source.noise_word() == expected);
    publish(kernel, publication, a, b);
    const auto tail = member(kernel, retained.handle).source;
    const auto resumed = kernel.admit_note(0, {note(69), 0}, block_frames);
    assert(resumed.status == CoreStatus::applied && state(kernel).fresh_bindings == 1);
    assert(unchanged(member(kernel, resumed.handle).source, tail));
    const auto unaffected = member(kernel, second.handle).source;
    assert(kernel.apply_to_handle(0, first.handle, {release(), 0}, block_frames).status == CoreStatus::stale_physical_voice_handle);
    assert(unchanged(member(kernel, second.handle).source, unaffected));
    render_span(kernel);
}

void pitch_pwm_segment_equivalence() {
    Kernel whole, split;
    ControlPublication wp, sp;
    Fixture wa, wb, sa, sb;
    wa.ordinary(SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_PORTAMENTO_MODE_ON);
    wa.time_frames(93); wa.width(0); wa.gains(0.25f, 1, 0.5f, 0.125f);
    sa = wa;
    initialize(whole, wp, wa, wb); initialize(split, sp, sa, sb);
    auto w = whole.admit_note(0, {note(36), 0}, block_frames);
    auto s = split.admit_note(0, {note(36), 0}, block_frames);
    assert(w.status == CoreStatus::applied && s.status == CoreStatus::applied);
    render_span(whole); render_span(split);
    wa.width(1); sa.width(1);
    publish(whole, wp, wa, wb); publish(split, sp, sa, sb);
    w = whole.admit_note(0, {note(96), 0}, block_frames);
    s = split.admit_note(0, {note(96), 0}, block_frames);
    const auto preparations = state(split).preparations;
    for (uint16_t block = 0; block < 4; ++block) {
        if (block != 0) {
            wa.width(block % 2); sa.width(block % 2);
            publish(whole, wp, wa, wb); publish(split, sp, sa, sb);
        }
        render_span(whole);
        render_span(split, 0, 1); render_span(split, 1, 6); render_span(split, 7, 24); render_span(split, 31, 1);
        assert(std::memcmp(state(whole).mixer, state(split).mixer, sizeof(state(whole).mixer)) == 0);
        assert(std::memcmp(state(whole).increments, state(split).increments, sizeof(state(whole).increments)) == 0);
        assert(unchanged(member(whole, w.handle).source, member(split, s.handle).source));
        assert(state(split).preparations == preparations + block && state(split).fresh_bindings == 1);
    }
}
}

SLATE_TEST(test_sub_source_kernel) {
    admission_ramp_positions();
    retained_binding_and_independence();
    pitch_pwm_segment_equivalence();
}
