/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "sequencer_runtime.h"
#include "integer_division.h"
#include <algorithm>
#include <array>
#include <limits>
#include <new>

namespace {
constexpr uint32_t whole_gate_percent = static_cast<uint32_t>(SLATE_PARAMETER_PERCENT_PER_UNIT);
constexpr uint32_t half_gate_percent = whole_gate_percent / 2;
constexpr int8_t euclidean_direct_root_offset_semitones = 0;
constexpr uint8_t euclidean_velocity_random_minimum = 60;   // MIDI velocity
constexpr uint8_t euclidean_velocity_random_maximum = 120;  // MIDI velocity
constexpr uint32_t euclidean_velocity_random_scale = 100;   // percent
constexpr uint32_t euclidean_velocity_seeds[slate::direct_midi_timbre_count] = {0x2545F491u, 0x6C078965u};
constexpr uint8_t no_root_port = SLATE_MIDI_PORT_COUNT;
constexpr uint16_t density_rounding_half_divisor = 2;

constexpr auto build_division_catalog() {
    struct WholeNoteFraction { uint16_t numerator, denominator; };
    constexpr WholeNoteFraction fractions[] = SLATE_PARAMETER_LINEAR_DIVISION_FRACTIONS;
    std::array<uint16_t, SLATE_PARAMETER_LINEAR_DIVISION_COUNT> catalog{};
    for (uint32_t index = 0; index < catalog.size(); ++index) {
        const auto& fraction = fractions[index];
        const uint32_t numerator_ticks = slate::grid_ticks_per_whole_note * fraction.numerator;
        const uint32_t ticks = numerator_ticks / fraction.denominator;
        if (ticks == 0 || ticks > UINT16_MAX || numerator_ticks % fraction.denominator != 0)
            return decltype(catalog){};
        catalog[index] = static_cast<uint16_t>(ticks);
    }
    return catalog;
}

constexpr auto division_ticks = build_division_catalog();
static_assert(division_ticks.front() != 0, "LINEAR divisions must be whole grid ticks");
}

bool slate::valid_euclidean_settings(const EuclideanSettings& settings) {
    for (const auto condition : settings.conditions)
        if (!valid_step_condition(condition)) return false;
    for (const auto velocity : settings.velocities)
        if (!valid_euclidean_step_velocity(velocity)) return false;
    return settings.velocity_random <= euclidean_velocity_random_scale && settings.steps >= euclidean_step_minimum && settings.steps <= euclidean_step_capacity &&
           settings.pulses <= settings.steps && settings.rotation < settings.steps &&
           settings.reference_steps >= euclidean_step_minimum &&
           settings.reference_steps <= euclidean_step_capacity &&
           settings.reference_pulses <= settings.reference_steps;
}

bool slate::equal_euclidean_settings(const EuclideanSettings& left, const EuclideanSettings& right) {
    for (uint8_t step = 0; step < euclidean_step_capacity; ++step)
        if (left.conditions[step] != right.conditions[step] || left.velocities[step] != right.velocities[step])
            return false;
    return left.velocity_random == right.velocity_random && left.steps == right.steps && left.pulses == right.pulses && left.rotation == right.rotation &&
           left.density_locked == right.density_locked && left.reference_steps == right.reference_steps &&
           left.reference_pulses == right.reference_pulses && left.source_division == right.source_division;
}

bool slate::set_euclidean_condition(EuclideanSettings& settings, uint8_t step, uint8_t condition) {
    if (!valid_euclidean_settings(settings) || step >= euclidean_step_capacity ||
        !valid_step_condition(condition)) return false;
    settings.conditions[step] = condition;
    return true;
}

bool slate::set_euclidean_velocity(EuclideanSettings& settings, uint8_t step, uint8_t velocity) {
    if (!valid_euclidean_settings(settings) || step >= euclidean_step_capacity ||
        !valid_euclidean_step_velocity(velocity)) return false;
    settings.velocities[step] = velocity;
    return true;
}

uint8_t slate::randomized_euclidean_velocity(uint8_t velocity, uint8_t amount, uint32_t& state) {
    if (amount == 0) return velocity;
    state = noise_advance(noise_seed(state));
    constexpr uint32_t span = euclidean_velocity_random_maximum - euclidean_velocity_random_minimum + 1u;
    const int32_t target = euclidean_velocity_random_minimum +
                           static_cast<int32_t>((uint64_t{state} * span) >> std::numeric_limits<uint32_t>::digits);
    const int32_t scaled = (target - velocity) * amount;
    constexpr int32_t half = euclidean_velocity_random_scale / 2;
    const int32_t moved = velocity + (scaled + (scaled < 0 ? -half : half)) /
                                         static_cast<int32_t>(euclidean_velocity_random_scale);
    return static_cast<uint8_t>(std::clamp<int32_t>(moved, euclidean_velocity_random_minimum,
                                                      euclidean_velocity_random_maximum));
}

bool slate::set_euclidean_steps(EuclideanSettings& settings, uint8_t steps) {
    if (!valid_euclidean_settings(settings) || steps < euclidean_step_minimum ||
        steps > euclidean_step_capacity) return false;

    auto candidate = settings;
    candidate.steps = steps;
    if (candidate.density_locked) {
        const auto scaled_pulses = static_cast<uint16_t>(candidate.reference_pulses) * steps;
        const auto rounded_pulses = static_cast<uint16_t>(
            (scaled_pulses + candidate.reference_steps / density_rounding_half_divisor) /
            candidate.reference_steps);
        candidate.pulses = static_cast<uint8_t>(rounded_pulses);
        if (candidate.reference_pulses != 0 && candidate.pulses == 0) candidate.pulses = 1;
        if (candidate.pulses > steps) candidate.pulses = steps;
    } else if (candidate.pulses > steps) {
        candidate.pulses = steps;
    }
    candidate.rotation = static_cast<uint8_t>(candidate.rotation % steps);
    settings = candidate;
    return true;
}

bool slate::set_euclidean_pulses(EuclideanSettings& settings, uint8_t pulses) {
    if (!valid_euclidean_settings(settings) || pulses > settings.steps) return false;
    auto candidate = settings;
    candidate.pulses = pulses;
    if (candidate.density_locked) {
        candidate.reference_steps = candidate.steps;
        candidate.reference_pulses = pulses;
    }
    settings = candidate;
    return true;
}

bool slate::set_euclidean_rotation(EuclideanSettings& settings, uint8_t rotation) {
    if (!valid_euclidean_settings(settings) || rotation >= settings.steps) return false;
    settings.rotation = rotation;
    return true;
}

bool slate::set_euclidean_density_lock(EuclideanSettings& settings, bool enabled) {
    if (!valid_euclidean_settings(settings)) return false;
    if (enabled && !settings.density_locked) {
        settings.reference_steps = settings.steps;
        settings.reference_pulses = settings.pulses;
    }
    settings.density_locked = enabled;
    return true;
}

bool slate::prepare_euclidean(const EuclideanSettings& settings, uint32_t working_revision,
                              EuclideanPrepared& prepared) {
    if (!valid_euclidean_settings(settings)) return false;

    uint64_t mask = 0;
    for (uint8_t position = 0; position < settings.steps; ++position) {
        const auto phase = static_cast<uint16_t>(position) * settings.pulses;
        if ((phase % settings.steps) < settings.pulses) {
            const auto rotated_position = static_cast<uint8_t>(
                (position + settings.rotation) % settings.steps);
            mask |= uint64_t{1} << rotated_position;
        }
    }

    const EuclideanPrepared candidate{settings, mask, working_revision};
    prepared = candidate;
    return true;
}

namespace {
struct LinearStepBounds {
    int32_t kind_min;
    int32_t kind_max;
    int32_t offset_min;
    int32_t offset_max;
    int32_t velocity_min;
    int32_t velocity_max;

    static LinearStepBounds generated() {
        const auto& kind = slate_parameters[SLATE_PARAMETER_LINEAR_STEP_KIND];
        const auto& offset = slate_parameters[SLATE_PARAMETER_LINEAR_STEP_OFFSET];
        const auto& velocity = slate_parameters[SLATE_PARAMETER_LINEAR_STEP_VELOCITY];
        return {
            static_cast<int32_t>(kind.minimum), static_cast<int32_t>(kind.maximum),
            static_cast<int32_t>(offset.minimum), static_cast<int32_t>(offset.maximum),
            static_cast<int32_t>(velocity.minimum), static_cast<int32_t>(velocity.maximum),
        };
    }

    bool valid(const slate::LinearStep& step) const {
        const auto kind = static_cast<int32_t>(step.kind);
        return kind >= kind_min && kind <= kind_max &&
               step.offset >= offset_min && step.offset <= offset_max &&
               step.velocity >= velocity_min && step.velocity <= velocity_max &&
               slate::valid_step_condition(step.condition);
    }
};
}  // namespace

bool slate::SequencerRuntime::valid_step(const LinearStep& step) {
    return LinearStepBounds::generated().valid(step);
}

slate::LinearStep slate::SequencerRuntime::default_note() {
    return {LinearStepKind::note, SLATE_PARAMETER_LINEAR_STEP_OFFSET_DEFAULT_A,
            SLATE_PARAMETER_LINEAR_STEP_VELOCITY_DEFAULT_A, SLATE_PARAMETER_LINEAR_STEP_CONDITION_DEFAULT_A};
}

slate::LinearStep slate::SequencerRuntime::rest_step() {
    auto step = default_note();
    step.kind = LinearStepKind::rest;
    return step;
}

bool slate::SequencerRuntime::read_step_field(const LinearStep& step, uint32_t parameter, slate_parameter_value& value) {
    if (parameter == SLATE_PARAMETER_LINEAR_STEP_KIND) value.discrete = static_cast<int32_t>(step.kind);
    else if (parameter == SLATE_PARAMETER_LINEAR_STEP_OFFSET) value.discrete = step.offset;
    else if (parameter == SLATE_PARAMETER_LINEAR_STEP_VELOCITY) value.discrete = step.velocity;
    else if (parameter == SLATE_PARAMETER_LINEAR_STEP_CONDITION) value.discrete = step.condition;
    else return false;
    return true;
}

bool slate::SequencerRuntime::set_step_field(LinearStep& step, uint32_t parameter, slate_parameter_value value) {
    if (!slate_parameter_validate(parameter, value)) return false;
    switch (parameter) {
    case SLATE_PARAMETER_LINEAR_STEP_KIND: {
        const auto kind = static_cast<LinearStepKind>(value.discrete);
        step.kind = kind;
        return true;
    }
    case SLATE_PARAMETER_LINEAR_STEP_OFFSET:
        step.offset = static_cast<int8_t>(value.discrete);
        return true;
    case SLATE_PARAMETER_LINEAR_STEP_VELOCITY:
        step.velocity = static_cast<uint8_t>(value.discrete);
        return true;
    case SLATE_PARAMETER_LINEAR_STEP_CONDITION:
        step.condition = static_cast<uint8_t>(value.discrete);
        return true;
    default: return false;
    }
}

uint8_t slate::SequencerRuntime::Settings::*slate::SequencerRuntime::setting_member(uint32_t parameter) {
    switch (parameter) {
    case SLATE_PARAMETER_LINEAR_MODE: return &Settings::mode;
    case SLATE_PARAMETER_LINEAR_DIVISION: return &Settings::division;
    case SLATE_PARAMETER_LINEAR_GATE_PERCENT: return &Settings::gate_percent;
    case SLATE_PARAMETER_LINEAR_LATCH: return &Settings::latch;
    case SLATE_PARAMETER_LINEAR_RECORD_ROOT: return &Settings::record_root;
    case SLATE_PARAMETER_LINEAR_PLAYBACK_ROOT: return &Settings::playback_root;
    case SLATE_PARAMETER_SEQUENCER_TRIGGER: return &Settings::trigger;
    case SLATE_PARAMETER_EUCLIDEAN_MUTE: return &Settings::euclidean_mute;
    default: return nullptr;
    }
}

bool slate::SequencerRuntime::euclidean_parameter(uint32_t parameter) {
    switch (parameter) {
    case SLATE_PARAMETER_EUCLIDEAN_STEPS:
    case SLATE_PARAMETER_EUCLIDEAN_PULSES:
    case SLATE_PARAMETER_EUCLIDEAN_ROTATION:
    case SLATE_PARAMETER_EUCLIDEAN_DENSITY_LOCK:
    case SLATE_PARAMETER_EUCLIDEAN_REFERENCE_STEPS:
    case SLATE_PARAMETER_EUCLIDEAN_REFERENCE_PULSES:
    case SLATE_PARAMETER_EUCLIDEAN_SOURCE_DIVISION:
    case SLATE_PARAMETER_EUCLIDEAN_VELOCITY_RANDOM: return true;
    default: return false;
    }
}

