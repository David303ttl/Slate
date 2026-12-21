/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "host_test.h"
#include "wavetable_test_banks.h"
#include "control_test_support.h"
#include "production_engines.h"
#include "shared_pitch.h"
#include <cassert>
#include <limits>
#include <new>
#if defined(SLATE_TIMING)
#include "timing_profile.h"
namespace {
uint32_t profile_counter;
}
extern "C" uint32_t slate_platform_cycles_now(void) { return ++profile_counter; }
extern "C" uint32_t slate_platform_interrupt_save(void) { return 0; }
extern "C" void slate_platform_interrupt_restore(uint32_t) {}
#endif

namespace slate {
struct KernelStateProbe {
    template<class Registry> static void slot_incarnation(BasicSynthesisKernel<Registry>& kernel,
                                                           uint8_t index, uint64_t value) {
        kernel.slots_[index].incarnation = value;
    }
    template<class Registry> static void slot_handle_valid(BasicSynthesisKernel<Registry>& kernel,
                                                            uint8_t index, bool valid) {
        kernel.slots_[index].handle_valid = valid;
    }
    template<class Registry> static bool slot_quarantined(const BasicSynthesisKernel<Registry>& kernel,
                                                           uint8_t index) {
        return kernel.slots_[index].quarantined;
    }
    template<class Registry> static void slot_quarantine(BasicSynthesisKernel<Registry>& kernel,
                                                          uint8_t index) {
        kernel.slots_[index].quarantined = true;
    }
    template<class Registry> static void engine_generation(BasicSynthesisKernel<Registry>& kernel,
                                                            uint8_t timbre, uint32_t value) {
        kernel.timbres_[timbre].generation = value;
    }
    template<class Registry> static void* voice_state(BasicSynthesisKernel<Registry>& kernel,
                                                       uint8_t slot) {
        return kernel.slots_[slot].data();
    }
    template<class Registry> static void* timbre_state(BasicSynthesisKernel<Registry>& kernel,
                                                       uint8_t timbre) {
        return kernel.timbres_[timbre].active_state();
    }
    template<class Registry> static uint8_t member_count(const BasicSynthesisKernel<Registry>& kernel,
                                                         uint8_t timbre) {
        return kernel.member_count(timbre);
    }
};
}

namespace {
constexpr float voice_level = 0.25f;
constexpr float timbre_level = 0.5f;
constexpr float retrigger_level = 0.5f;
constexpr uint16_t test_block_frames = SLATE_AUDIO_BLOCK_FRAMES;
constexpr uint16_t timed_test_block_frames = SLATE_AUDIO_BLOCK_FRAMES;
constexpr uint16_t note_on_test_offset = 4;
constexpr uint16_t note_off_test_offset = 20;
constexpr uint16_t continuity_interior_test_offset = 13;
constexpr uint16_t continuity_last_test_offset = timed_test_block_frames - 1;
constexpr float continuity_test_tolerance = 0.000001f;
struct VoiceState { uint8_t note; bool released; uint32_t source_history; float filter_history; };
struct TimbreState { uint8_t prepared; bool accent_latch; };
struct alignas(slate::maximum_engine_state_alignment_bytes) ScratchState {
    float mono[SLATE_AUDIO_BLOCK_FRAMES];
    uint8_t used;
};
// Faked engine behaviour and observations; reset_engine_fixture() restores every field.
struct FakeEngine {
    bool reject_candidate = false;
    bool reject_release = false;
    bool reject_admission = false;
    bool reject_reset = false;
    bool reject_timbre_reset = false;
    bool reject_prepare = false;
    bool reject_configured_prepare = false;
    bool retain_release_tail = false;
    uint32_t reset_voice_calls = 0;
    uint32_t reset_timbre_calls = 0;
    uint32_t initialize_voice_calls = 0;
    uint32_t reject_initialization_on_call = 0;
    uint32_t note_action_calls = 0;
    uint32_t reject_admission_on_call = 0;
    uint16_t last_action_frame_offset = 0;
    uint64_t last_prepared_control_generation = 0;
    uint16_t last_prepared_control_count = 0;
    uint8_t last_action_flags = 0;
    slate::EngineNoteAction last_semantic_action{};
    slate::EngineOpStatus semantic_action_result = slate::EngineOpStatus::applied;
    uint32_t accent_latch_calls = 0;
    uint32_t prepare_calls = 0;
    bool render_silent = false;
    slate::VoiceInitializationContext last_initialization{};
    slate::EngineBlockContext last_initialization_block{};
    slate::EngineBlockContext last_action_block{};
    slate::EngineBlockContext last_render_block{};
};
FakeEngine fake;

slate::EngineOpStatus initialize_timbre(void* state, const slate::PreparedControls&, void*) {
    if (fake.reject_candidate) return slate::EngineOpStatus::rejected;
    new (state) TimbreState{};
    return slate::EngineOpStatus::applied;
}
slate::EngineOpStatus reset_timbre(void* state, void*) {
    ++fake.reset_timbre_calls;
    if (fake.reject_timbre_reset) return slate::EngineOpStatus::rejected;
    *static_cast<TimbreState*>(state) = {};
    return slate::EngineOpStatus::applied;
}
slate::EngineOpStatus initialize_voice(void* state, void*,
    const slate::VoiceInitializationContext& identity, const slate::EngineBlockContext& block, void*) {
    ++fake.initialize_voice_calls;
    assert(identity.slot_index < slate::timbre_count && identity.slot_incarnation != 0 &&
           identity.engine_generation != 0 && block.frame_offset < block.frames);
    fake.last_initialization = identity;
    fake.last_initialization_block = block;
    if (fake.initialize_voice_calls == fake.reject_initialization_on_call)
        return slate::EngineOpStatus::rejected;
    new (state) VoiceState{};
    return slate::EngineOpStatus::applied;
}
slate::EngineOpStatus reset_voice(void* state, void*, void*) {
    ++fake.reset_voice_calls;
    if (fake.reject_reset) return slate::EngineOpStatus::rejected;
    *static_cast<VoiceState*>(state) = {};
    return slate::EngineOpStatus::applied;
}
void set_accent_latch(void* timbre, bool accented) {
    ++fake.accent_latch_calls;
    static_cast<TimbreState*>(timbre)->accent_latch = accented;
}
slate::EngineOpStatus action(void* state, void*, const slate::EngineNoteAction& event,
    const slate::EngineBlockContext& block, void*) {
    ++fake.note_action_calls;
    fake.last_action_frame_offset = block.frame_offset;
    fake.last_action_block = block;
    fake.last_action_flags = event.flags;
    if (event.kind == slate::EngineActionKind::step) {
        fake.last_semantic_action = event;
        return fake.semantic_action_result;
    }
    if (event.kind == slate::EngineActionKind::note_off) {
        if (fake.reject_release) return slate::EngineOpStatus::rejected;
        static_cast<VoiceState*>(state)->released = true;
    } else {
        if (fake.reject_admission || fake.note_action_calls == fake.reject_admission_on_call)
            return slate::EngineOpStatus::rejected;
        static_cast<VoiceState*>(state)->note = event.pitch.key;
        static_cast<VoiceState*>(state)->released = false;
    }
    return slate::EngineOpStatus::applied;
}
slate::EngineOpStatus prepare(void* state, const slate::PreparedControls& controls, uint16_t, void*) {
    ++fake.prepare_calls;
    fake.last_prepared_control_generation = controls.generation;
    fake.last_prepared_control_count = controls.value_count;
    if (fake.reject_configured_prepare && controls.value_count != 0)
        return slate::EngineOpStatus::rejected;
    if (fake.reject_prepare) return slate::EngineOpStatus::invariant_fault;
    static_cast<TimbreState*>(state)->prepared = 1;
    return slate::EngineOpStatus::applied;
}
const float* render_voice(void* voice, void* timbre, uint16_t frames,
                          const slate::EngineBlockContext& block, void* scratch) {
    fake.last_render_block = block;
    assert(static_cast<VoiceState*>(voice)->note != 0);
    assert(static_cast<TimbreState*>(timbre)->prepared == 1);
    assert(scratch != nullptr);
    if (fake.render_silent) return nullptr;
    auto& work = *static_cast<ScratchState*>(scratch);
    const float level = static_cast<VoiceState*>(voice)->note == 61 ? retrigger_level : voice_level;
    for (uint16_t frame = 0; frame < frames; ++frame) work.mono[frame] = level;
    return work.mono;
}
const float* render_timbre(void* voice, void* timbre, uint16_t frames,
                           const slate::EngineBlockContext& block, void* scratch) {
    fake.last_render_block = block;
    assert(static_cast<TimbreState*>(timbre)->prepared == 1);
    assert(voice != nullptr && scratch != nullptr);
    if (fake.render_silent) return nullptr;
    auto& work = *static_cast<ScratchState*>(scratch);
    const float level = timbre_level;
    for (uint16_t frame = 0; frame < frames; ++frame) work.mono[frame] = level;
    return work.mono;
}
slate::VoiceLifecycle lifecycle(const void* voice) {
    return static_cast<const VoiceState*>(voice)->released ?
        (fake.retain_release_tail ? slate::VoiceLifecycle::release_tail : slate::VoiceLifecycle::quiescent)
                                                          : slate::VoiceLifecycle::active;
}

constexpr slate::EngineRuntimeOps voice_ops{
    initialize_timbre, reset_timbre, initialize_voice, reset_voice, set_accent_latch, action, prepare,
    render_voice, lifecycle, prepare_fixture_controls};
constexpr slate::EngineRuntimeOps timbre_ops{
    initialize_timbre, reset_timbre, initialize_voice, reset_voice, set_accent_latch, action, prepare,
    render_timbre, lifecycle, prepare_fixture_controls};
struct VoiceEngine : slate::EngineDeclaration<slate::EngineId::subtractive, VoiceState, TimbreState, ScratchState> {
    inline static constexpr slate::EngineCapabilities capabilities{true, true};
    inline static constexpr auto operations = voice_ops;
    inline static constexpr const slate_engine_parameter_layout* parameter_layout =
        &slate_engine_parameter_layouts[SLATE_ENGINE_PARAMETER_ENGINE_SUB];
};
struct TimbreEngine : slate::EngineDeclaration<slate::EngineId::acid, VoiceState, TimbreState, ScratchState> {
    inline static constexpr slate::EngineCapabilities capabilities{true, true};
    inline static constexpr auto operations = timbre_ops;
    inline static constexpr const slate_engine_parameter_layout* parameter_layout =
        &slate_engine_parameter_layouts[SLATE_ENGINE_PARAMETER_ENGINE_ACID];
};
struct WavetableEngine : slate::EngineDeclaration<slate::EngineId::wavetable, VoiceState, TimbreState, ScratchState> {
    inline static constexpr slate::EngineCapabilities capabilities{true, true};
    inline static constexpr auto operations = timbre_ops;
    inline static constexpr const slate_engine_parameter_layout* parameter_layout =
        &slate_engine_parameter_layouts[SLATE_ENGINE_PARAMETER_ENGINE_WAVETABLE];
};
using FixtureRegistry = slate::EngineSet<VoiceEngine, TimbreEngine, WavetableEngine>;
using FixtureKernel = slate::BasicSynthesisKernel<FixtureRegistry>;

void render_timed_span(FixtureKernel& kernel, float* output,
                       uint16_t first_frame, uint16_t end_frame) {
    assert(output != nullptr && first_frame <= end_frame &&
           end_frame <= timed_test_block_frames);
    if (first_frame == end_frame) return;
    render_mono_for_test(kernel, output + first_frame,
                        static_cast<uint16_t>(end_frame - first_frame),
                        {timed_test_block_frames, first_frame});
}

void assert_continuity_value(float actual, float expected) {
    assert(actual >= expected - continuity_test_tolerance &&
           actual <= expected + continuity_test_tolerance);
}

void test_quiescent_note_off_at_action_boundary(slate::ControlPublication& controls) {
    FixtureKernel kernel{};
    kernel.initialize();
    assert(kernel.request_binding(0, slate::EngineId::subtractive) == slate::CoreStatus::applied);
    kernel.prepare_block(controls, timed_test_block_frames);

    float output[timed_test_block_frames]{};
    render_timed_span(kernel, output, 0, note_on_test_offset);

    const slate::TimedEngineNoteAction note_on{{1, slate::EngineActionKind::note_on,
        slate::StepKind::none, slate::SharedPitchService::from_key(60), 100, 0, 0},
        note_on_test_offset};
    const auto admitted = kernel.admit_note(0, note_on, timed_test_block_frames);
    assert(admitted.status == slate::CoreStatus::applied &&
           fake.last_action_frame_offset == note_on_test_offset);
    render_timed_span(kernel, output, note_on_test_offset, note_off_test_offset);

    const slate::TimedEngineNoteAction note_off{{1, slate::EngineActionKind::note_off,
        slate::StepKind::none, {}, 0, 0, 0}, note_off_test_offset};
    assert(kernel.apply_to_handle(0, admitted.handle, note_off,
                                  timed_test_block_frames).status == slate::CoreStatus::applied);
    assert(kernel.member_count(0) == 0 && fake.last_action_frame_offset == note_off_test_offset);
    render_timed_span(kernel, output, note_off_test_offset, timed_test_block_frames);

    for (uint16_t frame = 0; frame < note_on_test_offset; ++frame)
        assert(output[frame] == 0.0f);
    for (uint16_t frame = note_on_test_offset; frame < note_off_test_offset; ++frame)
        assert(output[frame] == voice_level);
    for (uint16_t frame = note_off_test_offset; frame < timed_test_block_frames; ++frame)
        assert(output[frame] == 0.0f);
}

void test_continuity_starts_at_each_action_offset(slate::ControlPublication& controls) {
    FixtureKernel kernel{};
    kernel.initialize();
    assert(kernel.request_binding(0, slate::EngineId::subtractive) == slate::CoreStatus::applied);

    auto note_on = slate::TimedEngineNoteAction{{1, slate::EngineActionKind::note_on,
        slate::StepKind::none, slate::SharedPitchService::from_key(60), 100, 0, 0}, 0};
    kernel.prepare_block(controls, timed_test_block_frames);
    const auto initial = kernel.admit_note(0, note_on, timed_test_block_frames);
    assert(initial.status == slate::CoreStatus::applied);
    float output[timed_test_block_frames]{};
    render_mono_for_test(kernel, output, timed_test_block_frames, {timed_test_block_frames, 0});

    kernel.prepare_block(controls, timed_test_block_frames);
    for (auto& sample : output) sample = {};

    note_on.action.pitch = slate::SharedPitchService::from_key(61);
    note_on.frame_offset = 0;
    assert(kernel.admit_note(0, note_on, timed_test_block_frames).status ==
           slate::CoreStatus::applied);
    assert(fake.last_action_frame_offset == 0);
    render_timed_span(kernel, output, 0, continuity_interior_test_offset);

    note_on.action.pitch = slate::SharedPitchService::from_key(60);
    note_on.frame_offset = continuity_interior_test_offset;
    assert(kernel.admit_note(0, note_on, timed_test_block_frames).status ==
           slate::CoreStatus::applied);
    assert(fake.last_action_frame_offset == continuity_interior_test_offset);
    render_timed_span(kernel, output, continuity_interior_test_offset,
                      continuity_last_test_offset);

    note_on.action.pitch = slate::SharedPitchService::from_key(61);
    note_on.frame_offset = continuity_last_test_offset;
    assert(kernel.admit_note(0, note_on, timed_test_block_frames).status ==
           slate::CoreStatus::applied);
    assert(fake.last_action_frame_offset == continuity_last_test_offset);
    render_timed_span(kernel, output, continuity_last_test_offset,
                      timed_test_block_frames);

    const float first_ramp_end = voice_level + (retrigger_level - voice_level) *
        static_cast<float>(continuity_interior_test_offset - 1) /
        static_cast<float>(slate::voice_handoff_frames - 1);
    const float second_ramp_end = first_ramp_end + (voice_level - first_ramp_end) *
        static_cast<float>(continuity_last_test_offset - continuity_interior_test_offset - 1) /
        static_cast<float>(slate::voice_handoff_frames - 1);
    assert_continuity_value(output[0], voice_level);
    assert_continuity_value(output[continuity_interior_test_offset - 1],
                            first_ramp_end);
    assert_continuity_value(output[continuity_interior_test_offset],
                            first_ramp_end);
    assert_continuity_value(output[continuity_last_test_offset - 1],
                            second_ramp_end);
    assert_continuity_value(output[continuity_last_test_offset],
                            second_ramp_end);
}

void test_silent_render_updates_handoff_endpoint(slate::ControlPublication& controls) {
    FixtureKernel kernel{};
    kernel.initialize();
    assert(kernel.request_binding(0, slate::EngineId::subtractive) == slate::CoreStatus::applied);
    kernel.prepare_block(controls, test_block_frames);
    auto note = slate::TimedEngineNoteAction{{1, slate::EngineActionKind::note_on,
        slate::StepKind::none, slate::SharedPitchService::from_key(60), 100, 0, 0}, 0};
    assert(kernel.admit_note(0, note, test_block_frames).status == slate::CoreStatus::applied);
    float output[test_block_frames]{};
    assert(render_mono_for_test(kernel, output, test_block_frames, {test_block_frames, 0}));
    assert(output[0] == voice_level);

    fake.render_silent = true;
    kernel.prepare_block(controls, test_block_frames);
    assert(!render_mono_for_test(kernel, output, test_block_frames, {test_block_frames, 0}));
    for (const float sample : output) assert(sample == 0.0f);

    fake.render_silent = false;
    kernel.prepare_block(controls, test_block_frames);
    note.action.pitch = slate::SharedPitchService::from_key(61);
    assert(kernel.admit_note(0, note, test_block_frames).status == slate::CoreStatus::applied);
    render_mono_for_test(kernel, output, test_block_frames, {test_block_frames, 0});
    assert(output[0] == 0.0f && output[test_block_frames - 1] == retrigger_level);
}

bool load_defaults(const slate::EngineRegistryEntry& engine, slate_parameter_value* values) {
    if (engine.parameter_layout == nullptr || values == nullptr) return false;
    uint32_t context = SLATE_CONTEXT_SUB_NEUTRAL;
    if (engine.id == slate::EngineId::acid) context = SLATE_CONTEXT_ACID_INITIAL;
    else if (engine.id == slate::EngineId::wavetable) context = SLATE_CONTEXT_WAVETABLE_NEUTRAL;
    for (uint16_t local = 0; local < engine.parameter_layout->count; ++local) {
        const auto* descriptor = engine.parameter_layout->parameters[local];
        uint32_t index = 0;
        while (index < SLATE_PARAMETER_COUNT && &slate_parameters[index] != descriptor) ++index;
        if (index == SLATE_PARAMETER_COUNT || !slate_parameter_default(index, context, &values[local]))
            return false;
    }
    return true;
}

slate::ControlStageStatus stage_successor(FixtureKernel& kernel,
                                          slate::ControlPublication& controls,
                                          uint8_t timbre, slate::EngineId engine_id) {
    const auto* engine = FixtureRegistry::find(engine_id);
    if (engine == nullptr) return slate::ControlStageStatus::invalid_layout;
    slate_parameter_value values[SLATE_ENGINE_PARAMETER_MAX_COUNT]{};
    if (!load_defaults(*engine, values)) return slate::ControlStageStatus::invalid_value;
    return kernel.stage_binding_successor(controls, timbre, values, engine->parameter_layout->count);
}
}

