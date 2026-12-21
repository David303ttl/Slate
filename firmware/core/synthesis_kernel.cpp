/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "synthesis_kernel.h"
#include "bytes_equal.h"
#include "parameter_controls.h"
#include <cstring>
#if defined(SLATE_TIMING)
#include "timing_profile.h"
#endif

namespace slate {
namespace {
bool same_value(const slate_parameter_descriptor& descriptor, slate_parameter_value left,
                slate_parameter_value right) {
    return descriptor.type == SLATE_PARAMETER_CONTINUOUS
        ? left.continuous == right.continuous : left.discrete == right.discrete;
}
static_assert(sizeof(slate_parameter_value) == sizeof(uint32_t), "parameter values are one word");
void copy_values(slate_parameter_value* output, const slate_parameter_value* input, uint16_t count) {
    std::memcpy(output, input, count * sizeof(*output));
}
bool same_words(const slate_parameter_value* left, const slate_parameter_value* right, uint16_t count) {
    for (uint16_t index = 0; index < count; ++index)
        if (left[index].discrete != right[index].discrete) return false;
    return true;
}
bool same_values(const ControlSnapshot& snapshot, const slate_parameter_value* values) {
    const auto* layout = snapshot.modulation.layout;
    for (uint16_t index = 0; index < layout->count; ++index)
        if (snapshot.values[index].discrete != values[index].discrete &&
            !same_value(*layout->parameters[index], snapshot.values[index], values[index])) return false;
    return true;
}
bool resolved_pitch_reserved_fields_are_zero(const ResolvedPitch& pitch) {
    for (size_t index = 0; index < sizeof(pitch.reserved); ++index)
        if (pitch.reserved[index] != resolved_pitch_reserved_byte_value) return false;
    return true;
}
}

bool valid_engine_note_action(const EngineNoteAction& action) {
    const auto kind = static_cast<uint8_t>(action.kind);
    const auto step_kind = static_cast<uint8_t>(action.step_kind);
    constexpr uint8_t allowed_flags = accent | slide | gate_continuous | pitch_latch_strobe | force_retrigger;
    const auto& pitch = action.pitch;
    const bool reserved_fields_zero = resolved_pitch_reserved_fields_are_zero(pitch);
    const bool zero_pitch = pitch.key == midi_key_min && reserved_fields_zero &&
        pitch.reference_hz == zero_reference_hz && pitch.key_norm == zero_key_norm;
    const bool valid_pitch = pitch.key <= midi_key_max && reserved_fields_zero &&
        std::isfinite(pitch.reference_hz) && pitch.reference_hz > zero_reference_hz &&
        std::isfinite(pitch.key_norm) && pitch.key_norm >= pitch_key_norm_minimum &&
        pitch.key_norm <= pitch_key_norm_maximum &&
        std::fabs(pitch.key_norm - midi_key_norm(pitch.key)) <= pitch_key_norm_match_tolerance;
    const bool pitch_action = (action.kind == EngineActionKind::note_on &&
                               action.step_kind == StepKind::none) ||
        (action.kind == EngineActionKind::step &&
         action.step_kind == StepKind::note);
    const bool valid_pitch_velocity = action.kind == EngineActionKind::step
        ? action.velocity.raw() == nominal_step_velocity
        : action.velocity.valid_note_on();
    const bool pitch_free_action = (action.kind == EngineActionKind::note_off &&
                                    action.step_kind == StepKind::none) ||
        (action.kind == EngineActionKind::step &&
         (action.step_kind == StepKind::rest ||
          action.step_kind == StepKind::tie));
    return kind <= static_cast<uint8_t>(EngineActionKind::step) &&
           step_kind <= static_cast<uint8_t>(StepKind::tie) &&
           (action.flags & static_cast<uint8_t>(~allowed_flags)) == 0 &&
           action.engine_generation != 0 && action.reserved == 0 &&
           ((pitch_action && valid_pitch && valid_pitch_velocity) ||
            (pitch_free_action && zero_pitch));
}

void ControlPublication::initialize() {
    for (uint8_t timbre = 0; timbre < timbre_count; ++timbre) {
        for (auto& slot : slots_[timbre]) slot = {};
        active_index_[timbre] = 0;
        pending_[timbre] = false;
        progress_[timbre].step = SuccessorStep::idle;
        settle_pending_[timbre] = false;
        bank_only_[timbre] = false;
        bank_deferred_[timbre] = false;
    }
}
ControlStageStatus ControlPublication::stage(uint8_t timbre_id, const EngineRegistryEntry& engine,
                                             const slate_parameter_value* values, uint16_t count,
                                             const UtilityFilterPrepared* preprepared_utility,
                                             const PreparedGain* preprepared_level,
                                             uint8_t bank_transition_mask, const WavetableSet* banks) {
    return stage_candidate(timbre_id, engine, values, count, false, preprepared_utility, preprepared_level,
                           bank_transition_mask, banks);
}
ControlStageStatus ControlPublication::stage_parameter(uint8_t timbre_id,
                                                       const EngineRegistryEntry& engine,
                                                       uint32_t parameter,
                                                       slate_parameter_value value,
                                                       const UtilityFilterPrepared* preprepared_utility,
                                                       const PreparedGain* preprepared_level,
                                                       uint8_t bank_transition_mask, const WavetableSet* banks) {
    const ParameterEdit edit{parameter, value};
    return stage_candidate(timbre_id, engine, nullptr, 0, false, preprepared_utility,
                           preprepared_level, bank_transition_mask, banks, &edit);
}
ControlStageStatus ControlPublication::stage_successor(uint8_t timbre_id,
                                                       const EngineRegistryEntry& engine,
                                                       const slate_parameter_value* values,
                                                       uint16_t count,
                                                       const WavetableSet* banks,
                                                       bool defer_prepare) {
    return stage_candidate(timbre_id, engine, values, count, true, nullptr, nullptr, 0, banks, nullptr,
                           defer_prepare);
}
const slate_engine_parameter_layout* ControlPublication::checked_layout(uint8_t timbre_id,
                                                                    const EngineRegistryEntry& engine,
                                                                    ControlStageStatus& failure) const {
    failure = ControlStageStatus::invalid_timbre;
    if (timbre_id >= timbre_count) return nullptr;
    const auto* expected_layout = generated_parameter_layout_for_engine(engine.id);
    failure = ControlStageStatus::engine_unavailable;
    if (expected_layout == nullptr || engine.operations == nullptr || engine.operations->prepare_controls == nullptr)
        return nullptr;
    failure = ControlStageStatus::resource_limit;
    if (!valid_engine_resources(engine)) return nullptr;
    failure = ControlStageStatus::invalid_layout;
    return engine.parameter_layout == expected_layout ? expected_layout : nullptr;
}

// Equal values can still select other PCM after a bank file is replaced. Engines that fade between banks admit one
// bank transition per slot at a time.
bool ControlPublication::resolve_banks(const EngineRegistryEntry& engine, const ControlSnapshot& validated,
                                       const ControlSnapshot& current, const slate_parameter_value* values,
                                       const WavetableSet* banks, bool binding_successor,
                                       uint8_t bank_transition_mask, ResolvedBanks& resolved,
                                       ControlStageStatus& failure) const {
    const auto& fields = *engine.banks;
    const bool bank_transitions = engine.operations->bank_transition_active != nullptr;
    const auto prepared_by = [&](const ControlSnapshot& snapshot, uint8_t slot) {
        return snapshot.generation != 0 && snapshot.modulation.engine_id == engine.id ?
            *prepared_bank(fields, snapshot.prepared, slot) : WavetableBank{};
    };
    const auto differs = [](const WavetableBank& left, const WavetableBank& right) {
        return left.pcm != right.pcm || !left.same_sound(right);
    };
    for (uint8_t slot = 0; slot < fields.count; ++slot) {
        auto& bank = resolved.resident[slot];
        const auto accepted = prepared_by(validated, slot), published = prepared_by(current, slot);
        if (!bank_referenced(fields, slot, values)) {
            bank.number = static_cast<uint8_t>(values[fields.values[slot]].discrete);
            continue;
        }
        bank = banks != nullptr ? banks->banks[slot] : binding_successor ? WavetableBank{} : accepted;
        if (!bank_answers(fields, slot, values, bank)) {
            failure = banks != nullptr ? ControlStageStatus::invalid_value : ControlStageStatus::bank_unresolved;
            return false;
        }
        resolved.rebanked |= differs(bank, accepted);
        resolved.differs_from_published |= differs(bank, published);
        if (bank_transitions && !binding_successor && !bank.same_sound(accepted) &&
            (((bank_transition_mask >> slot) & 1u) != 0 || !accepted.same_sound(published))) {
            failure = ControlStageStatus::bank_busy;
            return false;
        }
    }
    return true;
}

ControlStageStatus ControlPublication::arm_morph_step(uint8_t timbre_id, EngineId engine, uint64_t generation,
                                                      SuccessorStep step) {
    progress_[timbre_id].morph = true;
    progress_[timbre_id].engine = engine;
    progress_[timbre_id].generation = generation;
    progress_[timbre_id].step = step;
    return ControlStageStatus::prepare_pending;
}

ControlStageStatus ControlPublication::stage_candidate(uint8_t timbre_id,
                                                      const EngineRegistryEntry& engine,
                                                      const slate_parameter_value* values,
                                                      uint16_t count, bool binding_successor,
                                                      const UtilityFilterPrepared* preprepared_utility,
                                                      const PreparedGain* preprepared_level,
                                                      uint8_t bank_transition_mask,
                                                      const WavetableSet* banks,
                                                      const ParameterEdit* edit, bool defer_prepare) {
    ControlStageStatus failure{};
    const auto* layout = checked_layout(timbre_id, engine, failure);
    if (layout == nullptr) return failure;
    if (edit != nullptr) count = layout->count;
    if (count != layout->count || count > SLATE_ENGINE_PARAMETER_MAX_COUNT ||
        (count != 0 && (layout->parameters == nullptr || (edit == nullptr && values == nullptr))))
        return ControlStageStatus::invalid_layout;
    auto& current = slots_[timbre_id][active_index_[timbre_id]];
    auto& candidate = slots_[timbre_id][active_index_[timbre_id] ^ 1u];
    const auto& validated = pending_[timbre_id] ? candidate : current;
    const bool reuse_validation = validated.generation != 0 &&
        validated.modulation.compatible_with(engine.id, layout);
    // A deferred successor advances one step per request and keeps its intermediate state in the unpublished
    // slot. Any other request, or a change of engine, values or published controls, restarts it.
    const bool stepwise = defer_prepare && binding_successor && edit == nullptr && !pending_[timbre_id];
    if (!stepwise || progress_[timbre_id].morph ||
        (progress_[timbre_id].step != SuccessorStep::idle &&
         (progress_[timbre_id].engine != engine.id || progress_[timbre_id].generation != current.generation ||
          !same_words(candidate.values, values, count))))
        progress_[timbre_id].step = SuccessorStep::idle;
    if (stepwise) progress_[timbre_id].morph = false;
    const SuccessorStep step = progress_[timbre_id].step;
    const bool compiled = stepwise && step >= SuccessorStep::compiled;
    const auto& bank_fields = *engine.banks;
    const bool bank_parameter_edit = edit != nullptr && !binding_successor &&
        bank_selection_slot(bank_fields, edit->parameter) != no_engine_bank;
    ModulationProgram workspace{};
    if (!reuse_validation && !compiled) workspace = {engine.id, layout};
    PreparedControls input{current.generation + 1, values, count,
                           reuse_validation ? &validated.modulation :
                           compiled ? &candidate.modulation : &workspace};
    slate_parameter_value scratch_values[SLATE_ENGINE_PARAMETER_MAX_COUNT];
    auto* constrained = pending_[timbre_id] ? scratch_values : candidate.values;
    if (edit != nullptr) {
        if (pending_[timbre_id] && candidate.binding_successor) return ControlStageStatus::binding_successor_pending;
        if (!reuse_validation || edit->parameter >= SLATE_PARAMETER_COUNT) return ControlStageStatus::invalid_layout;
        input.values = validated.values;
        const auto* field = control_parameter(input, edit->parameter);
        if (field == nullptr) return ControlStageStatus::invalid_layout;
        if (!same_value(slate_parameters[edit->parameter], *field, edit->value) &&
            !slate_parameter_validate(edit->parameter, edit->value))
            return ControlStageStatus::invalid_value;
        copy_values(constrained, validated.values, count);
        constrained[field - validated.values] = edit->value;
        input.values = constrained;
    } else if (!stepwise || step == SuccessorStep::idle || step == SuccessorStep::validating) {
        const uint16_t first = stepwise && step == SuccessorStep::validating ? progress_[timbre_id].validated : 0;
        const uint16_t end = stepwise && count - first > validation_parameters_per_request ?
            static_cast<uint16_t>(first + validation_parameters_per_request) : count;
        for (uint16_t index = first; index < end; ++index) {
            const auto* descriptor = layout->parameters[index];
            if (reuse_validation && same_value(*descriptor, validated.values[index], values[index])) continue;
            const auto parameter = static_cast<uint32_t>(descriptor - slate_parameters);
            if (!slate_parameter_validate(parameter, values[index])) return ControlStageStatus::invalid_value;
        }
        if (stepwise) {
            if (step == SuccessorStep::idle) {
                copy_values(candidate.values, values, count);
                progress_[timbre_id].engine = engine.id;
                progress_[timbre_id].generation = current.generation;
            }
            progress_[timbre_id].validated = end;
            progress_[timbre_id].step = end == count ? SuccessorStep::validated : SuccessorStep::validating;
            return ControlStageStatus::prepare_pending;
        }
    }
    if (pending_[timbre_id] && candidate.binding_successor && !binding_successor)
        return ControlStageStatus::binding_successor_pending;
    if (pending_[timbre_id] && !binding_successor &&
        (candidate.modulation.engine_id != engine.id || candidate.modulation.layout != layout))
        return ControlStageStatus::incompatible_pending;
    ResolvedBanks resolved{};
    if (!resolve_banks(engine, validated, current, input.values, banks, binding_successor, bank_transition_mask,
                       resolved, failure))
        return failure;
    UtilityFilterPrepared utility;
    ParameterDelta delta{};
    const ParameterDelta* changes = nullptr;
    const auto* base = control_parameter(input, SLATE_PARAMETER_FILTER_UTILITY_BASE);
    const auto* width = control_parameter(input, SLATE_PARAMETER_FILTER_UTILITY_WIDTH);
    if (base != nullptr && width != nullptr) {
        UtilityFilterRequest request{base->continuous, width->continuous};
        if (preprepared_utility != nullptr) {
            if (edit != nullptr) {
                if (!preprepared_utility->ready() ||
                    (edit->parameter != SLATE_PARAMETER_FILTER_UTILITY_BASE &&
                     edit->parameter != SLATE_PARAMETER_FILTER_UTILITY_WIDTH)) return ControlStageStatus::invalid_value;
                request = preprepared_utility->request();
                const float resolved = edit->parameter == SLATE_PARAMETER_FILTER_UTILITY_BASE ? request.base : request.width;
                if (edit->value.continuous != resolved) return ControlStageStatus::invalid_value;
            } else if (!preprepared_utility->matches(request)) {
                return ControlStageStatus::invalid_value;
            }
        } else if (!validated.prepared.utility.matches(request)) {
            if (!utility.constrain(request)) return ControlStageStatus::invalid_value;
            preprepared_utility = &utility;
        }
        if (request.base != base->continuous || request.width != width->continuous) {
            if (input.values != constrained)
                copy_values(constrained, input.values, count);
            constrained[base - input.values].continuous = request.base;
            constrained[width - input.values].continuous = request.width;
            input.values = constrained;
        }
    } else if (preprepared_utility != nullptr) return ControlStageStatus::invalid_value;
    // A step sequence resumes from the values it validated, so it cannot carry a changed utility pair.
    if (stepwise && input.values != values) {
        progress_[timbre_id].step = SuccessorStep::idle;
        return ControlStageStatus::invalid_value;
    }
    if (edit != nullptr) {
        const auto same_at = [&](uint32_t parameter) {
            const uint16_t index = layout->local_indices[parameter];
            return index >= count || same_value(slate_parameters[parameter], validated.values[index],
                                                input.values[index]);
        };
        for (const uint32_t parameter : {edit->parameter, uint32_t{SLATE_PARAMETER_FILTER_UTILITY_BASE},
                                         uint32_t{SLATE_PARAMETER_FILTER_UTILITY_WIDTH}})
            if (!delta.contains(parameter) && !same_at(parameter))
                delta.parameters[delta.count++] = static_cast<uint16_t>(parameter);
        if (delta.count == 0 && !resolved.rebanked) return ControlStageStatus::unchanged;
        changes = &delta;
        if (!resolved.differs_from_published && pending_[timbre_id] && current.generation != 0 &&
            current.modulation.compatible_with(engine.id, layout) &&
            same_words(current.values, input.values, count)) {
            pending_[timbre_id] = false;
            return ControlStageStatus::unchanged;
        }
    } else if (!stepwise) {
        if (pending_[timbre_id] && candidate.binding_successor == binding_successor &&
            candidate.modulation.compatible_with(engine.id, layout) && same_values(candidate, input.values) &&
            !resolved.rebanked)
            return ControlStageStatus::unchanged;
        if (!binding_successor && !resolved.differs_from_published && current.generation != 0 &&
            current.modulation.compatible_with(engine.id, layout) && same_values(current, input.values)) {
            pending_[timbre_id] = false;
            return ControlStageStatus::unchanged;
        }
    }
    if (current.generation == UINT64_MAX) return ControlStageStatus::generation_exhausted;
    const uint64_t next_generation = current.generation + 1;
    const bool bank_only = bank_parameter_edit && preprepared_utility == nullptr && preprepared_level == nullptr;
    if (bank_only) {
        if (!pending_[timbre_id]) {
            candidate.prepared = validated.prepared;
            candidate.modulation = validated.modulation;
            candidate.modulation_generation = validated.modulation_generation;
        }
        candidate.prepared.envelopes.generation = next_generation;
        candidate.prepared.engine_generation = next_generation;
    } else {
        auto& program = pending_[timbre_id] ? workspace : candidate.modulation;
        if (!compiled) {
#if defined(SLATE_TIMING)
            ForegroundProbe probe(SLATE_TIMING_EDIT_COMPILE);
#endif
            if (!(reuse_validation && changes != nullptr &&
                  refresh_modulation_program(validated.modulation, *changes, input.values, program)) &&
                !compile_modulation_program(engine.id, layout, input.values, program,
                                            reuse_validation ? &validated.modulation : nullptr, changes,
                                            morph_spans_[timbre_id]))
                return ControlStageStatus::invalid_value;
            input.modulation = &program;
            if (stepwise) {
                progress_[timbre_id].step = SuccessorStep::compiled;
                return ControlStageStatus::prepare_pending;
            }
        }
        const auto* previous = current.generation != 0 && current.modulation.engine_id == engine.id
            ? &current.prepared : nullptr;
        const auto cached = validated.view();
        const auto prepare = [&](PreparedSoundControls& destination, PreparationPart part) {
#if defined(SLATE_TIMING)
            ForegroundProbe probe(SLATE_TIMING_EDIT_PREPARE);
#endif
            return prepare_sound_controls(input, previous, engine.operations->prepare_controls, destination,
                                          &cached, preprepared_utility, preprepared_level,
                                          reuse_validation ? changes : nullptr, part);
        };
        if (stepwise && step >= SuccessorStep::compiled && step < SuccessorStep::shared) {
            const auto part = step == SuccessorStep::compiled ? PreparationPart::head
                : step == SuccessorStep::headed ? PreparationPart::sources : PreparationPart::common;
            if (!prepare(candidate.prepared, part)) {
                progress_[timbre_id].step = SuccessorStep::idle;
                return ControlStageStatus::preparation_failed;
            }
            progress_[timbre_id].step = step == SuccessorStep::compiled ? SuccessorStep::headed
                : step == SuccessorStep::headed ? SuccessorStep::sourced : SuccessorStep::shared;
            return ControlStageStatus::prepare_pending;
        }
        if (pending_[timbre_id]) {
            // A failed coalesced edit must preserve the whole pending snapshot.
            PreparedSoundControls replacement;
            if (!prepare(replacement, PreparationPart::whole)) return ControlStageStatus::preparation_failed;
            candidate.prepared = replacement;
        } else if (!prepare(candidate.prepared, stepwise ? PreparationPart::engine : PreparationPart::whole)) {
            progress_[timbre_id].step = SuccessorStep::idle;
            return ControlStageStatus::preparation_failed;
        }
        if (&program != &candidate.modulation) candidate.modulation = program;
        candidate.modulation_generation = next_generation;
    }
    for (uint8_t slot = 0; slot < bank_fields.count; ++slot)
        *prepared_bank(bank_fields, candidate.prepared, slot) = resolved.resident[slot];
    candidate.generation = next_generation;
    candidate.binding_successor = binding_successor;
    if (!stepwise && candidate.values != input.values)
        copy_values(candidate.values, input.values, count);
    bank_only_[timbre_id] = bank_only && (!pending_[timbre_id] || bank_only_[timbre_id]);
    if (!pending_[timbre_id]) bank_deferred_[timbre_id] = false;
    pending_[timbre_id] = true;
    reset_step(timbre_id);
    return ControlStageStatus::staged;
}

ControlStageStatus ControlPublication::stage_morph(uint8_t timbre_id, const EngineRegistryEntry& engine,
                                                   const slate_parameter_value* values, uint16_t count,
                                                   const SectionMask& sections,
                                                   const UtilityFilterPrepared* preprepared_utility,
                                                   uint8_t bank_transition_mask, const WavetableSet* banks,
                                                   bool defer_prepare) {
    ControlStageStatus failure{};
    const auto* layout = checked_layout(timbre_id, engine, failure);
    if (layout == nullptr) return failure;
    if (count != layout->count || count > SLATE_ENGINE_PARAMETER_MAX_COUNT ||
        (count != 0 && (layout->parameters == nullptr || values == nullptr)))
        return ControlStageStatus::invalid_layout;
    auto& current = slots_[timbre_id][active_index_[timbre_id]];
    auto& candidate = slots_[timbre_id][active_index_[timbre_id] ^ 1u];
    if (current.generation == 0 || !current.modulation.compatible_with(engine.id, layout))
        return ControlStageStatus::invalid_layout;
    if (pending_[timbre_id]) {
        if (candidate.binding_successor) return ControlStageStatus::binding_successor_pending;
        if (candidate.modulation.engine_id != engine.id || candidate.modulation.layout != layout)
            return ControlStageStatus::incompatible_pending;
        if (defer_prepare) return ControlStageStatus::prepare_pending;
    }
    if (!defer_prepare || !progress_[timbre_id].morph ||
        (progress_[timbre_id].step != SuccessorStep::idle &&
         (progress_[timbre_id].engine != engine.id || progress_[timbre_id].generation != current.generation ||
          !same_words(candidate.values, values, count)))) {
        progress_[timbre_id].step = SuccessorStep::idle;
    }
    const SuccessorStep step = progress_[timbre_id].step;
    const auto& validated = pending_[timbre_id] ? candidate : current;
    const auto& bank_fields = *engine.banks;
    ResolvedBanks resolved{};
    if (!resolve_banks(engine, validated, current, values, banks, false, bank_transition_mask, resolved, failure))
        return failure;
    const uint32_t morph_revision = this->morph_revision(timbre_id, engine.id);
    const auto morph_current = [&](const ControlSnapshot& snapshot) {
        return snapshot.modulation.morph_destination == modulation_no_destination ||
            snapshot.modulation.morph_revision == morph_revision;
    };
    if (step == SuccessorStep::idle) {
        if (pending_[timbre_id] && same_values(candidate, values) && !resolved.rebanked && morph_current(candidate))
            return ControlStageStatus::unchanged;
        if (!pending_[timbre_id] && !resolved.differs_from_published && same_values(current, values) &&
            morph_current(current))
            return ControlStageStatus::unchanged;
        if (pending_[timbre_id] && !resolved.differs_from_published && same_values(current, values) &&
            morph_current(current)) {
            pending_[timbre_id] = false;
            return ControlStageStatus::unchanged;
        }
    }
    if (current.generation == UINT64_MAX) return ControlStageStatus::generation_exhausted;
    const uint64_t next_generation = current.generation + 1;
    PreparedControls input{next_generation, values, count, &current.modulation};
    UtilityFilterPrepared constrained_utility{};
    slate_parameter_value scratch_values[SLATE_ENGINE_PARAMETER_MAX_COUNT];
    auto* target_values = pending_[timbre_id] ? scratch_values : candidate.values;
    if (step == SuccessorStep::idle) {
        copy_values(target_values, values, count);
        const auto* base = control_parameter(input, SLATE_PARAMETER_FILTER_UTILITY_BASE);
        const auto* width = control_parameter(input, SLATE_PARAMETER_FILTER_UTILITY_WIDTH);
        if (base != nullptr && width != nullptr) {
            UtilityFilterRequest request{base->continuous, width->continuous};
            if (preprepared_utility != nullptr) {
                if (!preprepared_utility->matches(request)) return ControlStageStatus::invalid_value;
                constrained_utility = *preprepared_utility;
            } else if (!validated.prepared.utility.matches(request)) {
                if (!constrained_utility.constrain(request)) return ControlStageStatus::invalid_value;
                preprepared_utility = &constrained_utility;
            }
            target_values[base - values].continuous = request.base;
            target_values[width - values].continuous = request.width;
        } else if (preprepared_utility != nullptr) {
            return ControlStageStatus::invalid_value;
        }
    } else {
        target_values = candidate.values;
    }
    input.values = target_values;
    const bool need_mod_compile = sections.mod_routes || current.modulation.route_count != 0;
    const bool defer_after_compile = defer_prepare && need_mod_compile;
    const bool defer_after_head = defer_prepare;
    const bool defer_after_sources = defer_prepare;
    const bool defer_after_common = defer_prepare;

    ModulationProgram workspace{};
    auto& program = pending_[timbre_id] ? workspace : candidate.modulation;
    if (step == SuccessorStep::idle && defer_after_compile && !pending_[timbre_id]) {
        const bool refreshed = !sections.mod_routes &&
            refresh_modulation_bases(current.modulation, current.values, target_values, program,
                                     morph_spans_[timbre_id]);
        return arm_morph_step(timbre_id, engine.id, current.generation,
                              refreshed ? SuccessorStep::compiled : SuccessorStep::validated);
    }
    if (step == SuccessorStep::idle || step == SuccessorStep::validated) {
        if (need_mod_compile) {
#if defined(SLATE_TIMING)
            ForegroundProbe probe(SLATE_TIMING_EDIT_COMPILE);
#endif
            if (!compile_modulation_program(engine.id, layout, target_values, program, nullptr, nullptr,
                                            morph_spans_[timbre_id]))
                return ControlStageStatus::invalid_value;
        } else {
            program = current.modulation;
        }
        if (defer_after_compile) {
            return arm_morph_step(timbre_id, engine.id, current.generation, SuccessorStep::compiled);
        }
    }
    input.modulation = &program;
    const auto cached = validated.view();
    const auto prepare = [&](PreparedSoundControls& destination, PreparationPart part) {
#if defined(SLATE_TIMING)
        ForegroundProbe probe(SLATE_TIMING_EDIT_PREPARE);
#endif
        return prepare_sound_controls(input, &current.prepared, engine.operations->prepare_controls, destination,
                                      &cached, preprepared_utility, nullptr, nullptr, part, &sections);
    };
    if (pending_[timbre_id]) {
        PreparedSoundControls replacement;
        if (!prepare(replacement, PreparationPart::whole)) return ControlStageStatus::preparation_failed;
        candidate.prepared = replacement;
    } else {
        if (step == SuccessorStep::idle || step == SuccessorStep::compiled) {
            if (!prepare(candidate.prepared, PreparationPart::head)) {
                reset_step(timbre_id);
                return ControlStageStatus::preparation_failed;
            }
            if (defer_after_head) {
                return arm_morph_step(timbre_id, engine.id, current.generation, SuccessorStep::headed);
            }
        }
        if (step == SuccessorStep::idle || step == SuccessorStep::compiled || step == SuccessorStep::headed) {
            if (!prepare(candidate.prepared, PreparationPart::sources)) {
                reset_step(timbre_id);
                return ControlStageStatus::preparation_failed;
            }
            if (defer_after_sources) {
                return arm_morph_step(timbre_id, engine.id, current.generation, SuccessorStep::sourced);
            }
        }
        if (step != SuccessorStep::shared) {
            if (!prepare(candidate.prepared, PreparationPart::common)) {
                reset_step(timbre_id);
                return ControlStageStatus::preparation_failed;
            }
            if (defer_after_common) {
                return arm_morph_step(timbre_id, engine.id, current.generation, SuccessorStep::shared);
            }
        }
        if (!prepare(candidate.prepared, PreparationPart::engine)) {
            reset_step(timbre_id);
            return ControlStageStatus::preparation_failed;
        }
    }
    if (&program != &candidate.modulation) candidate.modulation = program;
    candidate.modulation_generation = next_generation;
    for (uint8_t slot = 0; slot < bank_fields.count; ++slot)
        *prepared_bank(bank_fields, candidate.prepared, slot) = resolved.resident[slot];
    candidate.generation = next_generation;
    candidate.binding_successor = false;
    if (candidate.values != target_values) copy_values(candidate.values, target_values, count);
    bank_only_[timbre_id] = false;
    bank_deferred_[timbre_id] = false;
    pending_[timbre_id] = true;
    reset_step(timbre_id);
    return ControlStageStatus::staged;
}
const ControlSnapshot* ControlPublication::block_candidate(uint8_t timbre_id,
    const ControlSnapshot& current, EngineId bound, EngineId successor) {
    const auto& candidate = slots_[timbre_id][active_index_[timbre_id] ^ 1u];
    if (successor != EngineId::unbound) {
        if (!has_successor(timbre_id, successor, generated_parameter_layout_for_engine(successor)))
            pending_[timbre_id] = false;
        return nullptr;
    }
    if (candidate.binding_successor ||
        !candidate.compatible_with(bound, generated_parameter_layout_for_engine(bound)) ||
        current.generation == UINT64_MAX || candidate.generation != current.generation + 1) {
        pending_[timbre_id] = false;
        return nullptr;
    }
    return &candidate;
}
bool ControlPublication::has_successor(uint8_t timbre_id, EngineId engine,
                                       const slate_engine_parameter_layout* layout) const {
    if (timbre_id >= timbre_count || !pending_[timbre_id]) return false;
    const auto& candidate = slots_[timbre_id][active_index_[timbre_id] ^ 1u];
    return candidate.binding_successor && candidate.compatible_with(engine, layout) &&
        candidate.generation == slots_[timbre_id][active_index_[timbre_id]].generation + 1;
}
void ControlPublication::publish_successor(uint8_t timbre_id) {
    if (!pending_[timbre_id]) return;
    active_index_[timbre_id] ^= 1u;
    pending_[timbre_id] = false;
    bank_only_[timbre_id] = false;
    bank_deferred_[timbre_id] = false;
    auto& published = slots_[timbre_id][active_index_[timbre_id]];
    published.binding_successor = false;
    settle_pending_[timbre_id] = true;
}
void ControlPublication::discard_successor(uint8_t timbre_id) {
    if (timbre_id < timbre_count) progress_[timbre_id].step = SuccessorStep::idle;
    if (timbre_id < timbre_count && pending_[timbre_id] &&
        slots_[timbre_id][active_index_[timbre_id] ^ 1u].binding_successor)
        pending_[timbre_id] = false;
}
const ControlSnapshot* ControlPublication::active(uint8_t timbre_id) const {
    return timbre_id < timbre_count ? &slots_[timbre_id][active_index_[timbre_id]] : nullptr;
}
const ControlSnapshot* ControlPublication::pending(uint8_t timbre_id) const {
    return timbre_id < timbre_count && pending_[timbre_id]
        ? &slots_[timbre_id][active_index_[timbre_id] ^ 1u] : nullptr;
}
}