void slate::SequencerRuntime::initialize(EuclideanStaging* staging) {
    new (this) SequencerRuntime{};
    capture_owner_ = no_capture_owner;
    constexpr uint32_t settings[] = {
        SLATE_PARAMETER_LINEAR_MODE, SLATE_PARAMETER_LINEAR_DIVISION, SLATE_PARAMETER_LINEAR_GATE_PERCENT,
        SLATE_PARAMETER_LINEAR_LATCH, SLATE_PARAMETER_LINEAR_RECORD_ROOT, SLATE_PARAMETER_LINEAR_PLAYBACK_ROOT,
        SLATE_PARAMETER_SEQUENCER_TRIGGER, SLATE_PARAMETER_EUCLIDEAN_MUTE
    };
    static_assert(sizeof(step_condition_chance_seeds) / sizeof(step_condition_chance_seeds[0]) ==
                  direct_midi_timbre_count, "Each timbre owns one chance stream");
    static_assert(sizeof(euclidean_velocity_seeds) / sizeof(euclidean_velocity_seeds[0]) ==
                  direct_midi_timbre_count, "Each timbre owns one velocity stream");
#if !defined(__arm__)
    if (staging == nullptr) staging = &owned_staging_;
#endif
    for (uint8_t timbre = 0; timbre < direct_midi_timbre_count; ++timbre) {
        timbres_[timbre].pending_euclidean = &staging->pending[timbre];
        timbres_[timbre].library_euclidean = &staging->library[timbre];
        timbres_[timbre].library_phrase_active_role = no_library_role;
        timbres_[timbre].library_phrase_queued_role = no_library_role;
        timbres_[timbre].library_euclidean_active_role = no_library_role;
        timbres_[timbre].library_euclidean_queued_role = no_library_role;
        clear_root(timbre);
        rearm_note(timbre);
        const auto acid_context = timbre == 0 ? SLATE_PARAMETER_PERFORMANCE_TARGET_A :
                                                SLATE_PARAMETER_PERFORMANCE_TARGET_B;
        (void)initialize_acid_resident(acid_residents_[timbre], acid_context);
        acid_interpreter_start(acid_interpreters_[timbre]);
        EuclideanSettings euclidean{
            static_cast<uint8_t>(timbre == 0 ? SLATE_PARAMETER_EUCLIDEAN_STEPS_DEFAULT_A :
                                                SLATE_PARAMETER_EUCLIDEAN_STEPS_DEFAULT_B),
            static_cast<uint8_t>(timbre == 0 ? SLATE_PARAMETER_EUCLIDEAN_PULSES_DEFAULT_A :
                                                SLATE_PARAMETER_EUCLIDEAN_PULSES_DEFAULT_B),
            static_cast<uint8_t>(timbre == 0 ? SLATE_PARAMETER_EUCLIDEAN_ROTATION_DEFAULT_A :
                                                SLATE_PARAMETER_EUCLIDEAN_ROTATION_DEFAULT_B),
            static_cast<uint8_t>(timbre == 0 ? SLATE_PARAMETER_EUCLIDEAN_SOURCE_DIVISION_DEFAULT_A :
                                                SLATE_PARAMETER_EUCLIDEAN_SOURCE_DIVISION_DEFAULT_B),
            (timbre == 0 ? SLATE_PARAMETER_EUCLIDEAN_DENSITY_LOCK_DEFAULT_A :
                           SLATE_PARAMETER_EUCLIDEAN_DENSITY_LOCK_DEFAULT_B) != 0,
            static_cast<uint8_t>(timbre == 0 ? SLATE_PARAMETER_EUCLIDEAN_REFERENCE_STEPS_DEFAULT_A :
                                                SLATE_PARAMETER_EUCLIDEAN_REFERENCE_STEPS_DEFAULT_B),
            static_cast<uint8_t>(timbre == 0 ? SLATE_PARAMETER_EUCLIDEAN_REFERENCE_PULSES_DEFAULT_A :
                                                SLATE_PARAMETER_EUCLIDEAN_REFERENCE_PULSES_DEFAULT_B),
            static_cast<uint8_t>(timbre == 0 ? SLATE_PARAMETER_EUCLIDEAN_VELOCITY_RANDOM_DEFAULT_A :
                                                SLATE_PARAMETER_EUCLIDEAN_VELOCITY_RANDOM_DEFAULT_B),
            {}, {}};
        timbres_[timbre].euclidean = euclidean;
        timbres_[timbre].chance_state = step_condition_chance_seeds[timbre];
        timbres_[timbre].velocity_state = euclidean_velocity_seeds[timbre];
        (void)prepare_euclidean(euclidean, 0, timbres_[timbre].prepared_euclidean);
        *timbres_[timbre].pending_euclidean = timbres_[timbre].prepared_euclidean;
        for (const auto parameter : settings) {
            slate_parameter_value value{};
            if (slate_parameter_default(parameter, timbre, &value)) (void)write_setting(timbre, parameter, value);
        }
    }
}

bool slate::SequencerRuntime::enabled(uint8_t timbre) const {
    return linear_mode(timbre) || euclidean_direct_mode(timbre) || acid_mode(timbre);
}

bool slate::SequencerRuntime::linear_mode(uint8_t timbre) const {
    return timbre < direct_midi_timbre_count &&
           timbres_[timbre].settings.mode == SLATE_PARAMETER_LINEAR_MODE_LINEAR;
}

bool slate::SequencerRuntime::euclidean_direct_mode(uint8_t timbre) const {
    return timbre < direct_midi_timbre_count &&
           timbres_[timbre].settings.mode == SLATE_PARAMETER_LINEAR_MODE_EUCLIDEAN_DIRECT;
}

bool slate::SequencerRuntime::acid_mode(uint8_t timbre) const {
    return timbre < direct_midi_timbre_count &&
           timbres_[timbre].settings.mode == SLATE_PARAMETER_LINEAR_MODE_ACID;
}

bool slate::SequencerRuntime::acid_euclidean_trigger(uint8_t timbre) const {
    return acid_mode(timbre) &&
           timbres_[timbre].settings.trigger == SLATE_PARAMETER_SEQUENCER_TRIGGER_EUCLIDEAN;
}

bool slate::SequencerRuntime::euclidean_source(uint8_t timbre) const {
    return euclidean_direct_mode(timbre) || acid_euclidean_trigger(timbre) ||
           (linear_mode(timbre) && timbres_[timbre].settings.trigger == SLATE_PARAMETER_SEQUENCER_TRIGGER_EUCLIDEAN);
}

bool slate::SequencerRuntime::read_setting(uint8_t timbre, uint32_t parameter, slate_parameter_value& value) const {
    if (timbre >= direct_midi_timbre_count) return false;
    if (parameter == SLATE_PARAMETER_ACID_LENGTH || parameter == SLATE_PARAMETER_ACID_METER ||
        parameter == SLATE_PARAMETER_ACID_GRID) {
        const auto& resident = acid_residents_[timbre];
        if (!resident.editor.valid || resident.editor.slot >= acid_working_pattern_slot_count ||
            resident.editor.incarnation != resident.slot_incarnation[resident.editor.slot]) return false;
        const auto& pattern = resident.payloads[resident.editor.slot];
        value.discrete = parameter == SLATE_PARAMETER_ACID_LENGTH ? pattern.length :
                         parameter == SLATE_PARAMETER_ACID_METER ? pattern.meter : pattern.grid;
        return true;
    }
    const auto& euclidean = timbres_[timbre].euclidean;
    switch (parameter) {
    case SLATE_PARAMETER_EUCLIDEAN_STEPS: value.discrete = euclidean.steps; return true;
    case SLATE_PARAMETER_EUCLIDEAN_PULSES: value.discrete = euclidean.pulses; return true;
    case SLATE_PARAMETER_EUCLIDEAN_ROTATION: value.discrete = euclidean.rotation; return true;
    case SLATE_PARAMETER_EUCLIDEAN_DENSITY_LOCK: value.discrete = euclidean.density_locked; return true;
    case SLATE_PARAMETER_EUCLIDEAN_REFERENCE_STEPS: value.discrete = euclidean.reference_steps; return true;
    case SLATE_PARAMETER_EUCLIDEAN_REFERENCE_PULSES: value.discrete = euclidean.reference_pulses; return true;
    case SLATE_PARAMETER_EUCLIDEAN_SOURCE_DIVISION: value.discrete = euclidean.source_division; return true;
    case SLATE_PARAMETER_EUCLIDEAN_VELOCITY_RANDOM: value.discrete = euclidean.velocity_random; return true;
    default: break;
    }
    const auto field = setting_member(parameter);
    if (field == nullptr) return false;
    value.discrete = timbres_[timbre].settings.*field;
    return true;
}

bool slate::SequencerRuntime::write_setting(uint8_t timbre, uint32_t parameter, slate_parameter_value value) {
    if (timbre < direct_midi_timbre_count &&
        (parameter == SLATE_PARAMETER_ACID_LENGTH || parameter == SLATE_PARAMETER_ACID_METER ||
         parameter == SLATE_PARAMETER_ACID_GRID)) {
        const auto& editor = acid_residents_[timbre].editor;
        if (!editor.valid || editor.slot >= acid_working_pattern_slot_count ||
            editor.incarnation != acid_residents_[timbre].slot_incarnation[editor.slot]) return false;
        const PatternRevision expected{editor.incarnation, acid_residents_[timbre].working_revision[editor.slot],
                                           editor.slot, true};
        return edit_acid_pattern_field(timbre, expected, 0, parameter, value);
    }
    if (euclidean_parameter(parameter)) return write_euclidean(timbre, parameter, value);
    const auto field = setting_member(parameter);
    if (timbre >= direct_midi_timbre_count || field == nullptr || !slate_parameter_validate(parameter, value))
        return false;
    if (capture_owner_ == timbre && (parameter == SLATE_PARAMETER_LINEAR_RECORD_ROOT ||
        (parameter == SLATE_PARAMETER_LINEAR_MODE && value.discrete != SLATE_PARAMETER_LINEAR_MODE_LINEAR)))
        return false;
    if ((parameter == SLATE_PARAMETER_SEQUENCER_TRIGGER && acid_mode(timbre) &&
         value.discrete == SLATE_PARAMETER_SEQUENCER_TRIGGER_NOTE) ||
        (parameter == SLATE_PARAMETER_LINEAR_MODE && value.discrete == SLATE_PARAMETER_LINEAR_MODE_ACID &&
         timbres_[timbre].settings.trigger == SLATE_PARAMETER_SEQUENCER_TRIGGER_NOTE)) return false;
    publish_setting(timbre, parameter, value);
    return true;
}

bool slate::SequencerRuntime::write_euclidean(uint8_t timbre, uint32_t parameter, slate_parameter_value value) {
    if (timbre >= direct_midi_timbre_count || !slate_parameter_validate(parameter, value)) return false;
    auto& state = timbres_[timbre];
    auto candidate = state.euclidean;
    bool accepted = false;
    switch (parameter) {
    case SLATE_PARAMETER_EUCLIDEAN_STEPS:
        accepted = set_euclidean_steps(candidate, static_cast<uint8_t>(value.discrete)); break;
    case SLATE_PARAMETER_EUCLIDEAN_PULSES:
        accepted = set_euclidean_pulses(candidate, static_cast<uint8_t>(value.discrete)); break;
    case SLATE_PARAMETER_EUCLIDEAN_ROTATION:
        accepted = set_euclidean_rotation(candidate, static_cast<uint8_t>(value.discrete)); break;
    case SLATE_PARAMETER_EUCLIDEAN_DENSITY_LOCK:
        accepted = set_euclidean_density_lock(candidate, value.discrete != 0); break;
    case SLATE_PARAMETER_EUCLIDEAN_SOURCE_DIVISION:
        candidate.source_division = static_cast<uint8_t>(value.discrete);
        accepted = valid_euclidean_settings(candidate);
        break;
    case SLATE_PARAMETER_EUCLIDEAN_VELOCITY_RANDOM:
        candidate.velocity_random = static_cast<uint8_t>(value.discrete);
        accepted = valid_euclidean_settings(candidate);
        break;
    default: return false;
    }
    return accepted && adopt_euclidean(timbre, candidate);
}

bool slate::SequencerRuntime::load_working_euclidean_pattern(uint8_t timbre, const EuclideanSettings& settings,
                                                              bool running, bool& adopted_immediately) {
    adopted_immediately = false;
    if (timbre >= direct_midi_timbre_count || !euclidean_source(timbre) ||
        !valid_euclidean_settings(settings)) return false;
    auto& state = timbres_[timbre];
    const uint8_t active_role = state.library_euclidean_active_role;
    const bool replace_queued = state.library_euclidean_queued_role != no_library_role;
    const bool changed = !equal_euclidean_settings(settings, state.euclidean);
    if (changed && (state.euclidean_revision == UINT32_MAX || state.content_revision == UINT64_MAX)) return false;

    if (replace_queued) cancel_library_queue(timbre);
    if (!adopt_euclidean(timbre, settings)) return false;
    adopted_immediately = !running;
    if (!running) {
        if (active_role != 1) state.prepared_euclidean = *state.pending_euclidean;
        *state.pending_euclidean = state.prepared_euclidean;
        state.library_euclidean_active_role = no_library_role;
        state.library_euclidean_queued_role = no_library_role;
        library_active_[timbre] = {};
        library_queued_[timbre] = {};
    } else {
        state.library_euclidean_queued_role = working_selection_role;
        library_queued_[timbre] = {};
    }
    return true;
}