#if defined(SLATE_TEST_INVALID_ALIGNMENT)
struct alignas(32) InvalidState { uint8_t value; };
using InvalidDeclaration = slate::EngineDeclaration<slate::EngineId::subtractive, InvalidState, TimbreState>;
static_assert(sizeof(InvalidDeclaration) != 0, "invalid declaration must fail to compile");
#endif
#if defined(SLATE_TEST_MISSING_RENDER)
struct MissingRenderEngine : slate::EngineDeclaration<slate::EngineId::acid, VoiceState, TimbreState> {
    inline static constexpr slate::EngineCapabilities capabilities{true, true};
    inline static constexpr auto operations = [] {
        auto missing_renderer = timbre_ops;
        missing_renderer.render_voice_block = nullptr;
        return missing_renderer;
    }();
    inline static constexpr const slate_engine_parameter_layout* parameter_layout =
        &slate_engine_parameter_layouts[SLATE_ENGINE_PARAMETER_ENGINE_ACID];
};
using MissingRenderRegistry = slate::EngineSet<MissingRenderEngine>;
static_assert(sizeof(MissingRenderRegistry) != 0, "missing member renderer must fail to compile");
#endif
#if defined(SLATE_TEST_INVALID_LAYOUT)
struct InvalidLayoutEngine : TimbreEngine {
    inline static constexpr const slate_engine_parameter_layout* parameter_layout =
        &slate_engine_parameter_layouts[SLATE_ENGINE_PARAMETER_ENGINE_SUB];
};
using InvalidLayoutRegistry = slate::EngineSet<InvalidLayoutEngine>;
static_assert(sizeof(InvalidLayoutRegistry) != 0, "engine layout mismatch must fail to compile");
#endif

