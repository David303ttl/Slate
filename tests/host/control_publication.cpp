/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "host_test.h"
#include "control_test_support.h"
#include "fm_engine.h"
#include "sub_source.h"
#include "audio_cadence.h"
#include "audio_producer.h"
#include "block_handoff.h"
#include "parameter_controls.h"
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <limits>
#include <utility>
#if defined(SLATE_TIMING)
#include "timing_profile.h"
#include "audio_test_support.h"
namespace {
uint32_t profile_counter;
uint32_t profile_reads;
}
extern "C" uint32_t slate_platform_cycles_now(void) { ++profile_reads; return ++profile_counter; }
#endif

namespace slate {
struct BlockHandoffTestAccess {
    static float* samples(BlockHandoff& handoff) { return handoff.samples_[0]; }
    static void begin(BlockHandoff& handoff) { handoff.master_gain_.begin_block(); }
    static void convert(BlockHandoff& handoff, slate_audio_frame* output) { handoff.convert_output(output, true); }
};
struct KernelStateProbe {
    template<class Registry> static void* timbre_state(BasicSynthesisKernel<Registry>& kernel, uint8_t timbre) {
        return kernel.timbres_[timbre].active_state();
    }
};
struct SynthesisFilterTestAccess {
    static bool targets(const SynthesisFilter& filter, const SynthesisFilterPrepared& prepared) {
        const auto& a = filter.target_;
        const auto& b = prepared.coefficients();
        return a.a1 == b.a1 && a.a2 == b.a2 && a.a3 == b.a3 && a.damping == b.damping;
    }
    static FilterHistory history(const SynthesisFilter& filter) { return filter.history_; }
};
}