bool slate::SequencerRuntime::edit_euclidean_step(uint8_t timbre, uint8_t step, uint32_t parameter,
                                                   slate_parameter_value value) {
    if (timbre >= direct_midi_timbre_count || !slate_parameter_validate(parameter, value)) return false;
    auto candidate = timbres_[timbre].euclidean;
    const auto field = static_cast<uint8_t>(value.discrete);
    switch (parameter) {
    case SLATE_PARAMETER_EUCLIDEAN_STEP_CONDITION:
        if (!set_euclidean_condition(candidate, step, field)) return false;
        break;
    case SLATE_PARAMETER_EUCLIDEAN_STEP_VELOCITY:
        if (!set_euclidean_velocity(candidate, step, field)) return false;
        break;
    default: return false;
    }
    return adopt_euclidean(timbre, candidate);
}

bool slate::SequencerRuntime::euclidean_settings(uint8_t timbre, EuclideanSettings& settings) const {
    if (timbre >= direct_midi_timbre_count) return false;
    settings = timbres_[timbre].euclidean;
    return true;
}

bool slate::SequencerRuntime::queue_acid_snapshot(uint8_t timbre, const AcidPatternPayload& pattern,
                                                   LibraryPlaybackSource source) {
    if (timbre >= direct_midi_timbre_count || !acid_mode(timbre) || !source.valid ||
        library_queued_[timbre].valid) return false;
    auto& resident = acid_residents_[timbre];
    if (resident.queued.valid || resident.preparation.valid) return false;
    resident.payloads[resident.frozen_payload_role] = pattern;
    resident.queued = {0, 0, UINT8_MAX, true};
    library_queued_[timbre] = source;
    return true;
}

bool slate::SequencerRuntime::queue_linear_snapshot(uint8_t timbre, const LinearPhrase& phrase,
                                                     LibraryPlaybackSource source, bool running) {
    if (timbre >= direct_midi_timbre_count || !linear_mode(timbre) || !source.valid ||
        phrase.length == 0 || phrase.length > linear_phrase_capacity ||
        library_queued_[timbre].valid) return false;
    auto& state = timbres_[timbre];
    const uint8_t role = state.library_phrase_active_role == 0 ? 1 : 0;
    if (role == 1 && state.pending_class != LinearPublication::none) return false;
    const bool stage_at_wrap = running && playback_phrase(state).length != 0;
    if (role == 1) {
        state.pending = phrase;
        if (stage_at_wrap) state.pending_class = LinearPublication::library;
    } else {
        state.library_phrase = phrase;
    }
    if (stage_at_wrap) {
        state.library_phrase_queued_role = role;
        library_queued_[timbre] = source;
    } else {
        state.library_phrase_active_role = role;
        state.library_phrase_queued_role = no_library_role;
        state.cursor = 0;
        state.position = 0;
        state.continuation = false;
        library_active_[timbre] = source;
        library_queued_[timbre] = {};
        if (role == 1) state.pending_class = LinearPublication::none;
    }
    return true;
}

bool slate::SequencerRuntime::queue_euclidean_snapshot(uint8_t timbre, const EuclideanSettings& settings,
                                                       LibraryPlaybackSource source, bool running) {
    if (timbre >= direct_midi_timbre_count || !euclidean_source(timbre) || !source.valid ||
        !valid_euclidean_settings(settings) || library_queued_[timbre].valid) return false;
    auto& state = timbres_[timbre];
    const uint8_t role = state.library_euclidean_active_role == 0 ? 1 : 0;
    const bool pending_was_borrowed = state.library_euclidean_active_role == 1 ||
                                      state.library_euclidean_queued_role == 1;
    EuclideanPrepared* destination = role == 0 ? state.library_euclidean : state.pending_euclidean;
    if (!prepare_euclidean(settings, state.euclidean_revision, *destination)) return false;
    if (running) {
        state.library_euclidean_queued_role = role;
        library_queued_[timbre] = source;
    } else {
        state.library_euclidean_active_role = role;
        state.library_euclidean_queued_role = no_library_role;
        library_active_[timbre] = source;
        library_queued_[timbre] = {};
        if (pending_was_borrowed) release_euclidean_pending_if_unborrowed(state);
    }
    return true;
}

void slate::SequencerRuntime::cancel_library_queue(uint8_t timbre) {
    if (timbre >= direct_midi_timbre_count) return;
    auto& resident = acid_residents_[timbre];
    auto& state = timbres_[timbre];
    if (resident.queued.valid && resident.queued.slot == UINT8_MAX) resident.queued = {};
    if (state.pending_class == LinearPublication::library)
        state.pending_class = LinearPublication::none;
    state.library_phrase_queued_role = no_library_role;
    const bool freed_pending = state.library_euclidean_queued_role == 1 &&
                               state.library_euclidean_active_role != 1;
    state.library_euclidean_queued_role = no_library_role;
    if (freed_pending) *state.pending_euclidean = state.prepared_euclidean;
    state.launch_timing = LaunchTiming::wrap;
    state.launch_overdue = false;
    library_queued_[timbre] = {};
}

void slate::SequencerRuntime::clear_library_playback(uint8_t timbre) {
    if (timbre >= direct_midi_timbre_count) return;
    auto& resident = acid_residents_[timbre];
    auto& state = timbres_[timbre];
    const bool euclidean_pending_borrowed = state.library_euclidean_active_role == 1 ||
                                            state.library_euclidean_queued_role == 1;
    cancel_library_queue(timbre);
    if (resident.playing.valid && resident.playing.slot == UINT8_MAX) {
        const uint8_t slot = resident.editor.valid && resident.editor.slot < acid_working_pattern_slot_count ?
                                 resident.editor.slot : 0;
        resident.active_pattern() = resident.payloads[slot];
        resident.playing = {resident.slot_incarnation[slot], resident.working_revision[slot], slot, true};
        acid_interpreter_start(acid_interpreters_[timbre]);
    }
    state.library_phrase_active_role = no_library_role;
    state.library_phrase_queued_role = no_library_role;
    state.library_euclidean_active_role = no_library_role;
    state.library_euclidean_queued_role = no_library_role;
    state.phrase_wrap_pending = false;
    state.euclidean_wrap_pending = false;
    if (euclidean_pending_borrowed) release_euclidean_pending_if_unborrowed(state);
    library_active_[timbre] = {};
}

bool slate::SequencerRuntime::adopt_euclidean(uint8_t timbre, const EuclideanSettings& candidate) {
    auto& state = timbres_[timbre];
    if (equal_euclidean_settings(candidate, state.euclidean)) return true;
    if (state.euclidean_revision == UINT32_MAX || state.content_revision == UINT64_MAX) return false;
    EuclideanPrepared prepared{};
    const uint32_t revision = state.euclidean_revision + 1;
    if (!prepare_euclidean(candidate, revision, prepared)) return false;
    state.euclidean = candidate;
    if (state.library_euclidean_active_role == 1 || state.library_euclidean_queued_role == 1)
        state.prepared_euclidean = prepared;
    else
        *state.pending_euclidean = prepared;
    state.euclidean_revision = revision;
    ++state.content_revision;
    return true;
}

void slate::SequencerRuntime::publish_setting(uint8_t timbre, uint32_t parameter, slate_parameter_value value) {
    if (euclidean_parameter(parameter)) {
        auto& state = timbres_[timbre];
        switch (parameter) {
        case SLATE_PARAMETER_EUCLIDEAN_STEPS: state.euclidean.steps = static_cast<uint8_t>(value.discrete); break;
        case SLATE_PARAMETER_EUCLIDEAN_PULSES: state.euclidean.pulses = static_cast<uint8_t>(value.discrete); break;
        case SLATE_PARAMETER_EUCLIDEAN_ROTATION: state.euclidean.rotation = static_cast<uint8_t>(value.discrete); break;
        case SLATE_PARAMETER_EUCLIDEAN_DENSITY_LOCK: state.euclidean.density_locked = value.discrete != 0; break;
        case SLATE_PARAMETER_EUCLIDEAN_REFERENCE_STEPS:
            state.euclidean.reference_steps = static_cast<uint8_t>(value.discrete); break;
        case SLATE_PARAMETER_EUCLIDEAN_REFERENCE_PULSES:
            state.euclidean.reference_pulses = static_cast<uint8_t>(value.discrete); break;
        case SLATE_PARAMETER_EUCLIDEAN_SOURCE_DIVISION:
            state.euclidean.source_division = static_cast<uint8_t>(value.discrete);
            prepare_published_euclidean(state);
            break;
        case SLATE_PARAMETER_EUCLIDEAN_VELOCITY_RANDOM:
            state.euclidean.velocity_random = static_cast<uint8_t>(value.discrete);
            prepare_published_euclidean(state);
            break;
        default: break;
        }
        ++state.content_revision;
        return;
    }
    const auto field = setting_member(parameter);
    auto& state = timbres_[timbre];
    const auto next = static_cast<uint8_t>(value.discrete);
    const bool changed = state.settings.*field != next;
    if (changed && parameter != SLATE_PARAMETER_LINEAR_RECORD_ROOT)
        ++state.content_revision;
    state.settings.*field = next;
    if (parameter == SLATE_PARAMETER_LINEAR_LATCH && value.discrete == 0) clear_root(timbre);
    if (parameter == SLATE_PARAMETER_LINEAR_MODE && changed) {
        clear_library_playback(timbre);
        state.continuation = false;
        state.note_session = {0, no_root_port};
        acid_interpreter_release(acid_interpreters_[timbre]);
        if (next != SLATE_PARAMETER_LINEAR_MODE_ACID)
            cancel_acid_mode_transactions(timbre);
    }
    if (parameter == SLATE_PARAMETER_SEQUENCER_TRIGGER && changed)
        state.note_session = {0, no_root_port};
}

void slate::SequencerRuntime::prepare_published_euclidean(Timbre& state) {
    if (state.euclidean_revision == UINT32_MAX) return;
    EuclideanPrepared prepared{};
    const auto revision = state.euclidean_revision + 1;
    if (!prepare_euclidean(state.euclidean, revision, prepared)) return;
    state.prepared_euclidean = prepared;
    *state.pending_euclidean = prepared;
    state.euclidean_revision = revision;
}

void slate::SequencerRuntime::publish_euclidean_steps(uint8_t timbre,
                                                      const uint8_t (&conditions)[euclidean_step_capacity],
                                                      const uint8_t (&velocities)[euclidean_step_capacity]) {
    if (timbre >= direct_midi_timbre_count) return;
    auto& state = timbres_[timbre];
    for (uint8_t step = 0; step < euclidean_step_capacity; ++step) {
        state.euclidean.conditions[step] = conditions[step];
        state.euclidean.velocities[step] = velocities[step];
    }
    prepare_published_euclidean(state);
    ++state.content_revision;
}

bool slate::SequencerRuntime::acid_payload_equal(const AcidPatternPayload& left,
                                                  const AcidPatternPayload& right) {
    for (uint16_t index = 0; index < acid_pattern_payload_bytes; ++index)
        if (acid_pattern_byte(left, index) != acid_pattern_byte(right, index)) return false;
    return true;
}

bool slate::SequencerRuntime::copy_acid_working_pattern(uint8_t timbre, uint8_t slot,
                                                         AcidPatternPayload& pattern) const {
    if (timbre >= direct_midi_timbre_count || slot >= acid_working_pattern_slot_count) return false;
    const auto& source = acid_residents_[timbre].payloads[slot];
    if (!valid_acid_pattern(source)) return false;
    pattern = source;
    return true;
}

bool slate::SequencerRuntime::acid_slot_identity(uint8_t timbre, uint8_t slot,
                                                  AcidSlotIdentity& identity) const {
    if (timbre >= direct_midi_timbre_count || slot >= acid_working_pattern_slot_count) return false;
    const auto incarnation = acid_residents_[timbre].slot_incarnation[slot];
    if (incarnation == 0) return false;
    identity = {slot, incarnation, true};
    return true;
}

bool slate::SequencerRuntime::acid_slot_revision(uint8_t timbre, uint8_t slot,
                                                  PatternRevision& revision) const {
    if (timbre >= direct_midi_timbre_count || slot >= acid_working_pattern_slot_count) return false;
    const auto& resident = acid_residents_[timbre];
    const auto incarnation = resident.slot_incarnation[slot];
    if (incarnation == 0) return false;
    revision = {incarnation, resident.working_revision[slot], slot, true};
    return true;
}