namespace {
void reset_engine_fixture() { fake = FakeEngine{}; }
const bool engine_fixture_setup = slate::test::set_host_test_setup(reset_engine_fixture);
struct KernelFixture {
    FixtureKernel kernel{};
    slate::ControlPublication controls{};
    const slate::EngineRegistryEntry* initial_engine = FixtureRegistry::find(slate::EngineId::subtractive);
    slate_parameter_value initial_values[SLATE_ENGINE_PARAMETER_MAX_COUNT]{};
    const std::array<slate::EngineId, slate::timbre_count> initial_bindings = {
        slate::EngineId::subtractive, slate::EngineId::acid};
    const std::array<slate::EngineId, slate::timbre_count> no_pending_bindings = {
        slate::EngineId::unbound, slate::EngineId::unbound};
    float output[test_block_frames]{};
    const slate::TimedEngineNoteAction voice_note{{1, slate::EngineActionKind::note_on,
        slate::StepKind::none, slate::SharedPitchService::from_key(60), 100, 0, 0}, 0};
    const slate::TimedEngineNoteAction timbre_note{{1, slate::EngineActionKind::note_on,
        slate::StepKind::none, slate::SharedPitchService::from_key(64), 100, 0, 0}, 0};
    const slate::TimedEngineNoteAction note_off{{1, slate::EngineActionKind::note_off,
        slate::StepKind::none, {}, 0, 0, 0}, 0};
    static constexpr uint8_t semantic_note_flags =
        slate::accent | slate::slide | slate::gate_continuous | slate::pitch_latch_strobe;
    const slate::TimedEngineNoteAction acid_note{{1, slate::EngineActionKind::step,
        slate::StepKind::note, slate::SharedPitchService::from_key(64), 100,
        semantic_note_flags, 0}, 1};
    const slate::TimedEngineNoteAction acid_rest{{1, slate::EngineActionKind::step,
        slate::StepKind::rest, {}, 0, 0, 0}, 2};
    const slate::TimedEngineNoteAction acid_tie{{1, slate::EngineActionKind::step,
        slate::StepKind::tie, {}, 0, slate::gate_continuous, 0}, 3};
    const slate::TimedEngineNoteAction next_note{{1, slate::EngineActionKind::note_on,
        slate::StepKind::none, slate::SharedPitchService::from_key(61), 100, 0, 0}, 0};
    const slate::TimedEngineNoteAction next_off{{1, slate::EngineActionKind::note_off,
        slate::StepKind::none, {}, 0, 0, 0}, 0};
    KernelFixture() {
        reset_engine_fixture();
        kernel.initialize();
        assert(kernel.bound_generation(0) == 0);
        assert(kernel.bound_generation(slate::timbre_count) == 0);
        assert(kernel.member_count(0) == 0);
        assert(kernel.member_count(slate::timbre_count) == 0);
        assert(kernel.request_binding(0, slate::EngineId::unbound) == slate::CoreStatus::engine_unavailable);
        assert(kernel.request_binding(0, static_cast<slate::EngineId>(99)) == slate::CoreStatus::engine_unavailable);
        assert(kernel.request_binding(slate::timbre_count, slate::EngineId::subtractive) == slate::CoreStatus::invalid_timbre);
        assert(kernel.request_binding(0, slate::EngineId::subtractive) == slate::CoreStatus::applied);
        assert(kernel.request_binding(1, slate::EngineId::acid) == slate::CoreStatus::applied);
        assert(kernel.bound_generation(0) == 1 && kernel.bound_generation(1) == 1);
        assert(kernel.member_count(0) == 0);
        controls.initialize();
        assert(initial_engine != nullptr && load_defaults(*initial_engine, initial_values));
        assert(controls.stage(0, *initial_engine, initial_values, initial_engine->parameter_layout->count) ==
               slate::ControlStageStatus::staged);
        const auto* staged_initial = controls.pending(0);
        assert(staged_initial != nullptr && staged_initial->modulation.route_count == 0 &&
               staged_initial->modulation.compatible_with(slate::EngineId::subtractive,
                                                            initial_engine->parameter_layout) &&
               !staged_initial->binding_successor);
        kernel.prepare_block(controls, test_block_frames);
        assert(controls.active(0)->generation == 1 && controls.pending(0) == nullptr);
    }
};
void test_mute_keeps_both_engine_timelines_and_buses() {
    KernelFixture fixture;
    auto& kernel = fixture.kernel;
    auto& controls = fixture.controls;
    auto a_note = fixture.voice_note;
    auto b_note = fixture.timbre_note;
    assert(kernel.admit_note(0, a_note, test_block_frames).status == slate::CoreStatus::applied);
    assert(kernel.admit_note(1, b_note, test_block_frames).status == slate::CoreStatus::applied);
    float output_a[test_block_frames]{};
    float output_b[test_block_frames]{};

    assert(kernel.render_block(output_a, output_b, test_block_frames, {test_block_frames, 0}));
    assert(output_a[0] == voice_level && output_b[0] == timbre_level);

    const uint32_t actions_before_mute = fake.note_action_calls;
    assert(kernel.set_timbre_muted(0, true));
    kernel.prepare_block(controls, test_block_frames);
    assert(kernel.render_block(output_a, output_b, test_block_frames, {test_block_frames, 0}));
    assert(output_a[0] > 0.0f && output_a[test_block_frames - 1] == 0.0f);
    for (uint16_t frame = 0; frame < test_block_frames; ++frame)
        assert(output_b[frame] == timbre_level);
    assert(kernel.member_count(0) == slate::monophonic_member_count &&
           kernel.member_count(1) == slate::monophonic_member_count &&
           fake.note_action_calls == actions_before_mute);

    kernel.prepare_block(controls, test_block_frames);
    assert(kernel.render_block(output_a, output_b, test_block_frames, {test_block_frames, 0}));
    for (uint16_t frame = 0; frame < test_block_frames; ++frame) {
        assert(output_a[frame] == 0.0f);
        assert(output_b[frame] == timbre_level);
    }

    a_note.action.pitch = slate::SharedPitchService::from_key(61);
    assert(kernel.admit_note(0, a_note, test_block_frames).status == slate::CoreStatus::applied);
    kernel.prepare_block(controls, test_block_frames);
    assert(kernel.render_block(output_a, output_b, test_block_frames, {test_block_frames, 0}));
    for (uint16_t frame = 0; frame < test_block_frames; ++frame) assert(output_a[frame] == 0.0f);

    assert(kernel.set_timbre_muted(0, false));
    kernel.prepare_block(controls, test_block_frames);
    assert(kernel.render_block(output_a, output_b, test_block_frames, {test_block_frames, 0}));
    assert(output_a[0] > 0.0f && output_a[0] < retrigger_level);
    assert(output_a[test_block_frames - 1] == retrigger_level);
    assert(kernel.member_count(0) == slate::monophonic_member_count &&
           kernel.member_count(1) == slate::monophonic_member_count &&
           fake.note_action_calls == actions_before_mute + 1u);
}

void test_mute_uses_the_shared_path_for_every_engine() {
    const slate::EngineId engines[] = {
        slate::EngineId::subtractive, slate::EngineId::acid, slate::EngineId::wavetable};
    for (const auto engine_id : engines) {
        reset_engine_fixture();
        FixtureKernel kernel{};
        kernel.initialize();
        const auto* engine = FixtureRegistry::find(engine_id);
        assert(engine != nullptr && kernel.request_binding(0, engine_id) == slate::CoreStatus::applied);
        slate::ControlPublication controls{};
        controls.initialize();
        slate_parameter_value values[SLATE_ENGINE_PARAMETER_MAX_COUNT]{};
        assert(load_defaults(*engine, values));
        assert(controls.stage(0, *engine, values, engine->parameter_layout->count, nullptr, nullptr, 0,
                              &slate::test::default_wavetable_set()) ==
               slate::ControlStageStatus::staged);
        kernel.prepare_block(controls, test_block_frames);

        const slate::TimedEngineNoteAction note{{1, slate::EngineActionKind::note_on,
            slate::StepKind::none, slate::SharedPitchService::from_key(60), 100, 0, 0}, 0};
        assert(kernel.admit_note(0, note, test_block_frames).status == slate::CoreStatus::applied);
        float output_a[test_block_frames]{};
        float output_b[test_block_frames]{};
        assert(kernel.render_block(output_a, output_b, test_block_frames, {test_block_frames, 0}));
        assert(output_a[0] > 0.0f && output_b[0] == 0.0f);

        assert(kernel.set_timbre_muted(0, true));
        kernel.prepare_block(controls, test_block_frames);
        assert(kernel.render_block(output_a, output_b, test_block_frames, {test_block_frames, 0}));
        assert(output_a[0] > 0.0f && output_a[test_block_frames - 1] == 0.0f);
        assert(kernel.member_count(0) == slate::monophonic_member_count);
        kernel.prepare_block(controls, test_block_frames);
        assert(kernel.render_block(output_a, output_b, test_block_frames, {test_block_frames, 0}));
        for (const float sample : output_a) assert(sample == 0.0f);
        assert(kernel.member_count(0) == slate::monophonic_member_count);
    }
}


SLATE_TEST(test_initial_binding_and_render) {
    KernelFixture fixture;
    fixture.kernel.prepare_block(fixture.controls, test_block_frames);
    float idle_output[test_block_frames]{};
    assert(!render_mono_for_test(fixture.kernel, idle_output, test_block_frames, {test_block_frames, 0}));
    for (const auto sample : idle_output) assert(sample == 0.0f);
    test_quiescent_note_off_at_action_boundary(fixture.controls);
    test_continuity_starts_at_each_action_offset(fixture.controls);
    test_silent_render_updates_handoff_endpoint(fixture.controls);
    test_mute_keeps_both_engine_timelines_and_buses();
    test_mute_uses_the_shared_path_for_every_engine();
    FixtureKernel semantic_kernel{};
    semantic_kernel.initialize();
    assert(semantic_kernel.request_binding(0, slate::EngineId::acid) == slate::CoreStatus::applied);
    const auto semantic_admission = semantic_kernel.admit_note(0, fixture.timbre_note, test_block_frames);
    assert(semantic_admission.status == slate::CoreStatus::applied &&
           semantic_kernel.member_count(0) == slate::monophonic_member_count);
    const uint32_t semantic_voice_initializations = fake.initialize_voice_calls;
    const auto ordinary_action_count = fake.note_action_calls;
    assert(semantic_kernel.apply_to_handle(0, semantic_admission.handle,
        fixture.timbre_note, test_block_frames).status == slate::CoreStatus::invalid_action);
    assert(fake.note_action_calls == ordinary_action_count &&
           semantic_kernel.member_count(0) == slate::monophonic_member_count);
    assert(semantic_kernel.apply_to_handle(0, semantic_admission.handle,
        fixture.acid_note, test_block_frames).status == slate::CoreStatus::applied);
    assert(fake.last_semantic_action.kind == slate::EngineActionKind::step &&
           fake.last_semantic_action.step_kind == slate::StepKind::note &&
           fake.last_semantic_action.pitch.key == 64 && fake.last_semantic_action.velocity.raw() == 100 &&
           fake.last_semantic_action.flags == fixture.semantic_note_flags &&
           semantic_kernel.primary_handle(0).slot_incarnation ==
               semantic_admission.handle.slot_incarnation);
    assert(semantic_kernel.apply_to_handle(0, semantic_admission.handle,
        fixture.acid_rest, test_block_frames).status == slate::CoreStatus::applied);
    assert(fake.last_semantic_action.step_kind == slate::StepKind::rest &&
           fake.last_semantic_action.pitch.reference_hz == 0.0f);
    assert(semantic_kernel.apply_to_handle(0, semantic_admission.handle,
        fixture.acid_tie, test_block_frames).status == slate::CoreStatus::applied);
    assert(fake.last_semantic_action.step_kind == slate::StepKind::tie &&
           fake.last_semantic_action.flags == slate::gate_continuous &&
           fake.initialize_voice_calls == semantic_voice_initializations &&
           semantic_kernel.member_count(0) == slate::monophonic_member_count);
    fake.semantic_action_result = slate::EngineOpStatus::unsupported;
    const auto unsupported_semantic = semantic_kernel.apply_to_handle(
        0, semantic_admission.handle, fixture.acid_tie, test_block_frames);
    fake.semantic_action_result = slate::EngineOpStatus::applied;
    assert(unsupported_semantic.status == slate::CoreStatus::forced_cleanup &&
           unsupported_semantic.engine_status == slate::EngineOpStatus::unsupported &&
           semantic_kernel.member_count(0) == 0 &&
           semantic_kernel.apply_to_handle(0, semantic_admission.handle,
               fixture.acid_tie, test_block_frames).status == slate::CoreStatus::stale_physical_voice_handle);
    auto outside_block = fixture.voice_note;
    outside_block.frame_offset = test_block_frames;
    for (const auto timbre : {uint8_t{0}, uint8_t{slate::timbre_count}}) {
        const auto expected = timbre == 0 ? slate::CoreStatus::invalid_action : slate::CoreStatus::invalid_timbre;
        assert(fixture.kernel.admit_note(timbre, outside_block, test_block_frames).status == expected);
        assert(fixture.kernel.apply_to_handle(timbre, {}, outside_block, test_block_frames).status == expected);
    }
    assert(fixture.kernel.admit_note(0, fixture.voice_note, 0).status == slate::CoreStatus::invalid_action);
    assert(fixture.kernel.admit_note(0, fixture.voice_note, SLATE_AUDIO_BLOCK_FRAMES + 1).status ==
           slate::CoreStatus::invalid_action);
    auto mismatched_pitch = fixture.voice_note;
    mismatched_pitch.action.pitch.key_norm = 0.0f;
    const uint32_t calls_before_bad_pitch = fake.note_action_calls;
    assert(fixture.kernel.admit_note(0, mismatched_pitch, test_block_frames).status ==
           slate::CoreStatus::invalid_action);
    assert(fake.note_action_calls == calls_before_bad_pitch && fixture.kernel.member_count(0) == 0);
    const auto voice_result = fixture.kernel.admit_note(0, fixture.voice_note, test_block_frames);
    assert(voice_result.status == slate::CoreStatus::applied);
    assert(fixture.kernel.member_count(0) == 1);
    auto pitched_note_off = fixture.note_off;
    pitched_note_off.action.pitch = slate::SharedPitchService::from_key(60);
    const uint32_t calls_before_bad_release = fake.note_action_calls;
    assert(fixture.kernel.apply_to_handle(0, voice_result.handle, pitched_note_off,
                                  test_block_frames).status == slate::CoreStatus::invalid_action);
    assert(fake.note_action_calls == calls_before_bad_release && fixture.kernel.member_count(0) == 1);
    assert(fixture.kernel.apply_to_handle(0, voice_result.handle, fixture.note_off,
                                  SLATE_AUDIO_BLOCK_FRAMES + 1).status ==
           slate::CoreStatus::invalid_action);
    assert(fixture.kernel.admit_note(1, fixture.timbre_note, test_block_frames).status == slate::CoreStatus::applied);
    assert(fixture.kernel.admit_note(0, fixture.note_off, test_block_frames).status == slate::CoreStatus::invalid_action);
    assert(fixture.kernel.apply_to_handle(0, voice_result.handle, fixture.voice_note, test_block_frames).status ==
           slate::CoreStatus::invalid_action);
    const uint32_t calls_before_sub_semantics = fake.note_action_calls;
    assert(fixture.kernel.apply_to_handle(0, voice_result.handle, fixture.acid_tie, test_block_frames).status ==
           slate::CoreStatus::applied);
    assert(fake.note_action_calls == calls_before_sub_semantics + fixture.kernel.member_count(0) &&
           fake.last_semantic_action.step_kind == slate::StepKind::tie);
    FixtureKernel wavetable_semantic_kernel{};
    wavetable_semantic_kernel.initialize();
    assert(wavetable_semantic_kernel.request_binding(0, slate::EngineId::wavetable) ==
           slate::CoreStatus::applied);
    const auto wavetable_semantic_voice = wavetable_semantic_kernel.admit_note(
        0, fixture.voice_note, test_block_frames);
    assert(wavetable_semantic_voice.status == slate::CoreStatus::applied);
    const uint32_t calls_before_wavetable_semantics = fake.note_action_calls;
    assert(wavetable_semantic_kernel.apply_to_handle(0, wavetable_semantic_voice.handle,
        fixture.acid_tie, test_block_frames).status == slate::CoreStatus::applied);
    assert(fake.note_action_calls == calls_before_wavetable_semantics +
           wavetable_semantic_kernel.member_count(0) &&
           fake.last_semantic_action.step_kind == slate::StepKind::tie);
    render_mono_for_test(fixture.kernel, fixture.output, test_block_frames, {test_block_frames, 0});
    for (const auto& sample : fixture.output) {
        assert(sample == voice_level + timbre_level);
    }
    fake.reject_candidate = true;
    assert(fixture.kernel.request_binding(0, slate::EngineId::wavetable) ==
           slate::CoreStatus::applied);
    assert(stage_successor(fixture.kernel, fixture.controls, 0, slate::EngineId::wavetable) ==
           slate::ControlStageStatus::staged);
    assert(fixture.kernel.apply_to_handle(0, voice_result.handle, fixture.note_off, test_block_frames).status == slate::CoreStatus::applied);
    assert(fixture.kernel.apply_to_handle(0, voice_result.handle, fixture.note_off, test_block_frames).status ==
           slate::CoreStatus::stale_physical_voice_handle);
    assert(fixture.kernel.begin_binding_transition(0, true, fixture.controls) ==
           slate::CoreStatus::engine_initialization_failed);
    assert(fixture.kernel.bound_engine(0) == slate::EngineId::subtractive);
    assert(!fixture.kernel.binding_transition_pending(0) && fixture.controls.pending(0) == nullptr);
    fake.reject_candidate = false;
    fake.reject_release = true;
    const auto second_voice = fixture.kernel.admit_note(0, fixture.voice_note, test_block_frames);
    assert(second_voice.status == slate::CoreStatus::applied);
    assert(fixture.kernel.apply_to_handle(0, second_voice.handle, fixture.note_off, test_block_frames).status ==
           slate::CoreStatus::forced_cleanup);
    fake.reject_release = false;
    assert(fixture.kernel.request_binding(0, slate::EngineId::wavetable) == slate::CoreStatus::applied);
    FixtureKernel other{};
    other.initialize();
    assert(other.request_binding(0, slate::EngineId::wavetable) == slate::CoreStatus::applied);
    const auto wavetable_note = other.admit_note(0, fixture.voice_note, test_block_frames);
    assert(wavetable_note.status == slate::CoreStatus::applied);
    assert(wavetable_note.handle.engine_id == slate::EngineId::wavetable);
    assert(other.apply_to_handle(0, wavetable_note.handle, fixture.note_off, test_block_frames).status ==
           slate::CoreStatus::applied);
    assert(other.request_binding(1, slate::EngineId::wavetable) ==
           slate::CoreStatus::incompatible_engine_voice_state);
    assert(other.bound_engine(1) == slate::EngineId::unbound);
}

SLATE_TEST(test_initialization_identity_and_block_position) {
    KernelFixture fixture;
    const uint16_t offsets[] = {0, 1, 31};
    const slate::EngineId engines[] = {slate::EngineId::subtractive, slate::EngineId::acid};
    for (const auto engine : engines) {
        for (const auto offset : offsets) {
            FixtureKernel kernel{};
            kernel.initialize();
            assert(kernel.request_binding(0, engine) == slate::CoreStatus::applied);
            kernel.prepare_block(fixture.controls, timed_test_block_frames);
            auto timed = fixture.voice_note;
            timed.frame_offset = offset;
            const uint32_t preparations = fake.prepare_calls;
            const uint32_t actions = fake.note_action_calls;
            const auto admitted = kernel.admit_note(0, timed, timed_test_block_frames);
            assert(admitted.status == slate::CoreStatus::applied);
            assert(fake.last_initialization.slot_index == admitted.handle.slot_index &&
                   fake.last_initialization.slot_incarnation == admitted.handle.slot_incarnation &&
                   fake.last_initialization.engine_generation == admitted.handle.engine_generation);
            assert(fake.last_initialization_block.frames == timed_test_block_frames &&
                   fake.last_initialization_block.frame_offset == offset &&
                   fake.last_action_block.frames == timed_test_block_frames &&
                   fake.last_action_block.frame_offset == offset);
            float output[timed_test_block_frames]{};
            render_timed_span(kernel, output, offset, static_cast<uint16_t>(offset + 1));
            assert(fake.last_render_block.frames == timed_test_block_frames &&
                   fake.last_render_block.frame_offset == offset);
            render_timed_span(kernel, output, static_cast<uint16_t>(offset + 1),
                               timed_test_block_frames);
            assert(fake.last_render_block.frame_offset == (offset + 1 < timed_test_block_frames
                ? offset + 1 : offset));
            assert(fake.prepare_calls == preparations && fake.note_action_calls == actions + 1);
        }
    }

    FixtureKernel kernel{};
    kernel.initialize();
    assert(kernel.request_binding(0, slate::EngineId::subtractive) == slate::CoreStatus::applied);
    assert(kernel.request_binding(1, slate::EngineId::acid) == slate::CoreStatus::applied);
    const auto companion = kernel.admit_note(1, fixture.timbre_note, test_block_frames);
    assert(companion.status == slate::CoreStatus::applied);
    auto& companion_state = *static_cast<VoiceState*>(
        slate::KernelStateProbe::voice_state(kernel, companion.handle.slot_index));
    companion_state.source_history = 0xAABBCCDD;
    const uint32_t resets = fake.reset_voice_calls;
    fake.reject_initialization_on_call = fake.initialize_voice_calls + 1;
    const auto rejected = kernel.admit_note(0, fixture.voice_note, test_block_frames);
    assert(rejected.status == slate::CoreStatus::engine_initialization_failed &&
           rejected.handle.slot_incarnation == 0 && kernel.primary_handle(0).slot_incarnation == 0);
    assert(fake.reset_voice_calls == resets && kernel.member_count(0) == 0 &&
           companion_state.source_history == 0xAABBCCDD &&
           kernel.primary_handle(1).slot_incarnation == companion.handle.slot_incarnation);
    const auto prospective = fake.last_initialization;
    fake.reject_initialization_on_call = 0;
    const auto admitted = kernel.admit_note(0, fixture.voice_note, test_block_frames);
    assert(admitted.status == slate::CoreStatus::applied &&
           admitted.handle.slot_index == prospective.slot_index &&
           admitted.handle.slot_incarnation == prospective.slot_incarnation);

    const uint32_t initializations = fake.initialize_voice_calls;
    auto invalid = fixture.voice_note;
    invalid.action.engine_generation = 0;
    assert(kernel.admit_note(0, invalid, test_block_frames).status == slate::CoreStatus::invalid_action);
    slate::KernelStateProbe::engine_generation(kernel, 0, 0);
    assert(kernel.admit_note(0, fixture.voice_note, test_block_frames).status ==
           slate::CoreStatus::stale_engine_generation);
    assert(fake.initialize_voice_calls == initializations);
}

SLATE_TEST(test_consumed_note_accent) {
    KernelFixture fixture;
    const auto companion = fixture.kernel.admit_note(1, fixture.timbre_note, test_block_frames);
    assert(companion.status == slate::CoreStatus::applied);
    fake.accent_latch_calls = 0;
    for (uint8_t slot = 0; slot < slate::timbre_count; ++slot)
        if (slot != companion.handle.slot_index) slate::KernelStateProbe::slot_quarantine(fixture.kernel, slot);
    auto& timbre = *static_cast<TimbreState*>(slate::KernelStateProbe::timbre_state(fixture.kernel, 0));
    assert(!timbre.accent_latch);
    auto note = fixture.acid_note;
    const uint32_t initializations = fake.initialize_voice_calls;
    const uint32_t actions = fake.note_action_calls;
    assert(fixture.kernel.admit_note(0, note, test_block_frames).status ==
           slate::CoreStatus::quarantined);
    assert(timbre.accent_latch && fake.accent_latch_calls == 1 &&
           fake.initialize_voice_calls == initializations && fake.note_action_calls == actions);
    note.action.flags = 0;
    assert(fixture.kernel.admit_note(0, note, test_block_frames).status ==
           slate::CoreStatus::quarantined);
    assert(!timbre.accent_latch && fake.accent_latch_calls == 2 &&
           fixture.kernel.primary_handle(1).slot_incarnation == companion.handle.slot_incarnation);
    note.action.engine_generation = 0;
    assert(fixture.kernel.admit_note(0, note, test_block_frames).status == slate::CoreStatus::invalid_action);
    assert(fixture.kernel.admit_note(0, fixture.acid_tie, test_block_frames).status == slate::CoreStatus::invalid_action);
    assert(fixture.kernel.admit_note(0, fixture.acid_rest, test_block_frames).status == slate::CoreStatus::invalid_action);
    assert(!timbre.accent_latch && fake.accent_latch_calls == 2);

    auto& companion_timbre = *static_cast<TimbreState*>(slate::KernelStateProbe::timbre_state(fixture.kernel, 1));
    assert(fixture.kernel.apply_to_handle(1, companion.handle, fixture.acid_note,
                                          test_block_frames).status == slate::CoreStatus::applied);
    assert(companion_timbre.accent_latch && fake.accent_latch_calls == 3);
    assert(fixture.kernel.apply_to_handle(1, companion.handle, fixture.acid_tie,
                                          test_block_frames).status == slate::CoreStatus::applied);
    assert(fixture.kernel.apply_to_handle(1, companion.handle, fixture.acid_rest,
                                          test_block_frames).status == slate::CoreStatus::applied);
    assert(companion_timbre.accent_latch && fake.accent_latch_calls == 3);
    const auto successor = fixture.kernel.admit_note(1, fixture.timbre_note, test_block_frames);
    assert(successor.status == slate::CoreStatus::applied);
    assert(!companion_timbre.accent_latch && fake.accent_latch_calls == 4);
    note.action.engine_generation = 1;
    note.action.flags = slate::accent;
    assert(fixture.kernel.apply_to_handle(1, companion.handle, note, test_block_frames).status ==
           slate::CoreStatus::stale_physical_voice_handle);
    assert(!companion_timbre.accent_latch && fake.accent_latch_calls == 4);

    FixtureKernel rejected{};
    rejected.initialize();
    assert(rejected.request_binding(0, slate::EngineId::subtractive) == slate::CoreStatus::applied);
    fake.semantic_action_result = slate::EngineOpStatus::rejected;
    const auto failure = rejected.admit_note(0, fixture.acid_note, test_block_frames);
    fake.semantic_action_result = slate::EngineOpStatus::applied;
    const auto& rejected_timbre = *static_cast<TimbreState*>(slate::KernelStateProbe::timbre_state(rejected, 0));
    assert(failure.status == slate::CoreStatus::engine_initialization_failed &&
           failure.handle.slot_incarnation == 0 && rejected.member_count(0) == 0 &&
           rejected_timbre.accent_latch);
    assert(rejected.request_binding(0, slate::EngineId::acid) == slate::CoreStatus::applied);
    assert(stage_successor(rejected, fixture.controls, 0, slate::EngineId::acid) ==
           slate::ControlStageStatus::staged);
    assert(rejected.begin_binding_transition(0, true, fixture.controls) == slate::CoreStatus::applied);
    assert(rejected.finish_binding_transition(0, fixture.controls) == slate::CoreStatus::applied);
    const auto& reset_timbre_state = *static_cast<TimbreState*>(slate::KernelStateProbe::timbre_state(rejected, 0));
    assert(!rejected_timbre.accent_latch && !reset_timbre_state.accent_latch);
}

SLATE_TEST(test_native_acid_note_requires_nominal_velocity) {
    KernelFixture fixture;
    auto native_note = fixture.acid_note;
    native_note.frame_offset = 0;
    native_note.action.velocity = slate::NoteVelocity(99);
    assert(fixture.kernel.admit_note(0, native_note, test_block_frames).status ==
           slate::CoreStatus::invalid_action);
    native_note.action.velocity = slate::NoteVelocity(101);
    assert(fixture.kernel.admit_note(0, native_note, test_block_frames).status ==
           slate::CoreStatus::invalid_action);
    assert(fixture.kernel.member_count(0) == 0);

    native_note.action.velocity = slate::NoteVelocity(slate::nominal_step_velocity);
    assert(fixture.kernel.admit_note(0, native_note, test_block_frames).status ==
           slate::CoreStatus::applied);

    auto ordinary_note = fixture.timbre_note;
    ordinary_note.action.velocity = slate::NoteVelocity(99);
    assert(fixture.kernel.admit_note(1, ordinary_note, test_block_frames).status ==
           slate::CoreStatus::applied);
}

SLATE_TEST(test_empty_registry_block_context) {
    KernelFixture fixture;
    slate::BasicSynthesisKernel<slate::EngineSet<>> kernel{};
    kernel.initialize();
    assert(kernel.request_binding(0, slate::EngineId::subtractive) == slate::CoreStatus::engine_unavailable);
    kernel.prepare_block(fixture.controls, test_block_frames);
    for (auto& sample : fixture.output) sample = 1.0f;
    render_mono_for_test(kernel, fixture.output, test_block_frames, {test_block_frames, 0});
    for (const auto sample : fixture.output) assert(sample == 0.0f);
    const auto admission = kernel.admit_note(0, fixture.voice_note, test_block_frames);
    assert(admission.status == slate::CoreStatus::engine_unavailable && admission.handle.slot_incarnation == 0);
}

SLATE_TEST(test_monophonic_retrigger) {
    KernelFixture fixture;
    FixtureKernel retrigger{};
    retrigger.initialize();
    assert(retrigger.request_binding(0, slate::EngineId::subtractive) == slate::CoreStatus::applied);
    retrigger.prepare_block(fixture.controls, test_block_frames);
    const auto first = retrigger.admit_note(0, fixture.voice_note, test_block_frames);
    assert(first.status == slate::CoreStatus::applied);
    auto& retained = *static_cast<VoiceState*>(
        slate::KernelStateProbe::voice_state(retrigger, first.handle.slot_index));
    retained.source_history = 0x12345678;
    retained.filter_history = 0.75f;
    uint32_t fresh_initializations = fake.initialize_voice_calls;
    render_mono_for_test(retrigger, fixture.output, test_block_frames, {test_block_frames, 0});
    assert(fixture.output[0] == voice_level && fixture.output[test_block_frames - 1] == voice_level);
    const auto next = retrigger.admit_note(0, fixture.next_note, test_block_frames);
    assert(next.status == slate::CoreStatus::applied);
    assert(next.retired_handle.slot_incarnation == first.handle.slot_incarnation);
    assert(next.handle.slot_index == first.handle.slot_index &&
           next.handle.slot_incarnation > first.handle.slot_incarnation);
    assert(fake.initialize_voice_calls == fresh_initializations &&
           retained.source_history == 0x12345678 && retained.filter_history == 0.75f);
    assert(retrigger.apply_to_handle(0, first.handle, fixture.note_off, test_block_frames).status ==
           slate::CoreStatus::stale_physical_voice_handle);
    assert(!retained.released && retained.source_history == 0x12345678 &&
           retained.filter_history == 0.75f);
    for (uint16_t block = 0; block < slate::voice_handoff_frames / test_block_frames; ++block) {
        retrigger.prepare_block(fixture.controls, test_block_frames);
        render_mono_for_test(retrigger, fixture.output, test_block_frames, {test_block_frames, 0});
        if (block == 0) assert(fixture.output[0] == voice_level);
    }
    assert(fixture.output[test_block_frames - 1] == retrigger_level);

    FixtureKernel failed_mono_revoice{};
    failed_mono_revoice.initialize();
    assert(failed_mono_revoice.request_binding(0, slate::EngineId::subtractive) ==
           slate::CoreStatus::applied);
    const auto prior_mono_voice = failed_mono_revoice.admit_note(0, fixture.voice_note, test_block_frames);
    assert(prior_mono_voice.status == slate::CoreStatus::applied);
    fake.reject_admission_on_call = fake.note_action_calls + 1;
    const auto rejected_mono_revoice = failed_mono_revoice.admit_note(
        0, fixture.next_note, test_block_frames);
    fake.reject_admission_on_call = 0;
    assert(rejected_mono_revoice.status == slate::CoreStatus::engine_initialization_failed &&
           rejected_mono_revoice.handle.slot_incarnation == 0 &&
           rejected_mono_revoice.retired_handle.slot_incarnation != 0);
    const auto retired_mono_handle = rejected_mono_revoice.retired_handle;
    assert(retired_mono_handle.slot_incarnation == prior_mono_voice.handle.slot_incarnation &&
           retired_mono_handle.engine_generation == prior_mono_voice.handle.engine_generation &&
           retired_mono_handle.slot_index == prior_mono_voice.handle.slot_index &&
           retired_mono_handle.timbre_id == prior_mono_voice.handle.timbre_id &&
           retired_mono_handle.engine_id == prior_mono_voice.handle.engine_id);
    assert(failed_mono_revoice.apply_to_handle(0, prior_mono_voice.handle, fixture.note_off,
                                               test_block_frames).status ==
           slate::CoreStatus::stale_physical_voice_handle);
    const auto fallback_mono_voice = failed_mono_revoice.admit_note(
        0, fixture.voice_note, test_block_frames);
    assert(fallback_mono_voice.status == slate::CoreStatus::applied &&
           fallback_mono_voice.handle.slot_index == prior_mono_voice.handle.slot_index &&
           fallback_mono_voice.handle.slot_incarnation > prior_mono_voice.handle.slot_incarnation);

    fresh_initializations = fake.initialize_voice_calls;
    fake.retain_release_tail = true;
    assert(retrigger.apply_to_handle(0, next.handle, fixture.next_off, test_block_frames).status ==
           slate::CoreStatus::applied);
    const auto tail_reuse = retrigger.admit_note(0, fixture.voice_note, test_block_frames);
    assert(tail_reuse.status == slate::CoreStatus::applied &&
           tail_reuse.retired_handle.slot_incarnation == 0 &&
           tail_reuse.handle.slot_index == next.handle.slot_index &&
           tail_reuse.handle.slot_incarnation > next.handle.slot_incarnation);
    assert(fake.initialize_voice_calls == fresh_initializations &&
           retained.source_history == 0x12345678 && retained.filter_history == 0.75f);
    assert(retrigger.apply_to_handle(0, next.handle, fixture.next_off, test_block_frames).status ==
           slate::CoreStatus::stale_physical_voice_handle);
    for (uint16_t block = 0; block < slate::voice_handoff_frames / test_block_frames; ++block) {
        retrigger.prepare_block(fixture.controls, test_block_frames);
        render_mono_for_test(retrigger, fixture.output, test_block_frames, {test_block_frames, 0});
        if (block == 0) assert(fixture.output[0] == retrigger_level);
    }
    assert(fixture.output[test_block_frames - 1] == voice_level);
    auto legato_note = fixture.next_note;
    legato_note.action.flags = slate::gate_continuous;
    const auto legato = retrigger.admit_note(0, legato_note, test_block_frames);
    assert(legato.status == slate::CoreStatus::applied &&
           legato.handle.slot_index == tail_reuse.handle.slot_index &&
           legato.handle.slot_incarnation > tail_reuse.handle.slot_incarnation);
    assert(fake.last_action_flags == slate::gate_continuous);
    assert(fake.initialize_voice_calls == fresh_initializations &&
           retained.source_history == 0x12345678 && retained.filter_history == 0.75f);
    assert(retrigger.apply_to_handle(0, tail_reuse.handle, fixture.next_off, test_block_frames).status ==
           slate::CoreStatus::stale_physical_voice_handle);
    for (uint16_t block = 0; block < slate::voice_handoff_frames / test_block_frames; ++block) {
        retrigger.prepare_block(fixture.controls, test_block_frames);
        render_mono_for_test(retrigger, fixture.output, test_block_frames, {test_block_frames, 0});
        if (block == 0) assert(fixture.output[0] == voice_level);
    }
    assert(fixture.output[test_block_frames - 1] == retrigger_level);
    fake.retain_release_tail = false;
}

SLATE_TEST(test_admission_and_release_failures) {
    KernelFixture fixture;
    FixtureKernel failed{};
    failed.initialize();
    assert(failed.request_binding(0, slate::EngineId::subtractive) == slate::CoreStatus::applied);
    fake.reset_voice_calls = 0;
    fake.reject_admission = true;
    const auto rejected_admission = failed.admit_note(0, fixture.voice_note, test_block_frames);
    assert(rejected_admission.status == slate::CoreStatus::engine_initialization_failed &&
           rejected_admission.engine_status == slate::EngineOpStatus::rejected);
    assert(fake.reset_voice_calls == 1);
    fake.reject_reset = true;
    assert(failed.admit_note(0, fixture.voice_note, test_block_frames).status == slate::CoreStatus::quarantined);
    assert(fake.reset_voice_calls == 2);
    assert(slate::KernelStateProbe::slot_quarantined(failed, 0));
    fake.reject_admission = false;
    fake.reject_reset = false;
    assert(failed.admit_note(0, fixture.voice_note, test_block_frames).status == slate::CoreStatus::quarantined);
    assert(failed.request_binding(1, slate::EngineId::subtractive) == slate::CoreStatus::applied);
    const auto companion = failed.admit_note(1, fixture.voice_note, test_block_frames);
    assert(companion.status == slate::CoreStatus::applied && companion.handle.slot_index == 1);
    failed.initialize();
    assert(failed.request_binding(0, slate::EngineId::subtractive) == slate::CoreStatus::applied);
    const auto recovered = failed.admit_note(0, fixture.voice_note, test_block_frames);
    assert(recovered.status == slate::CoreStatus::applied && recovered.handle.slot_index == 0);
    auto malformed = recovered.handle;
    malformed.reserved = 1;
    const uint32_t calls_before_rejection = fake.note_action_calls;
    assert(failed.apply_to_handle(0, malformed, fixture.note_off, test_block_frames).status ==
           slate::CoreStatus::invalid_physical_voice_handle);
    assert(fake.note_action_calls == calls_before_rejection);
    fake.reject_release = true;
    fake.reset_voice_calls = 0;
    const auto rejected_release = failed.apply_to_handle(0, recovered.handle, fixture.note_off, test_block_frames);
    assert(rejected_release.status == slate::CoreStatus::forced_cleanup &&
           rejected_release.engine_status == slate::EngineOpStatus::rejected);
    assert(fake.reset_voice_calls == 1);
    fake.reject_release = false;
    const auto faulty_release = failed.admit_note(0, fixture.voice_note, test_block_frames);
    assert(faulty_release.status == slate::CoreStatus::applied);
    fake.reject_release = true;
    fake.reject_reset = true;
    fake.reset_voice_calls = 0;
    assert(failed.apply_to_handle(0, faulty_release.handle, fixture.note_off, test_block_frames).status ==
           slate::CoreStatus::quarantined);
    assert(fake.reset_voice_calls == 1);
    assert(failed.apply_to_handle(0, faulty_release.handle, fixture.note_off, test_block_frames).status ==
           slate::CoreStatus::stale_physical_voice_handle);
    fake.reject_release = false;
    fake.reject_reset = false;
}

SLATE_TEST(test_slot_incarnation_exhaustion) {
    KernelFixture fixture;
    FixtureKernel exhausted_slot{};
    exhausted_slot.initialize();
    assert(exhausted_slot.request_binding(0, slate::EngineId::subtractive) == slate::CoreStatus::applied);
    slate::KernelStateProbe::slot_incarnation(exhausted_slot, 0, UINT64_MAX - 1);
    const auto final_incarnation = exhausted_slot.admit_note(0, fixture.voice_note, test_block_frames);
    assert(final_incarnation.status == slate::CoreStatus::applied &&
           final_incarnation.handle.slot_incarnation == UINT64_MAX);
    assert(fake.last_initialization.slot_incarnation == UINT64_MAX &&
           fake.last_initialization.slot_index == final_incarnation.handle.slot_index &&
           fake.last_initialization.engine_generation == final_incarnation.handle.engine_generation);
    assert(exhausted_slot.apply_to_handle(0, final_incarnation.handle, fixture.note_off, test_block_frames).status ==
           slate::CoreStatus::applied);
    const auto after_exhaustion = exhausted_slot.admit_note(0, fixture.voice_note, test_block_frames);
    assert(after_exhaustion.status == slate::CoreStatus::quarantined);
    assert(exhausted_slot.request_binding(1, slate::EngineId::subtractive) == slate::CoreStatus::applied);
    auto companion_note = fixture.voice_note;
    const auto companion = exhausted_slot.admit_note(1, companion_note, test_block_frames);
    assert(companion.status == slate::CoreStatus::applied && companion.handle.slot_index == 1);
    assert(exhausted_slot.primary_handle(0).slot_incarnation == 0);
}

SLATE_TEST(test_binding_generation_exhaustion) {
    KernelFixture fixture;
    FixtureKernel exhausted_generation{};
    exhausted_generation.initialize();
    assert(exhausted_generation.request_binding(0, slate::EngineId::subtractive) == slate::CoreStatus::applied);
    slate::KernelStateProbe::engine_generation(exhausted_generation, 0, UINT32_MAX);
    const slate::TimedEngineNoteAction final_generation_note{{UINT32_MAX,
        slate::EngineActionKind::note_on, slate::StepKind::none,
        slate::SharedPitchService::from_key(60), 100, 0, 0}, 0};
    const slate::TimedEngineNoteAction final_generation_off{{UINT32_MAX,
        slate::EngineActionKind::note_off, slate::StepKind::none, {}, 0, 0, 0}, 0};
    const auto final_generation_handle = exhausted_generation.admit_note(
        0, final_generation_note, test_block_frames);
    assert(final_generation_handle.status == slate::CoreStatus::applied);
    assert(fake.last_initialization.engine_generation == UINT32_MAX);
    fake.retain_release_tail = true;
    assert(exhausted_generation.apply_to_handle(0, final_generation_handle.handle,
        final_generation_off, test_block_frames).status == slate::CoreStatus::applied);
    assert(exhausted_generation.member_count(0) == 1);
    assert(exhausted_generation.request_binding(0, slate::EngineId::acid) == slate::CoreStatus::applied);
    assert(exhausted_generation.binding_transition_pending(0));
    assert(exhausted_generation.begin_binding_transition(0, false, fixture.controls) ==
           slate::CoreStatus::binding_controls_not_staged);
    const auto* wavetable_engine = FixtureRegistry::find(slate::EngineId::wavetable);
    slate_parameter_value wavetable_values[SLATE_ENGINE_PARAMETER_MAX_COUNT]{};
    assert(wavetable_engine != nullptr && load_defaults(*wavetable_engine, wavetable_values));
    assert(fixture.controls.stage(0, *wavetable_engine, wavetable_values,
                          wavetable_engine->parameter_layout->count) == slate::ControlStageStatus::staged);
    exhausted_generation.prepare_block(fixture.controls, test_block_frames);
    assert(fixture.controls.pending(0) == nullptr && fixture.controls.active(0)->modulation.engine_id == slate::EngineId::subtractive);
    assert(stage_successor(exhausted_generation, fixture.controls, 0, slate::EngineId::acid) ==
           slate::ControlStageStatus::staged);
    exhausted_generation.prepare_block(fixture.controls, test_block_frames);
    assert(fixture.controls.pending(0) != nullptr && fixture.controls.pending(0)->binding_successor);
    assert(fixture.controls.stage(0, *wavetable_engine, wavetable_values,
                          wavetable_engine->parameter_layout->count) ==
           slate::ControlStageStatus::binding_successor_pending);
    assert(exhausted_generation.begin_binding_transition(0, false, fixture.controls) ==
           slate::CoreStatus::generation_actions_not_drained);
    assert(exhausted_generation.begin_binding_transition(0, true, fixture.controls) == slate::CoreStatus::applied);
    fake.reset_voice_calls = 0;
    fake.reset_timbre_calls = 0;
    for (uint16_t block = 0; block < slate::binding_fade_frames / test_block_frames; ++block) {
        exhausted_generation.prepare_block(fixture.controls, test_block_frames);
        render_mono_for_test(exhausted_generation, fixture.output, test_block_frames, {test_block_frames, 0});
    }
    assert(exhausted_generation.member_count(0) == 1);
    const uint64_t controls_before_successor = fixture.controls.active(0)->generation;
    assert(exhausted_generation.finish_binding_transition(0, fixture.controls) == slate::CoreStatus::applied);
    assert(exhausted_generation.bound_engine(0) == slate::EngineId::acid);
    assert(exhausted_generation.bound_generation(0) == 1);
    const auto* acid_engine = FixtureRegistry::find(slate::EngineId::acid);
    assert(fixture.controls.active(0)->modulation.engine_id == slate::EngineId::acid &&
           fixture.controls.active(0)->generation == controls_before_successor + 1 &&
           fixture.controls.active(0)->modulation.compatible_with(slate::EngineId::acid,
                                                           acid_engine->parameter_layout) &&
           !fixture.controls.active(0)->binding_successor && fixture.controls.pending(0) == nullptr);
    assert(fake.reset_voice_calls == 1 && fake.reset_timbre_calls == 1 && exhausted_generation.member_count(0) == 0);
    const slate::TimedEngineNoteAction stale_generation{{UINT32_MAX, slate::EngineActionKind::note_on,
        slate::StepKind::none, slate::SharedPitchService::from_key(60), 100, 0, 0}, 0};
    assert(exhausted_generation.admit_note(0, stale_generation, test_block_frames).status ==
           slate::CoreStatus::stale_engine_generation);
    auto stale_generation_handle_action = fixture.note_off;
    stale_generation_handle_action.action.engine_generation = 1;
    assert(exhausted_generation.apply_to_handle(0, final_generation_handle.handle,
        stale_generation_handle_action, test_block_frames).status ==
           slate::CoreStatus::stale_engine_generation);
    assert(exhausted_generation.admit_note(0, fixture.voice_note, test_block_frames).status == slate::CoreStatus::applied);
    fake.retain_release_tail = false;
}

SLATE_TEST(test_binding_fade) {
    KernelFixture fixture;
    FixtureKernel fading{};
    fading.initialize();
    assert(fading.request_binding(0, slate::EngineId::subtractive) == slate::CoreStatus::applied);
    fading.prepare_block(fixture.controls, test_block_frames);
    const auto fading_handle = fading.admit_note(0, fixture.voice_note, test_block_frames);
    render_mono_for_test(fading, fixture.output, test_block_frames, {test_block_frames, 0});
    fake.retain_release_tail = true;
    assert(fading.request_binding(0, slate::EngineId::acid) == slate::CoreStatus::applied);
    assert(stage_successor(fading, fixture.controls, 0, slate::EngineId::acid) ==
           slate::ControlStageStatus::staged);
    assert(fading.primary_handle(0).slot_incarnation == fading_handle.handle.slot_incarnation);
    assert(fading.begin_binding_transition(0, true, fixture.controls) == slate::CoreStatus::applied);
    assert(fading.primary_handle(0).slot_incarnation == 0);
    assert(fading.finish_binding_transition(0, fixture.controls) == slate::CoreStatus::binding_transition_active);
    for (uint16_t block = 0; block < slate::binding_fade_frames / test_block_frames; ++block) {
        fading.prepare_block(fixture.controls, test_block_frames);
        render_mono_for_test(fading, fixture.output, test_block_frames, {test_block_frames, 0});
        if (block == 0) assert(fixture.output[0] == voice_level);
    }
    assert(fixture.output[test_block_frames - 1] == 0.0f);
    assert(fading.finish_binding_transition(0, fixture.controls) == slate::CoreStatus::applied);
    assert(fading.bound_engine(0) == slate::EngineId::acid);
    assert(fading.apply_to_handle(0, fading_handle.handle, fixture.note_off, test_block_frames).status ==
           slate::CoreStatus::stale_engine_generation);
    fake.retain_release_tail = false;
}

SLATE_TEST(test_prepare_failure_during_transition) {
    for (const bool invalid_expression : {false, true}) {
        KernelFixture fixture;
        FixtureKernel failed_transition{};
        failed_transition.initialize();
        assert(failed_transition.request_binding(0, slate::EngineId::subtractive) == slate::CoreStatus::applied);
        const auto transition_note = failed_transition.admit_note(0, fixture.voice_note, test_block_frames);
        fake.retain_release_tail = true;
        assert(failed_transition.request_binding(0, slate::EngineId::acid) == slate::CoreStatus::applied);
        assert(stage_successor(failed_transition, fixture.controls, 0, slate::EngineId::acid) ==
               slate::ControlStageStatus::staged);
        assert(failed_transition.apply_to_handle(0, transition_note.handle, fixture.note_off, test_block_frames).status ==
               slate::CoreStatus::applied);
        failed_transition.reconcile_lifecycle();
        assert(failed_transition.begin_binding_transition(0, true, fixture.controls) == slate::CoreStatus::applied);
        std::array<float, slate::timbre_count> pitch_bends{};
        if (invalid_expression) pitch_bends[0] = std::numeric_limits<float>::quiet_NaN();
        const auto preparations = fake.prepare_calls;
        fake.reject_prepare = !invalid_expression;
        failed_transition.prepare_block(fixture.controls, test_block_frames, pitch_bends);
        fake.reject_prepare = false;
        if (invalid_expression) assert(fake.prepare_calls == preparations);
        assert(failed_transition.finish_binding_transition(0, fixture.controls) == slate::CoreStatus::applied);
        assert(failed_transition.bound_engine(0) == slate::EngineId::acid);
        fake.retain_release_tail = false;
    }
}

SLATE_TEST(test_rejected_successor) {
    KernelFixture fixture;
    FixtureKernel rejected_successor{};
    rejected_successor.initialize();
    slate::ControlPublication rejected_successor_controls{};
    rejected_successor_controls.initialize();
    assert(rejected_successor.request_binding(0, slate::EngineId::subtractive) ==
           slate::CoreStatus::applied);
    const auto rejected_old_voice = rejected_successor.admit_note(0, fixture.voice_note, test_block_frames);
    assert(rejected_old_voice.status == slate::CoreStatus::applied);
    assert(rejected_successor.request_binding(0, slate::EngineId::acid) == slate::CoreStatus::applied);
    assert(stage_successor(rejected_successor, rejected_successor_controls, 0, slate::EngineId::acid) ==
           slate::ControlStageStatus::staged);
    const auto* rejected_snapshot = rejected_successor_controls.pending(0);
    assert(rejected_snapshot != nullptr);
    const auto rejected_generation = rejected_snapshot->generation;
    const auto rejected_value_count = rejected_snapshot->modulation.layout->count;
    fake.reject_configured_prepare = true;
    assert(rejected_successor.begin_binding_transition(0, true, rejected_successor_controls) ==
           slate::CoreStatus::engine_initialization_failed);
    fake.reject_configured_prepare = false;
    assert(fake.last_prepared_control_generation == rejected_generation &&
           fake.last_prepared_control_count == rejected_value_count && rejected_value_count != 0);
    assert(rejected_successor.bound_engine(0) == slate::EngineId::subtractive &&
           rejected_successor.bound_generation(0) == 1 &&
           !rejected_successor.binding_transition_pending(0) &&
           !rejected_successor.binding_transition_active(0) &&
           rejected_successor_controls.pending(0) == nullptr);
    assert(rejected_successor.primary_handle(0).slot_incarnation == rejected_old_voice.handle.slot_incarnation);
    const auto retained_binding_note = rejected_successor.admit_note(0, fixture.voice_note, test_block_frames);
    assert(retained_binding_note.status == slate::CoreStatus::applied &&
           retained_binding_note.handle.engine_id == slate::EngineId::subtractive);
}

SLATE_TEST(test_invalid_successor) {
    KernelFixture fixture;
    FixtureKernel invalid_successor{};
    invalid_successor.initialize();
    slate::ControlPublication invalid_successor_controls{};
    invalid_successor_controls.initialize();
    assert(invalid_successor.request_binding(0, slate::EngineId::subtractive) == slate::CoreStatus::applied);
    assert(invalid_successor.request_binding(0, slate::EngineId::acid) == slate::CoreStatus::applied);
    const auto before_successor_validation = invalid_successor.admit_note(
        0, fixture.voice_note, test_block_frames);
    assert(before_successor_validation.status == slate::CoreStatus::applied &&
           before_successor_validation.handle.engine_id == slate::EngineId::subtractive);
    const auto* acid_engine_for_invalid_values = FixtureRegistry::find(slate::EngineId::acid);
    assert(acid_engine_for_invalid_values != nullptr);
    assert(invalid_successor.stage_binding_successor(invalid_successor_controls, 0, nullptr,
        acid_engine_for_invalid_values->parameter_layout->count) == slate::ControlStageStatus::invalid_layout);
    assert(invalid_successor.bound_engine(0) == slate::EngineId::subtractive &&
           !invalid_successor.binding_transition_pending(0) &&
           invalid_successor.pending_engine(0) == slate::EngineId::unbound &&
           invalid_successor_controls.pending(0) == nullptr);
    const auto after_invalid_successor = invalid_successor.admit_note(0, fixture.voice_note, test_block_frames);
    assert(after_invalid_successor.status == slate::CoreStatus::applied &&
           after_invalid_successor.handle.engine_id == slate::EngineId::subtractive);
}

SLATE_TEST(test_quarantined_transition) {
    KernelFixture fixture;
    FixtureKernel quarantined_transition{};
    quarantined_transition.initialize();
    assert(quarantined_transition.request_binding(0, slate::EngineId::subtractive) ==
           slate::CoreStatus::applied);
    assert(quarantined_transition.admit_note(0, fixture.voice_note, test_block_frames).status ==
           slate::CoreStatus::applied);
    fake.reject_prepare = true;
    quarantined_transition.prepare_block(fixture.controls, test_block_frames);
    fake.reject_prepare = false;
    assert(quarantined_transition.bound_engine(0) == slate::EngineId::unbound &&
           quarantined_transition.bound_generation(0) == 0);
    assert(quarantined_transition.request_binding(0, slate::EngineId::acid) ==
           slate::CoreStatus::applied);
    assert(stage_successor(quarantined_transition, fixture.controls, 0, slate::EngineId::acid) ==
           slate::ControlStageStatus::staged);
    assert(quarantined_transition.begin_binding_transition(0, true, fixture.controls) == slate::CoreStatus::applied);
    assert(quarantined_transition.finish_binding_transition(0, fixture.controls) == slate::CoreStatus::applied);
    assert(quarantined_transition.bound_engine(0) == slate::EngineId::acid);
    assert(quarantined_transition.bound_generation(0) == 2);
}

SLATE_TEST(test_failed_teardown) {
    KernelFixture fixture;
    FixtureKernel failed_teardown{};
    failed_teardown.initialize();
    assert(failed_teardown.request_binding(0, slate::EngineId::subtractive) == slate::CoreStatus::applied);
    slate::ControlPublication teardown_controls{};
    teardown_controls.initialize();
    assert(teardown_controls.stage(0, *fixture.initial_engine, fixture.initial_values,
                                   fixture.initial_engine->parameter_layout->count) ==
           slate::ControlStageStatus::staged);
    failed_teardown.prepare_block(teardown_controls, test_block_frames);
    const uint64_t old_controls_generation = teardown_controls.active(0)->generation;
    assert(failed_teardown.request_binding(0, slate::EngineId::acid) == slate::CoreStatus::applied);
    assert(stage_successor(failed_teardown, teardown_controls, 0, slate::EngineId::acid) ==
           slate::ControlStageStatus::staged);
    assert(failed_teardown.begin_binding_transition(0, true, teardown_controls) ==
           slate::CoreStatus::applied);
    fake.reject_timbre_reset = true;
    assert(failed_teardown.finish_binding_transition(0, teardown_controls) == slate::CoreStatus::quarantined);
    fake.reject_timbre_reset = false;
    assert(failed_teardown.bound_engine(0) == slate::EngineId::unbound &&
           teardown_controls.pending(0) == nullptr &&
           teardown_controls.active(0)->modulation.engine_id == slate::EngineId::subtractive &&
           teardown_controls.active(0)->generation == old_controls_generation);
    assert(failed_teardown.request_binding(0, slate::EngineId::acid) == slate::CoreStatus::quarantined);
    failed_teardown.prepare_block(teardown_controls, test_block_frames);
    assert(teardown_controls.pending(0) == nullptr &&
           teardown_controls.active(0)->modulation.engine_id == slate::EngineId::subtractive &&
           teardown_controls.active(0)->generation == old_controls_generation);
}

SLATE_TEST(test_prepared_control_compatibility) {
    using namespace slate;
    slate_parameter_value values[SLATE_ENGINE_PARAMETER_MAX_COUNT]{};
    for (const auto engine : {EngineId::subtractive, EngineId::wavetable, EngineId::acid}) {
        const auto* layout = generated_parameter_layout_for_engine(engine);
        ModulationProgram program{engine, layout, 0};
        const PreparedControls valid{1, values, layout->count, &program};
        assert(valid.compatible_with(engine));
        assert(!valid.compatible_with(EngineId::unbound));
        auto candidate = valid;
        candidate.generation = 0;
        assert(!candidate.compatible_with(engine));
        candidate = valid; candidate.values = nullptr;
        assert(!candidate.compatible_with(engine));
        candidate = valid; candidate.modulation = nullptr;
        assert(!candidate.compatible_with(engine));
        candidate = valid; --candidate.value_count;
        assert(!candidate.compatible_with(engine));
        program.engine_id = EngineId::unbound;
        assert(!valid.compatible_with(engine));
        program.engine_id = engine; program.layout = nullptr;
        assert(!valid.compatible_with(engine));
        program.layout = layout; program.route_count = UINT8_MAX;
        assert(!valid.compatible_with(engine));
    }
}

SLATE_TEST(test_sound_control_storage) {
    const auto* engine = FixtureRegistry::find(slate::EngineId::subtractive);
    assert(engine != nullptr);
    slate_parameter_value values[SLATE_ENGINE_PARAMETER_MAX_COUNT]{};
    assert(load_defaults(*engine, values));
    slate::ControlPublication controls{};
    controls.initialize();
    FixtureKernel kernel{};
    kernel.initialize();
    for (uint8_t timbre = 0; timbre < slate::timbre_count; ++timbre)
        assert(kernel.request_binding(timbre, slate::EngineId::subtractive) == slate::CoreStatus::applied);
    for (uint8_t timbre = 0; timbre < slate::timbre_count; ++timbre)
        assert(controls.stage(timbre, *engine, values, engine->parameter_layout->count) ==
               slate::ControlStageStatus::staged);
    kernel.prepare_block(controls, test_block_frames);
    const auto* a = controls.active(0);
    const auto* b = controls.active(1);
    assert(a != nullptr && b != nullptr && &a->values[0] != &b->values[0] && a->modulation.layout == b->modulation.layout);
    constexpr auto level = SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_OSC_SAW_LEVEL;
    values[level].continuous = 0.1234567f;
    assert(controls.stage(0, *engine, values, engine->parameter_layout->count) ==
           slate::ControlStageStatus::staged);
    assert(controls.pending(0)->values[level].continuous == 0.1234567f);
    assert(a->values[level].continuous == 1 && b->values[level].continuous == 1);
    assert(controls.pending(1) == nullptr);
    const auto generation = a->generation;
    assert(controls.stage(0, *engine, values, SLATE_PARAMETER_COUNT) == slate::ControlStageStatus::invalid_layout);
    assert(controls.active(0)->generation == generation && controls.pending(0) != nullptr);
    kernel.prepare_block(controls, test_block_frames);
    assert(controls.active(0)->values[level].continuous == 0.1234567f &&
           controls.active(0)->generation == generation + 1);
    assert(controls.active(1)->values[level].continuous == 1 &&
           controls.active(1)->generation == generation);
}

static_assert(slate::engine_count == SLATE_ENGINE_PARAMETER_ENGINE_COUNT, "engine metadata count");
static_assert(slate::valid_engine_id(slate::EngineId::subtractive) &&
              slate::valid_engine_id(slate::EngineId::wavetable) &&
              slate::valid_engine_id(slate::EngineId::acid) &&
              slate::valid_engine_id(slate::EngineId::fm) &&
              slate::valid_engine_id(slate::EngineId::kick) &&
              !slate::valid_engine_id(slate::EngineId::unbound),
              "engine id bounds");
static_assert(static_cast<uint32_t>(slate::EngineId::subtractive) == SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE_SUB &&
              static_cast<uint32_t>(slate::EngineId::acid) == SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE_ACID &&
              static_cast<uint32_t>(slate::EngineId::wavetable) == SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE_WAVETABLE &&
              static_cast<uint32_t>(slate::EngineId::fm) == SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE_FM &&
              static_cast<uint32_t>(slate::EngineId::kick) == SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE_KICK &&
              slate::engine_metadata_for(slate::EngineId::unbound) == nullptr,
              "engine ids equal selector choices");
static_assert(slate::engine_metadata_for(slate::EngineId::kick)->mask == SLATE_PARAMETER_ENGINE_KICK &&
              slate::engine_metadata_for_name("wavetable")->id == slate::EngineId::wavetable &&
              slate::engine_metadata_for_name("kick")->default_context == SLATE_CONTEXT_KICK_NEUTRAL &&
              slate::engine_metadata_for_name("unknown") == nullptr &&
              slate::generated_parameter_layout_for_engine(slate::EngineId::acid) ==
                  &slate_engine_parameter_layouts[SLATE_ENGINE_PARAMETER_ENGINE_ACID] &&
              slate::generated_parameter_layout_for_engine(slate::EngineId::unbound) == nullptr,
              "engine metadata lookups");
}