namespace {
using namespace slate;
constexpr uint16_t frames_per_block = SLATE_AUDIO_BLOCK_FRAMES;
uint32_t law_calls = 0;
uint32_t timing_preparation_calls = 0;
bool fail_law = false;
EngineOpStatus preparation_status = EngineOpStatus::applied;
const PreparedSoundControls* rejected_controls;

template<class T> bool same(const T& left, const T& right) {
    return std::memcmp(&left, &right, sizeof(T)) == 0;
}

struct Values {
    slate_parameter_value values[SLATE_ENGINE_PARAMETER_SUB_COUNT]{};
    Values() {
        const auto* layout = generated_parameter_layout_for_engine(EngineId::subtractive);
        for (uint16_t i = 0; i < layout->count; ++i)
            assert(slate_parameter_default(static_cast<uint32_t>(layout->parameters[i] - slate_parameters),
                SLATE_CONTEXT_SUB_NEUTRAL, &values[i]));
    }
    void set(uint16_t index, float value) { values[index].continuous = value; }
};

using Timbre = SubTimbre;
EngineOpStatus prepare(void* memory, const PreparedControls& input, uint16_t frames, void* scratch) {
    if (input.sound == rejected_controls && preparation_status != EngineOpStatus::applied)
        return preparation_status;
    return SubLifecycle::prepare_block(memory, input, frames, scratch);
}
struct Engine : SubEngine {
    inline static constexpr EngineRuntimeOps operations = [] {
        auto result = SubEngine::operations;
        result.prepare_block = prepare;
        return result;
    }();
};
using Registry = EngineSet<Engine>;
using Kernel = BasicSynthesisKernel<Registry>;
const auto& engine = Registry::entries[0];

struct Fixture {
    Kernel kernel{};
    ControlPublication publication{};
    Values values[2];
    Fixture() {
        kernel.initialize(); publication.initialize();
        for (uint8_t timbre = 0; timbre < timbre_count; ++timbre) {
            assert(kernel.request_binding(timbre, EngineId::subtractive) == CoreStatus::applied);
            stage(timbre);
        }
        boundary();
    }
    Timbre& state(uint8_t timbre = 0) {
        return *static_cast<Timbre*>(KernelStateProbe::timbre_state(kernel, timbre));
    }
    ControlStageStatus edit(uint8_t timbre = 0) {
        return publication.stage(timbre, engine, values[timbre].values, SLATE_ENGINE_PARAMETER_SUB_COUNT);
    }
    void stage(uint8_t timbre = 0) {
        const auto status = edit(timbre);
        if (status != ControlStageStatus::staged)
            std::fprintf(stderr, "Unexpected control stage status %u, timbre %u\n",
                static_cast<unsigned>(status), timbre);
        assert(status == ControlStageStatus::staged);
    }
    void boundary() { kernel.prepare_block(publication, frames_per_block); }
    CoreResult note(uint16_t offset, uint8_t timbre = 0, uint8_t key = 69, bool accented = true) {
        return kernel.admit_note(timbre, {{kernel.bound_generation(timbre), EngineActionKind::step,
            StepKind::note, SharedPitchService::from_key(key), 100,
            static_cast<uint8_t>(accented ? accent : 0), 0}, offset}, frames_per_block);
    }
    void span(float* output, uint16_t offset = 0, uint16_t frames = frames_per_block) {
        render_mono_for_test(kernel, output, frames, {frames_per_block, offset});
    }
    void block() { float output[frames_per_block]; span(output); }
};

SLATE_TEST(generated_default_tables_match_descriptors) {
    for (const auto& metadata : engine_metadata) {
        const auto& engine = *ProductionEngineSet::find(metadata.id);
        const auto& layout = *engine.parameter_layout;
        slate_parameter_value values[SLATE_ENGINE_PARAMETER_MAX_COUNT]{};
        assert(generated_defaults(engine, values) && generated_defaults(engine, nullptr, values));
        for (uint16_t index = 0; index < layout.count; ++index) {
            const auto& descriptor = *layout.parameters[index];
            const float native = descriptor.defaults[metadata.default_context];
            slate_parameter_value single{};
            assert(generated_default(engine, index, single) && std::memcmp(&single, &values[index], sizeof(single)) == 0);
            if (descriptor.type == SLATE_PARAMETER_CONTINUOUS) {
                assert(std::memcmp(&values[index].continuous, &native, sizeof(native)) == 0);
                if (native == 0) {
                    slate_parameter_value negative_zero[SLATE_ENGINE_PARAMETER_MAX_COUNT];
                    std::memcpy(negative_zero, values, sizeof(values));
                    negative_zero[index].continuous = -0.0f;
                    assert(generated_defaults(engine, nullptr, negative_zero));
                }
            } else {
                assert(values[index].discrete == static_cast<int32_t>(native));
            }
            slate_parameter_value edited[SLATE_ENGINE_PARAMETER_MAX_COUNT];
            std::memcpy(edited, values, sizeof(values));
            edited[index].discrete ^= 1;
            assert(!generated_defaults(engine, nullptr, edited));
        }
    }
}

SLATE_TEST(complete_and_coalesced_generations) {
    Fixture fixture;
    auto& publication = fixture.publication;
    assert(publication.active(0)->generation == 1 && publication.pending(0) == nullptr);
    const auto* first = publication.active(0);
    assert(first->prepared.engine_generation == first->generation);
    {
        auto snapshot = *first;
        const auto* layout = snapshot.modulation.layout;
        assert(snapshot.compatible_with(EngineId::subtractive, layout));
        ++snapshot.prepared.engine_generation;
        assert(!snapshot.compatible_with(EngineId::subtractive, layout));
        --snapshot.prepared.engine_generation;
        --snapshot.prepared.engine_generation;
        assert(!snapshot.compatible_with(EngineId::subtractive, layout));
    }
    assert(first->prepared.utility.ready() && first->prepared.neutral_lowpass.ready());
    for (unsigned edit = 1; edit <= 16; ++edit) {
        fixture.values[0].set(SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_OSC_SAW_LEVEL, edit / 32.0f);
        fixture.stage();
        assert(publication.active(0) == first && publication.pending(0)->generation == 2);
    }
    const auto pending = *publication.pending(0);
    assert(fixture.edit() == ControlStageStatus::unchanged && same(pending, *publication.pending(0)));
    fixture.boundary();
    assert(publication.active(0)->generation == 2 && publication.active(1)->generation == 1);
    const auto view = publication.active(0)->view();
    assert(fixture.state().sound == view.sound);
    assert(view.sound == &publication.active(0)->prepared && view.generation == 2 &&
        view.sound->engine_generation == view.generation);
    fixture.values[0].set(SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_OSC_SAW_LEVEL, .75f);
    fixture.stage();
    fixture.values[0].set(SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_OSC_SAW_LEVEL, .5f);
    assert(fixture.edit() == ControlStageStatus::unchanged && publication.pending(0) == nullptr);
    for (const auto* layout : {publication.active(0)->modulation.layout, publication.active(1)->modulation.layout})
        for (uint16_t i = 0; i < layout->count; ++i) {
            assert(layout->parameters[i] != &slate_parameters[SLATE_PARAMETER_OUTPUT_MASTER_GAIN]);
            assert(layout->parameters[i] != &slate_parameters[SLATE_PARAMETER_MIDI_RECEIVE_CHANNEL]);
        }
}

SLATE_TEST(route_eligibility_preserves_pending_sound) {
    Fixture fixture;
    const auto select = [&](uint32_t parameter, int32_t choice) {
        slate_parameter_value value{};
        value.discrete = choice;
        return fixture.publication.stage_parameter(0, engine, parameter, value);
    };
    constexpr auto source = SLATE_PARAMETER_MOD_ROUTE_08_SOURCE;
    constexpr auto destination = SLATE_PARAMETER_MOD_ROUTE_08_DESTINATION;
    constexpr auto depth = SLATE_PARAMETER_MOD_ROUTE_08_DEPTH;
    assert(select(source, SLATE_PARAMETER_MOD_ROUTE_08_SOURCE_VEL) == ControlStageStatus::staged);
    assert(select(destination, SLATE_PARAMETER_MOD_ROUTE_08_DESTINATION_AMP_ATK) == ControlStageStatus::staged);
    assert(fixture.publication.stage_parameter(0, engine, depth, {0.25f}) == ControlStageStatus::staged);
    const auto pending = *fixture.publication.pending(0);
    assert(pending.modulation.route_count == 1);
    assert(select(source, SLATE_PARAMETER_MOD_ROUTE_08_SOURCE_M1) == ControlStageStatus::invalid_value);
    assert(select(destination, SLATE_PARAMETER_MOD_ROUTE_08_DESTINATION_ACID_SLIDE) ==
           ControlStageStatus::invalid_value);
    assert(same(*fixture.publication.pending(0), pending));
    assert(fixture.publication.active(0)->modulation.route_count == 0);
    fixture.boundary();
    assert(fixture.publication.active(0)->modulation.route_count == 1);
    assert(fixture.publication.active(1)->modulation.route_count == 0);

    assert(fixture.publication.stage_parameter(0, engine, depth, {0}) == ControlStageStatus::staged);
    assert(select(source, SLATE_PARAMETER_MOD_ROUTE_08_SOURCE_M1) == ControlStageStatus::staged);
    assert(select(destination, SLATE_PARAMETER_MOD_ROUTE_08_DESTINATION_LP_CUTOFF) == ControlStageStatus::staged);
    assert(fixture.publication.stage_parameter(0, engine, depth, {-0.25f}) == ControlStageStatus::staged);
    fixture.boundary();
    const auto active = fixture.publication.active(0)->view();
    assert(control_parameter(active, depth)->continuous == -0.25f);
    assert(active.modulation->route_count == 1);
}

SLATE_TEST(modulation_random_streams_are_timbre_owned) {
    Fixture fixture;
    for (uint8_t timbre = 0; timbre < timbre_count; ++timbre) {
        auto& values = fixture.values[timbre].values;
        values[SLATE_ENGINE_PARAMETER_SUB_MOD_LFO_1_SHAPE].discrete =
            SLATE_PARAMETER_MOD_LFO_1_SHAPE_SAMPLE_AND_HOLD;
        values[SLATE_ENGINE_PARAMETER_SUB_MOD_ROUTE_01_SOURCE].discrete =
            SLATE_PARAMETER_MOD_ROUTE_01_SOURCE_RND;
        values[SLATE_ENGINE_PARAMETER_SUB_MOD_ROUTE_01_DESTINATION].discrete =
            SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_LP_CUTOFF;
        values[SLATE_ENGINE_PARAMETER_SUB_MOD_ROUTE_01_DEPTH].continuous = 0.1f;
        fixture.stage(timbre);
    }
    fixture.boundary();
    assert(fixture.note(0, 0).status == CoreStatus::applied);
    assert(fixture.note(0, 1).status == CoreStatus::applied);
    const auto& a = fixture.state(0).modulation.sources;
    const auto& b = fixture.state(1).modulation.sources;
    assert(a.note_random != b.note_random);
    assert(a.lfos[0].held_random != b.lfos[0].held_random);
}

SLATE_TEST(single_parameter_updates_coalesce_and_revert) {
    Fixture fixture;
    constexpr uint16_t saw_index = SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_OSC_SAW_LEVEL;
    constexpr uint16_t pulse_index = SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_OSC_PULSE_LEVEL;
    constexpr auto saw = SLATE_PARAMETER_ENGINE_SUB_OSC_SAW_LEVEL;
    constexpr auto pulse = SLATE_PARAMETER_ENGINE_SUB_OSC_PULSE_LEVEL;
    const auto* active = fixture.publication.active(0);
    const auto original_saw = active->values[saw_index];
    const auto original_pulse = active->values[pulse_index];
    const slate_parameter_value next_saw{original_saw.continuous == 0.25f ? 0.75f : 0.25f};
    const slate_parameter_value next_pulse{original_pulse.continuous == 0.25f ? 0.75f : 0.25f};

    ControlPublication empty;
    empty.initialize();
    assert(empty.stage_parameter(0, engine, saw, next_saw) == ControlStageStatus::invalid_layout);
    assert(fixture.publication.stage_parameter(0, engine, SLATE_PARAMETER_COUNT, next_saw) ==
           ControlStageStatus::invalid_layout);
    UtilityFilterPrepared utility{};
    assert(utility.prepare({0.0f, 1.0f}));
    for (const float invalid : {std::numeric_limits<float>::quiet_NaN(), 0.25f}) {
        assert(fixture.publication.stage_parameter(0, engine, SLATE_PARAMETER_FILTER_UTILITY_BASE, {invalid},
                                                  &utility) == ControlStageStatus::invalid_value);
    }
    assert(fixture.publication.stage_parameter(0, engine, saw, next_saw, &utility) ==
           ControlStageStatus::invalid_value);
    assert(fixture.publication.pending(0) == nullptr);
    assert(fixture.publication.stage_parameter(0, engine, saw, next_saw) == ControlStageStatus::staged);
    assert(fixture.publication.stage_parameter(0, engine, pulse, {2.0f}) == ControlStageStatus::invalid_value);
    assert(fixture.publication.pending(0)->values[saw_index].continuous == next_saw.continuous);
    assert(fixture.publication.pending(0)->values[pulse_index].continuous == original_pulse.continuous);
    assert(fixture.publication.stage_parameter(0, engine, pulse, next_pulse) == ControlStageStatus::staged);
    assert(fixture.publication.pending(0)->values[saw_index].continuous == next_saw.continuous);
    assert(fixture.publication.pending(0)->values[pulse_index].continuous == next_pulse.continuous);
    assert(fixture.publication.stage_parameter(0, engine, saw, original_saw) == ControlStageStatus::staged);
    assert(fixture.publication.pending(0)->values[pulse_index].continuous == next_pulse.continuous);
    assert(fixture.publication.stage_parameter(0, engine, pulse, original_pulse) == ControlStageStatus::unchanged);
    assert(fixture.publication.pending(0) == nullptr);
    assert(fixture.publication.active(0)->values[saw_index].continuous == original_saw.continuous);
    assert(fixture.publication.active(0)->values[pulse_index].continuous == original_pulse.continuous);
    const UtilityFilterRequest window{0.2f, 0.4f};
    assert(utility.prepare(window));
    assert(fixture.publication.stage_parameter(0, engine, SLATE_PARAMETER_FILTER_UTILITY_BASE, {window.base},
                                              &utility) == ControlStageStatus::staged);
    const auto* pending = fixture.publication.pending(0);
    assert(pending->prepared.utility.matches(window));
    assert(control_parameter(pending->view(), SLATE_PARAMETER_FILTER_UTILITY_WIDTH)->continuous == window.width);
}

SLATE_TEST(prepared_replacements_are_invisible_until_group_publication) {
    Fixture fixture;
    const auto* a = fixture.publication.active(0);
    const auto* b = fixture.publication.active(1);
    const auto stage_pair = [&] {
        for (uint8_t timbre = 0; timbre < timbre_count; ++timbre)
            assert(fixture.kernel.stage_replacement(timbre, engine.id, fixture.values[timbre].values,
                engine.parameter_layout->count, fixture.publication) == CoreStatus::applied);
    };
    stage_pair();
    assert(fixture.kernel.prepare_binding_transition(0, fixture.publication) == CoreStatus::applied);
    rejected_controls = &fixture.publication.pending(1)->prepared;
    preparation_status = EngineOpStatus::rejected;
    assert(fixture.kernel.prepare_binding_transition(1, fixture.publication) == CoreStatus::engine_initialization_failed);
    fixture.kernel.discard_replacements(fixture.publication);
    rejected_controls = nullptr;
    preparation_status = EngineOpStatus::applied;
    assert(fixture.publication.active(0) == a && fixture.publication.active(1) == b);
    assert(!fixture.publication.pending(0) && !fixture.publication.pending(1));
    stage_pair();
    for (uint8_t timbre = 0; timbre < timbre_count; ++timbre)
        assert(fixture.kernel.prepare_binding_transition(timbre, fixture.publication) == CoreStatus::applied);
    fixture.boundary();
    assert(fixture.publication.active(0) == a && fixture.publication.active(1) == b);
    assert(fixture.kernel.start_replacements());
    assert(fixture.kernel.finish_replacements(fixture.publication) == CoreStatus::applied);
    assert(fixture.publication.active(0)->generation == a->generation + 1 &&
           fixture.publication.active(1)->generation == b->generation + 1);
}

SLATE_TEST(deferred_replacement_prepares_like_whole_staging) {
    Fixture whole, deferred;
    assert(whole.kernel.stage_replacement(0, engine.id, whole.values[0].values, engine.parameter_layout->count,
                                          whole.publication) == CoreStatus::applied);
    uint32_t requests = 0;
    CoreStatus status;
    do {
        status = deferred.kernel.stage_replacement(0, engine.id, deferred.values[0].values,
                                                   engine.parameter_layout->count, deferred.publication, nullptr, true);
        ++requests;
        // A deferred successor stays invisible to the audio path and to other staging until it completes.
        assert(status == CoreStatus::applied || deferred.publication.pending(0) == nullptr);
    } while (status == CoreStatus::staging_continues && requests < 16);
    assert(status == CoreStatus::applied && requests > 1);
    assert(whole.publication.pending(0) != nullptr && deferred.publication.pending(0) != nullptr);
    assert(same(*whole.publication.pending(0), *deferred.publication.pending(0)));
    // Discarding between requests leaves the timbre stageable and nothing prepared.
    Fixture abandoned;
    for (uint32_t request = 0; request < 2; ++request)
        assert(abandoned.kernel.stage_replacement(0, engine.id, abandoned.values[0].values,
            engine.parameter_layout->count, abandoned.publication, nullptr, true) == CoreStatus::staging_continues);
    abandoned.kernel.discard_replacements(abandoned.publication);
    assert(abandoned.publication.pending(0) == nullptr);
    assert(abandoned.kernel.stage_replacement(0, engine.id, abandoned.values[0].values,
        engine.parameter_layout->count, abandoned.publication) == CoreStatus::applied);
    // Changed values restart the sequence instead of resuming it.
    Fixture changed;
    assert(changed.kernel.stage_replacement(0, engine.id, changed.values[0].values, engine.parameter_layout->count,
                                            changed.publication, nullptr, true) == CoreStatus::staging_continues);
    changed.values[0].set(SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_OSC_PULSE_WIDTH, 0);
    for (requests = 0; requests < 16; ++requests) {
        status = changed.kernel.stage_replacement(0, engine.id, changed.values[0].values,
            engine.parameter_layout->count, changed.publication, nullptr, true);
        if (status != CoreStatus::staging_continues) break;
    }
    Fixture reference;
    reference.values[0].set(SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_OSC_PULSE_WIDTH, 0);
    assert(status == CoreStatus::applied &&
           reference.kernel.stage_replacement(0, engine.id, reference.values[0].values,
               engine.parameter_layout->count, reference.publication) == CoreStatus::applied);
    assert(same(*changed.publication.pending(0), *reference.publication.pending(0)));
}

SLATE_TEST(stage_rejections_preserve_both_slots) {
    Fixture fixture, reference;
    fixture.values[0].set(SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_OSC_PULSE_WIDTH, 0);
    fixture.stage(); fixture.boundary();
    reference.values[0].set(SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_OSC_PULSE_WIDTH, 0);
    reference.stage(); reference.boundary();
    assert(fixture.note(0).status == CoreStatus::applied && reference.note(0).status == CoreStatus::applied);
    fixture.block(); reference.block();
    fixture.values[0].set(SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_OSC_SAW_LEVEL, .5f);
    fixture.stage();
    const auto active = *fixture.publication.active(0);
    const auto pending = *fixture.publication.pending(0);
    const auto state = fixture.state();
    const auto voice = *fixture.state().voice;
    const auto rejected = [&](ControlStageStatus status) {
        assert(status != ControlStageStatus::staged && status != ControlStageStatus::unchanged);
        assert(same(active, *fixture.publication.active(0)) && same(pending, *fixture.publication.pending(0)));
        assert(same(state, fixture.state()) && same(voice, *fixture.state().voice));
    };
    auto invalid = engine;
    invalid.id = static_cast<EngineId>(99);
    rejected(fixture.publication.stage(0, invalid, fixture.values[0].values, SLATE_ENGINE_PARAMETER_SUB_COUNT));
    invalid = engine; invalid.operations = nullptr;
    rejected(fixture.publication.stage(0, invalid, fixture.values[0].values, SLATE_ENGINE_PARAMETER_SUB_COUNT));
    invalid = engine; invalid.resources.state_alignment_bytes = 32;
    assert(fixture.publication.stage(0, invalid, fixture.values[0].values, SLATE_ENGINE_PARAMETER_SUB_COUNT) ==
        ControlStageStatus::resource_limit);
    invalid = engine; ++invalid.resources.staged_state_bytes;
    rejected(fixture.publication.stage(0, invalid, fixture.values[0].values, SLATE_ENGINE_PARAMETER_SUB_COUNT));
    invalid = engine; invalid.parameter_layout = generated_parameter_layout_for_engine(EngineId::wavetable);
    rejected(fixture.publication.stage(0, invalid, fixture.values[0].values, SLATE_ENGINE_PARAMETER_SUB_COUNT));
    for (const float value : {NAN, INFINITY, -.1f, 1.1f}) {
        fixture.values[0].set(SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_OSC_SAW_LEVEL, value);
        rejected(fixture.edit());
    }
    fixture.values[0].set(SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_OSC_SAW_LEVEL, .5f);
    fixture.values[0].set(SLATE_ENGINE_PARAMETER_SUB_FILTER_SYNTHESIS_LOWPASS_CUTOFF, .25f);
    fail_law = true;
    assert(fixture.edit() == ControlStageStatus::preparation_failed);
    fail_law = false;
    rejected(ControlStageStatus::preparation_failed);
    reference.values[0].set(SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_OSC_SAW_LEVEL, .5f);
    reference.stage(); reference.boundary(); fixture.boundary();
    float actual[frames_per_block], expected[frames_per_block];
    fixture.span(actual); reference.span(expected); assert(same(actual, expected));
}

// Delta reuse must leave the pending program, sources, envelopes and level identical to a full rebuild.
SLATE_TEST(incremental_edits_match_full_preparation) {
    Fixture fixture;
    const auto choose = [&](uint32_t parameter, int32_t choice) {
        slate_parameter_value value{};
        value.discrete = choice;
        assert(fixture.publication.stage_parameter(0, engine, parameter, value) == ControlStageStatus::staged);
    };
    const auto set = [&](uint32_t parameter, float value) {
        assert(fixture.publication.stage_parameter(0, engine, parameter, {value}) == ControlStageStatus::staged);
    };
    const auto matches_rebuild = [&] {
        const auto& pending = *fixture.publication.pending(0);
        ModulationProgram program{};
        assert(compile_modulation_program(EngineId::subtractive, pending.modulation.layout, pending.values,
                                          program));
        assert(program.route_count == pending.modulation.route_count &&
               program.destination_count == pending.modulation.destination_count);
        for (uint8_t index = 0; index < program.route_count; ++index)
            assert(program.routes[index].source == pending.modulation.routes[index].source &&
                   program.routes[index].destination == pending.modulation.routes[index].destination &&
                   program.routes[index].depth == pending.modulation.routes[index].depth);
        for (uint8_t index = 0; index < program.destination_count; ++index)
            assert(program.destinations[index].parameter == pending.modulation.destinations[index].parameter &&
                   program.destinations[index].base_composition ==
                       pending.modulation.destinations[index].base_composition);
        const auto view = pending.view();
        ModulationSourceControls sources{};
        assert(prepare_modulation_source_controls(view, pending.prepared.envelopes, sources));
        assert(same(sources, pending.prepared.modulation_sources));
        assert(sources.active_source_mask == modulation_route_sources(program, all_modulation_destinations_mask));
        PreparedEnvelopeControls envelopes{};
        assert(prepare_envelope_controls(pending.modulation.layout, pending.values, view.value_count,
                                         pending.generation, &envelopes));
        assert(same(envelopes, pending.prepared.envelopes));
        const auto* level = control_parameter(view, SLATE_PARAMETER_OUTPUT_TIMBRE_LEVEL);
        PreparedGain gain{};
        assert(level != nullptr &&
               prepare_output_gain(SLATE_PARAMETER_OUTPUT_TIMBRE_LEVEL, level->continuous, gain));
        assert(same(gain, pending.prepared.timbre_level));
    };
    choose(SLATE_PARAMETER_MOD_ROUTE_01_SOURCE, SLATE_PARAMETER_MOD_ROUTE_01_SOURCE_L1);
    choose(SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION, SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_LP_CUTOFF);
    set(SLATE_PARAMETER_MOD_ROUTE_01_DEPTH, .25f);
    fixture.boundary();
    set(SLATE_PARAMETER_ENGINE_SUB_OSC_SAW_LEVEL, .4f);
    matches_rebuild();
    fixture.boundary();
    set(SLATE_PARAMETER_MOD_LFO_1_RATE, 3.5f);
    matches_rebuild();
    fixture.boundary();
    const auto base = fixture.publication.active(0)->modulation.destinations[0].base_composition;
    set(SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF, .6f);
    matches_rebuild();
    assert(fixture.publication.pending(0)->modulation.destinations[0].base_composition != base);
    set(SLATE_PARAMETER_MOD_SEQUENCE_STEP_03, -.5f);
    matches_rebuild();
    set(SLATE_PARAMETER_ENV_AMP_ATTACK_DURATION, .3f);
    matches_rebuild();
    set(SLATE_PARAMETER_OUTPUT_TIMBRE_LEVEL, -6.f);
    matches_rebuild();
    fixture.boundary();
    set(SLATE_PARAMETER_ENV_FILTER_DECAY_DURATION, .7f);
    matches_rebuild();
}

SLATE_TEST(modulation_destinations_follow_engine_layout) {
    for (uint16_t dest = 0; dest < SLATE_MODULATION_DESTINATION_COUNT; ++dest) {
        const auto* descriptor = &slate_parameters[slate_modulation_destination_parameters[dest]];
        bool envelope = false;
        for (uint8_t engine = 0; engine < SLATE_ENGINE_PARAMETER_ENGINE_COUNT; ++engine) {
            const auto& layout = slate_engine_parameter_layouts[engine];
            for (const auto& role : slate_engine_envelope_bindings[engine])
                for (const auto field : {role.attack_index, role.decay_index, role.sustain_index, role.release_index})
                    envelope |= field < layout.count && layout.parameters[field] == descriptor;
        }
        assert(envelope == (slate_modulation_destination_is_envelope[dest] != 0));
    }
    assert(modulation_destination_available(SLATE_PARAMETER_ENGINE_SUB,
        SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_LP_CUTOFF));
    assert(!modulation_destination_available(SLATE_PARAMETER_ENGINE_SUB,
        SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_WT_FM));
    assert(modulation_destination_available(SLATE_PARAMETER_ENGINE_WAVETABLE,
        SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_WT_FM));
    assert(!modulation_destination_available(SLATE_PARAMETER_ENGINE_ACID,
        SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_WT_FM));
    assert(modulation_route_pair_available(SLATE_PARAMETER_ENGINE_SUB,
        SLATE_PARAMETER_MOD_ROUTE_01_SOURCE_L1, SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_LP_CUTOFF));
    assert(!modulation_route_pair_available(SLATE_PARAMETER_ENGINE_SUB,
        SLATE_PARAMETER_MOD_ROUTE_01_SOURCE_L1, SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_WT_FM));
}

void modulation_morph_destination_evaluates_delta(EngineId id, uint32_t context) {
    const auto* layout = generated_parameter_layout_for_engine(id);
    assert(layout != nullptr);
    assert(modulation_destination_available(layout->engine_mask,
        SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_MORPH));
    assert(modulation_route_pair_available(layout->engine_mask,
        SLATE_PARAMETER_MOD_ROUTE_01_SOURCE_L1, SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_MORPH));
    slate_parameter_value base[SLATE_ENGINE_PARAMETER_MAX_COUNT]{};
    for (uint16_t i = 0; i < layout->count; ++i)
        assert(slate_parameter_default(static_cast<uint32_t>(layout->parameters[i] - slate_parameters),
            context, &base[i]));
    const auto route = [&](slate_parameter_value* values, uint8_t row, int32_t source,
                           int32_t destination, float depth) {
        values[layout->local_indices[slate_modulation_route_source_parameters[row]]].discrete = source;
        values[layout->local_indices[slate_modulation_route_destination_parameters[row]]].discrete = destination;
        values[layout->local_indices[slate_modulation_route_depth_parameters[row]]].continuous = depth;
    };
    const auto evaluate = [&](float depth1, float depth2, float l1, float l2,
                              float expected, bool two_routes) {
        slate_parameter_value edited[SLATE_ENGINE_PARAMETER_MAX_COUNT];
        std::memcpy(edited, base, sizeof(edited));
        route(edited, 0, SLATE_MODULATION_SOURCE_LFO_1,
              SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_MORPH, depth1);
        if (two_routes)
            route(edited, 1, SLATE_MODULATION_SOURCE_LFO_2,
                  SLATE_PARAMETER_MOD_ROUTE_02_DESTINATION_MORPH, depth2);
        ModulationProgram program{};
        assert(compile_modulation_program(id, layout, edited, program));
        assert(program.route_count == (two_routes ? 2 : 1) && program.destination_count == 1);
        assert(program.morph_destination != modulation_no_destination &&
               program.morph_destination < program.destination_count);
        const auto& destination = program.destinations[program.morph_destination];
        assert(destination.parameter == SLATE_PARAMETER_MORPH_AMOUNT);
        assert(destination.base_composition == 0.0f);
        float sources[SLATE_MODULATION_SOURCE_COUNT]{};
        sources[SLATE_MODULATION_SOURCE_LFO_1] = l1;
        sources[SLATE_MODULATION_SOURCE_LFO_2] = l2;
        ModulationValues evaluated{};
        assert(evaluate_modulation(program, sources, all_modulation_destinations_mask, evaluated));
        float value = 0.0f;
        assert(find_modulation_value(evaluated, SLATE_PARAMETER_MORPH_AMOUNT, value));
        assert(std::fabs(value - expected) <= 1.0e-6f);
    };
    evaluate(0.5f, 0.0f, 0.5f, 0.0f, 0.25f, false);
    evaluate(-0.4f, 0.0f, 0.5f, 0.0f, -0.2f, false);
    evaluate(0.5f, 0.25f, 0.8f, 0.4f, 0.5f, true);
    evaluate(1.0f, 1.0f, 0.8f, 0.8f, 1.0f, true);
    evaluate(-1.0f, -1.0f, 0.8f, 0.8f, -1.0f, true);
    slate_parameter_value edited[SLATE_ENGINE_PARAMETER_MAX_COUNT];
    std::memcpy(edited, base, sizeof(edited));
    route(edited, 0, SLATE_MODULATION_SOURCE_LFO_1,
          SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_MORPH, 0.0f);
    ModulationProgram unrouted{};
    assert(compile_modulation_program(id, layout, edited, unrouted));
    assert(unrouted.route_count == 0 && unrouted.destination_count == 0 &&
           unrouted.morph_destination == modulation_no_destination);
}

SLATE_TEST(morph_route_publication_clears_removed_route) {
    Fixture fixture;
    const auto route = [&](float depth) {
        auto& values = fixture.values[0].values;
        values[SLATE_ENGINE_PARAMETER_SUB_MOD_ROUTE_01_SOURCE].discrete =
            SLATE_PARAMETER_MOD_ROUTE_01_SOURCE_MW;
        values[SLATE_ENGINE_PARAMETER_SUB_MOD_ROUTE_01_DESTINATION].discrete =
            SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_MORPH;
        values[SLATE_ENGINE_PARAMETER_SUB_MOD_ROUTE_01_DEPTH].continuous = depth;
        fixture.stage(0);
    };
    ModulationControllers modulation_controllers{};
    modulation_controllers.values[modulation_controller_index(SLATE_MODULATION_SOURCE_MOD_WHEEL)] = 0.5f;
    std::array<ModulationControllers, timbre_count> controllers{};
    controllers[0] = modulation_controllers;
    const auto prepare = [&] {
        fixture.kernel.prepare_block(fixture.publication, frames_per_block, {}, 0, {}, controllers);
    };
    route(0.0f);
    assert(fixture.publication.pending(0) != nullptr &&
           fixture.publication.pending(0)->modulation.route_count == 0 &&
           fixture.publication.pending(0)->modulation.morph_destination == modulation_no_destination);
    prepare();
    assert(fixture.publication.active(0)->modulation.route_count == 0 &&
           fixture.publication.active(0)->modulation.morph_destination == modulation_no_destination);
    assert(fixture.note(0).status == CoreStatus::applied);
    fixture.block();
    route(0.5f);
    prepare();
    assert(fixture.publication.active(0)->modulation.morph_destination != modulation_no_destination);
    fixture.block();
    route(0.0f);
    prepare();
    assert(fixture.publication.active(0)->modulation.route_count == 0 &&
           fixture.publication.active(0)->modulation.morph_destination == modulation_no_destination);
    fixture.block();
}

// Every field edit prepared from the previous snapshot equals full preparation.
void kick_pitch_and_capture(const kick::Controls& defaults) {
    auto controls = defaults;
    kick::Timbre t{};
    auto& pitch = t.pitch;
    pitch.controls = &controls;
    for (int mode : {SLATE_PARAMETER_ENGINE_KICK_TUNING_MODE_NOTE, SLATE_PARAMETER_ENGINE_KICK_TUNING_MODE_HZ,
                     SLATE_PARAMETER_ENGINE_KICK_TUNING_MODE_KEYS}) {
        pitch.mode = mode;
        for (int note = 24; note <= 60; ++note) {
            controls.note_hz = SharedPitchService::from_key(note).reference_hz;
            for (float hz : {30.f, 265.f}) {
                controls.frequency_hz = hz;
                for (int key : {0, 29, 60, 127}) {
                    pitch.key = SharedPitchService::from_key(key);
                    for (int transpose : {-36, 0, 36}) {
                        controls.transpose = transpose;
                        pitch.target = pitch.base();
                        const bool keys = mode == SLATE_PARAMETER_ENGINE_KICK_TUNING_MODE_KEYS;
                        const float expected = keys ?
                            SharedPitchService::from_key(std::clamp(key + transpose, 0, 127)).reference_hz :
                            mode == SLATE_PARAMETER_ENGINE_KICK_TUNING_MODE_NOTE ? controls.note_hz : hz;
                        assert(pitch.target == expected && pitch.tracking() == (keys ? pitch.key.key_norm : 0));
                        for (float bend : {-2.f, 2.f}) {
                            pitch.bend = bend;
                            pitch.stage_modulation_pitch(5);
                            const double ratio = std::exp2((bend + 5.0) / 12.0);
                            assert(std::fabs(pitch.frequency() / expected - ratio) < 0.00001);
                        }
                    }
                }
            }
        }
    }
    controls = defaults;
    pitch.target = defaults.note_hz;
    pitch.bend = pitch.offset = 0;
    ModulationValues routes{};
    const auto set = [&](uint16_t parameter, float value) {
        const auto row = routes.count++;
        routes.signature |= ModulationValues::parameter_signature(parameter);
        routes.present |= 1u << row;
        routes.parameters[row] = parameter;
        routes.native_values[row] = value;
    };
    set(SLATE_PARAMETER_ENGINE_KICK_SWEEP_DEPTH, 12);
    set(SLATE_PARAMETER_ENGINE_KICK_SWEEP_DROP, 0.01f);
    set(SLATE_PARAMETER_ENGINE_KICK_SWEEP_SETTLE, 0.1f);
    set(SLATE_PARAMETER_ENGINE_KICK_CLICK_BALANCE, 1);
    set(SLATE_PARAMETER_ENGINE_KICK_CLICK_TONE, 12000);
    set(SLATE_PARAMETER_ENGINE_KICK_CLICK_DECAY, 0.02f);
    set(SLATE_PARAMETER_ENGINE_KICK_CLICK_FALL, 3);
    set(SLATE_PARAMETER_ENGINE_KICK_BODY_LEVEL, 0);
    assert(routes.count == SLATE_MODULATION_ROUTE_COUNT);
    kick::KickArticulation::trigger(t, EnvelopeActionKind::trigger, routes);
    auto& hit = t.source.active;
    const auto& sweep = hit.oscillators.sweep;
    assert(std::fabs(sweep.active.value - 2) < 0.00001f);
    assert(sweep.active.remaining == kick::intervals(0.01f) && sweep.settle.frames == kick::intervals(0.1f));
    assert(hit.click.strike_gain == 0 && hit.click.noise_gain > 0 && hit.click.fall == 3);
    assert(hit.click.decay.remaining == kick::intervals(0.02f));
    assert(hit.click.increment == 12000 * kick::words_per_hz && hit.live.levels.body == 0);
    t.source.pending_entry = false;
    assert(kick::KickArticulation::apply_source(t, {}));
    assert(hit.click.increment == 12000 * kick::words_per_hz && hit.click.fall == 3);
    assert(hit.current(0).body > 0 && hit.current(0).body < defaults.live.levels.body);
    assert(hit.current(frames_per_block - 1).body == defaults.live.levels.body);
    t.accented = true;
    for (float boost : {0.f, 1.f}) {
        controls.accent_shape = controls.accent_click = boost;
        for (float level : {0.f, 0.8f}) {
            controls.live.levels.click = controls.live.levels.shape = level;
            kick::KickArticulation::trigger(t, EnvelopeActionKind::trigger, {});
            assert(hit.live.levels.click == std::min(1.f, level * (1 + boost)));
            assert(hit.live.levels.shape == std::min(1.f, level + boost));
        }
    }
}

SLATE_TEST(kick_note_lifecycle) {
    const auto& engine = *ProductionEngineSet::find(EngineId::kick);
    for (const auto& other : ProductionEngineSet::entries)
        assert(compatible_engine_pair(EngineId::kick, other.id) && compatible_engine_pair(other.id, EngineId::kick));
    for (const int mode : {SLATE_PARAMETER_ENGINE_KICK_TUNING_MODE_NOTE, SLATE_PARAMETER_ENGINE_KICK_TUNING_MODE_HZ,
                           SLATE_PARAMETER_ENGINE_KICK_TUNING_MODE_KEYS}) {
        BasicSynthesisKernel<EngineSet<KickEngine>> kernel{};
        ControlPublication publication{};
        kernel.initialize();
        publication.initialize();
        assert(kernel.request_binding(0, EngineId::kick) == CoreStatus::applied);
        slate_parameter_value values[SLATE_ENGINE_PARAMETER_KICK_COUNT]{};
        assert(generated_defaults(engine, values));
        values[SLATE_ENGINE_PARAMETER_KICK_ENGINE_KICK_TUNING_MODE].discrete = mode;
        values[SLATE_ENGINE_PARAMETER_KICK_FILTER_SYNTHESIS_LOWPASS_TRACK].continuous = 1;
        assert(publication.stage(0, engine, values, engine.parameter_layout->count) == ControlStageStatus::staged);
        auto& state = *static_cast<kick::Timbre*>(KernelStateProbe::timbre_state(kernel, 0));
        const auto boundary = [&] { kernel.prepare_block(publication, frames_per_block); };
        const auto note = [&](StepKind step, uint8_t key, uint8_t flags, uint16_t offset) {
            const TimedEngineNoteAction action{{kernel.bound_generation(0), EngineActionKind::step, step,
                step == StepKind::note ? SharedPitchService::from_key(key) : ResolvedPitch{}, 100, flags, 0}, offset};
            const auto outcome = step == StepKind::note ?
                kernel.admit_note(0, action, frames_per_block).status :
                kernel.apply_to_handle(0, kernel.primary_handle(0), action, frames_per_block).status;
            if (outcome != CoreStatus::applied)
                std::fprintf(stderr, "Kick mode %d step %u offset %u status %u\n", mode,
                             unsigned(step), offset, unsigned(outcome));
            assert(outcome == CoreStatus::applied);
        };
        float samples[frames_per_block]{};
        const auto span = [&](uint16_t offset, uint16_t frames) {
            render_mono_for_test(kernel, samples, frames, {frames_per_block, offset});
            for (uint16_t i = 0; i < frames; ++i) assert(std::isfinite(samples[i]));
        };
        boundary();
        note(StepKind::note, 60, 0, 0);
        const bool keys = mode == SLATE_PARAMETER_ENGINE_KICK_TUNING_MODE_KEYS;
        if (keys) kick_pitch_and_capture(*state.pitch.controls);
        const float initial = mode == SLATE_PARAMETER_ENGINE_KICK_TUNING_MODE_HZ ? 43.65f :
            SharedPitchService::from_key(keys ? 60 : 29).reference_hz;
        assert(std::fabs(state.pitch.frequency() - initial) < 0.0001f);
        span(0, 11);
        const auto left = state.source.active.body.attack_left;
        note(StepKind::tie, 60, 0, 11);
        span(11, 5);
        note(StepKind::note, 84, slide, 16);
        span(16, 16);
        assert(state.source.active.body.attack_left == left - 21 && state.source.overlap == 0);
        assert(keys ? state.pitch.frequency() > initial : state.pitch.frequency() == initial);
        assert(state.pitch.tracking() == (keys ? SharedPitchService::from_key(84).key_norm : 0));
        boundary();
        note(StepKind::note, 60, accent, 0);
        assert(state.source.overlap == frames_per_block);
        assert(std::fabs(state.source.active.live.levels.click - 0.25f) < 0.00001f);
        span(0, frames_per_block);
        for (uint8_t raw : {1, 64, 100, 101, 127}) {
            boundary();
            span(0, 31);
            const NoteVelocity velocity{raw};
            const auto flags = static_cast<uint8_t>(velocity.accents() ? accent : 0);
            const TimedEngineNoteAction hit{{kernel.bound_generation(0), EngineActionKind::note_on, StepKind::none,
                SharedPitchService::from_key(60), velocity, flags, 0}, 31};
            assert(kernel.admit_note(0, hit, frames_per_block).status == CoreStatus::applied);
            const auto& levels = state.source.active.live.levels;
            assert(std::fabs(levels.click - (raw > 100 ? 0.25f : 0.2f)) < 0.00001f);
            assert(std::fabs(levels.shape - (raw > 100 ? 0.35f : 0.2f)) < 0.00001f);
            span(31, 1);
        }
        kernel.cycle_solo_layer(0);
        boundary();
        span(0, frames_per_block);
        const auto& levels = state.source.active.live.levels;
        assert(levels.body == 0.75f && levels.punch == 0 && levels.click == 0);
        assert(publication.pending(0) == nullptr);
        boundary();
        note(StepKind::rest, 60, 0, 0);
        span(0, frames_per_block);
        assert(state.source.sounding && kernel.member_count(0) == 1);
        for (int i = 0; i < 1000 && kernel.member_count(0); ++i) {
            boundary();
            span(0, frames_per_block);
            kernel.reconcile_lifecycle();
        }
        assert(kernel.member_count(0) == 0);
    }
}

// A retrigger fades the previous hit under the new note's gain, which ramps from the attained gain over the
// fade, so a velocity or Accent change bends the join instead of stepping it.
SLATE_TEST(kick_retrigger_gain_join) {
    const auto& engine = *ProductionEngineSet::find(EngineId::kick);
    constexpr uint8_t settle_blocks = 3;
    constexpr uint16_t join_frames = 4;
    struct Join { float before; float after[join_frames]; };
    const auto play = [&](NoteVelocity velocity, bool accented) {
        BasicSynthesisKernel<EngineSet<KickEngine>> kernel{};
        ControlPublication publication{};
        kernel.initialize();
        publication.initialize();
        assert(kernel.request_binding(0, EngineId::kick) == CoreStatus::applied);
        slate_parameter_value values[SLATE_ENGINE_PARAMETER_KICK_COUNT]{};
        assert(generated_defaults(engine, values));
        values[SLATE_ENGINE_PARAMETER_KICK_ENGINE_SUB_VELOCITY_VCA_DEPTH].continuous = 1;
        // Accent then changes only the VCA level, not the new hit's Click, Punch shape or filter.
        values[SLATE_ENGINE_PARAMETER_KICK_ENGINE_KICK_ACCENT_CLICK].continuous = 0;
        values[SLATE_ENGINE_PARAMETER_KICK_ENGINE_KICK_ACCENT_SHAPE].continuous = 0;
        values[SLATE_ENGINE_PARAMETER_KICK_ACCENT_FILTER].continuous = 0;
        assert(publication.stage(0, engine, values, engine.parameter_layout->count) == ControlStageStatus::staged);
        const auto hit = [&](NoteVelocity v, uint8_t flags) {
            const TimedEngineNoteAction action{{kernel.bound_generation(0), EngineActionKind::note_on, StepKind::none,
                SharedPitchService::from_key(36), v, flags, 0}, 0};
            assert(kernel.admit_note(0, action, frames_per_block).status == CoreStatus::applied);
        };
        float samples[frames_per_block]{};
        kernel.prepare_block(publication, frames_per_block);
        hit(NoteVelocity{100}, 0);
        for (uint8_t block = 0; block < settle_blocks; ++block) {
            render_mono_for_test(kernel, samples, frames_per_block, {frames_per_block, 0});
            kernel.prepare_block(publication, frames_per_block);
        }
        Join join{samples[frames_per_block - 1], {}};
        hit(velocity, static_cast<uint8_t>(accented ? accent : 0));
        render_mono_for_test(kernel, samples, frames_per_block, {frames_per_block, 0});
        std::copy_n(samples, join_frames, join.after);
        return join;
    };
    const auto reference = play(NoteVelocity{100}, false);
    assert(std::fabs(reference.before) > 0.01f);
    for (const auto& [velocity, accented] : {std::pair<uint8_t, bool>{1, false}, {127, false}, {100, true}}) {
        const auto changed = play(NoteVelocity{velocity}, accented);
        assert(changed.before == reference.before);
        assert(changed.after[join_frames - 1] != reference.after[join_frames - 1]);
        // The gain moves at most 1/32 of its change per frame from the attained value.
        for (uint16_t i = 0; i < join_frames; ++i) {
            const float bound = std::fabs(reference.after[i]) * static_cast<float>(i + 1) /
                                static_cast<float>(frames_per_block) * 2.0f + 1e-6f;
            if (std::fabs(changed.after[i] - reference.after[i]) > bound)
                std::fprintf(stderr, "Kick join velocity %u accent %d frame %u: %g vs %g\n", velocity, accented,
                             i, changed.after[i], reference.after[i]);
            assert(std::fabs(changed.after[i] - reference.after[i]) <= bound);
        }
    }
}

// Note Off leaves the one-shot running, a slide needs an open gate and a hit plays its note-entry routes.
SLATE_TEST(kick_gate_and_entry_routes) {
    const auto& engine = *ProductionEngineSet::find(EngineId::kick);
    const auto with = [&](std::initializer_list<std::pair<uint32_t, slate_parameter_value>> edits, const auto& check) {
        BasicSynthesisKernel<EngineSet<KickEngine>> kernel{};
        ControlPublication publication{};
        kernel.initialize();
        publication.initialize();
        assert(kernel.request_binding(0, EngineId::kick) == CoreStatus::applied);
        slate_parameter_value values[SLATE_ENGINE_PARAMETER_KICK_COUNT]{};
        assert(generated_defaults(engine, values));
        for (const auto& edit : edits) values[engine.parameter_layout->local_indices[edit.first]] = edit.second;
        assert(publication.stage(0, engine, values, engine.parameter_layout->count) == ControlStageStatus::staged);
        check(kernel, publication, *static_cast<kick::Timbre*>(KernelStateProbe::timbre_state(kernel, 0)));
    };
    const auto action = [](const auto& kernel, EngineActionKind kind, uint8_t key, uint8_t flags, uint16_t offset) {
        const bool off = kind == EngineActionKind::note_off;
        return TimedEngineNoteAction{{kernel.bound_generation(0), kind,
            kind == EngineActionKind::step ? StepKind::note : StepKind::none,
            off ? ResolvedPitch{} : SharedPitchService::from_key(key), off ? uint8_t{0} : nominal_step_velocity, flags, 0}, offset};
    };
    float samples[frames_per_block]{};
    with({}, [&](auto& kernel, auto& publication, auto& state) {
        const auto block = [&] {
            kernel.prepare_block(publication, frames_per_block);
            render_mono_for_test(kernel, samples, frames_per_block, {frames_per_block, 0});
            kernel.reconcile_lifecycle();
            return *std::max_element(samples, samples + frames_per_block);
        };
        kernel.prepare_block(publication, frames_per_block);
        assert(kernel.admit_note(0, action(kernel, EngineActionKind::note_on, 60, 0, 0), frames_per_block).status ==
               CoreStatus::applied);
        block();
        kernel.prepare_block(publication, frames_per_block);
        assert(kernel.apply_to_handle(0, kernel.primary_handle(0),
            action(kernel, EngineActionKind::note_off, 0, 0, 0), frames_per_block).status == CoreStatus::applied);
        assert(kernel.member_count(0) == 1 && state.source.sounding);
        float peak = 0;
        unsigned blocks = 0;
        for (; blocks < 2000 && kernel.member_count(0); ++blocks) peak = std::max(peak, block());
        assert(peak > 0.1f && blocks > 800 && kernel.member_count(0) == 0);
        // A slid step without an open gate starts a hit, also while the released one decays.
        for (int hit = 0; hit < 2; ++hit) {
            kernel.prepare_block(publication, frames_per_block);
            const auto started = kernel.admit_note(0, action(kernel, EngineActionKind::step, 60, slide, 0), frames_per_block);
            assert(started.status == CoreStatus::applied && state.source.sounding &&
                   state.source.active.body.pending_hold && state.source.overlap == frames_per_block);
            block();
            kernel.prepare_block(publication, frames_per_block);
            assert(kernel.apply_to_handle(0, started.handle, action(kernel, EngineActionKind::note_off, 0, 0, 0),
                                          frames_per_block).status == CoreStatus::applied);
        }
    });
    const auto amount = [](float value) { slate_parameter_value v{}; v.continuous = value; return v; };
    // A repeated hit keeps the onset of the first one, including the single-frame Tap impulse.
    with({{SLATE_PARAMETER_ENGINE_KICK_BODY_LEVEL, amount(0)}, {SLATE_PARAMETER_ENGINE_KICK_CLICK_LEVEL, amount(1)},
          {SLATE_PARAMETER_ENGINE_KICK_PUNCH_DECAY, amount(0.01f)}},
         [&](auto& kernel, auto& publication, auto&) {
        float first[frames_per_block]{};
        kernel.prepare_block(publication, frames_per_block);
        render_mono_for_test(kernel, samples, frames_per_block, {frames_per_block, 0});
        for (int hit = 0; hit < 2; ++hit) {
            kernel.prepare_block(publication, frames_per_block);
            assert(kernel.admit_note(0, action(kernel, EngineActionKind::note_on, 60, 0, 0), frames_per_block).status ==
                   CoreStatus::applied);
            render_mono_for_test(kernel, samples, frames_per_block, {frames_per_block, 0});
            if (hit == 0) std::memcpy(first, samples, sizeof(first));
            for (int wait = 0; hit == 0 && wait < 40; ++wait) {
                float rest[frames_per_block];
                kernel.prepare_block(publication, frames_per_block);
                render_mono_for_test(kernel, rest, frames_per_block, {frames_per_block, 0});
                kernel.reconcile_lifecycle();
            }
            assert(kernel.member_count(0) == 1);
        }
        for (uint16_t i = 0; i < frames_per_block; ++i) assert(std::fabs(samples[i] - first[i]) < 0.0001f);
    });
    const auto choice = [](int32_t value) { slate_parameter_value v{}; v.discrete = value; return v; };
    with({{SLATE_PARAMETER_MOD_ROUTE_01_SOURCE, choice(SLATE_PARAMETER_MOD_ROUTE_01_SOURCE_KEY)},
          {SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION, choice(SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_KICK_BODY)},
          {SLATE_PARAMETER_MOD_ROUTE_01_DEPTH, amount(-0.5f)},
          {SLATE_PARAMETER_MOD_ROUTE_02_SOURCE, choice(SLATE_PARAMETER_MOD_ROUTE_02_SOURCE_KEY)},
          {SLATE_PARAMETER_MOD_ROUTE_02_DESTINATION, choice(SLATE_PARAMETER_MOD_ROUTE_02_DESTINATION_LP_CUTOFF)},
          {SLATE_PARAMETER_MOD_ROUTE_02_DEPTH, amount(-0.5f)},
          {SLATE_PARAMETER_MOD_ROUTE_03_SOURCE, choice(SLATE_PARAMETER_MOD_ROUTE_03_SOURCE_FE)},
          {SLATE_PARAMETER_MOD_ROUTE_03_DESTINATION, choice(SLATE_PARAMETER_MOD_ROUTE_03_DESTINATION_KICK_PNCH)},
          {SLATE_PARAMETER_MOD_ROUTE_03_DEPTH, amount(-0.5f)}},
         [&](auto& kernel, auto& publication, auto& state) {
        const auto& levels = state.source.active.live.levels;
        const auto hit = [&](uint8_t key, uint8_t flags, uint16_t offset) {
            assert(kernel.admit_note(0, action(kernel, EngineActionKind::step, key, flags, offset),
                                     frames_per_block).status == CoreStatus::applied);
        };
        for (int i = 0; i < 5; ++i) {
            for (int wait = 0; wait < 21; ++wait) {
                kernel.prepare_block(publication, frames_per_block);
                render_mono_for_test(kernel, samples, frames_per_block, {frames_per_block, 0});
            }
            kernel.prepare_block(publication, frames_per_block);
            render_mono_for_test(kernel, samples, 16, {frames_per_block, 0});
            // The FILTER envelope restarts at zero, so the new hit enters at the authored Punch level.
            hit(84, 0, 16);
            assert(std::fabs(levels.punch - 0.7f) < 0.00001f);
            const float high = levels.body;
            render_mono_for_test(kernel, samples, 4, {frames_per_block, 16});
            hit(36, 0, 20);
            assert(std::fabs(levels.punch - 0.7f) < 0.00001f && levels.body - high > 0.05f);
            render_mono_for_test(kernel, samples, 4, {frames_per_block, 20});
            hit(84, slide, 24);
            assert(levels.body == high);
            render_mono_for_test(kernel, samples, 8, {frames_per_block, 24});
        }
    });
}

void source_reuse_matches_full_preparation(EngineId id, uint32_t context) {
    const auto* layout = generated_parameter_layout_for_engine(id);
    const auto prepare_engine = ProductionEngineSet::find(id)->operations->prepare_controls;
    slate_parameter_value base[SLATE_ENGINE_PARAMETER_MAX_COUNT]{};
    for (uint16_t i = 0; i < layout->count; ++i)
        assert(slate_parameter_default(static_cast<uint32_t>(layout->parameters[i] - slate_parameters), context, &base[i]));
    ModulationProgram cached_program{};
    assert(compile_modulation_program(id, layout, base, cached_program));
    PreparedControls cached{1, base, layout->count, &cached_program};
    PreparedSoundControls cached_sound{};
    assert(prepare_sound_controls(cached, nullptr, prepare_engine, cached_sound));
    cached.sound = &cached_sound;
    const auto edited_sound = [&](uint32_t parameter, slate_parameter_value value, bool reuse) {
        slate_parameter_value edited[SLATE_ENGINE_PARAMETER_MAX_COUNT];
        std::memcpy(edited, base, sizeof(edited));
        edited[layout->local_indices[parameter]] = value;
        ModulationProgram program{};
        assert(compile_modulation_program(id, layout, edited, program));
        const PreparedControls input{2, edited, layout->count, &program};
        ParameterDelta delta;
        delta.count = 1;
        delta.parameters[0] = static_cast<uint16_t>(parameter);
        PreparedSoundControls output{};
        assert(prepare_sound_controls(input, &cached_sound, prepare_engine, output,
                                      reuse ? &cached : nullptr, nullptr, nullptr, reuse ? &delta : nullptr));
        return output;
    };
    uint16_t compared = 0;
    for (uint16_t index = 0; index < layout->count; ++index) {
        const auto parameter = static_cast<uint32_t>(layout->parameters[index] - slate_parameters);
        const auto& descriptor = slate_parameters[parameter];
        for (const float bound : {descriptor.maximum, descriptor.minimum}) {
            slate_parameter_value value{};
            if (descriptor.type == SLATE_PARAMETER_CONTINUOUS) value.continuous = bound;
            else value.discrete = static_cast<int32_t>(bound);
            // The publication resolves the coupled Utility pair before preparation.
            if (parameter == SLATE_PARAMETER_FILTER_UTILITY_BASE) value.continuous = descriptor.minimum;
            if (parameter == SLATE_PARAMETER_FILTER_UTILITY_WIDTH) value.continuous = .5f;
            if (same(value, base[index]) || !slate_parameter_validate(parameter, value)) continue;
            const auto full = edited_sound(parameter, value, false);
            const auto reused = edited_sound(parameter, value, true);
            assert(same(full.engine_storage, reused.engine_storage) && same(full.pitch, reused.pitch) &&
                   same(full.utility, reused.utility) && same(full.neutral_lowpass, reused.neutral_lowpass) &&
                   same(full.envelopes, reused.envelopes) && same(full.modulation_sources, reused.modulation_sources));
            if (id == EngineId::fm) {
                if (const auto* field = fm_route_field(static_cast<uint16_t>(parameter))) {
                    assert(field->value == index);
                    auto expected = fm_prepared(cached_sound).source;
                    expected.routes[field->source][field->destination] = bound;
                    assert(same(expected, fm_prepared(reused).source));
                    FmTimbre timbre{};
                    timbre.sound = &reused;
                    auto& live = timbre.modulation.values;
                    live.present = 1;
                    live.parameters[0] = field->parameter;
                    for (const float depth : {-24.0f, 4.5f, 24.0f}) {
                        live.native_values[0] = depth;
                        assert(FmArticulation::apply_source(timbre, {}));
                        expected.routes[field->source][field->destination] =
                            depth < descriptor.minimum ? descriptor.minimum :
                            depth > descriptor.maximum ? descriptor.maximum : depth;
                        assert(same(expected, timbre.modulated_source));
                    }
                    live.native_values[0] = std::numeric_limits<float>::quiet_NaN();
                    assert(!FmArticulation::apply_source(timbre, {}));
                    live.parameters[0] = SLATE_PARAMETER_ENGINE_FM_OP1_PULSE_WIDTH;
                    for (const float width : {-0.1f, 0.f, 1.f, 1.1f}) {
                        live.native_values[0] = width;
                        assert(FmArticulation::apply_source(timbre, {}) == (width >= 0 && width <= 1));
                    }
                }
            }
            ++compared;
        }
    }
    assert(compared >= layout->count / 2u);
}

void morph_section_reuse_matches_full_preparation(EngineId id, uint32_t context) {
    const auto* layout = generated_parameter_layout_for_engine(id);
    const auto prepare_engine = ProductionEngineSet::find(id)->operations->prepare_controls;
    slate_parameter_value base[SLATE_ENGINE_PARAMETER_MAX_COUNT]{};
    slate_parameter_value alt[SLATE_ENGINE_PARAMETER_MAX_COUNT]{};
    for (uint16_t i = 0; i < layout->count; ++i) {
        const auto pid = static_cast<uint32_t>(layout->parameters[i] - slate_parameters);
        assert(slate_parameter_default(pid, context, &base[i]));
        alt[i] = base[i];
        const auto& desc = slate_parameters[pid];
        if (desc.type == SLATE_PARAMETER_CONTINUOUS) {
            const float candidate = base[i].continuous != desc.maximum ? desc.maximum : desc.minimum;
            slate_parameter_value v{};
            v.continuous = candidate;
            if (pid == SLATE_PARAMETER_FILTER_UTILITY_BASE) v.continuous = desc.minimum;
            if (pid == SLATE_PARAMETER_FILTER_UTILITY_WIDTH) v.continuous = .5f;
            if (slate_parameter_validate(pid, v)) alt[i] = v;
        }
    }
    ModulationProgram cached_program{};
    assert(compile_modulation_program(id, layout, base, cached_program));
    PreparedControls cached{1, base, layout->count, &cached_program};
    PreparedSoundControls cached_sound{};
    assert(prepare_sound_controls(cached, nullptr, prepare_engine, cached_sound));
    cached.sound = &cached_sound;

    const auto check_subset = [&](SectionMask mask) {
        slate_parameter_value edited[SLATE_ENGINE_PARAMETER_MAX_COUNT];
        std::memcpy(edited, base, sizeof(edited));
        for (uint16_t i = 0; i < layout->count; ++i) {
            const auto pid = static_cast<uint32_t>(layout->parameters[i] - slate_parameters);
            const bool is_env = envelope_parameter(layout, pid);
            const bool is_mod = modulation_source_input(pid);
            const bool is_route = modulation_route_field(pid);
            const bool is_util = pid == SLATE_PARAMETER_FILTER_UTILITY_BASE ||
                                 pid == SLATE_PARAMETER_FILTER_UTILITY_WIDTH;
            const bool is_level = pid == SLATE_PARAMETER_OUTPUT_TIMBRE_LEVEL ||
                                  pid == SLATE_PARAMETER_ACCENT_LEVEL ||
                                  pid == SLATE_PARAMETER_ACCENT_FILTER ||
                                  pid == SLATE_PARAMETER_ENGINE_PITCH_OFFSET ||
                                  pid == SLATE_PARAMETER_VCA_GAIN ||
                                  pid == SLATE_PARAMETER_ENGINE_SUB_VELOCITY_VCA_DEPTH ||
                                  pid == SLATE_PARAMETER_ENGINE_SUB_VELOCITY_VCF_DEPTH;
            const bool is_filter = pid == SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF ||
                                   pid == SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_RESONANCE ||
                                   pid == SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_TRACK ||
                                   pid == SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_TYPE ||
                                   pid == SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_DRIVE ||
                                   pid == SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_DRIVE_TYPE ||
                                   pid == SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_BASS_COMP ||
                                   pid == SLATE_PARAMETER_ENV_FILTER_AMOUNT;
            const bool is_pitch = pid == SLATE_PARAMETER_ENGINE_SUB_PITCH_BEND_RANGE ||
                                  pid == SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_PORTAMENTO_TIME ||
                                  pid == SLATE_PARAMETER_ENGINE_WT_PITCH_BEND_RANGE ||
                                  pid == SLATE_PARAMETER_ENGINE_WT_ARTICULATION_PORTAMENTO_TIME ||
                                  pid == SLATE_PARAMETER_ENGINE_FM_PITCH_BEND_RANGE ||
                                  pid == SLATE_PARAMETER_ENGINE_FM_ARTICULATION_PORTAMENTO_TIME ||
                                  pid == SLATE_PARAMETER_ENGINE_KICK_TUNE_FREQUENCY;
            const bool is_engine_source = !is_env && !is_mod && !is_route && !is_util && !is_level && !is_filter &&
                                          !is_pitch && pid != SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE &&
                                          slate_parameters[pid].midi_scope == SLATE_PARAMETER_MIDI_SCOPE_TIMBRE &&
                                          slate_parameters[pid].type == SLATE_PARAMETER_CONTINUOUS;
            const bool include =
                (mask.envelopes && is_env) ||
                (mask.mod_sources && is_mod) ||
                (mask.utility && is_util) ||
                (mask.level && is_level) ||
                (mask.filter && is_filter) ||
                (mask.engine_pitch && is_pitch) ||
                (mask.engine_source && is_engine_source);
            if (include) edited[i] = alt[i];
        }
        ModulationProgram program{};
        assert(compile_modulation_program(id, layout, edited, program));
        const PreparedControls input{2, edited, layout->count, &program};
        PreparedSoundControls full{};
        assert(prepare_sound_controls(input, &cached_sound, prepare_engine, full));
        PreparedSoundControls stepwise{};
        assert(prepare_sound_controls(input, &cached_sound, prepare_engine, stepwise, &cached, nullptr, nullptr,
                                      nullptr, PreparationPart::head, &mask));
        assert(prepare_sound_controls(input, &cached_sound, prepare_engine, stepwise, &cached, nullptr, nullptr,
                                      nullptr, PreparationPart::sources, &mask));
        assert(prepare_sound_controls(input, &cached_sound, prepare_engine, stepwise, &cached, nullptr, nullptr,
                                      nullptr, PreparationPart::common, &mask));
        assert(prepare_sound_controls(input, &cached_sound, prepare_engine, stepwise, &cached, nullptr, nullptr,
                                      nullptr, PreparationPart::engine, &mask));
        assert(same(full.engine_storage, stepwise.engine_storage) &&
               same(full.pitch, stepwise.pitch) &&
               same(full.utility, stepwise.utility) &&
               same(full.neutral_lowpass, stepwise.neutral_lowpass) &&
               same(full.envelopes, stepwise.envelopes) &&
               same(full.modulation_sources, stepwise.modulation_sources) &&
               full.accent_level_db == stepwise.accent_level_db &&
               full.accent_gain == stepwise.accent_gain &&
               full.accent_filter == stepwise.accent_filter &&
               full.pitch_offset == stepwise.pitch_offset &&
               full.velocity_vca_depth == stepwise.velocity_vca_depth &&
               full.velocity_vcf_depth == stepwise.velocity_vcf_depth &&
               full.vca_gain == stepwise.vca_gain &&
               same(full.timbre_level, stepwise.timbre_level));
    };
    check_subset(SectionMask{true, false, false, false, false, false, false, false, false});
    check_subset(SectionMask{false, true, false, false, false, false, false, false, false});
    check_subset(SectionMask{false, false, false, true, false, false, false, false, false});
    check_subset(SectionMask{false, false, false, false, true, false, false, false, false});
    check_subset(SectionMask{false, false, false, false, false, true, false, false, false});
    check_subset(SectionMask{false, false, false, false, false, false, true, false, false});
    check_subset(SectionMask{false, false, false, false, false, false, false, true, false});
    check_subset(SectionMask::all());
}

// With every route active, a route or destination-base edit compiled from the previous program equals a full compile.
SLATE_TEST(route_edits_match_full_compilation) {
    const auto* layout = generated_parameter_layout_for_engine(EngineId::fm);
    slate_parameter_value base[SLATE_ENGINE_PARAMETER_FM_COUNT]{};
    for (uint16_t i = 0; i < layout->count; ++i)
        assert(slate_parameter_default(static_cast<uint32_t>(layout->parameters[i] - slate_parameters),
            SLATE_CONTEXT_FM_NEUTRAL, &base[i]));
    constexpr int32_t source = SLATE_PARAMETER_MOD_ROUTE_01_SOURCE_L1;
    int32_t destinations[SLATE_MODULATION_ROUTE_COUNT + 1u]{};
    uint8_t found = 0;
    for (int32_t choice = 0; choice < static_cast<int32_t>(SLATE_MODULATION_DESTINATION_COUNT); ++choice)
        if (found <= SLATE_MODULATION_ROUTE_COUNT &&
            modulation_route_pair_available(SLATE_PARAMETER_ENGINE_FM, source, choice)) destinations[found++] = choice;
    assert(found == SLATE_MODULATION_ROUTE_COUNT + 1u);
    for (uint8_t route = 0; route < SLATE_MODULATION_ROUTE_COUNT; ++route) {
        base[layout->local_indices[slate_modulation_route_source_parameters[route]]].discrete = source;
        // The last two routes share a destination.
        base[layout->local_indices[slate_modulation_route_destination_parameters[route]]].discrete =
            destinations[route + 1u == SLATE_MODULATION_ROUTE_COUNT ? route - 1u : route];
        base[layout->local_indices[slate_modulation_route_depth_parameters[route]]].continuous = .25f;
    }
    ModulationProgram previous{};
    assert(compile_modulation_program(EngineId::fm, layout, base, previous));
    assert(previous.route_count == SLATE_MODULATION_ROUTE_COUNT);
    uint32_t refreshed = 0;
    const auto check = [&](uint32_t parameter, slate_parameter_value value) {
        slate_parameter_value edited[SLATE_ENGINE_PARAMETER_FM_COUNT];
        std::memcpy(edited, base, sizeof(edited));
        edited[layout->local_indices[parameter]] = value;
        ParameterDelta delta;
        delta.count = 1;
        delta.parameters[0] = static_cast<uint16_t>(parameter);
        ModulationProgram full{}, reused{};
        assert(compile_modulation_program(EngineId::fm, layout, edited, full));
        assert(compile_modulation_program(EngineId::fm, layout, edited, reused, &previous, &delta));
        assert(same(full, reused));
        if (refresh_modulation_program(previous, delta, edited, reused)) {
            assert(same(full, reused));
            ++refreshed;
        }
        ModulationProgram bases{};
        const bool route_field = modulation_route_field(parameter);
        const bool unchanged = edited[layout->local_indices[parameter]].discrete ==
                               base[layout->local_indices[parameter]].discrete;
        if (refresh_modulation_bases(previous, base, edited, bases)) {
            assert(!route_field || unchanged);
            assert(same(full, bases));
        } else {
            assert(route_field && !unchanged);
        }
    };
    for (uint8_t route = 0; route < SLATE_MODULATION_ROUTE_COUNT; ++route) {
        for (const float depth : {0.f, -.5f, 1.f}) check(slate_modulation_route_depth_parameters[route], {depth});
        slate_parameter_value choice{};
        choice.discrete = SLATE_PARAMETER_MOD_ROUTE_01_SOURCE_L2;
        check(slate_modulation_route_source_parameters[route], choice);
        choice.discrete = SLATE_MODULATION_SOURCE_COUNT;
        check(slate_modulation_route_source_parameters[route], choice);
        for (const int32_t destination : {destinations[0], destinations[SLATE_MODULATION_ROUTE_COUNT],
                                          static_cast<int32_t>(SLATE_MODULATION_DESTINATION_COUNT)}) {
            choice.discrete = destination;
            check(slate_modulation_route_destination_parameters[route], choice);
        }
    }
    for (const auto& destination : previous.destinations) {
        const auto& descriptor = slate_parameters[destination.parameter];
        if (destination.parameter != 0 && descriptor.type == SLATE_PARAMETER_CONTINUOUS)
            check(destination.parameter, {descriptor.maximum});
    }
    // Both nonzero depths of every route, and the destination bases.
    assert(refreshed >= 2u * SLATE_MODULATION_ROUTE_COUNT);
    {
        // Every destination base changes at once, as in one morph step.
        slate_parameter_value edited[SLATE_ENGINE_PARAMETER_FM_COUNT];
        std::memcpy(edited, base, sizeof(edited));
        for (uint8_t index = 0; index < previous.destination_count; ++index) {
            const auto parameter = previous.destinations[index].parameter;
            if (slate_parameters[parameter].type == SLATE_PARAMETER_CONTINUOUS)
                edited[layout->local_indices[parameter]].continuous = slate_parameters[parameter].maximum;
        }
        ModulationProgram full{}, bases{};
        assert(compile_modulation_program(EngineId::fm, layout, edited, full));
        assert(refresh_modulation_bases(previous, base, edited, bases));
        assert(same(full, bases));
    }

    // Inactive rows shift the compiled indices, including routes sharing a destination.
    const auto first = slate_modulation_route_depth_parameters[0];
    base[layout->local_indices[first]].continuous = 0;
    assert(compile_modulation_program(EngineId::fm, layout, base, previous));
    check(first, {.5f});
    for (uint8_t row = 1; row < SLATE_MODULATION_ROUTE_COUNT; ++row) {
        const auto depth = slate_modulation_route_depth_parameters[row];
        base[layout->local_indices[depth]].continuous = -.75f;
        ParameterDelta delta{};
        delta.count = 1;
        delta.parameters[0] = static_cast<uint16_t>(depth);
        ModulationProgram full{};
        assert(compile_modulation_program(EngineId::fm, layout, base, full));
        assert(refresh_modulation_program(previous, delta, base, previous));
        assert(same(full, previous));
    }
}

// Every single-field edit, alone or followed by a coalesced edit, must equal a full preparation.
SLATE_TEST(every_edit_matches_full_preparation) {
    Fixture fixture;
    const auto* layout = generated_parameter_layout_for_engine(EngineId::subtractive);
    const auto check = [&] {
        const auto& pending = *fixture.publication.pending(0);
        ModulationProgram program{};
        assert(compile_modulation_program(EngineId::subtractive, layout, pending.values, program));
        assert(same(program, pending.modulation));
        PreparedControls view{pending.generation, pending.values, layout->count, &program};
        PreparedSoundControls expected = fixture.publication.active(0)->prepared;
        assert(prepare_sound_controls(view, &fixture.publication.active(0)->prepared,
                                      engine.operations->prepare_controls, expected));
        // SynthesisFilterRequest carries padding; compare it by field, the rest by representation.
        const auto& left = expected.synthesis;
        const auto& right = pending.prepared.synthesis;
        assert(left.authored.cutoff == right.authored.cutoff && left.authored.resonance == right.authored.resonance &&
               left.authored.type == right.authored.type &&
               left.authored.bass_compensation == right.authored.bass_compensation && left.track == right.track &&
               left.envelope_amount == right.envelope_amount && left.drive_amount == right.drive_amount &&
               left.drive_type == right.drive_type && left.drive == right.drive);
        expected.synthesis = right;
        assert(same(expected, pending.prepared));
    };
    uint16_t staged = 0;
    for (uint16_t index = 0; index < layout->count; ++index) {
        const auto parameter = static_cast<uint32_t>(layout->parameters[index] - slate_parameters);
        const auto& descriptor = slate_parameters[parameter];
        const auto current = fixture.publication.active(0)->values[index];
        for (const float bound : {descriptor.maximum, descriptor.minimum}) {
            slate_parameter_value value{};
            if (descriptor.type == SLATE_PARAMETER_CONTINUOUS) value.continuous = bound;
            else value.discrete = static_cast<int32_t>(bound);
            if (same(value, current) || !slate_parameter_validate(parameter, value)) continue;
            if (fixture.publication.stage_parameter(0, engine, parameter, value) != ControlStageStatus::staged)
                continue;
            check();
            // A coalesced common-field edit keeps the engine controls prepared from the pending sound.
            const auto attack_index = layout->local_indices[SLATE_PARAMETER_ENV_AMP_ATTACK_DURATION];
            float attack = .2f;
            while (attack == fixture.publication.pending(0)->values[attack_index].continuous ||
                   attack == fixture.publication.active(0)->values[attack_index].continuous) attack += .1f;
            assert(fixture.publication.stage_parameter(0, engine, SLATE_PARAMETER_ENV_AMP_ATTACK_DURATION,
                                                       {attack}) == ControlStageStatus::staged);
            check();
            ++staged;
            break;
        }
        fixture.boundary();
    }
    assert(staged > layout->count / 2);

    fixture.stage(0);
    fixture.boundary();
    slate_parameter_value timebase{};
    timebase.discrete = SLATE_PARAMETER_MOD_LFO_1_TIMEBASE_SYNC;
    assert(fixture.publication.stage_parameter(0, engine, SLATE_PARAMETER_MOD_LFO_1_TIMEBASE,
                                               timebase) == ControlStageStatus::staged);
    check();
    assert(fixture.publication.stage_parameter(0, engine, SLATE_PARAMETER_MOD_LFO_2_RATE,
                                               {2.0f}) == ControlStageStatus::staged);
    check();
    slate_parameter_value sequence_length{};
    sequence_length.discrete = 7;
    assert(fixture.publication.stage_parameter(0, engine, SLATE_PARAMETER_MOD_SEQUENCE_LENGTH,
                                               sequence_length) == ControlStageStatus::staged);
    check();
}

void configure_destinations(Fixture& fixture, uint8_t timbre = 0) {
    auto& values = fixture.values[timbre];
    values.set(SLATE_ENGINE_PARAMETER_SUB_FILTER_UTILITY_BASE, .35f);
    values.set(SLATE_ENGINE_PARAMETER_SUB_FILTER_UTILITY_WIDTH, .65f);
    values.set(SLATE_ENGINE_PARAMETER_SUB_FILTER_SYNTHESIS_LOWPASS_CUTOFF, .35f);
    values.set(SLATE_ENGINE_PARAMETER_SUB_FILTER_SYNTHESIS_LOWPASS_TRACK, .15f);
    values.set(SLATE_ENGINE_PARAMETER_SUB_ENV_FILTER_AMOUNT, .2f);
    fixture.stage(timbre);
    fixture.boundary();
}

SLATE_TEST(fresh_notes_and_split_continuity) {
    for (const uint16_t offset : {0, 1, 31}) {
        Fixture whole, split;
        configure_destinations(whole);
        configure_destinations(split);
        float a[frames_per_block], b[frames_per_block];
        if (offset != 0) {
            whole.span(a, 0, offset);
            split.span(b, 0, offset);
        }
        assert(whole.note(offset).status == CoreStatus::applied);
        assert(split.note(offset).status == CoreStatus::applied);
        const auto& neutral = whole.state().sound->neutral_lowpass;
        const auto targets = [&](const SynthesisFilterPrepared& prepared) {
            return SynthesisFilterTestAccess::targets(whole.state().voice->synthesis, prepared);
        };
        assert(targets(neutral));
        whole.span(a + offset, offset, frames_per_block - offset);
        for (uint16_t frame = offset; frame < frames_per_block; ++frame) split.span(b + frame, frame, 1);
        assert(same(a, b));
        assert(targets(offset == 0 ? whole.state().lowpass : neutral));
        whole.boundary();
        split.boundary();
        whole.span(a);
        split.span(b);
        assert(same(a, b));
        assert(targets(whole.state().lowpass));
    }
}

SLATE_TEST(unchanged_effective_tuples_and_record_lifetimes) {
    Fixture fixture;
    fixture.values[0].set(SLATE_ENGINE_PARAMETER_SUB_ENV_FILTER_AMOUNT, 0);
    fixture.values[0].set(SLATE_ENGINE_PARAMETER_SUB_FILTER_SYNTHESIS_LOWPASS_TRACK, 0);
    fixture.stage();
    fixture.boundary();
    assert(fixture.note(0, 0, 69, false).status == CoreStatus::applied);
    fixture.block();
    const auto laws = law_calls;
    for (int block = 0; block < 8; ++block) {
        fixture.values[0].set(SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_OSC_SAW_LEVEL,
                              (block % 2) != 0 ? 0.5f : 0.75f);
        fixture.stage();
        fixture.boundary();
        fixture.block();
        assert(SynthesisFilterTestAccess::targets(fixture.state().voice->synthesis,
               fixture.publication.active(0)->prepared.neutral_lowpass));
    }
    assert(law_calls == laws);
}

SLATE_TEST(utility_histories_are_independent) {
    Fixture dual, solo_a, solo_b;
    configure_destinations(dual, 0);
    configure_destinations(dual, 1);
    configure_destinations(solo_a, 0);
    configure_destinations(solo_b, 1);
    assert(dual.note(0, 0, 60).status == CoreStatus::applied);
    assert(dual.note(0, 1, 76).status == CoreStatus::applied);
    assert(solo_a.note(0, 0, 60).status == CoreStatus::applied);
    assert(solo_b.note(0, 1, 76).status == CoreStatus::applied);
    bool audible_a = false, audible_b = false;
    for (unsigned block = 0; block < 32; ++block) {
        if (block == 16) {
            for (auto* fixture : {&dual, &solo_b}) {
                fixture->values[1].set(SLATE_ENGINE_PARAMETER_SUB_FILTER_UTILITY_WIDTH, .8f);
                fixture->stage(1);
            }
        }
        float mixed[frames_per_block], a[frames_per_block], b[frames_per_block];
        dual.span(mixed); solo_a.span(a); solo_b.span(b);
        for (unsigned frame = 0; frame < frames_per_block; ++frame) {
            assert(mixed[frame] == a[frame] + b[frame]);
            audible_a |= a[frame] != 0;
            audible_b |= b[frame] != 0;
        }
        dual.boundary(); solo_a.boundary(); solo_b.boundary();
    }
    assert(audible_a && audible_b);
}

SLATE_TEST(boundary_rejection_and_independent_timbres) {
    for (const uint8_t failed : {uint8_t(0), uint8_t(1)}) {
    Fixture actual, reference;
    for (uint8_t timbre = 0; timbre < timbre_count; ++timbre) {
        configure_destinations(actual, timbre); configure_destinations(reference, timbre);
    }
    for (uint8_t timbre = 0; timbre < timbre_count; ++timbre) {
        assert(actual.note(0, timbre).status == CoreStatus::applied &&
            reference.note(0, timbre).status == CoreStatus::applied);
    }
    actual.block(); reference.block();
    actual.boundary(); reference.boundary(); actual.block(); reference.block();
    const uint8_t other = failed ^ 1u;
    const auto generation = actual.publication.active(failed)->generation;
    const auto other_generation = actual.publication.active(other)->generation;
    actual.values[failed].set(SLATE_ENGINE_PARAMETER_SUB_FILTER_SYNTHESIS_LOWPASS_CUTOFF, .45f);
    actual.values[other].set(SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_OSC_SAW_LEVEL, .5f);
    reference.values[other].set(SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_OSC_SAW_LEVEL, .5f);
    actual.stage(failed); actual.stage(other); reference.stage(other);
    const auto source = actual.state(failed).voice->source;
    const auto history = SynthesisFilterTestAccess::history(actual.state(failed).voice->synthesis);
    rejected_controls = &actual.publication.pending(failed)->prepared;
    preparation_status = EngineOpStatus::rejected;
    actual.boundary();
    preparation_status = EngineOpStatus::applied;
    rejected_controls = nullptr;
    reference.boundary();
    assert(actual.publication.pending(failed) == nullptr && actual.publication.active(failed)->generation == generation);
    assert(actual.publication.active(other)->generation == other_generation + 1);
    assert(same(source, actual.state(failed).voice->source) &&
        same(history, SynthesisFilterTestAccess::history(actual.state(failed).voice->synthesis)));
    float a[frames_per_block], b[frames_per_block];
    actual.span(a); reference.span(b);
    assert(same(a, b));
    assert(actual.state(failed).sound->engine_generation == generation);
    }
}

SLATE_TEST(stale_and_incompatible_pending_records) {
    for (unsigned invalid = 0; invalid < 7; ++invalid) {
        Fixture actual, reference;
        assert(actual.note(0).status == CoreStatus::applied && reference.note(0).status == CoreStatus::applied);
        actual.block(); reference.block();
        actual.values[0].set(SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_OSC_SAW_LEVEL, .5f);
        actual.stage();
        auto& candidate = *const_cast<ControlSnapshot*>(actual.publication.pending(0));
        if (invalid == 0) --candidate.generation;
        if (invalid == 1) candidate.modulation.route_count = UINT8_MAX;
        if (invalid == 2) candidate.modulation.layout = generated_parameter_layout_for_engine(EngineId::wavetable);
        if (invalid == 3) --candidate.prepared.envelopes.generation;
        if (invalid == 4) candidate.prepared.engine_generation = 0;
        if (invalid == 5) {
            rejected_controls = &candidate.prepared;
            preparation_status = EngineOpStatus::unsupported;
        }
        if (invalid == 6) candidate.prepared.timbre_level.amplitude = std::numeric_limits<float>::quiet_NaN();
        actual.boundary(); reference.boundary();
        preparation_status = EngineOpStatus::applied;
        rejected_controls = nullptr;
        assert(actual.publication.active(0)->generation == 1 && actual.publication.pending(0) == nullptr);
        float a[frames_per_block], b[frames_per_block];
        actual.span(a); reference.span(b); assert(same(a, b));
    }
    Fixture exhausted;
    auto& active = *const_cast<ControlSnapshot*>(exhausted.publication.active(0));
    active.generation = UINT64_MAX;
    exhausted.values[0].set(SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_OSC_SAW_LEVEL, .5f);
    assert(exhausted.edit() == ControlStageStatus::generation_exhausted);
    assert(exhausted.publication.active(0)->generation == UINT64_MAX && exhausted.publication.pending(0) == nullptr);
}

SLATE_TEST(nominal_block_ramps_reject_short_boundaries) {
    Fixture fixture;
    fixture.values[0].set(SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_OSC_SAW_LEVEL, .5f);
    fixture.stage();
    const auto pending = *fixture.publication.pending(0);
    const auto active = *fixture.publication.active(0);
    const auto calls = law_calls;
    for (const uint16_t frames : {uint16_t(0), uint16_t(1), uint16_t(31), uint16_t(33)}) {
        fixture.kernel.prepare_block(fixture.publication, frames);
        assert(same(pending, *fixture.publication.pending(0)) && same(active, *fixture.publication.active(0)));
    }
    fixture.boundary();
    assert(fixture.publication.active(0)->generation == active.generation + 1 && law_calls == calls);
    SubSourceSpan span{};
    const auto increment = PhaseIncrementSpan::constant(1);
    assert(sub_prepared(*fixture.state().sound).prepare_span(increment, 1, {32, 31}, span));
    assert(span.frame(increment, 0).gains.saw == .5f);
}

SLATE_TEST(gain_preparation_and_global_ramps) {
    PreparedGain level{};
    for (const float decibels : {-60.0f, -24.0f, -10.0f, 0.0f, 12.0f}) {
        assert(prepare_output_gain(SLATE_PARAMETER_OUTPUT_TIMBRE_LEVEL, decibels, level));
        const double expected = std::pow(10.0, static_cast<double>(decibels) / 20);
        assert(std::fabs(level.amplitude - expected) <= expected * 2e-7);
        if (decibels == 0) assert(level.amplitude == 1);
        const auto calls = law_calls;
        assert(prepare_output_gain(SLATE_PARAMETER_OUTPUT_TIMBRE_LEVEL, decibels, level));
        assert(law_calls == calls);
    }
    const auto saved = level;
    for (const float invalid : {-60.001f, 12.001f, std::numeric_limits<float>::quiet_NaN(),
            std::numeric_limits<float>::infinity()}) {
        assert(!prepare_output_gain(SLATE_PARAMETER_OUTPUT_TIMBRE_LEVEL, invalid, level));
        assert(same(level, saved));
    }
    assert(!prepare_output_gain(SLATE_PARAMETER_ENGINE_SUB_OSC_SAW_LEVEL, 0, level) && same(level, saved));
    fail_law = true;
    assert(!prepare_output_gain(SLATE_PARAMETER_OUTPUT_TIMBRE_LEVEL, -3, level) && same(level, saved));
    MasterOutputGain master{};
    master.initialize();
    assert(master.decibels() == 0);
    for (uint16_t f = 0; f < frames_per_block; ++f) assert(master.value(f) == 1);
    float realized = 1;
    for (const float decibels : {-60.0f, -10.0f, 0.0f, -24.0f, 0.0f}) {
        assert(master.set_decibels(decibels));
        const auto laws = law_calls;
        assert(master.set_decibels(decibels) && law_calls == laws);
        master.begin_block();
        float target = 0;
        assert(slate_parameter_to_physical(SLATE_PARAMETER_OUTPUT_MASTER_GAIN, decibels, &target));
        if (decibels == -60) assert(target == .001f);
        for (uint16_t f = 0; f < frames_per_block; ++f) {
            const float expected = f == 31 ? target : realized + (target - realized) * ((f + 1) / 32.0f);
            assert(master.value(f) == expected);
            assert(0.0f * master.value(f) == 0.0f);
        }
        realized = target;
    }
    const auto prior = master;
    for (const float invalid : {-60.001f, .001f, std::numeric_limits<float>::quiet_NaN(),
            std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity()}) {
        assert(!master.set_decibels(invalid) && same(master, prior));
    }
    // Edits within a nominal block prepare only the next boundary.
    assert(master.set_decibels(-60));
    for (uint16_t f = 0; f < frames_per_block; ++f) assert(master.value(f) == prior.value(f));
    assert(master.set_decibels(-10));
    master.begin_block();
    assert(std::fabs(master.value(31) - std::pow(10.0, -.5)) < 1e-7);

    Fixture fixture;
    fixture.values[0].set(SLATE_ENGINE_PARAMETER_SUB_OUTPUT_TIMBRE_LEVEL, -10);
    fixture.stage();
    const auto coalescing_calls = law_calls;
    for (unsigned edit = 1; edit <= 8; ++edit) {
        fixture.values[0].set(SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_OSC_SAW_LEVEL, edit / 16.0f);
        fixture.stage();
        assert(law_calls == coalescing_calls);
    }
    const auto active = *fixture.publication.active(0), pending = *fixture.publication.pending(0);
    fixture.values[0].set(SLATE_ENGINE_PARAMETER_SUB_OUTPUT_TIMBRE_LEVEL, -3);
    fail_law = true;
    assert(fixture.edit() == ControlStageStatus::preparation_failed);
    assert(same(active, *fixture.publication.active(0)) && same(pending, *fixture.publication.pending(0)));
    fixture.boundary();
    assert(fixture.publication.active(0)->prepared.timbre_level.decibels == -10);
    fixture.values[0].set(SLATE_ENGINE_PARAMETER_SUB_OUTPUT_TIMBRE_LEVEL, -10);
    const auto calls = law_calls;
    fixture.values[0].set(SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_OSC_SAW_LEVEL, .75f);
    fixture.stage(); fixture.boundary();
    assert(law_calls == calls);
}

SLATE_TEST(coalesced_filter_preparation_reuse) {
    Fixture fixture;
    fixture.values[0].set(SLATE_ENGINE_PARAMETER_SUB_FILTER_UTILITY_BASE, .2f);
    fixture.values[0].set(SLATE_ENGINE_PARAMETER_SUB_FILTER_UTILITY_WIDTH, .4f);
    fixture.values[0].set(SLATE_ENGINE_PARAMETER_SUB_FILTER_SYNTHESIS_LOWPASS_CUTOFF, .25f);
    const auto initial_laws = law_calls;
    fixture.stage();
    assert(law_calls > initial_laws);
    const auto laws = law_calls;
    for (const float saw : {.5f, .75f}) {
        fixture.values[0].set(SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_OSC_SAW_LEVEL, saw);
        fixture.stage();
        assert(law_calls == laws);
    }
    const auto active = *fixture.publication.active(0), pending = *fixture.publication.pending(0);
    const auto increments = PhaseIncrementSpan::constant(0);
    SubSourceSpan source{};
    assert(sub_prepared(pending.prepared).prepare_span(increments, frames_per_block, {frames_per_block, 0}, source));
    assert(source.frame(increments, 0).gains.saw == 1 + (.75f - 1) / 32.0f &&
           source.frame(increments, 31).gains.saw == .75f);
    fixture.values[0].set(SLATE_ENGINE_PARAMETER_SUB_FILTER_SYNTHESIS_LOWPASS_CUTOFF, .4f);
    fail_law = true;
    assert(fixture.edit() == ControlStageStatus::preparation_failed);
    assert(same(active, *fixture.publication.active(0)) && same(pending, *fixture.publication.pending(0)));
    fixture.boundary();
    assert(fixture.publication.active(0)->generation == pending.generation);
    assert(fixture.publication.active(1)->generation == 1);
}

SLATE_TEST(prepared_controls_require_matching_values) {
    Fixture fixture;
    auto& values = fixture.values[0];
    values.set(SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_OSC_SAW_LEVEL, .75f);
    values.set(SLATE_ENGINE_PARAMETER_SUB_FILTER_UTILITY_BASE, .2f);
    values.set(SLATE_ENGINE_PARAMETER_SUB_FILTER_UTILITY_WIDTH, .4f);
    const auto active = *fixture.publication.active(0);
    UtilityFilterPrepared mismatched;
    assert(mismatched.prepare({.3f, .4f}));
    assert(fixture.publication.stage(0, engine, values.values, SLATE_ENGINE_PARAMETER_SUB_COUNT,
                                     &mismatched) == ControlStageStatus::invalid_value);
    assert(same(active, *fixture.publication.active(0)) && fixture.publication.pending(0) == nullptr);

    UtilityFilterPrepared prepared;
    assert(prepared.prepare({.2f, .4f}));
    assert(fixture.publication.stage(0, engine, values.values, SLATE_ENGINE_PARAMETER_SUB_COUNT,
                                     &prepared) == ControlStageStatus::staged);
    assert(fixture.publication.pending(0)->prepared.utility.matches({.2f, .4f}));

    const auto pending = *fixture.publication.pending(0);
    constexpr float level_db = -12.0f;
    values.set(SLATE_ENGINE_PARAMETER_SUB_OUTPUT_TIMBRE_LEVEL, level_db);
    PreparedGain level{};
    assert(prepare_output_gain(SLATE_PARAMETER_OUTPUT_TIMBRE_LEVEL, -6.0f, level));
    assert(fixture.publication.stage(0, engine, values.values, SLATE_ENGINE_PARAMETER_SUB_COUNT,
                                     nullptr, &level) == ControlStageStatus::preparation_failed);
    assert(same(active, *fixture.publication.active(0)) && same(pending, *fixture.publication.pending(0)));
    assert(prepare_output_gain(SLATE_PARAMETER_OUTPUT_TIMBRE_LEVEL, level_db, level));
    assert(fixture.publication.stage(0, engine, values.values, SLATE_ENGINE_PARAMETER_SUB_COUNT,
                                     nullptr, &level) == ControlStageStatus::staged);
    assert(fixture.publication.pending(0)->prepared.timbre_level.amplitude == level.amplitude);
}

SLATE_TEST(filter_control_validation) {
    Values values;
    values.set(SLATE_ENGINE_PARAMETER_SUB_FILTER_UTILITY_BASE, .2f);
    values.set(SLATE_ENGINE_PARAMETER_SUB_FILTER_UTILITY_WIDTH, .4f);
    const auto* layout = generated_parameter_layout_for_engine(EngineId::subtractive);
    ModulationProgram program{EngineId::subtractive, layout, 0};
    PreparedControls input{1, values.values, layout->count, &program};
    UtilityFilterPrepared utility;
    SynthesisFilterPrepared lowpass;
    SynthesisFilterControls controls{};
    assert(utility.prepare_controls(input) && lowpass.prepare_controls(input, controls));
    const auto old_utility = utility;
    const auto old_lowpass = lowpass;
    const auto old_controls = controls;
    values.set(SLATE_ENGINE_PARAMETER_SUB_FILTER_UTILITY_BASE, NAN);
    assert(!utility.prepare_controls(input) && same(utility, old_utility));
    values.set(SLATE_ENGINE_PARAMETER_SUB_FILTER_SYNTHESIS_LOWPASS_CUTOFF, NAN);
    assert(!lowpass.prepare_controls(input, controls) && same(lowpass, old_lowpass) && same(controls, old_controls));
    values.set(SLATE_ENGINE_PARAMETER_SUB_FILTER_SYNTHESIS_LOWPASS_CUTOFF, .5f);
    values.set(SLATE_ENGINE_PARAMETER_SUB_FILTER_SYNTHESIS_LOWPASS_TRACK, NAN);
    assert(!lowpass.prepare_controls(input, controls) && same(lowpass, old_lowpass) && same(controls, old_controls));
}

SLATE_TEST(timing_preparation_reuse) {
    constexpr uint32_t timings_per_sound = SLATE_ENVELOPE_ROLE_COUNT * 3;
    const auto initial = timing_preparation_calls;
    Fixture fixture;
    assert(timing_preparation_calls == initial + timbre_count * timings_per_sound);
    const auto edit = [&](uint16_t index, float value, uint32_t preparations) {
        const auto before = timing_preparation_calls;
        fixture.values[0].set(index, value);
        fixture.stage();
        assert(timing_preparation_calls == before + preparations);
    };
    edit(SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_OSC_SAW_LEVEL, .5f, 0);
    edit(SLATE_ENGINE_PARAMETER_SUB_OUTPUT_TIMBRE_LEVEL, -10, 0);
    edit(SLATE_ENGINE_PARAMETER_SUB_ENV_AMP_SUSTAIN_RAMP_TARGET, .75f, 0);
    edit(SLATE_ENGINE_PARAMETER_SUB_ENV_AMP_ATTACK_DURATION, .125f, 1);
    edit(SLATE_ENGINE_PARAMETER_SUB_ENV_FILTER_DECAY_DURATION, .25f, 1);
    edit(SLATE_ENGINE_PARAMETER_SUB_ENV_AMP_RELEASE_DURATION, .5f, 1);
    edit(SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_OSC_SAW_LEVEL, .75f, 0);
    fixture.boundary();
    edit(SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_OSC_SAW_LEVEL, .625f, 0);
    const auto active = *fixture.publication.active(0), pending = *fixture.publication.pending(0);
    fixture.values[0].set(SLATE_ENGINE_PARAMETER_SUB_ENV_AMP_ATTACK_DURATION, -1);
    const auto rejected = timing_preparation_calls;
    assert(fixture.edit() == ControlStageStatus::invalid_value && timing_preparation_calls == rejected);
    assert(same(active, *fixture.publication.active(0)) && same(pending, *fixture.publication.pending(0)));
    fixture.values[0].set(SLATE_ENGINE_PARAMETER_SUB_ENV_AMP_ATTACK_DURATION, .25f);
    fixture.values[0].set(SLATE_ENGINE_PARAMETER_SUB_FILTER_SYNTHESIS_LOWPASS_CUTOFF, .2f);
    fail_law = true;
    assert(fixture.edit() == ControlStageStatus::preparation_failed);
    assert(timing_preparation_calls == rejected + 1);
    assert(same(active, *fixture.publication.active(0)) && same(pending, *fixture.publication.pending(0)));
    fixture.stage();
    assert(timing_preparation_calls == rejected + 2);
    fixture.boundary();
    const auto* snapshot = fixture.publication.active(0);
    auto prepared = snapshot->prepared.envelopes;
    const auto before_rate_change = timing_preparation_calls;
    assert(prepare_envelope_controls(snapshot->modulation.layout, snapshot->values,
        snapshot->modulation.layout->count, snapshot->generation, &prepared, 10,
        &snapshot->prepared.envelopes, snapshot->values));
    assert(timing_preparation_calls == before_rate_change + timings_per_sound);
    const auto before_reuse = timing_preparation_calls;
    // The output may alias the cache; commit happens after all borrowed reads.
    assert(prepare_envelope_controls(snapshot->modulation.layout, snapshot->values,
        snapshot->modulation.layout->count, snapshot->generation, &prepared, 10,
        &prepared, snapshot->values));
    assert(timing_preparation_calls == before_reuse);
}

SLATE_TEST(independent_timbre_levels_and_master_order) {
    for (const auto levels : {std::array<float, 2>{-24, 12}, std::array<float, 2>{12, -24},
            std::array<float, 2>{-10, 0}, std::array<float, 2>{0, -10}}) {
        Fixture dual, only_a, only_b, unity;
        for (auto* fixture : {&dual, &only_a, &only_b, &unity}) {
            for (uint8_t t = 0; t < timbre_count; ++t) {
                fixture->values[t].set(SLATE_ENGINE_PARAMETER_SUB_ENV_AMP_ATTACK_DURATION, 0);
                fixture->values[t].set(SLATE_ENGINE_PARAMETER_SUB_ENV_AMP_DECAY_DURATION, 0);
                fixture->values[t].set(SLATE_ENGINE_PARAMETER_SUB_ENV_AMP_SUSTAIN_RAMP_TARGET, .5f);
                fixture->values[t].set(SLATE_ENGINE_PARAMETER_SUB_ENV_AMP_SUSTAIN_RAMP_TARGET, .5f);
                if (fixture != &unity) fixture->values[t].set(SLATE_ENGINE_PARAMETER_SUB_OUTPUT_TIMBRE_LEVEL, levels[t]);
                fixture->stage(t);
            }
            fixture->boundary(); fixture->block(); fixture->boundary();
        }
        assert(dual.note(0, 0).status == CoreStatus::applied && dual.note(0, 1).status == CoreStatus::applied);
        assert(only_a.note(0, 0).status == CoreStatus::applied && only_b.note(0, 1).status == CoreStatus::applied);
        assert(unity.note(0, 0).status == CoreStatus::applied);
        float a[frames_per_block], b[frames_per_block], reference[frames_per_block];
        only_a.span(a); only_b.span(b); unity.span(reference);
        BlockHandoff handoff{}; handoff.initialize();
        assert(handoff.set_master_gain_decibels(-60));
        BlockHandoffTestAccess::begin(handoff);
        auto* sum = BlockHandoffTestAccess::samples(handoff);
        dual.span(sum);
        bool nonzero = false;
        for (uint16_t f = 0; f < frames_per_block; ++f) {
            assert(sum[f] == a[f] + b[f]);
            if (reference[f] != 0) {
                nonzero = true;
                assert(std::fabs(a[f] / reference[f] - std::pow(10.0, levels[0] / 20.0)) < 1e-6);
                assert(std::fabs(b[f] / reference[f] - std::pow(10.0, levels[1] / 20.0)) < 1e-6);
            }
        }
        assert(nonzero);
        slate_audio_frame codes[frames_per_block];
        BlockHandoffTestAccess::convert(handoff, codes);
        for (uint16_t f = 0; f < frames_per_block; ++f) {
            const float gain = f == 31 ? .001f : 1 + (.001f - 1) * ((f + 1) / 32.0f);
            OutputSafety safety{}; safety.initialize();
            assert(codes[f].left == safety.convert(sum[f] * gain));
        }
        assert(handoff.output_safety_counters().clipped_samples == 0);
    }
}

SLATE_TEST(independent_timbre_ramp_positions) {
    for (const uint16_t offset : {uint16_t(0), uint16_t(1), uint16_t(31)}) {
        Fixture whole, split, only_a, only_b;
        for (auto* fixture : {&whole, &split, &only_a, &only_b}) {
            assert((fixture == &only_b || fixture->note(0, 0).status == CoreStatus::applied));
            assert((fixture == &only_a || fixture->note(0, 1).status == CoreStatus::applied));
            fixture->block();
            if (fixture == &whole || fixture == &split) {
                fixture->values[0].set(SLATE_ENGINE_PARAMETER_SUB_OUTPUT_TIMBRE_LEVEL, -24);
                fixture->values[1].set(SLATE_ENGINE_PARAMETER_SUB_OUTPUT_TIMBRE_LEVEL, 12);
                fixture->stage(0); fixture->stage(1);
            }
            fixture->boundary();
        }
        float actual[frames_per_block]{}, segmented[frames_per_block]{};
        float a[frames_per_block]{}, b[frames_per_block]{};
        if (offset != 0) {
            whole.span(actual, 0, offset); split.span(segmented, 0, offset);
            only_a.span(a, 0, offset); only_b.span(b, 0, offset);
        }
        for (auto* fixture : {&whole, &split, &only_a, &only_b}) {
            assert((fixture == &only_b || fixture->note(offset, 0, 72).status == CoreStatus::applied));
            assert((fixture == &only_a || fixture->note(offset, 1, 72).status == CoreStatus::applied));
        }
        whole.span(actual + offset, offset, frames_per_block - offset);
        only_a.span(a + offset, offset, frames_per_block - offset);
        only_b.span(b + offset, offset, frames_per_block - offset);
        for (uint16_t f = offset; f < frames_per_block; ++f) split.span(segmented + f, f, 1);
        const float target_a = whole.publication.active(0)->prepared.timbre_level.amplitude;
        const float target_b = whole.publication.active(1)->prepared.timbre_level.amplitude;
        for (uint16_t f = 0; f < frames_per_block; ++f) {
            const float level_a = f == 31 ? target_a : 1 + (target_a - 1) * ((f + 1) / 32.0f);
            const float level_b = f == 31 ? target_b : 1 + (target_b - 1) * ((f + 1) / 32.0f);
            assert(actual[f] == a[f] * level_a + b[f] * level_b);
            assert(same(actual[f], segmented[f]));
        }
    }
}

SLATE_TEST(post_master_publication) {
    BlockHandoff handoff{};
    handoff.initialize();
    AudioProducer producer{};
    initialize_audio_producer(producer);
    connect_audio_block(producer, &handoff, [](void* context, slate_audio_frame* output, uint16_t frames,
                                              bool& silent) {
        silent = false;
        assert(frames == frames_per_block);
        auto& source = *static_cast<BlockHandoff*>(context);
        BlockHandoffTestAccess::begin(source);
        BlockHandoffTestAccess::convert(source, output);
    });
    const auto expect_frame = [](uint32_t left, uint32_t right) {
        slate_audio_frame frame{};
        assert(test_audio_consume(&frame));
        assert(frame.left == left && frame.right == right);
    };
    const auto expect_empty = [] {
        slate_audio_frame frame{};
        assert(!test_audio_consume(&frame));
    };
    slate_audio_ring_reset(UINT32_MAX - frames_per_block / 2);
    auto* samples = BlockHandoffTestAccess::samples(handoff);
    samples[0] = .25f;
    samples[1] = 2.0f;
    assert(produce_audio_block(producer));
    expect_frame(163839, 163839);
    expect_frame(SLATE_AUDIO_CODE_MAX, SLATE_AUDIO_CODE_MAX);
    for (uint16_t i = 2; i < frames_per_block; ++i)
        expect_frame(SLATE_AUDIO_SILENCE, SLATE_AUDIO_SILENCE);
    expect_empty();

    for (uint16_t i = 0; i < frames_per_block; ++i) samples[i] = .5f;
    assert(handoff.set_master_gain_decibels(-20));
    assert(produce_audio_block(producer));
    slate_audio_frame first{}, last{};
    assert(test_audio_consume(&first));
    for (uint16_t i = 1; i < frames_per_block; ++i) assert(test_audio_consume(&last));
    OutputSafety oracle{};
    oracle.initialize();
    assert(first.left > last.left && first.left == first.right);
    assert(last.left == oracle.convert(.05f) && last.right == last.left);
    expect_empty();
}

SLATE_TEST(output_faults_and_zero_ramps) {
    for (const uint32_t context : {SLATE_CONTEXT_SUB_NEUTRAL, SLATE_CONTEXT_ACID_INITIAL, SLATE_CONTEXT_WAVETABLE_NEUTRAL}) {
        Fixture sound;
        for (uint16_t i = 0; i < engine.parameter_layout->count; ++i)
            assert(slate_parameter_default(static_cast<uint32_t>(engine.parameter_layout->parameters[i] - slate_parameters),
                context, &sound.values[0].values[i]));
        const auto status = sound.edit();
        assert(status == ControlStageStatus::staged || status == ControlStageStatus::unchanged);
        sound.boundary();
        BlockHandoff handoff{}; handoff.initialize();
        assert(handoff.master_gain_decibels() == 0);
        BlockHandoffTestAccess::samples(handoff)[0] = .25f;
        slate_audio_frame startup[frames_per_block];
        BlockHandoffTestAccess::convert(handoff, startup);
        assert(startup[0].left == 163839 && startup[0].right == 163839);
        handoff.initialize();
        BlockHandoffTestAccess::samples(handoff)[0] = {};
        for (const float target : {-60.0f, 0.0f, -10.0f, 0.0f}) {
            assert(handoff.set_master_gain_decibels(target));
            BlockHandoffTestAccess::begin(handoff);
            slate_audio_frame output[frames_per_block];
            BlockHandoffTestAccess::convert(handoff, output);
            for (const auto sample : output) assert(sample.left == SLATE_AUDIO_SILENCE && sample.right == SLATE_AUDIO_SILENCE);
        }
        assert(handoff.output_safety_counters().clipped_samples == 0);
    }
    BlockHandoff handoff{}; handoff.initialize(); BlockHandoffTestAccess::begin(handoff);
    auto* samples = BlockHandoffTestAccess::samples(handoff);
    const float faults[] = {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(),
        -std::numeric_limits<float>::infinity(), 2, -2};
    for (uint16_t i = 0; i < 5; ++i) samples[i] = faults[i];
    samples[5] = .5f;
    slate_audio_frame output[frames_per_block];
    BlockHandoffTestAccess::convert(handoff, output);
    for (uint16_t i = 0; i < 3; ++i) assert(output[i].left == SLATE_AUDIO_SILENCE && output[i].right == SLATE_AUDIO_SILENCE);
    assert(output[3].left == SLATE_AUDIO_CODE_MAX && output[3].right == SLATE_AUDIO_CODE_MAX);
    assert(output[4].left == 0 && output[4].right == 0);
    assert(output[5].left == 196607 && output[5].right == 196607);
    assert(slate_audio_encode(&output[5], 0) == 0x3bff && slate_audio_encode(&output[5], 1) == 0x3bff);
    assert(slate_audio_encode(&output[5], 2) == 0xb03f && slate_audio_encode(&output[5], 3) == 0xb03f);
    assert(handoff.output_safety_counters().non_finite_samples == 6 &&
        handoff.output_safety_counters().clipped_samples == 4 && handoff.output_safety_counters().conversion_saturations == 0);
    // Finite headroom survives until the single final guard, after master.
    BlockHandoff headroom{}; headroom.initialize();
    assert(headroom.set_master_gain_decibels(-10));
    BlockHandoffTestAccess::begin(headroom);
    BlockHandoffTestAccess::convert(headroom, output);
    BlockHandoffTestAccess::begin(headroom);
    for (uint16_t f = 0; f < frames_per_block; ++f) BlockHandoffTestAccess::samples(headroom)[f] = 2;
    BlockHandoffTestAccess::convert(headroom, output);
    OutputSafety oracle{}; oracle.initialize();
    const float expected = 2 * static_cast<float>(std::pow(10.0, -.5));
    for (const auto frame : output) assert(frame.left == oracle.convert(expected) && frame.right == frame.left);
    assert(headroom.output_safety_counters().clipped_samples == 0 && headroom.output_safety_counters().non_finite_samples == 0);
}
}