bool slate::SequencerRuntime::edit_acid_pattern_field(uint8_t timbre, PatternRevision expected,
                                                       uint8_t position, uint32_t parameter,
                                                       slate_parameter_value value) {
    if (timbre >= direct_midi_timbre_count || !expected.valid ||
        expected.slot >= acid_working_pattern_slot_count || !slate_parameter_validate(parameter, value) ||
        position >= acid_pitch_position_capacity) return false;
    auto& resident = acid_residents_[timbre];
    const uint8_t slot = expected.slot;
    if (resident.slot_incarnation[slot] != expected.incarnation ||
        resident.working_revision[slot] != expected.revision) return false;
    AcidPatternPayload candidate = resident.payloads[slot];
    if (parameter == SLATE_PARAMETER_ACID_LENGTH) candidate.length = static_cast<uint8_t>(value.discrete);
    else if (parameter == SLATE_PARAMETER_ACID_METER) candidate.meter = static_cast<uint8_t>(value.discrete);
    else if (parameter == SLATE_PARAMETER_ACID_GRID) candidate.grid = static_cast<uint8_t>(value.discrete);
    else if (parameter == SLATE_PARAMETER_ACID_PITCH_NOTE) {
        auto& packed = candidate.pitch[position];
        packed = static_cast<uint8_t>((packed & static_cast<uint8_t>(~acid_pitch_note_mask)) |
                                      static_cast<uint8_t>(value.discrete));
    } else if (parameter == SLATE_PARAMETER_ACID_PITCH_OCTAVE) {
        auto& packed = candidate.pitch[position];
        packed = static_cast<uint8_t>((packed & static_cast<uint8_t>(~acid_pitch_octave_field_mask)) |
                                      (static_cast<uint8_t>(value.discrete) << acid_pitch_octave_shift));
    } else if (parameter == SLATE_PARAMETER_ACID_PITCH_ACCENT) {
        auto& packed = candidate.pitch[position];
        packed = static_cast<uint8_t>((packed & static_cast<uint8_t>(~acid_pitch_accent_mask)) |
                                      (value.discrete != 0 ? acid_pitch_accent_mask : 0u));
    } else if (parameter == SLATE_PARAMETER_ACID_PITCH_SLIDE) {
        auto& packed = candidate.pitch[position];
        packed = static_cast<uint8_t>((packed & static_cast<uint8_t>(~acid_pitch_slide_mask)) |
                                      (value.discrete != 0 ? acid_pitch_slide_mask : 0u));
    } else if (parameter == SLATE_PARAMETER_ACID_TIME_KIND) {
        candidate.timing[position] = pack_step_kind(static_cast<uint8_t>(value.discrete),
                                                    packed_step_condition(candidate.timing[position]));
    } else if (parameter == SLATE_PARAMETER_ACID_TIME_CONDITION) {
        candidate.timing[position] = pack_step_kind(packed_step_kind(candidate.timing[position]),
                                                    static_cast<uint8_t>(value.discrete));
    } else return false;
    if ((parameter == SLATE_PARAMETER_ACID_LENGTH || parameter == SLATE_PARAMETER_ACID_METER ||
         parameter == SLATE_PARAMETER_ACID_GRID) && position != 0) return false;
    if ((resident.pitch_draft.active && resident.pitch_draft.slot == slot) ||
        (resident.time_draft.active && resident.time_draft.slot == slot)) return false;
    if (acid_payload_equal(resident.payloads[slot], candidate)) return true;
    if (resident.content_revision == UINT64_MAX || resident.working_revision[slot] == UINT32_MAX) return false;
    resident.payloads[slot] = candidate;
    ++resident.working_revision[slot];
    ++resident.content_revision;
    return stage_acid_edit(timbre, slot);
}

bool slate::SequencerRuntime::load_acid_working_pattern(uint8_t timbre, uint8_t slot,
                                                         const AcidPatternPayload& pattern,
                                                         PatternRevision expected) {
    if (timbre >= direct_midi_timbre_count || slot >= acid_working_pattern_slot_count ||
        !valid_acid_pattern(pattern)) return false;
    auto& resident = acid_residents_[timbre];
    if (!expected.valid || expected.slot != slot || expected.incarnation != resident.slot_incarnation[slot] ||
        expected.revision != resident.working_revision[slot]) return false;
    if (resident.content_revision == UINT64_MAX || resident.slot_incarnation[slot] == UINT32_MAX) return false;
    resident.payloads[slot] = pattern;
    ++resident.slot_incarnation[slot];
    resident.working_revision[slot] = 0;
    ++resident.content_revision;
    if (resident.editor.valid && resident.editor.slot == slot) {
        resident.editor.incarnation = resident.slot_incarnation[slot];
        resident.pitch_draft = {};
        resident.time_draft = {};
    }
    if (resident.staged.valid && resident.staged.slot == slot) {
        resident.staged = {};
        resident.staged_structural = false;
    }
    if (resident.preparation.valid && resident.preparation.slot == slot) resident.preparation = {};
    return true;
}

bool slate::SequencerRuntime::stage_acid_edit(uint8_t timbre, uint8_t slot) {
    auto& resident = acid_residents_[timbre];
    const auto& playing = resident.playing;
    const uint8_t playing_slot = playing.slot;
    if (!acid_mode(timbre) || !playing.valid || playing_slot >= acid_working_pattern_slot_count || playing_slot != slot ||
        playing.incarnation != resident.slot_incarnation[slot]) return true;
    const auto role = resident.staged_payload_role;
    resident.payloads[role] = resident.payloads[slot];
    resident.staged = {resident.slot_incarnation[slot], resident.working_revision[slot], slot, true};
    const auto& active = resident.active_pattern();
    const auto& pending = resident.payloads[role];
    resident.staged_structural = active.length != pending.length || active.grid != pending.grid ||
                                 active.meter != pending.meter;
    return true;
}

bool slate::SequencerRuntime::set_acid_working_pattern(uint8_t timbre, PatternRevision expected,
                                                        const AcidPatternPayload& pattern) {
    const uint8_t slot = expected.slot;
    if (timbre >= direct_midi_timbre_count || slot >= acid_working_pattern_slot_count ||
        !valid_acid_pattern(pattern)) return false;
    auto& resident = acid_residents_[timbre];
    if (!expected.valid || expected.incarnation != resident.slot_incarnation[slot] ||
        expected.revision != resident.working_revision[slot]) return false;
    if (resident.pitch_draft.active && resident.pitch_draft.slot == slot) return false;
    if (resident.time_draft.active && resident.time_draft.slot == slot) return false;
    if (acid_payload_equal(resident.payloads[slot], pattern)) return true;
    if (resident.content_revision == UINT64_MAX || resident.working_revision[slot] == UINT32_MAX) return false;
    resident.payloads[slot] = pattern;
    ++resident.working_revision[slot];
    ++resident.content_revision;
    return stage_acid_edit(timbre, slot);
}

bool slate::SequencerRuntime::select_acid_editor_slot(uint8_t timbre, PatternRevision expected) {
    const uint8_t slot = expected.slot;
    if (timbre >= direct_midi_timbre_count || slot >= acid_working_pattern_slot_count) return false;
    auto& resident = acid_residents_[timbre];
    if (!expected.valid || expected.incarnation != resident.slot_incarnation[slot] ||
        expected.revision != resident.working_revision[slot]) return false;
    if (resident.pitch_draft.active || resident.time_draft.active) return false;
    resident.editor = {slot, resident.slot_incarnation[slot], true};
    return true;
}

bool slate::SequencerRuntime::acid_draft_current(uint8_t timbre, const AcidEditorDraft& draft) const {
    if (timbre >= direct_midi_timbre_count || !draft.active || draft.slot >= acid_working_pattern_slot_count)
        return false;
    const auto& resident = acid_residents_[timbre];
    return resident.editor.valid && resident.editor.slot == draft.slot &&
           resident.editor.incarnation == draft.incarnation &&
           resident.slot_incarnation[draft.slot] == draft.incarnation &&
           resident.working_revision[draft.slot] == draft.revision;
}

bool slate::SequencerRuntime::begin_acid_pitch_draft(uint8_t timbre, uint8_t position) {
    if (timbre >= direct_midi_timbre_count || position >= acid_pitch_position_capacity) return false;
    auto& resident = acid_residents_[timbre];
    if (!resident.editor.valid) return false;
    auto& draft = resident.pitch_draft;
    if (draft.active) return draft.slot == resident.editor.slot && draft.incarnation == resident.editor.incarnation &&
                             draft.position == position && acid_draft_current(timbre, draft);
    const uint8_t original = resident.payloads[resident.editor.slot].pitch[position];
    draft = {resident.editor.slot, resident.editor.incarnation,
             resident.working_revision[resident.editor.slot], position, original, original, true};
    return true;
}

bool slate::SequencerRuntime::begin_acid_time_draft(uint8_t timbre, uint8_t position) {
    if (timbre >= direct_midi_timbre_count || position >= acid_timing_position_capacity) return false;
    auto& resident = acid_residents_[timbre];
    if (!resident.editor.valid) return false;
    auto& draft = resident.time_draft;
    if (draft.active) return draft.slot == resident.editor.slot && draft.incarnation == resident.editor.incarnation &&
                             draft.position == position && acid_draft_current(timbre, draft);
    const uint8_t original = resident.payloads[resident.editor.slot].timing[position];
    draft = {resident.editor.slot, resident.editor.incarnation,
             resident.working_revision[resident.editor.slot], position, original, original, true};
    return true;
}

bool slate::SequencerRuntime::set_acid_pitch_draft(uint8_t timbre, uint32_t parameter,
                                                    slate_parameter_value value) {
    if (timbre >= direct_midi_timbre_count || !slate_parameter_validate(parameter, value)) return false;
    auto& draft = acid_residents_[timbre].pitch_draft;
    if (!acid_draft_current(timbre, draft)) return false;
    switch (parameter) {
    case SLATE_PARAMETER_ACID_PITCH_NOTE:
        draft.value = static_cast<uint8_t>((draft.value & static_cast<uint8_t>(~acid_pitch_note_mask)) |
                                           (value.discrete & acid_pitch_note_mask));
        return true;
    case SLATE_PARAMETER_ACID_PITCH_OCTAVE:
        draft.value = static_cast<uint8_t>((draft.value & static_cast<uint8_t>(~acid_pitch_octave_field_mask)) |
                                           (value.discrete << acid_pitch_octave_shift));
        return true;
    case SLATE_PARAMETER_ACID_PITCH_ACCENT:
        draft.value = static_cast<uint8_t>((draft.value & static_cast<uint8_t>(~acid_pitch_accent_mask)) |
                                           (value.discrete != 0 ? acid_pitch_accent_mask : 0u));
        return true;
    case SLATE_PARAMETER_ACID_PITCH_SLIDE:
        draft.value = static_cast<uint8_t>((draft.value & static_cast<uint8_t>(~acid_pitch_slide_mask)) |
                                           (value.discrete != 0 ? acid_pitch_slide_mask : 0u));
        return true;
    default: return false;
    }
}

bool slate::SequencerRuntime::set_acid_time_draft(uint8_t timbre, uint32_t parameter, slate_parameter_value value) {
    if (timbre >= direct_midi_timbre_count || !slate_parameter_validate(parameter, value)) return false;
    auto& draft = acid_residents_[timbre].time_draft;
    if (!acid_draft_current(timbre, draft)) return false;
    const auto field = static_cast<uint8_t>(value.discrete);
    if (parameter == SLATE_PARAMETER_ACID_TIME_KIND)
        draft.value = pack_step_kind(field, packed_step_condition(draft.value));
    else if (parameter == SLATE_PARAMETER_ACID_TIME_CONDITION)
        draft.value = pack_step_kind(packed_step_kind(draft.value), field);
    else return false;
    return true;
}

bool slate::SequencerRuntime::commit_acid_pitch_draft(uint8_t timbre) {
    if (timbre >= direct_midi_timbre_count) return false;
    auto& resident = acid_residents_[timbre];
    auto& draft = resident.pitch_draft;
    if (!acid_draft_current(timbre, draft) ||
        resident.payloads[draft.slot].pitch[draft.position] != draft.original) {
        draft = {};
        return false;
    }
    if (draft.value == draft.original) { draft = {}; return true; }
    if (!slate_parameter_validate(SLATE_PARAMETER_ACID_PITCH_NOTE,
                                 acid_discrete(draft.value & acid_pitch_note_mask)) ||
        !slate_parameter_validate(SLATE_PARAMETER_ACID_PITCH_OCTAVE,
                                 acid_discrete((draft.value >> acid_pitch_octave_shift) & acid_pitch_octave_mask)) ||
        !slate_parameter_validate(SLATE_PARAMETER_ACID_PITCH_ACCENT,
                                 acid_discrete((draft.value & acid_pitch_accent_mask) != 0)) ||
        !slate_parameter_validate(SLATE_PARAMETER_ACID_PITCH_SLIDE,
                                 acid_discrete((draft.value & acid_pitch_slide_mask) != 0)) ||
        resident.content_revision == UINT64_MAX || resident.working_revision[draft.slot] == UINT32_MAX)
        return false;
    const auto slot = draft.slot;
    resident.payloads[slot].pitch[draft.position] = draft.value;
    ++resident.working_revision[slot];
    ++resident.content_revision;
    draft = {};
    return stage_acid_edit(timbre, slot);
}

