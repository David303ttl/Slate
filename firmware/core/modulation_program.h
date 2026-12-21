/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_MODULATION_PROGRAM_H
#define SLATE_MODULATION_PROGRAM_H

#include <cstdint>
#include <limits>
#include "engine_controls.h"
#include "modulation_routes.h"
#include "modulation_sources.h"
#include "output_gain.h"

namespace slate {
constexpr uint32_t modulation_destination_mask_width = 32u;
constexpr uint32_t all_modulation_destinations_mask = 0xFFFFFFFFu;
constexpr uint8_t modulation_destination_capacity = 16u;
static_assert(SLATE_MODULATION_ROUTE_COUNT <= modulation_destination_capacity &&
              modulation_destination_capacity <= modulation_destination_mask_width);
constexpr uint8_t modulation_no_destination = 0xFF;

struct ModulatedEnvelopeParameters {
    uint16_t attack, decay, sustain, release;
};

constexpr ModulatedEnvelopeParameters modulation_envelope_parameters(uint8_t role) {
    if (role == SLATE_ENVELOPE_ROLE_AMP) {
        return {SLATE_PARAMETER_ENV_AMP_ATTACK_DURATION, SLATE_PARAMETER_ENV_AMP_DECAY_DURATION,
                SLATE_PARAMETER_ENV_AMP_SUSTAIN_RAMP_TARGET, SLATE_PARAMETER_ENV_AMP_RELEASE_DURATION};
    }
    return {SLATE_PARAMETER_ENV_FILTER_ATTACK_DURATION, SLATE_PARAMETER_ENV_FILTER_DECAY_DURATION,
            SLATE_PARAMETER_ENV_FILTER_SUSTAIN_RAMP_TARGET, SLATE_PARAMETER_ENV_FILTER_RELEASE_DURATION};
}

struct ModulationRoute {
    uint8_t source;
    uint8_t destination;
    float depth;
    bool bipolar_scan;
    uint8_t authored_index{};
};

constexpr uint8_t modulation_destination_stepped = 1u << 0;
constexpr uint8_t modulation_destination_cutoff = 1u << 1;

struct ModulationDestination {
    uint16_t parameter;
    uint8_t kind;
    uint8_t flags{};
    float base_composition;
    float morph_a{}, morph_b{};
};

struct MorphTarget {
    uint16_t parameter;
    bool entry_capture;
    float a, b;
};

struct MorphSpan {
    EngineId engine{EngineId::unbound};
    float amount{};
    uint32_t revision{};
    uint8_t count{};
    MorphTarget targets[modulation_destination_capacity]{};
};

bool morph_target_parameter(uint8_t engine_mask, uint32_t parameter);
bool prepare_morph_target(uint8_t engine_mask, uint32_t parameter, slate_parameter_value a, slate_parameter_value b,
                          MorphTarget& output);

struct ModulationEnvelopeMasks {
    uint32_t attack, decay, sustain, release;
};

struct ModulationProgram {
    EngineId engine_id{EngineId::unbound};
    const slate_engine_parameter_layout* layout{};
    uint8_t route_count{};
    uint8_t destination_count{};
    ModulationRoute routes[SLATE_MODULATION_ROUTE_COUNT]{};
    ModulationDestination destinations[modulation_destination_capacity]{};
    ModulationEnvelopeMasks envelope_masks[SLATE_ENVELOPE_ROLE_MOD1]{};
    uint32_t envelope_stage_mask{};
    uint32_t cutoff_mask{};
    uint32_t entry_mask{};
    uint32_t note_fed_mask{};
    uint8_t source_target_mask{};
    uint8_t source_targets[modulation_source_target_count]{};
    uint8_t morph_destination{modulation_no_destination};
    uint32_t morph_target_mask{};
    float morph_amount{};
    uint32_t morph_revision{};

    bool compatible_with(EngineId engine, const slate_engine_parameter_layout* schema) const {
        return engine != EngineId::unbound && schema != nullptr &&
            engine_id == engine && layout == schema &&
            route_count <= SLATE_MODULATION_ROUTE_COUNT &&
            destination_count <= modulation_destination_capacity &&
            ((route_count == 0) == (destination_count == 0));
    }
};

struct ModulationValues {
    uint8_t count;
    uint32_t present;
    /* Superset of parameter_signature() bits for present entries; rejects absent lookups. */
    uint32_t signature;
    float cutoff_delta{};
    uint16_t parameters[modulation_destination_capacity];
    float native_values[modulation_destination_capacity];