#if defined(SLATE_TIMING)
SLATE_TEST(test_callback_attribution) {
    using namespace slate;
    KernelFixture fixture;
    FixtureKernel kernel{};
    kernel.initialize();
    assert(kernel.request_binding(0, EngineId::subtractive) == CoreStatus::applied);
    assert(kernel.request_binding(1, EngineId::wavetable) == CoreStatus::applied);
    assert(kernel.admit_note(0, fixture.voice_note, test_block_frames).status == slate::CoreStatus::applied);
    assert(kernel.admit_note(1, fixture.timbre_note, test_block_frames).status == slate::CoreStatus::applied);
    timing_profile_initialize(true);
    assert(timing_profile_arm(0, profile_group_engine));
    timing_block_begin();
    timing_block_complete(profile_counter);
    timing_block_begin();
    kernel.prepare_block(fixture.controls, test_block_frames);
    render_timed_span(kernel, fixture.output, 0, 1);
    render_timed_span(kernel, fixture.output, 1, 31);
    render_timed_span(kernel, fixture.output, 31, 32);
    timing_block_complete(0);
    const auto& window = timing_profile_window();
    for (auto scope : {SLATE_TIMING_A_RENDER, SLATE_TIMING_B_RENDER}) {
        assert(window.scopes[scope].invocations == 3 && window.scopes[scope].processed_frames == 32);
        assert(window.scopes[scope].active_blocks == 1 && window.scopes[scope].maximum_cycles == 3);
    }
    assert(window.scopes[SLATE_TIMING_A_PREPARE].invocations == 1);
    assert(window.scopes[SLATE_TIMING_B_PREPARE].invocations == 1);
    assert(window.peak.context.engines[0] == static_cast<uint32_t>(EngineId::subtractive));
    assert(window.peak.context.engines[1] == static_cast<uint32_t>(EngineId::wavetable));
    assert(window.peak.context.members[0] == 1 && window.peak.context.members[1] == 1);
    for (const auto sample : fixture.output)
        assert(sample == voice_level + timbre_level);
    assert(timing_profile_stop(window.epoch));
    timing_block_begin();
    kernel.prepare_block(fixture.controls, test_block_frames);
    render_mono_for_test(kernel, fixture.output, 32, {32, 0});
    timing_block_complete(0);
    assert(window.state == ProfileState::frozen && window.blocks == 2);
    assert(window.scopes[SLATE_TIMING_A_RENDER].invocations == 4);
    assert(window.scopes[SLATE_TIMING_A_RENDER].processed_frames == 64);
    timing_profile_initialize(true);
}
#endif
static_assert(sizeof(slate::ControlSnapshot::values) / sizeof(slate_parameter_value) ==
              SLATE_ENGINE_PARAMETER_MAX_COUNT, "sound snapshot capacity follows the largest sound layout");