bool slate::SequencerRuntime::commit_acid_time_draft(uint8_t timbre) {
    if (timbre >= direct_midi_timbre_count) return false;
    auto& resident = acid_residents_[timbre];
    auto& draft = resident.time_draft;
    if (!acid_draft_current(timbre, draft) ||
        resident.payloads[draft.slot].timing[draft.position] != draft.original) {
        draft = {};
        return false;
    }
    if (draft.value == draft.original) { draft = {}; return true; }
    if (!slate_parameter_validate(SLATE_PARAMETER_ACID_TIME_KIND, acid_discrete(packed_step_kind(draft.value))) ||
        !slate_parameter_validate(SLATE_PARAMETER_ACID_TIME_CONDITION,
                                  acid_discrete(packed_step_condition(draft.value))) ||
        resident.content_revision == UINT64_MAX || resident.working_revision[draft.slot] == UINT32_MAX)
        return false;
    const auto slot = draft.slot;
    resident.payloads[slot].timing[draft.position] = draft.value;
    ++resident.working_revision[slot];
    ++resident.content_revision;
    draft = {};
    return stage_acid_edit(timbre, slot);
}

void slate::SequencerRuntime::discard_acid_pitch_draft(uint8_t timbre) {
    if (timbre < direct_midi_timbre_count) acid_residents_[timbre].pitch_draft = {};
}

void slate::SequencerRuntime::discard_acid_time_draft(uint8_t timbre) {
    if (timbre < direct_midi_timbre_count) acid_residents_[timbre].time_draft = {};
}

bool slate::SequencerRuntime::clear_acid_working_slot(uint8_t timbre, PatternRevision expected) {
    const uint8_t slot = expected.slot;
    if (timbre >= direct_midi_timbre_count || slot >= acid_working_pattern_slot_count) return false;
    auto& resident = acid_residents_[timbre];
    if (!expected.valid || expected.incarnation != resident.slot_incarnation[slot] ||
        expected.revision != resident.working_revision[slot]) return false;
    auto& candidate = resident.payloads[resident.preparation_payload_role];
    if (!initialize_acid_pattern(candidate)) return false;
    return set_acid_working_pattern(timbre, expected, candidate);
}

bool slate::SequencerRuntime::queue_acid_slot_internal(uint8_t timbre, PatternRevision expected,
                                                        bool replace) {
    const uint8_t slot = expected.slot;
    if (timbre >= direct_midi_timbre_count || slot >= acid_working_pattern_slot_count || !acid_mode(timbre))
        return false;
    auto& resident = acid_residents_[timbre];
    if (resident.queued.valid != replace || resident.preparation.valid ||
        !expected.valid || expected.incarnation != resident.slot_incarnation[slot] ||
        expected.revision != resident.working_revision[slot] ||
        resident.slot_incarnation[slot] == 0) return false;
    const PatternRevision candidate{resident.slot_incarnation[slot], resident.working_revision[slot], slot, true};
    const auto preparation_role = resident.preparation_payload_role;
    resident.payloads[preparation_role] = resident.payloads[slot];
    resident.preparation = candidate;
    resident.promote_preparation_to_frozen();
    resident.queued = candidate;
    resident.preparation = {};
    return true;
}

bool slate::SequencerRuntime::queue_acid_slot(uint8_t timbre, PatternRevision expected) {
    return queue_acid_slot_internal(timbre, expected, false);
}

bool slate::SequencerRuntime::requeue_acid_slot(uint8_t timbre, PatternRevision expected) {
    return queue_acid_slot_internal(timbre, expected, true);
}

bool slate::SequencerRuntime::cancel_acid_queue(uint8_t timbre, PatternRevision expected) {
    if (timbre >= direct_midi_timbre_count || !expected.valid) return false;
    auto& queued = acid_residents_[timbre].queued;
    if (!queued.valid || queued.slot != expected.slot || queued.incarnation != expected.incarnation ||
        queued.revision != expected.revision) return false;
    queued = {};
    return true;
}

bool slate::SequencerRuntime::adopt_acid_queue_stopped(uint8_t timbre) {
    if (timbre >= direct_midi_timbre_count) return false;
    auto& resident = acid_residents_[timbre];
    if (!resident.queued.valid) return false;
    resident.swap_active_frozen();
    resident.playing = resident.queued;
    resident.queued = {};
    library_active_[timbre] = library_queued_[timbre];
    library_queued_[timbre] = {};
    resident.staged = {};
    resident.staged_structural = false;
    acid_interpreter_start(acid_interpreters_[timbre]);
    timbres_[timbre].release_handle = {};
    timbres_[timbre].release_overdue = false;
    timbres_[timbre].launch_timing = LaunchTiming::wrap;
    timbres_[timbre].launch_overdue = false;
    return true;
}

void slate::SequencerRuntime::cancel_acid_mode_transactions(uint8_t timbre) {
    if (timbre >= direct_midi_timbre_count) return;
    cancel_library_queue(timbre);
    auto& resident = acid_residents_[timbre];
    resident.queued = {};
    resident.preparation = {};
    resident.pitch_draft = {};
    resident.time_draft = {};
}

void slate::SequencerRuntime::observe_acid_root(uint8_t timbre, const DirectInputSelection& selected) {
    if (!acid_mode(timbre) || !selected.valid) return;
    timbres_[timbre].acid_last_root = {selected.raw_key, selected.port, true};
}

void slate::SequencerRuntime::retire_acid_root(uint8_t timbre, uint8_t port,
                                                const DirectInputSelection& physical_survivor) {
    if (timbre >= direct_midi_timbre_count) return;
    auto& root = timbres_[timbre].acid_last_root;
    if (root.valid && root.port == port) root = {};
    if (physical_survivor.valid) root = {physical_survivor.raw_key, physical_survivor.port, true};
}

void slate::SequencerRuntime::clear_acid_root(uint8_t timbre) {
    if (timbre < direct_midi_timbre_count) timbres_[timbre].acid_last_root = {};
}

uint8_t slate::SequencerRuntime::acid_playback_root(uint8_t timbre,
                                                     const DirectInputSelection& physical) const {
    if (timbre >= direct_midi_timbre_count) return 0;
    if (physical.valid) return physical.raw_key;
    const auto& last = timbres_[timbre].acid_last_root;
    return last.valid ? last.key : acid_residents_[timbre].authored_root;
}

void slate::SequencerRuntime::publish_acid_edit(uint8_t timbre) {
    auto& resident = acid_residents_[timbre];
    if (!resident.staged.valid || resident.staged_structural) return;
    const auto staged = resident.staged;
    if (staged.slot >= acid_working_pattern_slot_count ||
        resident.slot_incarnation[staged.slot] != staged.incarnation ||
        resident.working_revision[staged.slot] != staged.revision) {
        resident.staged = {};
        resident.staged_structural = false;
        return;
    }
    resident.swap_active_staged();
    resident.playing = staged;
    resident.staged = {};
    resident.staged_structural = false;
}

bool slate::SequencerRuntime::publish_acid_wrap(uint8_t timbre, bool& launched) {
    launched = false;
    auto& resident = acid_residents_[timbre];
    if (resident.queued.valid && !bar_launch_waiting(timbres_[timbre])) {
        launched = adopt_acid_queue_stopped(timbre);
        return true;
    }
    if (resident.staged.valid) {
        const auto staged = resident.staged;
        if (staged.slot < acid_working_pattern_slot_count &&
            resident.slot_incarnation[staged.slot] == staged.incarnation &&
            resident.working_revision[staged.slot] == staged.revision) {
            resident.swap_active_staged();
            resident.playing = staged;
        }
        resident.staged = {};
        resident.staged_structural = false;
    }
    return true;
}

bool slate::SequencerRuntime::take_acid_event(uint8_t timbre, const SharedTransport& transport, GridPosition onset,
                                              const SharedPitchService& pitch_service, uint8_t root,
                                              uint32_t engine_generation, AcidInterpretedEvent& event,
                                              bool& launched) {
    if (timbre >= direct_midi_timbre_count) return false;
    const StepGate gate{transport.loop_index(onset.tick), &timbres_[timbre].chance_state, false};
    return take_acid_event_internal(timbre, onset, pitch_service, root, engine_generation, gate, event,
                                    launched, false, transport.row_loops(onset.tick));
}

bool slate::SequencerRuntime::take_acid_event_internal(
    uint8_t timbre, GridPosition onset, const SharedPitchService& pitch_service, uint8_t root,
    uint32_t engine_generation, const StepGate& gate, AcidInterpretedEvent& event, bool& launched,
    bool source_step_counted, bool row_loops) {
    launched = false;
    if (timbre >= direct_midi_timbre_count || !acid_mode(timbre) ||
        !acid_residents_[timbre].playing.valid) return false;
    auto& state = timbres_[timbre];
    if (!source_step_counted) ++state.source_steps;
    auto& interpreter = acid_interpreters_[timbre];
    if (interpreter.wrap_pending) {
        state.acid_loop = static_cast<uint16_t>((state.acid_loop + 1u) % step_condition_loop_cycle);
        if (!publish_acid_wrap(timbre, launched)) return false;
    } else if (acid_residents_[timbre].staged.valid && !acid_residents_[timbre].staged_structural) {
        publish_acid_edit(timbre);
    }
    auto& resident = acid_residents_[timbre];
    const StepGate row_gate{row_loops ? state.acid_loop : gate.loop, gate.chance, gate.silenced};
    if (!acid_interpreter_consume(resident.active_pattern(), interpreter, pitch_service, timbre, root,
                                  engine_generation, onset, row_gate, event)) return false;
    ++state.consumed_events;
    if (!acid_euclidean_trigger(timbre)) {
        state.next_step_tick = onset.tick > UINT64_MAX - event.event_ticks ? UINT64_MAX :
            onset.tick + event.event_ticks;
    }
    if (event.release_at_deadline) state.release_position = event.gate_deadline;
    return true;
}

bool slate::SequencerRuntime::take_euclidean_acid_event(uint8_t timbre, const EuclideanPulse& pulse,
                                                         const SharedPitchService& pitch_service,
                                                         uint8_t root, uint32_t engine_generation,
                                                         AcidInterpretedEvent& event, bool& launched) {
    if (!acid_euclidean_trigger(timbre)) return false;
    const StepGate gate{pulse.loop, &timbres_[timbre].chance_state, pulse.silenced};
    return take_acid_event_internal(timbre, {pulse.onset_tick, 0}, pitch_service, root, engine_generation,
                                    gate, event, launched, true, pulse.row_loops);
}

const slate::LinearPhrase* slate::SequencerRuntime::accepted_phrase(uint8_t timbre) const {
    if (timbre >= direct_midi_timbre_count) return nullptr;
    const auto& state = timbres_[timbre];
    return state.pending_class != LinearPublication::none &&
                   state.pending_class != LinearPublication::library ? &state.pending :
           state.committed.length != 0 ? &state.committed : nullptr;
}

const slate::LinearPhrase* slate::SequencerRuntime::committed_phrase(uint8_t timbre) const {
    if (timbre >= direct_midi_timbre_count || timbres_[timbre].committed.length == 0) return nullptr;
    return &timbres_[timbre].committed;
}

void slate::SequencerRuntime::adopt(Timbre& state, const LinearPhrase& phrase) {
    state.committed = phrase;
    ++state.content_revision;
    state.pending_class = LinearPublication::none;
    state.cursor = 0;
    state.position = 0;
}

void slate::SequencerRuntime::publish_pending(Timbre& state, bool preserve_cursor) {
    const auto cursor = state.cursor;
    const auto position = state.position;
    state.committed = state.pending;
    state.pending_class = LinearPublication::none;
    ++state.content_revision;
    state.cursor = preserve_cursor ? cursor : 0;
    state.position = position;
}

bool slate::SequencerRuntime::can_publish_phrase(uint8_t timbre, const LinearPhrase& phrase) const {
    return timbre < direct_midi_timbre_count && phrase.length <= linear_phrase_capacity &&
           timbres_[timbre].phrase_identity != UINT32_MAX;
}

void slate::SequencerRuntime::publish_phrase(uint8_t timbre, const LinearPhrase& phrase) {
    auto& state = timbres_[timbre];
    ++state.phrase_identity;
    adopt(state, phrase);
}

bool slate::SequencerRuntime::replace_phrase(uint8_t timbre, const LinearPhrase& phrase) {
    if (phrase.length == 0 || !can_publish_phrase(timbre, phrase)) return false;
    const auto bounds = LinearStepBounds::generated();
    for (uint8_t index = 0; index < phrase.length; ++index)
        if (!bounds.valid(phrase.steps[index])) return false;
    publish_phrase(timbre, phrase);
    return true;
}