    void clear() {
        count = 0;
        present = 0;
        signature = 0;
        cutoff_delta = 0;
    }
    bool has(uint8_t index) const { return (present & (uint32_t{1} << index)) != 0; }
    static uint32_t parameter_signature(uint32_t parameter) {
        return uint32_t{1} << (parameter % std::numeric_limits<uint32_t>::digits);
    }
};

struct ModulationRuntime {
    ModulationSourceState sources{};
    ModulationValues values{};
    PreparedGain level{};
    bool has_level{};
    bool dirty{true};
    uint64_t program_generation{};
    bool reapply{};
    bool refresh_due{true};
};

/* Each timbre refreshes every modulation_refresh_blocks nominal blocks. The shared block
 * position assigns timbres alternate blocks so at most one complete refresh starts per block.
 * Sources that entered the active set restart at this block start, before any render split. */
constexpr uint32_t modulation_refresh_blocks = 2u;
inline void begin_modulation_block(ModulationRuntime& runtime, const ModulationSourceControls& controls,
                                   uint8_t timbre_index, uint32_t block_frame_start) {
    const uint32_t block = block_frame_start / SLATE_AUDIO_BLOCK_FRAMES;
    runtime.refresh_due = (block + timbre_index) % modulation_refresh_blocks == 0u;
    restart_entering_modulation_sources(runtime.sources, controls);
}

/* values must already be validated against layout. With delta, reuse was compiled from values that differ only in
 * delta and is not output; unchanged destinations come from it. Failure may leave output incomplete. */
bool compile_modulation_program(EngineId engine,
                                const slate_engine_parameter_layout* layout,
                                const slate_parameter_value* values,
                                ModulationProgram& output,
                                const ModulationProgram* reuse = nullptr,
                                const ParameterDelta* delta = nullptr,
                                const MorphSpan* morph = nullptr);
bool modulation_route_field(uint32_t parameter);
/* When delta holds no route field, or only the depth of a route that stays active, writes program, compiled from
 * values that differ from next only in delta, to output (which may be program) with the change applied.
 * Returns false otherwise, possibly after writing output; the caller then compiles next in full. */
/* With every route field of next equal to previous, writes program (compiled
 * from previous) to output with the bases of changed destinations recomputed from next.
 * Returns false otherwise; the caller then compiles. */
bool refresh_modulation_bases(const ModulationProgram& program, const slate_parameter_value* previous,
                              const slate_parameter_value* next, ModulationProgram& output,
                              const MorphSpan* morph = nullptr);
bool refresh_modulation_program(const ModulationProgram& program, const ParameterDelta& delta,
                                const slate_parameter_value* next, ModulationProgram& output);

uint32_t modulation_destination_mask(const ModulationProgram& program, const uint16_t* parameters,
                                     uint8_t count);
uint32_t modulation_route_sources(const ModulationProgram& program, uint32_t destination_mask);
bool evaluate_modulation(const ModulationProgram& program,
                         const float* source_values,
                         uint32_t destination_mask,
                         ModulationValues& output);

inline bool find_modulation_value(const ModulationValues& values, uint32_t parameter, float& output) {
    if ((values.signature & ModulationValues::parameter_signature(parameter)) == 0) return false;
#pragma GCC unroll 1
    for (uint32_t pending = values.present; pending != 0; pending &= pending - 1) {
        const uint32_t index = static_cast<uint32_t>(__builtin_ctz(pending));
        if (values.parameters[index] == parameter) {
            output = values.native_values[index];
            return true;
        }
    }
    return false;
}
inline float modulation_value(const ModulationValues& values, uint32_t parameter, float fallback) {
    float value = fallback;
    find_modulation_value(values, parameter, value);
    return value;
}

void initialize_modulation_runtime(ModulationRuntime& runtime, EngineId engine, uint8_t timbre_index);
void reset_modulation_envelopes(ModulationRuntime& runtime);
void apply_modulation_runtime_action(ModulationRuntime& runtime,
                                     const ModulationSourceControls& controls,
                                     EnvelopeActionKind action,
                                     const ModulationClockPoint& clock);
void advance_modulation_runtime(ModulationRuntime& runtime,
                                const ModulationSourceControls& controls,
                                const ModulationClockPoint& clock,
                                uint16_t frames);
bool update_modulation_runtime(ModulationRuntime& runtime,
                              const ModulationProgram& program,
                              const ModulationSourceControls& controls,
                              const ModulationClockPoint& clock,
                              const ModulationSourceInputs& inputs);

bool apply_modulation_action_parameters(ModulationRuntime& runtime,
                                        const ModulationProgram& program,
                                        const ModulationSourceControls& controls,
                                        const ModulationClockPoint& clock,
                                        const ModulationSourceInputs& inputs,
                                        EnvelopeActionKind action,
                                        uint32_t mask, ModulationValues& output);
/* Evaluates the AMP and FILTER stage parameters that an applied action consumes; a note entry
 * also evaluates the note-fed destinations. Trigger observes AMP and FILTER envelopes at zero. */
bool modulation_envelope_action_values(ModulationRuntime& runtime,
                                       const ModulationProgram& program,
                                       const ModulationSourceControls& controls,
                                       const ModulationClockPoint& clock,
                                       const ModulationSourceInputs& inputs,
                                       EnvelopeActionKind action,
                                       ModulationValues& output);
bool adopt_note_modulation(ModulationRuntime& runtime, const ModulationProgram& program,
                           const ModulationValues& values);
inline uint32_t note_modulation_outputs(const ModulationProgram& program, uint32_t captured) {
    return program.note_fed_mask & ~program.envelope_stage_mask & ~captured;
}
bool note_entry_action(EnvelopeActionKind action);
inline bool modulation_refresh_due(const ModulationRuntime& runtime, const EngineBlockContext& block) {
    return runtime.dirty || (block.frame_offset == 0 && runtime.refresh_due);
}
float modulation_runtime_level(const ModulationRuntime& runtime);
}
#endif