static_assert(slate::timbre_count == 2, "fixed kernel multiplicity");
static_assert(sizeof(slate::PhysicalVoiceHandle) == slate::physical_voice_handle_bytes, "handle size");
static_assert(FixtureRegistry::voice_bytes == sizeof(VoiceState), "tagged voice size");
static_assert(FixtureRegistry::timbre_bytes == sizeof(TimbreState), "active state size");
static_assert(FixtureRegistry::staged_bytes == sizeof(TimbreState), "candidate state size");
static_assert(FixtureRegistry::scratch_bytes == sizeof(ScratchState), "shared scratch size");
static_assert(alignof(FixtureKernel) == slate::maximum_engine_state_alignment_bytes,
              "engine storage alignment");
using EmptyKernel = slate::BasicSynthesisKernel<slate::EngineSet<>>;
static_assert(EmptyKernel::registered_engine_count == 0 && EmptyKernel::tagged_voice_bytes == 0 &&
              EmptyKernel::active_timbre_bytes == 0 && EmptyKernel::staged_timbre_bytes == 0 &&
              EmptyKernel::operation_scratch_bytes == 0, "empty registry has no engine storage");
static_assert(slate::SynthesisKernel::registered_engine_count == 5 &&
    slate::SynthesisKernel::tagged_voice_bytes ==
        slate::maximum_resource<sizeof(slate::SubVoice), sizeof(slate::AcidVoice), sizeof(slate::WavetableVoice),
                                sizeof(slate::FmVoice), sizeof(slate::kick::Voice)>() &&
    slate::SynthesisKernel::active_timbre_bytes ==
        slate::maximum_resource<sizeof(slate::SubTimbre), sizeof(slate::AcidTimbre), sizeof(slate::WavetableTimbre),
                                sizeof(slate::FmTimbre), sizeof(slate::kick::Timbre)>() &&
    slate::SynthesisKernel::operation_scratch_bytes == slate::ProductionEngineSet::scratch_bytes,
    "production registry resources");

SLATE_TEST(production_registry_compiles_every_engine) { assert(slate::compiled_engine_count() == 5); }