bool slate::SequencerRuntime::load_working_linear_pattern(uint8_t timbre, const LinearPhrase& phrase,
                                                           bool running, bool& adopted_immediately) {
    adopted_immediately = false;
    if (timbre >= direct_midi_timbre_count || !linear_mode(timbre) || phrase.length == 0 ||
        phrase.length > linear_phrase_capacity) return false;
    auto& state = timbres_[timbre];
    if (state.phrase_identity == UINT32_MAX || state.content_revision == UINT64_MAX) return false;

    const bool active_snapshot = state.library_phrase_active_role != no_library_role;
    const bool replace_queued = state.library_phrase_queued_role != no_library_role;
    const bool playback_empty = playback_phrase(state).length == 0;
    if (replace_queued) cancel_library_queue(timbre);
    if (active_snapshot) state.pending_class = LinearPublication::none;
    if (!accept_structural_edit(timbre, phrase, running)) return false;

    adopted_immediately = !running || playback_empty;
    if (!running) {
        state.library_phrase_active_role = no_library_role;
        state.library_phrase_queued_role = no_library_role;
        library_active_[timbre] = {};
        library_queued_[timbre] = {};
        state.cursor = 0;
        state.position = 0;
        state.continuation = false;
    } else if (!playback_empty) {
        state.library_phrase_queued_role = working_selection_role;
        library_queued_[timbre] = {};
    }
    return true;
}

bool slate::SequencerRuntime::edit_step(uint8_t timbre, uint8_t index, LinearStep step, bool running) {
    if (timbre >= direct_midi_timbre_count) return false;
    const auto& current = timbres_[timbre];
    if (current.pending_class == LinearPublication::library &&
        current.library_phrase_active_role == no_library_role) return false;
    const auto* accepted = accepted_phrase(timbre);
    if (accepted == nullptr || index >= accepted->length || !valid_step(step)) return false;
    auto& state = timbres_[timbre];
    if (accepted->steps[index] == step) return true;
    if (state.library_phrase_active_role != no_library_role) {
        if (state.content_revision == UINT64_MAX) return false;
        state.committed.steps[index] = step;
        ++state.content_revision;
        return true;
    }
    if (running || state.pending_class != LinearPublication::none) {
        if (accepted != &state.pending) state.pending = *accepted;
        state.pending.steps[index] = step;
        if (state.pending_class == LinearPublication::none) state.pending_class = LinearPublication::content;
        ++state.pending_revision;
    } else {
        ++state.content_revision;
        state.committed.steps[index] = step;
        state.cursor = 0;
        state.position = 0;
    }
    return true;
}

bool slate::SequencerRuntime::accept_structural_edit(uint8_t timbre, const LinearPhrase& phrase, bool running) {
    if (timbre >= direct_midi_timbre_count) return false;
    const auto& current = timbres_[timbre];
    if (current.pending_class == LinearPublication::library &&
        current.library_phrase_active_role == no_library_role) return false;
    auto& state = timbres_[timbre];
    if (state.phrase_identity == UINT32_MAX) return false;
    if (state.library_phrase_active_role != no_library_role) {
        if (state.content_revision == UINT64_MAX) return false;
        ++state.phrase_identity;
        ++state.content_revision;
        state.committed = phrase;
        return true;
    }
    ++state.phrase_identity;
    if (running && playback_phrase(state).length != 0) {
        state.pending = phrase;
        state.pending_class = LinearPublication::structural;
        ++state.pending_revision;
    } else {
        adopt(state, phrase);
    }
    return true;
}

bool slate::SequencerRuntime::insert_step(uint8_t timbre, uint8_t index, bool after, bool running) {
    const auto* accepted = accepted_phrase(timbre);
    if (accepted == nullptr || index >= accepted->length || accepted->length >= linear_phrase_capacity) return false;
    auto candidate = *accepted;
    const uint8_t insertion = static_cast<uint8_t>(index + (after ? 1 : 0));
    for (uint8_t destination = candidate.length; destination > insertion; --destination)
        candidate.steps[destination] = candidate.steps[destination - 1];
    candidate.steps[insertion] = rest_step();
    ++candidate.length;
    return accept_structural_edit(timbre, candidate, running);
}

bool slate::SequencerRuntime::resize_phrase(uint8_t timbre, uint8_t length, bool running) {
    if (timbre >= direct_midi_timbre_count || length == 0 || length > linear_phrase_capacity) return false;
    const auto* accepted = accepted_phrase(timbre);
    LinearPhrase candidate = accepted != nullptr ? *accepted : LinearPhrase{};
    if (candidate.length == length) return true;
    for (uint8_t index = candidate.length; index < length; ++index) candidate.steps[index] = rest_step();
    for (uint8_t index = length; index < candidate.length; ++index) candidate.steps[index] = {};
    candidate.length = length;
    return accept_structural_edit(timbre, candidate, running);
}

bool slate::SequencerRuntime::delete_step(uint8_t timbre, uint8_t index, bool running) {
    const auto* accepted = accepted_phrase(timbre);
    if (accepted == nullptr || accepted->length <= 1 || index >= accepted->length) return false;
    auto candidate = *accepted;
    for (uint8_t destination = index; destination + 1 < candidate.length; ++destination)
        candidate.steps[destination] = candidate.steps[destination + 1];
    --candidate.length;
    candidate.steps[candidate.length] = {};
    return accept_structural_edit(timbre, candidate, running);
}

bool slate::SequencerRuntime::edit_structure(uint8_t timbre, uint16_t index, uint32_t identity,
                                              uint32_t action, bool running) {
    if (timbre >= direct_midi_timbre_count || timbres_[timbre].phrase_identity != identity) return false;
    switch (action) {
    case SLATE_PARAMETER_LINEAR_STRUCTURE_ACTION_INSERT_BEFORE:
        return index < linear_phrase_capacity &&
               insert_step(timbre, static_cast<uint8_t>(index), false, running);
    case SLATE_PARAMETER_LINEAR_STRUCTURE_ACTION_INSERT_AFTER:
        return index < linear_phrase_capacity &&
               insert_step(timbre, static_cast<uint8_t>(index), true, running);
    case SLATE_PARAMETER_LINEAR_STRUCTURE_ACTION_DELETE:
        return index < linear_phrase_capacity &&
               delete_step(timbre, static_cast<uint8_t>(index), running);
    default: return false;
    }
}

const slate::LinearStep* slate::SequencerRuntime::accepted_step(uint8_t timbre, uint16_t index,
                                                                  uint32_t identity) const {
    const auto* phrase = accepted_phrase(timbre);
    if (phrase == nullptr || index >= phrase->length || timbres_[timbre].phrase_identity != identity) return nullptr;
    return &phrase->steps[index];
}

bool slate::SequencerRuntime::edit_step_field(uint8_t timbre, uint16_t index, uint32_t identity,
                                               uint32_t parameter, slate_parameter_value value, bool running) {
    const auto* accepted = accepted_step(timbre, index, identity);
    if (accepted == nullptr) return false;
    auto step = *accepted;
    return set_step_field(step, parameter, value) && edit_step(timbre, static_cast<uint8_t>(index), step, running);
}

bool slate::SequencerRuntime::commit_step_draft(uint8_t timbre, uint8_t index, uint32_t identity,
                                                 LinearStep original, LinearStep step, bool running) {
    const auto* accepted = accepted_step(timbre, index, identity);
    return accepted != nullptr && *accepted == original && edit_step(timbre, index, step, running);
}

bool slate::SequencerRuntime::append_step(LinearStep step) {
    if (draft_.length >= linear_phrase_capacity || !valid_step(step)) return false;
    draft_.steps[draft_.length++] = step;
    ++timbres_[capture_owner_].capture_revision;
    return true;
}

bool slate::SequencerRuntime::capture_action(uint8_t timbre, CaptureAction action, bool running) {
    if (running || timbre >= direct_midi_timbre_count || !linear_mode(timbre)) return false;
    if (action == CaptureAction::arm) {
        if (capture_owner_ != no_capture_owner) return false;
        capture_owner_ = timbre;
        ++timbres_[timbre].capture_revision;
        return true;
    }
    if (capture_owner_ != timbre) return false;
    switch (action) {
    case CaptureAction::rest: {
        auto step = default_note();
        step.kind = LinearStepKind::rest;
        return append_step(step);
    }
    case CaptureAction::tie: {
        auto step = default_note();
        step.kind = LinearStepKind::tie;
        return append_step(step);
    }
    case CaptureAction::finish:
        if (!replace_phrase(timbre, draft_)) return false;
        timbres_[timbre].settings.playback_root = timbres_[timbre].settings.record_root;
        end_capture();
        return true;
    case CaptureAction::cancel:
        end_capture();
        return true;
    default: return false;
    }
}

void slate::SequencerRuntime::end_capture() {
    if (capture_owner_ != no_capture_owner) ++timbres_[capture_owner_].capture_revision;
    capture_owner_ = no_capture_owner;
    draft_.length = 0;
}

bool slate::SequencerRuntime::append_note(const DirectInputSelection& selected) {
    if (capture_owner_ == no_capture_owner) return false;
    const auto offset = selected.raw_key - timbres_[capture_owner_].settings.record_root;
    return append_step({LinearStepKind::note, static_cast<int8_t>(offset), selected.velocity});
}

void slate::SequencerRuntime::observe_root(uint8_t timbre, const DirectInputSelection& selected) {
    auto& state = timbres_[timbre];
    if (state.settings.latch && selected.valid) state.latched = {selected.raw_key, selected.port};
}

void slate::SequencerRuntime::retire_root(uint8_t timbre, uint8_t port, const DirectInputSelection& survivor) {
    if (timbres_[timbre].latched.port != port) return;
    clear_root(timbre);
    observe_root(timbre, survivor);
}

void slate::SequencerRuntime::clear_root(uint8_t timbre) {
    timbres_[timbre].latched = {0, no_root_port};
}

bool slate::SequencerRuntime::root_override(uint8_t timbre, const DirectInputSelection& selected, uint8_t& key) const {
    if (!enabled(timbre) || capture_owner_ == timbre) return false;
    const auto& latched = timbres_[timbre].latched;
    if (latched.port != no_root_port) {
        key = latched.key;
        return true;
    }
    if (!selected.valid) return false;
    key = selected.raw_key;
    return true;
}

uint8_t slate::SequencerRuntime::playback_root(uint8_t timbre, const DirectInputSelection& selected) const {
    uint8_t key = timbres_[timbre].settings.playback_root;
    (void)root_override(timbre, selected, key);
    return key;
}

void slate::SequencerRuntime::retire_note_root(uint8_t timbre, uint8_t port) {
    if (timbre < direct_midi_timbre_count && timbres_[timbre].note_session.port == port)
        timbres_[timbre].note_session = {0, no_root_port};
}

void slate::SequencerRuntime::clear_note_root(uint8_t timbre) {
    if (timbre < direct_midi_timbre_count) timbres_[timbre].note_session = {0, no_root_port};
}

void slate::SequencerRuntime::rearm_note(uint8_t timbre) {
    if (timbre >= direct_midi_timbre_count) return;
    auto& state = timbres_[timbre];
    state.note_session = {0, no_root_port};
    state.cursor = 0;
    state.position = 0;
}

bool slate::SequencerRuntime::note_session_root(uint8_t timbre, uint8_t& key) const {
    if (timbre >= direct_midi_timbre_count || timbres_[timbre].note_session.port == no_root_port) return false;
    key = timbres_[timbre].note_session.key;
    return true;
}

uint32_t slate::SequencerRuntime::gate_ticks(const Timbre& state) {
    const auto division = state.settings.mode == SLATE_PARAMETER_LINEAR_MODE_EUCLIDEAN_DIRECT ?
        playback_euclidean(state).controls.source_division : state.settings.division;
    const auto ticks = division_ticks[division];
    const uint32_t rounded = (ticks * state.settings.gate_percent + half_gate_percent) /
                             whole_gate_percent;
    return rounded == 0 ? 1 : rounded;
}

const slate::LinearPhrase& slate::SequencerRuntime::playback_phrase(const Timbre& state) {
    if (state.library_phrase_active_role == 0) return state.library_phrase;
    if (state.library_phrase_active_role == 1) return state.pending;
    return state.committed;
}

const slate::EuclideanPrepared& slate::SequencerRuntime::playback_euclidean(const Timbre& state) {
    if (state.library_euclidean_active_role == 0) return *state.library_euclidean;
    if (state.library_euclidean_active_role == 1) return *state.pending_euclidean;
    return state.prepared_euclidean;
}

void slate::SequencerRuntime::release_euclidean_pending_if_unborrowed(Timbre& state) {
    if (state.library_euclidean_active_role != 1 && state.library_euclidean_queued_role != 1)
        *state.pending_euclidean = state.prepared_euclidean;
}

bool slate::SequencerRuntime::adopt_linear_queued(uint8_t timbre, Timbre& state) {
    if (state.library_phrase_queued_role == no_library_role) return false;
    const uint8_t queued_role = state.library_phrase_queued_role;
    if (queued_role == working_selection_role && state.pending_class == LinearPublication::structural)
        publish_pending(state, false);
    state.library_phrase_active_role = queued_role == working_selection_role ? no_library_role : queued_role;
    state.library_phrase_queued_role = no_library_role;
    state.cursor = 0;
    state.position = 0;
    state.continuation = false;
    library_active_[timbre] = library_queued_[timbre];
    library_queued_[timbre] = {};
    if (queued_role == 1 || queued_role == working_selection_role)
        state.pending_class = LinearPublication::none;
    return true;
}