void slate::observe_envelope_timing_preparation() { ++timing_preparation_calls; }

extern "C" uint32_t slate_platform_interrupt_save(void) { return 0; }
extern "C" void slate_platform_interrupt_restore(uint32_t) {}
extern "C" uint32_t slate_platform_time_us(void) { return 0; }
extern "C" int slate_platform_audio_init(void) { return 0; }
extern "C" int slate_platform_audio_start(void) { return 0; }

extern "C" bool __real_slate_parameter_to_physical(uint32_t, float, float*);
extern "C" bool __wrap_slate_parameter_to_physical(uint32_t index, float native, float* output) {
    ++law_calls;
    if (fail_law) { fail_law = false; return false; }
    return __real_slate_parameter_to_physical(index, native, output);
}

#if defined(SLATE_TIMING)
SLATE_TEST(dsp_probe_parity) {
    float baseline[frames_per_block]{};
    for (uint32_t selection : {0u, static_cast<uint32_t>(profile_group_dsp)}) {
        timing_profile_initialize(true);
        Fixture fixture;
        assert(fixture.note(0, 0).status == CoreStatus::applied);
        assert(fixture.note(0, 1).status == CoreStatus::applied);
        assert(timing_profile_arm(0, selection));
        timing_block_begin(); timing_block_complete(profile_counter);
        timing_block_begin();
        float output[frames_per_block]{};
        profile_reads = 0;
        fixture.span(output, 0, 1);
        fixture.span(output + 1, 1, 30);
        fixture.span(output + 31, 31, 1);
        timing_block_complete(0);
        const auto& window = timing_profile_window();
        assert(selection == 0 ? profile_reads == 2 : profile_reads > 2);
        for (uint32_t scope = SLATE_TIMING_A_PITCH_SPAN; scope <= SLATE_TIMING_B_ENVELOPE_VCA; ++scope) {
            assert(window.scopes[scope].invocations == (selection == 0 ? 0u : 3u));
            assert(window.scopes[scope].processed_frames == (selection == 0 ? 0u : 32u));
            assert((window.scopes[scope].maximum_cycles != 0) == (selection != 0));
        }
        for (uint32_t scope : {SLATE_TIMING_A_SOURCE_PREPARE, SLATE_TIMING_B_SOURCE_PREPARE}) {
            assert(window.scopes[scope].invocations == (selection == 0 ? 0u : 3u));
            assert(window.scopes[scope].processed_frames == (selection == 0 ? 0u : 32u));
        }
        assert(window.peak.render_invocations[0] == 3 && window.peak.render_invocations[1] == 3);
        assert(window.peak.render_frames[0] == 32 && window.peak.render_frames[1] == 32);
        if (selection == 0) std::memcpy(baseline, output, sizeof(output));
        else assert(same(baseline, output));
        assert(fixture.publication.active(0)->generation == 1 && fixture.publication.active(1)->generation == 1);
    }
    timing_profile_initialize(true);
}
#endif
constexpr std::pair<EngineId, uint32_t> engine_contexts[] = {
    {EngineId::subtractive, SLATE_CONTEXT_SUB_NEUTRAL}, {EngineId::acid, SLATE_CONTEXT_ACID_INITIAL},
    {EngineId::wavetable, SLATE_CONTEXT_WAVETABLE_NEUTRAL}, {EngineId::fm, SLATE_CONTEXT_FM_NEUTRAL},
    {EngineId::kick, SLATE_CONTEXT_KICK_NEUTRAL}};

