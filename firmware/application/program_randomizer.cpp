/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "program_randomizer.h"
#include "modulation_routes.h"
#include "noise_generator.h"
#include "preset_morph.h"
#include "synthesis_runtime.h"
#include <algorithm>
#include <cstring>

namespace slate {
namespace {
constexpr int32_t route_source_none = SLATE_MODULATION_SOURCE_COUNT;
constexpr int32_t route_destination_none = SLATE_MODULATION_DESTINATION_COUNT;

bool numeric(const slate_parameter_descriptor& descriptor) {
    return descriptor.type == SLATE_PARAMETER_CONTINUOUS || descriptor.type == SLATE_PARAMETER_DISCRETE;
}

float native(const slate_parameter_descriptor& descriptor, slate_parameter_value value) {
    return descriptor.type == SLATE_PARAMETER_CONTINUOUS ? value.continuous : static_cast<float>(value.discrete);
}

uint16_t position(uint32_t parameter, float value) {
    uint16_t result = 0;
    (void)slate_parameter_editor_index(parameter, value, true, &result);
    return result;
}

slate_parameter_value value_at(uint32_t parameter, uint16_t index) {
    float value{};
    (void)slate_parameter_editor_value(parameter, index, true, &value);
    slate_parameter_value result{};
    if (slate_parameters[parameter].type == SLATE_PARAMETER_CONTINUOUS) result.continuous = value;
    else result.discrete = static_cast<int32_t>(value);
    return result;
}

uint32_t parameter_id(const slate_engine_parameter_layout& layout, uint16_t local) {
    return static_cast<uint32_t>(layout.parameters[local] - slate_parameters);
}

bool write(preset::Sound& sound, const slate_engine_parameter_layout& layout, uint32_t parameter,
           slate_parameter_value value, SectionMask& sections) {
    const uint16_t local = layout.local_indices[parameter];
    if (local >= layout.count || sound.values[local].discrete == value.discrete) return false;
    sound.values[local] = value;
    sections |= parameter_section_mask(&layout, parameter);
    return true;
}
}

uint32_t ProgramRandomizer::draw() {
    job_.stream = noise_advance(job_.stream);
    return job_.stream;
}

bool ProgramRandomizer::can_undo(uint8_t timbre, const SynthesisRuntime& synthesis, const PresetMorph& morph) const {
    const auto& state = timbres_[timbre];
    return !active(timbre) && state.has_undo && state.undo_incarnation == synthesis.sound_incarnation(timbre) &&
        state.undo_revision == morph.effective_a_revision(timbre, synthesis.sound_revision(timbre));
}

RandomStatus ProgramRandomizer::begin(uint8_t timbre, const SynthesisRuntime& synthesis, const PresetMorph& morph) {
    if (timbre >= timbre_count) return RandomStatus::unavailable;
    if (active() || synthesis.sound_busy(timbre) || morph.audition_bypassed(timbre) ||
        morph.staging_active(timbre) || morph.plan_pending(timbre))
        return RandomStatus::busy;
    const auto* published = synthesis.active_controls(timbre);
    const auto engine = synthesis.bound_engine(timbre);
    const auto* layout = generated_parameter_layout_for_engine(engine);
    if (published == nullptr || layout == nullptr) return RandomStatus::unavailable;
    auto& state = timbres_[timbre];
    const bool undoing = state.settings.mode == RandomMode::undo;
    if (undoing && !can_undo(timbre, synthesis, morph)) return RandomStatus::unavailable;
    job_ = {};
    job_.timbre = timbre;
    job_.mode = state.settings.mode;
    job_.incarnation = synthesis.sound_incarnation(timbre);
    job_.revision = morph.effective_a_revision(timbre, synthesis.sound_revision(timbre));
    if (undoing) {
        candidate_ = state.undo;
        job_.sections = SectionMask::all();
        job_.phase = Phase::utility;
    } else if (can_undo(timbre, synthesis, morph)) {
        candidate_ = state.undo;
        job_.sections = SectionMask::all();
    } else {
        candidate_ = {};
        candidate_.engine = engine;
        std::memcpy(candidate_.values, morph.editable_view(timbre, *published).values,
                    layout->count * sizeof(slate_parameter_value));
        state.undo = candidate_;
        state.has_undo = true;
    }
    if (!undoing) {
        const auto& banks = engine_bank_fields(engine);
        for (uint8_t slot = 0; slot < banks.count; ++slot)
            if (banks.selectors[slot] != no_bank_selector)
                job_.bank_selectors[slot] = candidate_.values[banks.selectors[slot]].discrete;
        state.stream = noise_advance(noise_seed(state.stream ^ randomize_stream_salts[timbre]));
        job_.stream = state.stream;
        job_.phase = Phase::generate;
    }
    state.failed = false;
    return RandomStatus::started;
}

bool ProgramRandomizer::current(const SynthesisRuntime& synthesis, const PresetMorph& morph) const {
    const uint8_t timbre = job_.timbre;
    return synthesis.bound_engine(timbre) == candidate_.engine &&
        synthesis.sound_incarnation(timbre) == job_.incarnation &&
        morph.effective_a_revision(timbre, synthesis.sound_revision(timbre)) == job_.revision;
}

void ProgramRandomizer::generate_slice() {
    const auto& layout = *generated_parameter_layout_for_engine(candidate_.engine);
    const auto& settings = timbres_[job_.timbre].settings;
    const uint16_t end = static_cast<uint16_t>(std::min<uint32_t>(job_.cursor + randomize_parameters_per_slice,
                                                                  layout.count));
    for (uint16_t local = job_.cursor; local < end; ++local) {
        const uint32_t parameter = parameter_id(layout, local);
        const auto& policy = slate_parameter_randomize_entries[parameter];
        if ((policy.groups & settings.groups) == 0) continue;
        const auto& descriptor = slate_parameters[parameter];
        uint16_t grid_last = 0;
        if (!slate_parameter_editor_last(parameter, true, &grid_last) || grid_last == 0) continue;
        const uint32_t last = grid_last;
        const uint32_t now = position(parameter, native(descriptor, candidate_.values[local]));
        uint32_t next = now;
        const bool curated = numeric(descriptor) &&
            (policy.minimum != descriptor.minimum || policy.maximum != descriptor.maximum);
        uint32_t low = curated ? position(parameter, policy.minimum) : 0u;
        uint32_t high = curated ? position(parameter, policy.maximum) : last;
        if (job_.mode == RandomMode::full) {
            next = low + draw() % (high - low + 1u);
        } else if (numeric(descriptor)) {
            low = std::min(low, now);
            high = std::max(high, now);
            const uint32_t span = last * settings.amount_percent / randomize_amount_max_percent;
            const int32_t offset = static_cast<int32_t>(draw() % (span + span + 1u)) - static_cast<int32_t>(span);
            next = static_cast<uint32_t>(std::clamp<int32_t>(static_cast<int32_t>(now) + offset,
                                                             static_cast<int32_t>(low), static_cast<int32_t>(high)));
        } else if (draw() % randomize_amount_max_percent < settings.amount_percent) {
            next = draw() % (last + 1u);
        }
        if (next != now) (void)write(candidate_, layout, parameter, value_at(parameter, static_cast<uint16_t>(next)),
                                     job_.sections);
        if (policy.audible && (job_.loudest < 0 ||
                               candidate_.values[local].continuous > candidate_.values[job_.loudest].continuous))
            job_.loudest = static_cast<int16_t>(local);
    }
    job_.cursor = end;
    if (end == layout.count) job_.phase = Phase::constrain;
}

void ProgramRandomizer::constrain() {
    const auto& layout = *generated_parameter_layout_for_engine(candidate_.engine);
    const uint8_t groups = timbres_[job_.timbre].settings.groups;
    const int32_t loudest = job_.loudest;
    if (loudest >= 0 && candidate_.values[loudest].continuous < SLATE_RANDOMIZE_AUDIBLE_FLOOR) {
        const uint32_t parameter = parameter_id(layout, static_cast<uint16_t>(loudest));
        uint16_t index = position(parameter, SLATE_RANDOMIZE_AUDIBLE_FLOOR);
        if (value_at(parameter, index).continuous < SLATE_RANDOMIZE_AUDIBLE_FLOOR) ++index;
        (void)write(candidate_, layout, parameter, value_at(parameter, index), job_.sections);
    }
    const uint16_t algorithm_local = layout.local_indices[SLATE_PARAMETER_ENGINE_FM_ALGORITHM];
    const auto* algorithm = algorithm_local < layout.count ?
        fm_algorithm_choice(candidate_.values[algorithm_local].discrete) : nullptr;
    const uint32_t limit = job_.mode == RandomMode::full ? draw() % (SLATE_RANDOMIZE_ROUTE_COUNT_MAX + 1u) :
        SLATE_MODULATION_ROUTE_COUNT;
    uint32_t kept = 0;
    for (uint8_t row = 0; row < SLATE_MODULATION_ROUTE_COUNT; ++row) {
        const uint32_t source_parameter = slate_modulation_route_source_parameters[row];
        const uint32_t destination_parameter = slate_modulation_route_destination_parameters[row];
        const uint16_t source_local = layout.local_indices[source_parameter];
        const uint16_t destination_local = layout.local_indices[destination_parameter];
        if (source_local >= layout.count || destination_local >= layout.count) continue;
        const int32_t source = candidate_.values[source_local].discrete;
        const int32_t destination = candidate_.values[destination_local].discrete;
        if (source == route_source_none && destination == route_destination_none) continue;
        const bool rolled = (slate_parameter_randomize_entries[source_parameter].groups & groups) != 0;
        const bool legal = destination != SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_MORPH &&
            modulation_route_available_for_algorithm(layout.engine_mask, source, destination, algorithm);
        if (legal && (!rolled || kept++ < limit)) continue;
        slate_parameter_value none{};
        none.discrete = route_source_none;
        (void)write(candidate_, layout, source_parameter, none, job_.sections);
        none.discrete = route_destination_none;
        (void)write(candidate_, layout, destination_parameter, none, job_.sections);
    }
    const auto& banks = engine_bank_fields(candidate_.engine);
    for (uint8_t slot = 0; slot < banks.count; ++slot) {
        if (banks.selectors[slot] == no_bank_selector) continue;
        const int32_t selected = candidate_.values[banks.selectors[slot]].discrete;
        if ((selected == banks.selector_choice) == (job_.bank_selectors[slot] == banks.selector_choice)) continue;
        slate_parameter_value source{};
        source.discrete = job_.bank_selectors[slot];
        (void)write(candidate_, layout, parameter_id(layout, banks.selectors[slot]), source, job_.sections);
    }
    job_.phase = Phase::utility;
}

void ProgramRandomizer::constrain_utility() {
    const auto& layout = *generated_parameter_layout_for_engine(candidate_.engine);
    const uint16_t base = layout.local_indices[SLATE_PARAMETER_FILTER_UTILITY_BASE];
    const uint16_t width = layout.local_indices[SLATE_PARAMETER_FILTER_UTILITY_WIDTH];
    if (base < layout.count && width < layout.count) {
        UtilityFilterRequest request{candidate_.values[base].continuous, candidate_.values[width].continuous};
        job_.utility_ready = job_.utility.constrain(request);
        if (job_.utility_ready) {
            (void)write(candidate_, layout, SLATE_PARAMETER_FILTER_UTILITY_BASE, {request.base}, job_.sections);
            (void)write(candidate_, layout, SLATE_PARAMETER_FILTER_UTILITY_WIDTH, {request.width}, job_.sections);
        }
    }
    job_.phase = Phase::stage;
}

bool ProgramRandomizer::stage(SynthesisRuntime& synthesis, PresetMorph& morph) {
    const uint8_t timbre = job_.timbre;
    if (morph.blending(timbre)) {
        morph.set_authored_sound(timbre, candidate_, true, false);
        job_.blending = true;
        job_.phase = Phase::settle;
        return false;
    }
    if (!job_.sections.any()) return true;
    // A roll keeps every bank number and reference, so staging reuses the accepted banks and no bank transition
    // can intervene.
    const auto count = generated_parameter_layout_for_engine(candidate_.engine)->count;
    const auto status = synthesis.stage_morph(timbre, candidate_.engine, candidate_.values, count, job_.sections,
                                              job_.utility_ready ? &job_.utility : nullptr, 0, nullptr, true);
    if (status == ControlStageStatus::prepare_pending || status == ControlStageStatus::bank_busy) return false;
    if (status == ControlStageStatus::staged) {
        job_.phase = Phase::settle;
        return false;
    }
    if (status != ControlStageStatus::unchanged) {
        finish(false, synthesis, morph);
        return false;
    }
    morph.set_authored_sound(timbre, candidate_, false, false);
    return true;
}

void ProgramRandomizer::finish(bool succeeded, const SynthesisRuntime& synthesis, const PresetMorph& morph) {
    auto& state = timbres_[job_.timbre];
    if (succeeded) {
        if (job_.mode == RandomMode::undo) {
            state.has_undo = false;
            state.settings.mode = RandomMode::mutate;
        }
        state.undo_incarnation = synthesis.sound_incarnation(job_.timbre);
        state.undo_revision = morph.effective_a_revision(job_.timbre, synthesis.sound_revision(job_.timbre));
    } else {
        state.failed = true;
    }
    job_.phase = Phase::idle;
}

bool ProgramRandomizer::step_foreground(SynthesisRuntime& synthesis, PresetMorph& morph) {
    switch (job_.phase) {
    case Phase::idle: return false;
    case Phase::generate:
    case Phase::constrain:
    case Phase::utility:
    case Phase::stage:
        if (!current(synthesis, morph)) {
            finish(false, synthesis, morph);
            return true;
        }
        if (job_.phase == Phase::generate) generate_slice();
        else if (job_.phase == Phase::constrain) constrain();
        else if (job_.phase == Phase::utility) constrain_utility();
        else if (stage(synthesis, morph)) finish(true, synthesis, morph);
        return true;
    case Phase::settle: {
        const uint8_t timbre = job_.timbre;
        if (synthesis.sound_busy(timbre) || (job_.blending && (morph.plan_pending(timbre) ||
            morph.reblend_pending(timbre) || morph.staging_active(timbre))))
            return false;
        const bool published = synthesis.sound_incarnation(timbre) == job_.incarnation;
        if (published && !job_.blending) morph.set_authored_sound(timbre, candidate_, false, false);
        finish(published, synthesis, morph);
        return true;
    }
    }
    return false;
}
}