bool slate::SequencerRuntime::adopt_euclidean_queued(uint8_t timbre, Timbre& state) {
    if (state.library_euclidean_queued_role == no_library_role) return false;
    const uint8_t queued_role = state.library_euclidean_queued_role;
    const bool pending_was_borrowed = state.library_euclidean_active_role == 1 || queued_role == 1;
    if (queued_role == working_selection_role) {
        if (state.library_euclidean_active_role != 1)
            state.prepared_euclidean = *state.pending_euclidean;
        state.library_euclidean_active_role = no_library_role;
    } else {
        state.library_euclidean_active_role = queued_role;
    }
    state.library_euclidean_queued_role = no_library_role;
    library_active_[timbre] = library_queued_[timbre];
    library_queued_[timbre] = {};
    if (pending_was_borrowed) release_euclidean_pending_if_unborrowed(state);
    if (queued_role == working_selection_role) *state.pending_euclidean = state.prepared_euclidean;
    return true;
}

slate::LinearStep slate::SequencerRuntime::advance_step(Timbre& state, bool* pattern_launch) {
    bool launched = false;
    const bool wrapped_at_previous_step = state.phrase_wrap_pending;
    state.phrase_wrap_pending = false;
    if (wrapped_at_previous_step) state.phrase_loop = static_cast<uint16_t>((state.phrase_loop + 1u) % step_condition_loop_cycle);
    if (wrapped_at_previous_step && !bar_launch_waiting(state))
        launched = adopt_linear_queued(static_cast<uint8_t>(&state - timbres_), state);
    if (pattern_launch != nullptr) *pattern_launch = launched;
    if (playback_phrase(state).length == 0) return default_note();
    if (state.pending_class == LinearPublication::content) publish_pending(state, true);
    state.position = state.cursor + 1;
    const auto& phrase = playback_phrase(state);
    const auto step = phrase.steps[state.cursor];
    const bool wrapped = state.position == phrase.length;
    state.cursor = wrapped ? 0 : state.position;
    state.continuation = phrase.steps[state.cursor].kind == LinearStepKind::tie;
    if (wrapped) {
        state.phrase_wrap_pending = true;
        if (state.pending_class == LinearPublication::structural) publish_pending(state, false);
    }
    return step;
}

void slate::SequencerRuntime::publish_euclidean(Timbre& state) {
    if (state.library_euclidean_active_role == 1 || state.library_euclidean_queued_role == 1 ||
        state.library_euclidean_queued_role == working_selection_role) return;
    if (state.pending_euclidean->working_revision == state.prepared_euclidean.working_revision) return;
    state.prepared_euclidean = *state.pending_euclidean;
}

slate::LinearStep slate::SequencerRuntime::gated(LinearStep step, const StepGate& gate) {
    if (step.kind == LinearStepKind::note && !gate.passes(step.condition)) step.kind = LinearStepKind::rest;
    return step;
}

slate::LinearNoteResult slate::SequencerRuntime::note_on(
    uint8_t timbre, const DirectInputSelection& selected, const SharedTransport& transport,
    uint64_t sample, LinearStep& step, bool* pattern_launch) {
    if (timbre >= direct_midi_timbre_count || !selected.valid || !linear_mode(timbre) ||
        timbres_[timbre].settings.trigger != SLATE_PARAMETER_SEQUENCER_TRIGGER_NOTE ||
        transport.state() != TransportState::playing)
        return LinearNoteResult::rejected;
    auto& state = timbres_[timbre];
    if (state.note_session.port == no_root_port) {
        state.note_session = {selected.raw_key, selected.port};
        return LinearNoteResult::root;
    }
    if (playback_phrase(state).length == 0) return LinearNoteResult::rejected;
    ++state.source_steps;
    const auto release_position = transport.position(sample);
    const auto duration = gate_ticks(state);
    if (release_position.tick > UINT64_MAX - duration) return LinearNoteResult::rejected;
    step = advance_step(state, pattern_launch);
    step = gated(step, {condition_loop(transport, release_position.tick, state.phrase_loop), &state.chance_state, false});
    ++state.consumed_events;
    state.release_position = release_position;
    state.release_position.tick += duration;
    return LinearNoteResult::step;
}

void slate::SequencerRuntime::start() {
    for (uint8_t timbre = 0; timbre < direct_midi_timbre_count; ++timbre) {
        rearm_note(timbre);
        acid_interpreter_start(acid_interpreters_[timbre]);
        publish_euclidean(timbres_[timbre]);
        timbres_[timbre].phrase_wrap_pending = false;
        timbres_[timbre].euclidean_wrap_pending = false;
    }
}

void slate::SequencerRuntime::set_row_loops(uint16_t loop) {
    for (auto& state : timbres_) {
        state.phrase_loop = state.acid_loop = loop;
        // The Euclidean pass follows the transport; its offset is aligned at the next source step.
        state.euclidean_loop_target = loop;
        state.euclidean_loop_reset = true;
    }
}

uint16_t slate::SequencerRuntime::euclidean_pass(const Timbre& state, uint64_t onset_tick) {
    const auto& prepared = playback_euclidean(state);
    const auto source_ticks = division_ticks[prepared.controls.source_division];
    const uint64_t elapsed = onset_tick > state.source_anchor ? onset_tick - state.source_anchor : 0;
    const auto passes = divide_u64_by_u32(divide_u64_by_u32(elapsed, source_ticks).whole, prepared.controls.steps).whole;
    return static_cast<uint16_t>(
        (divide_u64_by_u32(passes, step_condition_loop_cycle).remainder + state.euclidean_loop) % step_condition_loop_cycle);
}

uint16_t slate::SequencerRuntime::row_loop(uint8_t timbre) const {
    if (timbre >= direct_midi_timbre_count) return 0;
    const auto& state = timbres_[timbre];
    return acid_mode(timbre) ? state.acid_loop : linear_mode(timbre) ? state.phrase_loop :
           state.euclidean_loop_reset ? state.euclidean_loop_target : euclidean_pass(state, state.next_source_tick);
}

void slate::SequencerRuntime::fence(uint8_t timbre, const SharedTransport& transport, uint64_t sample) {
    auto& state = timbres_[timbre];
    state.position = 0;
    state.phrase_wrap_pending = false;
    state.euclidean_wrap_pending = false;
    (void)take_release(timbre);
    acid_interpreter_release(acid_interpreters_[timbre]);
    publish_euclidean(state);
    retime(timbre, transport, sample);
}

void slate::SequencerRuntime::retime(uint8_t timbre, const SharedTransport& transport, uint64_t sample) {
    auto& state = timbres_[timbre];
    if (transport.running() && linear_mode(timbre) &&
        state.settings.trigger == SLATE_PARAMETER_SEQUENCER_TRIGGER_CLOCK && playback_phrase(state).length != 0)
        state.next_step_tick = transport.first_grid_tick(sample, division_ticks[state.settings.division]);
    if (transport.running() && acid_mode(timbre) &&
        state.settings.trigger == SLATE_PARAMETER_SEQUENCER_TRIGGER_CLOCK) {
        const uint8_t grid = acid_residents_[timbre].active_pattern().grid;
        const uint16_t event_ticks = grid == SLATE_PARAMETER_ACID_GRID_TRIPLET ?
            acid_triplet_event_ticks : acid_straight_event_ticks;
        state.next_step_tick = transport.first_grid_tick(sample, event_ticks);
    }
    if (transport.running() && euclidean_source(timbre)) {
        state.source_anchor = 0;
        state.next_source_tick = transport.first_grid_tick(
            sample, division_ticks[playback_euclidean(state).controls.source_division]);
    }
    if (transport.running() && launch_staged(timbre) && state.launch_timing == LaunchTiming::bar) {
        state.launch_tick = transport.first_grid_tick(sample, grid_ticks_per_bar);
        state.launch_overdue = false;
    }
}

void slate::SequencerRuntime::reconcile_clock(const SharedTransport& transport, uint64_t sample) {
    if (!transport.running()) return;
    const uint64_t earliest = transport.first_grid_tick(sample, 1);
    for (uint8_t timbre = 0; timbre < direct_midi_timbre_count; ++timbre) {
        auto& state = timbres_[timbre];
        if (!enabled(timbre)) continue;
        // A newly confirmed pulse can overtake a projected subdivision.
        if (((linear_mode(timbre) && state.settings.trigger == SLATE_PARAMETER_SEQUENCER_TRIGGER_CLOCK) ||
             (acid_mode(timbre) && state.settings.trigger == SLATE_PARAMETER_SEQUENCER_TRIGGER_CLOCK)) &&
            state.next_step_tick < earliest) retime(timbre, transport, sample);
        if (euclidean_source(timbre) && state.next_source_tick < earliest) retime(timbre, transport, sample);
        if (state.launch_timing == LaunchTiming::bar && launch_staged(timbre) && state.launch_tick < earliest)
            state.launch_overdue = true;
        if (state.release_handle.slot_incarnation != 0 && state.release_position.tick < earliest)
            state.release_overdue = true;
    }
}

bool slate::SequencerRuntime::launch_overdue_at(const Timbre& state, const SharedTransport& transport,
                                                 uint64_t first_sample) const {
    return state.launch_timing == LaunchTiming::bar && first_sample != 0 &&
           transport.position(first_sample - 1).tick >= state.launch_tick;
}

bool slate::SequencerRuntime::launch_staged(uint8_t timbre) const {
    if (timbre >= direct_midi_timbre_count) return false;
    const auto& state = timbres_[timbre];
    return (acid_mode(timbre) && acid_residents_[timbre].queued.valid) ||
           (linear_mode(timbre) && state.library_phrase_queued_role != no_library_role) ||
           (euclidean_source(timbre) && state.library_euclidean_queued_role != no_library_role);
}

bool slate::SequencerRuntime::playing_library_snapshot(uint8_t timbre) const {
    if (timbre >= direct_midi_timbre_count) return false;
    const auto& state = timbres_[timbre];
    return (acid_mode(timbre) && acid_residents_[timbre].playing.valid &&
            acid_residents_[timbre].playing.slot == UINT8_MAX) ||
           (linear_mode(timbre) && state.library_phrase_active_role != no_library_role) ||
           (euclidean_source(timbre) && state.library_euclidean_active_role != no_library_role);
}

void slate::SequencerRuntime::arm_launch(uint8_t timbre, LaunchMode mode, const SharedTransport& transport,
                                          uint64_t sample) {
    if (timbre >= direct_midi_timbre_count) return;
    auto& state = timbres_[timbre];
    state.launch_timing = LaunchTiming::wrap;
    state.launch_overdue = false;
    if (!transport.running() || !launch_staged(timbre) || mode == LaunchMode::next_wrap) return;
    if (mode == LaunchMode::next_bar) state.launch_tick = transport.first_grid_tick(sample, grid_ticks_per_bar);
    state.launch_timing = mode == LaunchMode::now ? LaunchTiming::now : LaunchTiming::bar;
}

void slate::SequencerRuntime::apply_launch(uint8_t timbre, const SharedTransport& transport, uint64_t sample) {
    if (timbre >= direct_midi_timbre_count) return;
    auto& state = timbres_[timbre];
    const auto timing = state.launch_timing;
    const auto tick = state.launch_tick;
    state.launch_timing = LaunchTiming::wrap;
    state.launch_overdue = false;
    if (acid_mode(timbre)) (void)adopt_acid_queue_stopped(timbre);
    if (linear_mode(timbre)) (void)adopt_linear_queued(timbre, state);
    if (euclidean_source(timbre)) (void)adopt_euclidean_queued(timbre, state);
    state.phrase_wrap_pending = false;
    state.euclidean_wrap_pending = false;
    // A bar-anchored launch keeps the missed bar tick only while it is still offerable.
    if (timing == LaunchTiming::bar && tick >= transport.first_grid_tick(sample, 1)) {
        state.next_step_tick = tick;
        state.next_source_tick = tick;
        state.source_anchor = tick;
    } else {
        retime(timbre, transport, sample);
    }
}