SLATE_TEST(control_parameter_follows_every_layout) {
for (const auto& layout : slate_engine_parameter_layouts) {
    slate_parameter_value values[SLATE_ENGINE_PARAMETER_MAX_COUNT]{};
    ModulationProgram modulation{EngineId::unbound, &layout, 0};
    PreparedControls controls{1, values, layout.count, &modulation};
    for (uint16_t index = 1; index < layout.count; ++index)
        assert(layout.parameters[index - 1] < layout.parameters[index]);
    for (uint32_t id = 0; id < SLATE_PARAMETER_COUNT; ++id) {
        const slate_parameter_value* expected = nullptr;
        for (uint16_t index = 0; index < layout.count; ++index)
            if (layout.parameters[index] == &slate_parameters[id]) expected = &values[index];
        assert(control_parameter(controls, id) == expected);
    }
    assert(control_parameter(controls, SLATE_PARAMETER_COUNT) == nullptr);
}
}

SLATE_TEST(every_engine_evaluates_morph_destination_delta) {
    for (const auto& [id, context] : engine_contexts) modulation_morph_destination_evaluates_delta(id, context);
}

SLATE_TEST(every_engine_source_reuse_matches_full_preparation) {
    for (const auto& [id, context] : engine_contexts) source_reuse_matches_full_preparation(id, context);
}

SLATE_TEST(every_engine_morph_section_reuse_matches_full_preparation) {
    for (const auto& [id, context] : engine_contexts) morph_section_reuse_matches_full_preparation(id, context);
}

void reset_engine_fakes() {
    law_calls = 0;
    timing_preparation_calls = 0;
    fail_law = false;
    preparation_status = EngineOpStatus::applied;
    rejected_controls = nullptr;
}
const bool engine_fakes_setup = slate::test::set_host_test_setup(reset_engine_fakes);
