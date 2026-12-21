/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "application_runtime/support.h"
#include "modulation_routes.h"
#include "program_randomizer.h"
#include <cstdlib>

namespace {
using namespace slate;

constexpr uint32_t rig_step_us = morph_reblend_interval_us;
constexpr unsigned rig_step_limit = 4096;
constexpr uint16_t invariant_rolls = 48;
constexpr uint16_t reroll_count = 32;

struct RandomRig {
    MorphStore store{};
    PresetMorph morph{store};
    SynthesisRuntime synthesis{};
    MidiService midi{};
    WavetableResidency residency{};
    ProgramRandomizer randomizer{};
    slate_audio_frame audio[SLATE_AUDIO_BLOCK_FRAMES]{};
    uint32_t now_us{};

    explicit RandomRig(EngineId engine, EngineId companion = EngineId::unbound) {
        reset_fixture();
        slate_midi_capture_init();
        assert(synthesis.initialize());
        KernelStateProbe::kernel(synthesis).initialize();
        KernelStateProbe::controls(synthesis).initialize();
        bind(0, engine);
        if (companion != EngineId::unbound) bind(1, companion);
        morph.initialize(synthesis);
    }
    void bind(uint8_t timbre, EngineId id) {
        const auto& engine = *ProductionEngineSet::find(id);
        assert(KernelStateProbe::kernel(synthesis).request_binding(timbre, id) == CoreStatus::applied);
        slate_parameter_value values[SLATE_ENGINE_PARAMETER_MAX_COUNT]{};
        assert(generated_defaults(engine, values));
        const auto* banks = engine.banks->count != 0 ? &test::default_wavetable_set() : nullptr;
        assert(KernelStateProbe::controls(synthesis).stage(timbre, engine, values, engine.parameter_layout->count,
                                                           nullptr, nullptr, 0, banks) == ControlStageStatus::staged);
        KernelStateProbe::kernel(synthesis).prepare_block(KernelStateProbe::controls(synthesis),
                                                          SLATE_AUDIO_BLOCK_FRAMES);
    }
    bool settled(uint8_t timbre) const {
        return !randomizer.active() && !synthesis.sound_busy(timbre) && !morph.staging_active(timbre) &&
               !morph.plan_pending(timbre) && !morph.reblend_pending(timbre);
    }
    void step() {
        (void)randomizer.step_foreground(synthesis, morph);
        (void)morph.step_foreground(synthesis, residency, now_us += rig_step_us);
        synthesis.render_audio(midi, audio, SLATE_AUDIO_BLOCK_FRAMES);
    }
    void settle(uint8_t timbre = 0) {
        for (unsigned i = 0; i < rig_step_limit && !settled(timbre); ++i) step();
        assert(settled(timbre));
    }
    void roll(RandomMode mode, uint8_t timbre = 0) {
        randomizer.settings(timbre).mode = mode;
        assert(randomizer.begin(timbre, synthesis, morph) == RandomStatus::started);
        settle(timbre);
        assert(!randomizer.failed(timbre));
    }
    const slate_engine_parameter_layout& layout(uint8_t timbre = 0) const {
        return *generated_parameter_layout_for_engine(synthesis.bound_engine(timbre));
    }
    const slate_parameter_value* published(uint8_t timbre = 0) const {
        return synthesis.active_controls(timbre)->values;
    }
    preset::Sound working(uint8_t timbre = 0) const {
        preset::Sound sound{};
        sound.engine = synthesis.bound_engine(timbre);
        std::memcpy(sound.values, morph.editable_view(timbre, *synthesis.active_controls(timbre)).values,
                    layout(timbre).count * sizeof(slate_parameter_value));
        return sound;
    }
};

bool same_values(const preset::Sound& a, const preset::Sound& b, uint16_t count) {
    return std::memcmp(a.values, b.values, count * sizeof(slate_parameter_value)) == 0;
}

uint32_t parameter_of(const slate_engine_parameter_layout& layout, uint16_t local) {
    return static_cast<uint32_t>(layout.parameters[local] - slate_parameters);
}

uint16_t grid_position(uint32_t parameter, float native) {
    uint16_t index = 0;
    (void)slate_parameter_editor_index(parameter, native, true, &index);
    return index;
}

uint16_t grid_position(uint32_t parameter, slate_parameter_value value) {
    return grid_position(parameter, slate_parameters[parameter].type == SLATE_PARAMETER_CONTINUOUS ?
        value.continuous : static_cast<float>(value.discrete));
}

bool numeric_field(uint32_t parameter) {
    const auto type = slate_parameters[parameter].type;
    return type == SLATE_PARAMETER_CONTINUOUS || type == SLATE_PARAMETER_DISCRETE;
}

constexpr EngineId all_engines[] = {EngineId::acid, EngineId::subtractive, EngineId::wavetable, EngineId::fm,
                                    EngineId::kick};

SLATE_TEST(randomizer_metadata_covers_timbre_values) {
    for (uint32_t parameter = 0; parameter < SLATE_PARAMETER_COUNT; ++parameter) {
        const auto& policy = slate_parameter_randomize_entries[parameter];
        const auto& descriptor = slate_parameters[parameter];
        if (policy.groups == 0) continue;
        assert(std::strcmp(descriptor.owner, "timbre") == 0 && descriptor.operation == SLATE_PARAMETER_OPERATION_VALUE);
        assert((policy.groups & ~randomize_all_groups) == 0);
        assert(descriptor.minimum <= policy.minimum && policy.minimum <= policy.maximum &&
               policy.maximum <= descriptor.maximum);
    }
    for (const uint32_t locked : {uint32_t{SLATE_PARAMETER_OUTPUT_TIMBRE_LEVEL}, uint32_t{SLATE_PARAMETER_VCA_GAIN},
                                  uint32_t{SLATE_PARAMETER_ENGINE_WT_OSC1_BANK}, uint32_t{SLATE_PARAMETER_ENGINE_WT_OSC1_FRAME},
                                  uint32_t{SLATE_PARAMETER_ENGINE_KICK_TUNE_NOTE}, uint32_t{SLATE_PARAMETER_ENGINE_FM_OP1_BANK},
                                  uint32_t{SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE}, uint32_t{SLATE_PARAMETER_MORPH_AMOUNT}})
        assert(slate_parameter_randomize_entries[locked].groups == 0);
    assert(slate_parameter_randomize_entries[SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF].groups ==
           SLATE_RANDOMIZE_GROUP_FILTER);
    assert(slate_parameter_randomize_entries[SLATE_PARAMETER_ENGINE_FM_ROUTE_1_2].groups == SLATE_RANDOMIZE_GROUP_OSC);
    assert(slate_parameter_randomize_entries[SLATE_PARAMETER_MOD_ROUTE_01_DEPTH].groups == SLATE_RANDOMIZE_GROUP_MOD);
    assert(slate_parameter_randomize_entries[SLATE_PARAMETER_ENGINE_KICK_BODY_DECAY].groups ==
           (SLATE_RANDOMIZE_GROUP_ENV | SLATE_RANDOMIZE_GROUP_PERF));
    assert(slate_parameter_randomize_entries[SLATE_PARAMETER_ENGINE_FM_OP1_LEVEL].audible);
}

SLATE_TEST(randomizer_is_deterministic_and_zero_mutation_is_identity) {
    for (const auto engine : all_engines) {
        RandomRig first(engine), second(engine);
        const auto before = first.working();
        const auto count = first.layout().count;
        first.randomizer.settings(0).amount_percent = 0;
        first.roll(RandomMode::mutate);
        assert(same_values(first.working(), before, count));
        second.roll(RandomMode::mutate);
        for (auto* rig : {&first, &second}) {
            rig->randomizer.settings(0).groups = randomize_all_groups;
            rig->roll(RandomMode::full);
        }
        const auto rolled = first.working();
        assert(!same_values(rolled, before, count) && same_values(rolled, second.working(), count));
        assert(std::memcmp(first.published(), rolled.values, count * sizeof(slate_parameter_value)) == 0);
    }
}

SLATE_TEST(randomizer_groups_limit_changed_fields) {
    for (const auto engine : all_engines) {
        for (uint8_t bit = 0; bit < SLATE_RANDOMIZE_GROUP_COUNT; ++bit) {
            RandomRig rig(engine);
            const uint8_t group = static_cast<uint8_t>(1u << bit);
            const auto before = rig.working();
            rig.randomizer.settings(0).groups = group;
            rig.roll(RandomMode::full);
            const auto after = rig.working();
            const auto& layout = rig.layout();
            for (uint16_t local = 0; local < layout.count; ++local)
                if (before.values[local].discrete != after.values[local].discrete)
                    assert((slate_parameter_randomize_entries[parameter_of(layout, local)].groups & group) != 0);
        }
    }
}

SLATE_TEST(randomizer_invariants_hold_for_every_engine) {
    for (const auto engine : all_engines) {
        RandomRig rig(engine);
        const auto& layout = rig.layout();
        rig.randomizer.settings(0).groups = randomize_all_groups;
        rig.randomizer.settings(0).amount_percent = randomize_amount_max_percent;
        const auto initial = rig.working();
        bool has_audible = false;
        for (uint16_t local = 0; local < layout.count; ++local)
            has_audible = has_audible || slate_parameter_randomize_entries[parameter_of(layout, local)].audible;
        for (uint16_t roll = 1; roll <= invariant_rolls; ++roll) {
            rig.roll(roll % 2u == 0 ? RandomMode::full : RandomMode::mutate);
            const auto sound = rig.working();
            assert(std::memcmp(rig.published(), sound.values, layout.count * sizeof(slate_parameter_value)) == 0);
            float loudest = 0.0f;
            const auto* algorithm_value = control_parameter(rig.synthesis.active_controls(0)->view(),
                                                            SLATE_PARAMETER_ENGINE_FM_ALGORITHM);
            const auto* algorithm = algorithm_value != nullptr ? fm_algorithm_choice(algorithm_value->discrete) : nullptr;
            for (uint16_t local = 0; local < layout.count; ++local) {
                const uint32_t parameter = parameter_of(layout, local);
                const auto& policy = slate_parameter_randomize_entries[parameter];
                assert(slate_parameter_validate(parameter, sound.values[local]));
                if (policy.groups == 0) assert(sound.values[local].discrete == initial.values[local].discrete);
                if (numeric_field(parameter) && policy.groups != 0) {
                    const auto position = grid_position(parameter, sound.values[local]);
                    const auto base = grid_position(parameter, initial.values[local]);
                    assert(position >= std::min(base, grid_position(parameter, policy.minimum)) &&
                           position <= std::max(base, grid_position(parameter, policy.maximum)));
                }
                if (policy.audible) loudest = std::max(loudest, sound.values[local].continuous);
            }
            if (has_audible) assert(loudest >= SLATE_RANDOMIZE_AUDIBLE_FLOOR);
            const auto& banks = engine_bank_fields(engine);
            for (uint8_t slot = 0; slot < banks.count; ++slot)
                assert(bank_referenced(banks, slot, sound.values) == bank_referenced(banks, slot, initial.values));
            uint32_t active_rows = 0;
            for (uint8_t row = 0; row < SLATE_MODULATION_ROUTE_COUNT; ++row) {
                const int32_t source = sound.values[layout.local_indices[slate_modulation_route_source_parameters[row]]].discrete;
                const int32_t destination =
                    sound.values[layout.local_indices[slate_modulation_route_destination_parameters[row]]].discrete;
                if (source == SLATE_MODULATION_SOURCE_COUNT && destination == SLATE_MODULATION_DESTINATION_COUNT) continue;
                ++active_rows;
                assert(destination != SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_MORPH);
                assert(modulation_route_available_for_algorithm(layout.engine_mask, source, destination, algorithm));
            }
            if (roll % 2u == 0) assert(active_rows <= SLATE_RANDOMIZE_ROUTE_COUNT_MAX);
            const uint16_t base = layout.local_indices[SLATE_PARAMETER_FILTER_UTILITY_BASE];
            const uint16_t width = layout.local_indices[SLATE_PARAMETER_FILTER_UTILITY_WIDTH];
            if (base < layout.count && width < layout.count)
                assert(valid_utility_window({sound.values[base].continuous, sound.values[width].continuous}));
        }
    }
}

SLATE_TEST(randomizer_rerolls_vary_the_base_sound) {
    for (const auto engine : all_engines) {
        RandomRig rig(engine);
        const auto& layout = rig.layout();
        const auto base = rig.working();
        bool has_audible = false;
        for (uint16_t local = 0; local < layout.count; ++local)
            has_audible = has_audible || slate_parameter_randomize_entries[parameter_of(layout, local)].audible;
        auto previous = base;
        for (uint16_t roll = 0; roll < reroll_count; ++roll) {
            rig.roll(RandomMode::mutate);
            const auto sound = rig.working();
            assert(!same_values(sound, previous, layout.count));
            float loudest = 0.0f;
            for (uint16_t local = 0; local < layout.count; ++local) {
                const uint32_t parameter = parameter_of(layout, local);
                const auto& policy = slate_parameter_randomize_entries[parameter];
                if (policy.audible) loudest = std::max(loudest, sound.values[local].continuous);
                if (policy.groups == 0 || !numeric_field(parameter)) continue;
                uint16_t last = 0;
                if (!slate_parameter_editor_last(parameter, true, &last)) continue;
                const uint32_t span = static_cast<uint32_t>(last) * randomize_amount_default_percent /
                    randomize_amount_max_percent;
                const int32_t distance = static_cast<int32_t>(grid_position(parameter, sound.values[local])) -
                    static_cast<int32_t>(grid_position(parameter, base.values[local]));
                if (!policy.audible) assert(static_cast<uint32_t>(std::abs(distance)) <= span);
            }
            if (has_audible) assert(loudest >= SLATE_RANDOMIZE_AUDIBLE_FLOOR);
            assert(rig.randomizer.can_undo(0, rig.synthesis, rig.morph));
            previous = sound;
        }
        rig.roll(RandomMode::undo);
        assert(same_values(rig.working(), base, layout.count));
    }
}

SLATE_TEST(randomizer_generation_is_bounded_per_slice) {
    RandomRig rig(EngineId::fm);
    rig.randomizer.settings(0).mode = RandomMode::full;
    assert(rig.randomizer.begin(0, rig.synthesis, rig.morph) == RandomStatus::started);
    const uint32_t generate_slices = (rig.layout().count + randomize_parameters_per_slice - 1u) /
        randomize_parameters_per_slice;
    for (uint32_t slice = 0; slice < generate_slices; ++slice) {
        assert(rig.randomizer.active());
        assert(rig.randomizer.step_foreground(rig.synthesis, rig.morph));
    }
    assert(rig.randomizer.active() && !rig.synthesis.sound_busy(0));
    rig.settle();
}

SLATE_TEST(randomizer_restages_the_morph_blend) {
    RandomRig rig(EngineId::subtractive);
    auto b = rig.working();
    b.values[rig.layout().local_indices[SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF]].continuous = 0.9f;
    rig.morph.set_b_sound(0, {1, 3}, preset::ProgramName{"B"}, b, true);
    assert(rig.morph.set_target(0, 0.5f));
    rig.settle();
    assert(rig.morph.blending(0));
    const auto a = rig.morph.authored_a(0);
    rig.randomizer.settings(0).groups = randomize_all_groups;
    rig.roll(RandomMode::full);
    const auto count = rig.layout().count;
    assert(!same_values(rig.morph.authored_a(0), a, count));
    assert(same_values(rig.morph.morph_b(0), b, count));
    assert(rig.morph.b_address(0).bank == 1 && rig.morph.b_address(0).slot == 3);
    slate_parameter_value blend[SLATE_ENGINE_PARAMETER_MAX_COUNT]{};
    assert(rig.morph.blend_at_target(0, blend));
    assert(std::memcmp(rig.published(), blend, count * sizeof(slate_parameter_value)) == 0);
    rig.roll(RandomMode::undo);
    assert(same_values(rig.morph.authored_a(0), a, count));
}

SLATE_TEST(randomizer_timbres_are_independent) {
    RandomRig rig(EngineId::subtractive, EngineId::acid);
    const auto other = rig.working(1);
    const auto other_revision = rig.morph.effective_a_revision(1, rig.synthesis.sound_revision(1));
    for (int roll = 0; roll < 3; ++roll) rig.roll(RandomMode::full);
    assert(same_values(rig.working(1), other, rig.layout(1).count));
    assert(!rig.randomizer.can_undo(1, rig.synthesis, rig.morph));
    assert(rig.morph.effective_a_revision(1, rig.synthesis.sound_revision(1)) == other_revision);
    RandomRig pair(EngineId::subtractive, EngineId::subtractive);
    for (uint8_t timbre = 0; timbre < timbre_count; ++timbre) pair.roll(RandomMode::full, timbre);
    assert(!same_values(pair.working(0), pair.working(1), pair.layout().count));
}

SLATE_TEST(randomizer_undo_restores_the_sound_before_the_first_roll) {
    RandomRig rig(EngineId::wavetable);
    const auto original = rig.working();
    const auto count = rig.layout().count;
    assert(!rig.randomizer.can_undo(0, rig.synthesis, rig.morph));
    for (int roll = 0; roll < 3; ++roll) rig.roll(RandomMode::full);
    assert(rig.randomizer.can_undo(0, rig.synthesis, rig.morph));
    rig.roll(RandomMode::undo);
    assert(same_values(rig.working(), original, count));
    assert(std::memcmp(rig.published(), original.values, count * sizeof(slate_parameter_value)) == 0);
    assert(!rig.randomizer.can_undo(0, rig.synthesis, rig.morph));
    assert(rig.randomizer.settings(0).mode == RandomMode::mutate);
    // A later edit closes the undo window.
    rig.roll(RandomMode::full);
    assert(rig.synthesis.set_parameter(0, SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF, {0.5f}) ==
           ControlStageStatus::staged);
    rig.settle();
    assert(!rig.randomizer.can_undo(0, rig.synthesis, rig.morph));
    rig.randomizer.settings(0).mode = RandomMode::undo;
    assert(rig.randomizer.begin(0, rig.synthesis, rig.morph) == RandomStatus::unavailable);
    const auto edited = rig.working();
    rig.roll(RandomMode::full);
    rig.roll(RandomMode::full);
    rig.roll(RandomMode::undo);
    assert(same_values(rig.working(), edited, count));
}

SLATE_TEST(randomizer_rejects_busy_timbres_without_change) {
    RandomRig rig(EngineId::subtractive);
    const auto before = rig.working();
    const auto count = rig.layout().count;
    assert(rig.synthesis.set_parameter(0, SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF, {0.4f}) ==
           ControlStageStatus::staged);
    assert(rig.randomizer.begin(0, rig.synthesis, rig.morph) == RandomStatus::busy);
    assert(!rig.randomizer.active());
    rig.settle();
    const auto edited = rig.working();
    assert(!same_values(edited, before, count));
    rig.morph.set_audition_bypass(0, true);
    assert(rig.randomizer.begin(0, rig.synthesis, rig.morph) == RandomStatus::busy);
    rig.morph.set_audition_bypass(0, false);
    // A job is abandoned when another edit reaches the sound first.
    assert(rig.randomizer.begin(0, rig.synthesis, rig.morph) == RandomStatus::started);
    assert(rig.randomizer.begin(1, rig.synthesis, rig.morph) == RandomStatus::busy);
    assert(rig.synthesis.set_parameter(0, SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF, {0.3f}) ==
           ControlStageStatus::staged);
    rig.settle();
    assert(rig.randomizer.failed(0) && !rig.randomizer.can_undo(0, rig.synthesis, rig.morph));
    assert(rig.working().values[rig.layout().local_indices[SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF]]
               .continuous == 0.3f);
}

SLATE_TEST(randomizer_panel_rolls_and_undoes) {
    LivePresetFixture f;
    const PresetPanel panel{f.app};
    auto& randomizer = ApplicationRuntimeTestAccess::randomizer(f.app);
    auto& synthesis = ApplicationRuntimeTestAccess::synthesis(f.app);
    const auto values = [&] {
        const auto* active = synthesis.active_controls(0);
        return std::vector<slate_parameter_value>(active->values, active->values + active->modulation.layout->count);
    };
    const auto same = [](const std::vector<slate_parameter_value>& a, const std::vector<slate_parameter_value>& b) {
        return std::memcmp(a.data(), b.data(), a.size() * sizeof(slate_parameter_value)) == 0;
    };
    const auto pump = [&] {
        for (unsigned i = 0; i < rig_step_limit && (randomizer.active() || synthesis.sound_busy(0)); ++i) {
            ApplicationRuntimeTestAccess::foreground(f.app);
            render_application_audio(f.app);
        }
        assert(!randomizer.active() && !synthesis.sound_busy(0));
    };
    panel.press(SLATE_CONTROL_PERF);
    for (unsigned i = 0; i < SLATE_PARAMETER_PAGE_COUNT && !panel.contains("RANDOM"); ++i)
        panel.press(SLATE_CONTROL_PERF);
    assert(panel.contains("MODE") && panel.contains("MUT") && !panel.contains("SEED") && panel.shows(3, "PUSH:ROLL"));
    panel.turn(0, 1);
    assert(panel.contains("FULL") && panel.contains("--"));
    const auto original = values();
    panel.press(SLATE_CONTROL_PUSH);
    pump();
    assert(!same(values(), original) && randomizer.settings(0).mode == RandomMode::full);
    assert(panel.shows(3, "PUSH:ROLL  UNDO:E1"));
    const auto first_roll = values();
    panel.press(SLATE_CONTROL_PUSH);
    pump();
    assert(!same(values(), first_roll) && !same(values(), original));
    panel.turn(0, 1);
    assert(panel.contains("UNDO") && panel.shows(3, "PUSH:UNDO"));
    panel.press(SLATE_CONTROL_PUSH);
    pump();
    assert(same(values(), original) && panel.contains("MUT"));
    panel.press(SLATE_CONTROL_PERF);
    assert(panel.contains("RND GRP") && panel.contains("OSC") && panel.contains("FILT"));
    panel.turn(3, -1);
    assert(!(randomizer.settings(0).groups & SLATE_RANDOMIZE_GROUP_MOD));
}
}