slate::ReturnResult slate::SequencerRuntime::return_to_working(uint8_t timbre, bool running) {
    if (timbre >= direct_midi_timbre_count || !enabled(timbre))
        return ReturnResult::rejected;
    auto& state = timbres_[timbre];
    bool queued = false;
    bool adopted = false;
    if (acid_mode(timbre)) {
        auto& resident = acid_residents_[timbre];
        const auto editor = resident.editor;
        if (!editor.valid || editor.slot >= acid_working_pattern_slot_count ||
            editor.incarnation != resident.slot_incarnation[editor.slot]) return ReturnResult::rejected;
        const bool playing_editor = resident.playing.valid && resident.playing.slot == editor.slot &&
                                    resident.playing.incarnation == editor.incarnation;
        if (resident.queued.valid && resident.queued.slot == UINT8_MAX) {
            cancel_library_queue(timbre);
            adopted = true;
        }
        const PatternRevision target{editor.incarnation, resident.working_revision[editor.slot], editor.slot, true};
        if (resident.queued.valid) {
            if (resident.queued.slot == editor.slot && resident.queued.incarnation == editor.incarnation) {
                queued = true;
            } else if (playing_editor) {
                resident.queued = {};
                adopted = true;
            } else {
                queued = requeue_acid_slot(timbre, target);
                if (!queued) return ReturnResult::rejected;
            }
        } else if (!playing_editor) {
            queued = queue_acid_slot(timbre, target);
            if (!queued) return ReturnResult::rejected;
        }
        if (queued && !running) {
            (void)adopt_acid_queue_stopped(timbre);
            queued = false;
            adopted = true;
        }
    }
    if (linear_mode(timbre) &&
        (state.library_phrase_active_role != no_library_role || state.library_phrase_queued_role != no_library_role)) {
        cancel_library_queue(timbre);
        if (state.library_phrase_active_role == no_library_role) {
            adopted = true;
        } else if (running) {
            state.library_phrase_queued_role = working_selection_role;
            queued = true;
        } else {
            if (state.library_phrase_active_role == 1) state.pending_class = LinearPublication::none;
            state.library_phrase_active_role = no_library_role;
            state.cursor = 0;
            state.position = 0;
            state.continuation = false;
            library_active_[timbre] = {};
            adopted = true;
        }
    }
    if (euclidean_source(timbre) &&
        (state.library_euclidean_active_role != no_library_role ||
         state.library_euclidean_queued_role != no_library_role)) {
        cancel_library_queue(timbre);
        if (state.library_euclidean_active_role == no_library_role) {
            adopted = true;
        } else if (running) {
            state.library_euclidean_queued_role = working_selection_role;
            queued = true;
        } else {
            state.library_euclidean_active_role = no_library_role;
            library_active_[timbre] = {};
            release_euclidean_pending_if_unborrowed(state);
            adopted = true;
        }
    }
    return adopted ? ReturnResult::adopted : queued ? ReturnResult::queued : ReturnResult::unchanged;
}

bool slate::SequencerRuntime::due(uint8_t timbre, const SharedTransport& transport,
                                   const TransportWindow& window, SequencerDue& result) const {
    const auto& state = timbres_[timbre];
    const uint64_t first_sample = window.first_sample;
    if (!enabled(timbre) || first_sample >= window.end_sample) return false;
    TransportDue step{}, source{}, release{}, launch{};
    const bool linear_step_due = linear_mode(timbre) && playback_phrase(state).length != 0 &&
        state.settings.trigger == SLATE_PARAMETER_SEQUENCER_TRIGGER_CLOCK &&
        transport.due(state.next_step_tick, window, step);
    const bool acid_step_due = acid_mode(timbre) &&
        state.settings.trigger == SLATE_PARAMETER_SEQUENCER_TRIGGER_CLOCK &&
        acid_residents_[timbre].playing.valid &&
        transport.due(state.next_step_tick, window, step);
    const bool step_due = linear_step_due || acid_step_due;
    const bool source_due = euclidean_source(timbre) &&
        transport.due(state.next_source_tick, window, source);
    release.sample = first_sample;
    const bool release_due = state.release_handle.slot_incarnation != 0 &&
        (state.release_overdue || transport.due(state.release_position, window, release));
    launch.sample = first_sample;
    const bool launch_due = state.launch_timing != LaunchTiming::wrap && launch_staged(timbre) &&
        (state.launch_timing == LaunchTiming::now || state.launch_overdue ||
         transport.due(state.launch_tick, window, launch) ||
         launch_overdue_at(state, transport, first_sample));
    if (!step_due && !source_due && !release_due && !launch_due) return false;
    uint64_t sample = release_due ? release.sample : UINT64_MAX;
    if (step_due && step.sample < sample) sample = step.sample;
    if (source_due && source.sample < sample) sample = source.sample;
    if (launch_due && launch.sample < sample) sample = launch.sample;
    if (launch_due && launch.sample == sample) {
        result = {sample, SequencerDueKind::launch, release_due && release.sample == sample};
        return true;
    }
    const auto kind = step_due && step.sample == sample ?
                          (acid_step_due ? SequencerDueKind::acid_clock_step : SequencerDueKind::clock_step) :
                      source_due && source.sample == sample ?
                          (acid_euclidean_trigger(timbre) ? SequencerDueKind::acid_euclidean_source :
                                                           SequencerDueKind::euclidean_source) :
                                                             SequencerDueKind::release;
    result = {sample, kind, release_due && release.sample == sample};
    return true;
}

slate::LinearStep slate::SequencerRuntime::take_step(uint8_t timbre, const SharedTransport& transport,
                                                    bool* pattern_launch) {
    auto& state = timbres_[timbre];
    const auto ticks = division_ticks[state.settings.division];
    const auto taken = advance_step(state, pattern_launch);
    const auto step = gated(taken, {condition_loop(transport, state.next_step_tick, state.phrase_loop),
                                    &state.chance_state, false});
    ++state.source_steps;
    ++state.consumed_events;
    state.release_position = {state.next_step_tick + gate_ticks(state), 0};
    state.next_step_tick += ticks;
    return step;
}

slate::EuclideanAction slate::SequencerRuntime::take_euclidean_step(uint8_t timbre, const SharedTransport& transport,
                                                                     LinearStep& step, EuclideanPulse& pulse,
                                                                     bool* pattern_launch) {
    if (!euclidean_source(timbre)) return EuclideanAction::none;
    auto& state = timbres_[timbre];
    bool launched = false;
    ++state.source_steps;
    const auto onset_tick = state.next_source_tick;
    const bool wrapped_at_previous_source = state.euclidean_wrap_pending;
    state.euclidean_wrap_pending = false;
    const uint16_t pass_at_onset = euclidean_pass(state, onset_tick);
    if (wrapped_at_previous_source && !bar_launch_waiting(state) && adopt_euclidean_queued(timbre, state)) {
        launched = true;
        state.source_anchor = onset_tick;
        state.euclidean_loop = pass_at_onset;
    }
    if (pattern_launch != nullptr) *pattern_launch = launched;
    publish_euclidean(state);
    const auto& prepared = playback_euclidean(state);
    const uint8_t pulse_steps = prepared.controls.steps;
    const auto source_ticks = division_ticks[prepared.controls.source_division];
    // Phase is a function of the transport, the anchor and the current rhythm, so no edit can drift it.
    const auto quotient = divide_u64_by_u32(onset_tick - state.source_anchor, source_ticks).whole;
    const auto position = static_cast<uint8_t>(divide_u64_by_u32(quotient, pulse_steps).remainder);
    const bool wrapped = position + 1u == pulse_steps;
    state.euclidean_position = static_cast<uint8_t>(wrapped ? 0 : position + 1u);
    if (wrapped) state.euclidean_wrap_pending = true;
    const auto last_quotient = divide_u64_by_u32(UINT64_MAX - state.source_anchor, source_ticks).whole;
    state.next_source_tick = quotient >= last_quotient ? UINT64_MAX :
                             state.source_anchor + (quotient + 1) * source_ticks;
    if ((prepared.mask & (UINT64_C(1) << position)) == 0)
        return EuclideanAction::none;
    const bool row_loops = transport.row_loops(onset_tick);
    if (state.euclidean_loop_reset) {
        state.euclidean_loop = static_cast<uint16_t>(
            (state.euclidean_loop + step_condition_loop_cycle - euclidean_pass(state, onset_tick) + state.euclidean_loop_target) %
            step_condition_loop_cycle);
        state.euclidean_loop_reset = false;
    }
    const auto loop = row_loops ? euclidean_pass(state, onset_tick) : transport.loop_index(onset_tick);
    const bool silenced = !step_condition_passes(prepared.controls.conditions[position], loop, state.chance_state);
    pulse = {onset_tick, loop, silenced, row_loops};
    if (euclidean_direct_mode(timbre)) {
        if (state.settings.euclidean_mute != 0 || silenced) return EuclideanAction::none;
        const auto velocity = randomized_euclidean_velocity(prepared.controls.velocities[position],
                                                            prepared.controls.velocity_random,
                                                            state.velocity_state);
        step = {LinearStepKind::note, euclidean_direct_root_offset_semitones, velocity, step_condition_always};
        ++state.consumed_events;
        state.release_position = {onset_tick + gate_ticks(state), 0};
        return EuclideanAction::direct;
    }
    if (acid_mode(timbre)) return EuclideanAction::acid;
    if (playback_phrase(state).length == 0) return EuclideanAction::none;
    bool linear_launch = false;
    step = advance_step(state, &linear_launch);
    step = gated(step, {row_loops ? state.phrase_loop : loop, &state.chance_state, silenced});
    launched |= linear_launch;
    if (pattern_launch != nullptr) *pattern_launch = launched;
    ++state.consumed_events;
    state.release_position = {onset_tick + gate_ticks(state), 0};
    return EuclideanAction::linear;
}

void slate::SequencerRuntime::schedule_release(uint8_t timbre, PhysicalVoiceHandle handle) {
    auto& state = timbres_[timbre];
    if (!state.continuation) state.release_handle = handle;
}

void slate::SequencerRuntime::schedule_acid_release(uint8_t timbre, PhysicalVoiceHandle handle,
                                                     GridPosition deadline) {
    if (timbre >= direct_midi_timbre_count) return;
    auto& state = timbres_[timbre];
    state.release_handle = handle;
    state.release_position = deadline;
    state.release_overdue = false;
}

slate::PhysicalVoiceHandle slate::SequencerRuntime::take_release(uint8_t timbre) {
    auto& state = timbres_[timbre];
    const auto handle = state.release_handle;
    state.release_handle = {};
    state.release_overdue = false;
    return handle;
}

void slate::SequencerRuntime::release_acid_articulation(uint8_t timbre) {
    if (timbre < direct_midi_timbre_count) acid_interpreter_release(acid_interpreters_[timbre]);
}

void slate::SequencerRuntime::reset_acid_interpreter(uint8_t timbre) {
    if (timbre < direct_midi_timbre_count) acid_interpreter_start(acid_interpreters_[timbre]);
}

bool slate::SequencerRuntime::library_queue_pending(uint8_t timbre) const {
    if (timbre >= direct_midi_timbre_count) return false;
    const auto& state = timbres_[timbre];
    return library_queued_[timbre].valid ||
           state.library_phrase_queued_role != no_library_role ||
           state.library_euclidean_queued_role != no_library_role ||
           acid_residents_[timbre].queued.valid;
}

bool slate::SequencerRuntime::can_replace_working_linear(uint8_t timbre, bool running) const {
    if (timbre >= direct_midi_timbre_count) return false;
    const auto& state = timbres_[timbre];
    const bool active_snapshot = state.library_phrase_active_role != no_library_role;
    const bool phrase_nonempty = playback_phrase(state).length != 0;
    return state.phrase_identity != UINT32_MAX && state.content_revision != UINT64_MAX &&
           !(running && phrase_nonempty && !active_snapshot && state.pending_revision == UINT32_MAX);
}

bool slate::SequencerRuntime::can_replace_working_euclidean(uint8_t timbre,
                                                            const EuclideanSettings& candidate) const {
    if (timbre >= direct_midi_timbre_count) return false;
    const auto& state = timbres_[timbre];
    const auto& current = state.euclidean;
    const bool changed = candidate.steps != current.steps || candidate.pulses != current.pulses ||
        candidate.rotation != current.rotation || candidate.density_locked != current.density_locked ||
        candidate.reference_steps != current.reference_steps ||
        candidate.reference_pulses != current.reference_pulses ||
        candidate.source_division != current.source_division ||
        candidate.velocity_random != current.velocity_random;
    return !changed || (state.euclidean_revision != UINT32_MAX && state.content_revision != UINT64_MAX);
}

bool slate::SequencerRuntime::set_acid_authored_root(uint8_t timbre, uint8_t root) {
    if (timbre >= direct_midi_timbre_count) return false;
    auto& resident = acid_residents_[timbre];
    if (resident.authored_root == root) return true;
    if (resident.content_revision == UINT64_MAX) return false;
    resident.authored_root = root;
    ++resident.content_revision;
    return true;
}

void slate::SequencerRuntime::publish_acid_project_timbre(uint8_t timbre, uint8_t authored_root,
                                                            uint8_t playing_slot) {
    if (timbre >= direct_midi_timbre_count || playing_slot >= acid_working_pattern_slot_count) return;
    auto& resident = acid_residents_[timbre];
    resident.authored_root = authored_root;
    for (uint8_t slot = 0; slot < acid_working_pattern_slot_count; ++slot) {
        ++resident.slot_incarnation[slot];
        resident.working_revision[slot] = 0;
    }
    resident.reset_payload_roles();
    resident.active_pattern() = resident.payloads[playing_slot];
    resident.playing = {resident.slot_incarnation[playing_slot], 0, playing_slot, true};
    resident.editor = {playing_slot, resident.slot_incarnation[playing_slot], true};
    resident.staged = {};
    resident.queued = {};
    resident.preparation = {};
    resident.pitch_draft = {};
    resident.time_draft = {};
    clear_library_playback(timbre);
    reset_acid_interpreter(timbre);
    clear_acid_root(timbre);
    ++resident.content_revision;
}
