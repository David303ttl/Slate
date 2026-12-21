/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "modulation_program.h"
#include <algorithm>
#include <cmath>

namespace slate {
namespace {
constexpr float modulation_zero = 0.0f;
constexpr float modulation_one = 1.0f;
constexpr float modulation_two = 2.0f;
constexpr float modulation_half = 0.5f;
constexpr float modulation_bipolar_minimum = -1.0f;
constexpr float modulation_bipolar_maximum = 1.0f;
constexpr float modulation_unavailable_level = -1.0f;

void apply_source_targets(ModulationRuntime& runtime, const ModulationProgram& program) {
    if ((program.source_target_mask | runtime.sources.source_target_mask) == 0) return;
    float values[modulation_source_target_count]{};
    for (uint32_t pending = program.source_target_mask; pending != 0; pending &= pending - 1) {
        const uint32_t target = static_cast<uint32_t>(__builtin_ctz(pending));
        values[target] = runtime.values.native_values[program.source_targets[target]];
    }
    set_modulation_source_targets(runtime.sources, program.source_target_mask, values);
}

bool prepare_modulation_level(ModulationRuntime& runtime) {
    float level = modulation_zero;
    const bool has_level = find_modulation_value(runtime.values, SLATE_PARAMETER_OUTPUT_TIMBRE_LEVEL, level);
    if (has_level && !prepare_output_gain(SLATE_PARAMETER_OUTPUT_TIMBRE_LEVEL, level, runtime.level))
        return false;
    runtime.has_level = has_level;
    return true;
}

struct AuthoredRoute {
    uint32_t source, destination;
    float depth;
    bool active() const {
        return source < SLATE_MODULATION_SOURCE_COUNT && destination < SLATE_MODULATION_DESTINATION_COUNT &&
            depth != modulation_zero;
    }
};

bool read_route(const slate_engine_parameter_layout* layout, const slate_parameter_value* values, uint8_t index,
                AuthoredRoute& route) {
    const uint16_t source = layout->local_indices[slate_modulation_route_source_parameters[index]];
    const uint16_t destination = layout->local_indices[slate_modulation_route_destination_parameters[index]];
    const uint16_t depth = layout->local_indices[slate_modulation_route_depth_parameters[index]];
    if (source >= layout->count || destination >= layout->count || depth >= layout->count) return false;
    route = {static_cast<uint32_t>(values[source].discrete), static_cast<uint32_t>(values[destination].discrete),
             values[depth].continuous};
    return route.source <= SLATE_MODULATION_SOURCE_COUNT && route.destination <= SLATE_MODULATION_DESTINATION_COUNT;
}

float composition_depth(const slate_parameter_descriptor& descriptor, float depth) {
    return depth >= modulation_zero ? depth * descriptor.depth_maximum : -depth * descriptor.depth_minimum;
}

/* A single depth edit preserves the compiled order only while its row stays active. */
bool refresh_route_depth(const ModulationProgram& program, uint8_t index,
                         const slate_parameter_value* next, ModulationProgram& output) {
    const auto* layout = program.layout;
    const uint16_t local = layout->local_indices[slate_modulation_route_depth_parameters[index]];
    if (local >= layout->count || next[local].continuous == modulation_zero) return false;
    for (uint8_t active = 0; active < program.route_count; ++active) {
        if (program.routes[active].authored_index != index) continue;
        if (&output != &program) output = program;
        auto& route = output.routes[active];
        route.depth = composition_depth(slate_parameters[output.destinations[route.destination].parameter],
                                        next[local].continuous);
        return true;
    }
    return false;
}

float bounded(float value, float minimum, float maximum) {
    return std::clamp(value, minimum, maximum);
}

const ModulationDestination* reusable_destination(const ModulationProgram& program, const ParameterDelta& delta,
                                                  uint32_t parameter) {
    for (uint8_t index = 0; index < program.destination_count; ++index)
        if (program.destinations[index].parameter == parameter)
            return delta.contains(parameter) ? nullptr : &program.destinations[index];
    return nullptr;
}

float destination_native(uint32_t parameter, const slate_parameter_value& value) {
    return slate_parameters[parameter].type == SLATE_PARAMETER_ENUM ?
        static_cast<float>(value.discrete) : value.continuous;
}

bool destination_base(const slate_engine_parameter_layout* layout, uint32_t parameter,
                      const slate_parameter_value* values, float& base) {
    if (slate_parameters[parameter].midi_scope == SLATE_PARAMETER_MIDI_SCOPE_PERFORMANCE) {
        base = modulation_zero;
        return true;
    }
    const uint16_t local = layout->local_indices[parameter];
    return local < layout->count &&
        slate_parameter_to_composition(parameter, destination_native(parameter, values[local]), &base) &&
        std::isfinite(base);
}

bool prepare_destination(const slate_engine_parameter_layout* layout, uint32_t parameter,
                         const slate_parameter_value* values, ModulationDestination& output) {
    const auto& descriptor = slate_parameters[parameter];
    float base = modulation_zero;
    if ((descriptor.type != SLATE_PARAMETER_CONTINUOUS && descriptor.type != SLATE_PARAMETER_ENUM) ||
        !descriptor.modulation_destination ||
        (descriptor.type == SLATE_PARAMETER_CONTINUOUS && descriptor.step != modulation_zero) ||
        descriptor.has_fixed_value || descriptor.modulation_kind == SLATE_MODULATION_DESTINATION_NONE ||
        !(descriptor.composition_maximum > descriptor.composition_minimum) ||
        !std::isfinite(descriptor.depth_minimum) || !std::isfinite(descriptor.depth_maximum) ||
        descriptor.depth_minimum > modulation_zero || descriptor.depth_maximum < modulation_zero ||
        !destination_base(layout, parameter, values, base)) return false;
    const bool performance = descriptor.midi_scope == SLATE_PARAMETER_MIDI_SCOPE_PERFORMANCE;
    uint8_t flags = 0;
    if (!performance && descriptor.step != modulation_zero) flags |= modulation_destination_stepped;
    if (parameter == SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF) flags |= modulation_destination_cutoff;
    output = {static_cast<uint16_t>(parameter), static_cast<uint8_t>(descriptor.modulation_kind), flags, base};
    return true;
}

struct DestinationRange {
    float composition_minimum, composition_maximum, native_minimum, native_maximum;
};

DestinationRange destination_range(uint16_t parameter) {
    const auto& descriptor = slate_parameters[parameter];
    if (descriptor.midi_scope == SLATE_PARAMETER_MIDI_SCOPE_PERFORMANCE)
        return {modulation_bipolar_minimum, modulation_bipolar_maximum,
                modulation_bipolar_minimum, modulation_bipolar_maximum};
    return {descriptor.composition_minimum, descriptor.composition_maximum,
            descriptor.minimum, descriptor.maximum};
}

bool cutoff_parameter(uint16_t parameter) {
    return parameter == SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF;
}

uint32_t modulation_destination_index(uint8_t engine_mask, uint32_t parameter) {
    for (uint32_t index = 0; index < SLATE_MODULATION_DESTINATION_COUNT; ++index)
        if (slate_modulation_destination_parameters[index] == parameter &&
            modulation_destination_available(engine_mask, static_cast<int32_t>(index))) return index;
    return SLATE_MODULATION_DESTINATION_COUNT;
}

float morph_weight(const ModulationProgram& program, const float* source_values) {
    float delta = modulation_zero;
    for (uint8_t index = 0; index < program.route_count; ++index) {
        const auto& route = program.routes[index];
        if (route.destination == program.morph_destination) delta += source_values[route.source] * route.depth;
    }
    const float amount = program.morph_amount;
    const float effective = bounded(amount + bounded(delta, modulation_bipolar_minimum, modulation_bipolar_maximum),
                                    modulation_zero, modulation_one);
    if (effective > amount) return (effective - amount) / (modulation_one - amount);
    if (effective < amount) return (effective - amount) / amount;
    return modulation_zero;
}

bool add_morph_targets(const slate_engine_parameter_layout* layout, const slate_parameter_value* values,
                       const MorphSpan& morph, ModulationProgram& output) {
    output.morph_revision = morph.revision;
    output.morph_amount = morph.amount;
    const bool entry = (output.entry_mask & (uint32_t{1} << output.morph_destination)) != 0;
    for (uint8_t index = 0; index < morph.count; ++index) {
        const auto& target = morph.targets[index];
        uint8_t destination = 0;
        while (destination < output.destination_count && output.destinations[destination].parameter != target.parameter)
            ++destination;
        if (destination == output.destination_count) {
            if (destination == modulation_destination_capacity) continue;
            if (!prepare_destination(layout, target.parameter, values, output.destinations[destination])) return false;
            ++output.destination_count;
        }
        output.destinations[destination].morph_a = target.a;
        output.destinations[destination].morph_b = target.b;
        const uint32_t bit = uint32_t{1} << destination;
        output.morph_target_mask |= bit;
        if (entry || target.entry_capture) output.entry_mask |= bit;
    }
    return true;
}
}

bool morph_target_parameter(uint8_t engine_mask, uint32_t parameter) {
    if (parameter >= SLATE_PARAMETER_COUNT || parameter == SLATE_PARAMETER_MORPH_AMOUNT) return false;
    const auto& descriptor = slate_parameters[parameter];
    if (descriptor.type != SLATE_PARAMETER_CONTINUOUS || descriptor.step != modulation_zero ||
        (descriptor.morph_kind != SLATE_PARAMETER_MORPH_NATIVE &&
         descriptor.morph_kind != SLATE_PARAMETER_MORPH_EDITOR_SCALE)) return false;
    for (const auto source_target : modulation_source_target_parameters)
        if (parameter == source_target) return false;
    return modulation_destination_index(engine_mask, parameter) != SLATE_MODULATION_DESTINATION_COUNT;
}

bool prepare_morph_target(uint8_t engine_mask, uint32_t parameter, slate_parameter_value a, slate_parameter_value b,
                          MorphTarget& output) {
    if (!morph_target_parameter(engine_mask, parameter)) return false;
    output.parameter = static_cast<uint16_t>(parameter);
    output.entry_capture = slate_modulation_destination_capture[modulation_destination_index(engine_mask, parameter)] !=
        SLATE_MODULATION_CAPTURE_NONE;
    return slate_parameter_to_composition(parameter, a.continuous, &output.a) && std::isfinite(output.a) &&
        slate_parameter_to_composition(parameter, b.continuous, &output.b) && std::isfinite(output.b);
}

bool modulation_route_field(uint32_t parameter) {
    for (uint8_t route = 0; route < SLATE_MODULATION_ROUTE_COUNT; ++route)
        if (parameter == slate_modulation_route_source_parameters[route] ||
            parameter == slate_modulation_route_destination_parameters[route] ||
            parameter == slate_modulation_route_depth_parameters[route]) return true;
    return false;
}

bool refresh_modulation_program(const ModulationProgram& program, const ParameterDelta& delta,
                                const slate_parameter_value* next, ModulationProgram& output) {
    const auto* layout = program.layout;
    if (layout == nullptr || layout->local_indices == nullptr || next == nullptr) return false;
    if (delta.count == 1)
        for (uint8_t index = 0; index < SLATE_MODULATION_ROUTE_COUNT; ++index)
            if (delta.parameters[0] == slate_modulation_route_depth_parameters[index])
                return refresh_route_depth(program, index, next, output);
    for (uint8_t index = 0; index < delta.count; ++index)
        if (modulation_route_field(delta.parameters[index])) return false;
    if (&output != &program) output = program;
    for (uint8_t destination = 0; destination < output.destination_count; ++destination) {
        auto& target = output.destinations[destination];
        if (delta.contains(target.parameter) &&
            !destination_base(layout, target.parameter, next, target.base_composition)) return false;
    }
    return true;
}

bool refresh_modulation_bases(const ModulationProgram& program, const slate_parameter_value* previous,
                              const slate_parameter_value* next, ModulationProgram& output,
                              const MorphSpan* morph) {
    const auto* layout = program.layout;
    if (layout == nullptr || layout->local_indices == nullptr || previous == nullptr || next == nullptr)
        return false;
    const bool morph_active = morph != nullptr && morph->engine == program.engine_id;
    if (program.morph_destination != modulation_no_destination &&
        (morph_active ? morph->revision : 0u) != program.morph_revision) return false;
    const auto changed = [&](uint32_t parameter) {
        const uint16_t local = layout->local_indices[parameter];
        return local < layout->count && previous[local].discrete != next[local].discrete;
    };
    for (uint8_t route = 0; route < SLATE_MODULATION_ROUTE_COUNT; ++route)
        if (changed(slate_modulation_route_source_parameters[route]) ||
            changed(slate_modulation_route_destination_parameters[route]) ||
            changed(slate_modulation_route_depth_parameters[route])) return false;
    if (&output != &program) output = program;
    for (uint8_t destination = 0; destination < output.destination_count; ++destination) {
        auto& target = output.destinations[destination];
        if (changed(target.parameter) &&
            !destination_base(layout, target.parameter, next, target.base_composition)) return false;
    }
    if (morph_active) output.morph_amount = morph->amount;
    return true;
}

bool compile_modulation_program(EngineId engine,
                                const slate_engine_parameter_layout* layout,
                                const slate_parameter_value* values,
                                ModulationProgram& output,
                                const ModulationProgram* reuse, const ParameterDelta* delta,
                                const MorphSpan* morph) {
    if (values == nullptr || layout != generated_parameter_layout_for_engine(engine) ||
        layout == nullptr || layout->local_indices == nullptr || layout->parameters == nullptr ||
        SLATE_PARAMETER_COUNT > UINT16_MAX ||
        SLATE_MODULATION_DESTINATION_COUNT == 0) return false;

    output = {};
    output.engine_id = engine;
    output.layout = layout;
    for (uint8_t index = 0; index < SLATE_MODULATION_ROUTE_COUNT; ++index) {
        AuthoredRoute route{};
        if (!read_route(layout, values, index, route)) return false;
        if (!route.active()) continue;
        const uint32_t target = slate_modulation_destination_parameters[route.destination];
        if (target >= SLATE_PARAMETER_COUNT) return false;
        const auto* known = reuse == nullptr || delta == nullptr ? nullptr :
            reusable_destination(*reuse, *delta, target);
        const bool unchanged = known != nullptr &&
            !delta->contains(slate_modulation_route_source_parameters[index]) &&
            !delta->contains(slate_modulation_route_destination_parameters[index]) &&
            !delta->contains(slate_modulation_route_depth_parameters[index]);
        if (!unchanged && !modulation_route_pair_available(layout->engine_mask, static_cast<int32_t>(route.source),
                                                           static_cast<int32_t>(route.destination))) return false;

        uint8_t destination = 0;
        while (destination < output.destination_count && output.destinations[destination].parameter != target)
            ++destination;
        if (destination == output.destination_count) {
            if (known != nullptr) output.destinations[destination] = *known;
            else if (!prepare_destination(layout, target, values, output.destinations[destination])) return false;
            ++output.destination_count;
        }
        if (target == SLATE_PARAMETER_MORPH_AMOUNT) output.morph_destination = destination;
        if (slate_modulation_destination_capture[route.destination] != SLATE_MODULATION_CAPTURE_NONE)
            output.entry_mask |= uint32_t{1} << destination;
        const bool bipolar_scan =
            slate_modulation_sources[route.source].domain == SLATE_MODULATION_SOURCE_DOMAIN_BIPOLAR &&
            output.destinations[destination].kind == SLATE_MODULATION_DESTINATION_WAVETABLE_SCAN;
        output.routes[output.route_count++] = {
            static_cast<uint8_t>(route.source), destination, composition_depth(slate_parameters[target], route.depth),
            bipolar_scan, index};
    }
    if (output.morph_destination != modulation_no_destination && morph != nullptr && morph->engine == engine &&
        !add_morph_targets(layout, values, *morph, output)) return false;

    constexpr uint32_t note_sources = (uint32_t{1} << SLATE_MODULATION_SOURCE_VELOCITY) |
        (uint32_t{1} << SLATE_MODULATION_SOURCE_KEY_TRACKING) |
        (uint32_t{1} << SLATE_MODULATION_SOURCE_NOTE_RANDOM);
    for (uint8_t index = 0; index < output.route_count; ++index)
        if ((note_sources & (uint32_t{1} << output.routes[index].source)) != 0)
            output.note_fed_mask |= uint32_t{1} << output.routes[index].destination;
    if (output.morph_target_mask != 0 &&
        (output.note_fed_mask & (uint32_t{1} << output.morph_destination)) != 0)
        output.note_fed_mask |= output.morph_target_mask;
    constexpr auto amp_env = modulation_envelope_parameters(SLATE_ENVELOPE_ROLE_AMP);
    constexpr auto filter_env = modulation_envelope_parameters(SLATE_ENVELOPE_ROLE_FILTER);
    auto& amp_masks = output.envelope_masks[SLATE_ENVELOPE_ROLE_AMP];
    auto& filter_masks = output.envelope_masks[SLATE_ENVELOPE_ROLE_FILTER];
    for (uint8_t index = 0; index < output.destination_count; ++index) {
        const uint16_t parameter = output.destinations[index].parameter;
        const uint32_t bit = uint32_t{1} << index;
        if (parameter == amp_env.attack) amp_masks.attack |= bit;
        else if (parameter == amp_env.decay) amp_masks.decay |= bit;
        else if (parameter == amp_env.sustain) amp_masks.sustain |= bit;
        else if (parameter == amp_env.release) amp_masks.release |= bit;
        else if (parameter == filter_env.attack) filter_masks.attack |= bit;
        else if (parameter == filter_env.decay) filter_masks.decay |= bit;
        else if (parameter == filter_env.sustain) filter_masks.sustain |= bit;
        else if (parameter == filter_env.release) filter_masks.release |= bit;
        else if (cutoff_parameter(parameter)) output.cutoff_mask |= bit;
        else {
            for (uint8_t target = 0; target < modulation_source_target_count; ++target)
                if (parameter == modulation_source_target_parameters[target]) {
                    output.source_target_mask |= static_cast<uint8_t>(1u << target);
                    output.source_targets[target] = index;
                    break;
                }
        }
    }
    output.envelope_stage_mask = amp_masks.attack | amp_masks.decay | amp_masks.sustain | amp_masks.release |
        filter_masks.attack | filter_masks.decay | filter_masks.sustain | filter_masks.release;
    return true;
}

uint32_t modulation_destination_mask(const ModulationProgram& program, const uint16_t* parameters,
                                     uint8_t count) {
    uint32_t mask = 0;
    if (parameters == nullptr) return mask;
    for (uint8_t index = 0; index < program.destination_count; ++index)
        for (uint8_t parameter = 0; parameter < count; ++parameter)
            if (program.destinations[index].parameter == parameters[parameter])
                mask |= uint32_t{1} << index;
    return mask;
}

uint32_t modulation_route_sources(const ModulationProgram& program, uint32_t destination_mask) {
    if ((destination_mask & program.morph_target_mask) != 0)
        destination_mask |= uint32_t{1} << program.morph_destination;
    uint32_t sources = 0;
    for (uint8_t index = 0; index < program.route_count; ++index)
        if ((destination_mask & (uint32_t{1} << program.routes[index].destination)) != 0)
            sources |= uint32_t{1} << program.routes[index].source;
    return sources;
}

bool evaluate_modulation(const ModulationProgram& program,
                         const float* source_values,
                         uint32_t destination_mask,
                         ModulationValues& output) {
    if (program.layout == nullptr ||
        program.route_count > SLATE_MODULATION_ROUTE_COUNT ||
        program.destination_count > modulation_destination_capacity) return false;
    destination_mask &= program.destination_count == 0 ? 0u :
        all_modulation_destinations_mask >> (modulation_destination_mask_width - program.destination_count);
    if (destination_mask == 0) return true;
    if (source_values == nullptr) return false;
    output.count = program.destination_count;

    struct Accumulator { float base, scan_weighted, scan_depth; };
    Accumulator accumulators[modulation_destination_capacity];
    const float weight = (destination_mask & program.morph_target_mask) != 0 ?
        morph_weight(program, source_values) : modulation_zero;
    if (weight != modulation_zero) {
        const float abs_weight = std::fabs(weight);
        const bool toward_b = weight > modulation_zero;
        for (uint32_t pending = destination_mask; pending != 0; pending &= pending - 1) {
            const uint32_t index = static_cast<uint32_t>(__builtin_ctz(pending));
            const auto& destination = program.destinations[index];
            float base = destination.base_composition;
            if ((program.morph_target_mask & (uint32_t{1} << index)) != 0)
                base += abs_weight * ((toward_b ? destination.morph_b : destination.morph_a) - base);
            accumulators[index] = {base, modulation_zero, modulation_zero};
        }
    } else {
        for (uint32_t pending = destination_mask; pending != 0; pending &= pending - 1) {
            const uint32_t index = static_cast<uint32_t>(__builtin_ctz(pending));
            accumulators[index] = {program.destinations[index].base_composition, modulation_zero, modulation_zero};
        }
    }

    for (uint8_t route_index = 0; route_index < program.route_count; ++route_index) {
        const auto& route = program.routes[route_index];
        if ((destination_mask & (uint32_t{1} << route.destination)) == 0) continue;
        auto& accumulator = accumulators[route.destination];
        const float contribution = source_values[route.source] * route.depth;
        if (route.bipolar_scan) {
            accumulator.scan_weighted += contribution;
            accumulator.scan_depth += std::fabs(route.depth);
        } else {
            accumulator.base += contribution;
        }
    }

    for (uint32_t pending = destination_mask; pending != 0; pending &= pending - 1) {
        const uint32_t index = static_cast<uint32_t>(__builtin_ctz(pending));
        const auto& destination = program.destinations[index];
        const auto& accumulator = accumulators[index];
        const auto range = destination_range(destination.parameter);
        const float minimum = range.composition_minimum;
        const float maximum = range.composition_maximum;
        float composition = bounded(accumulator.base, minimum, maximum);
        if (destination.kind == SLATE_MODULATION_DESTINATION_WAVETABLE_SCAN &&
            accumulator.scan_depth > modulation_zero) {
            const float low = bounded(composition - accumulator.scan_depth, minimum, maximum);
            const float high = bounded(composition + accumulator.scan_depth, minimum, maximum);
            const float mix = bounded(accumulator.scan_weighted / accumulator.scan_depth,
                modulation_bipolar_minimum, modulation_bipolar_maximum);
            composition = low + (mix + modulation_one) * modulation_half * (high - low);
        } else if ((destination.flags & modulation_destination_cutoff) != 0 &&
                   destination.kind == SLATE_MODULATION_DESTINATION_ADDITIVE) {
            output.cutoff_delta = accumulator.base - destination.base_composition;
        }
        if (!std::isfinite(composition)) return false;
        float native;
        if ((destination.flags & modulation_destination_stepped) != 0) {
            if (!slate_parameter_from_composition(destination.parameter, composition, &native)) return false;
        } else if (composition <= minimum) {
            native = range.native_minimum;
        } else if (composition >= maximum) {
            native = range.native_maximum;
        } else {
            const float delta = composition - minimum;
            const float span = maximum - minimum;
            const float normalized = span == modulation_one ? delta :
                span == modulation_two ? delta * modulation_half : delta / span;
            native = bounded(range.native_minimum + normalized * (range.native_maximum - range.native_minimum),
                range.native_minimum, range.native_maximum);
        }
        output.parameters[index] = destination.parameter;
        output.native_values[index] = native;
        output.signature |= ModulationValues::parameter_signature(destination.parameter);
    }
    output.present |= destination_mask;
    return true;
}

void initialize_modulation_runtime(ModulationRuntime& runtime, EngineId engine, uint8_t timbre_index) {
    runtime = {};
    constexpr uint32_t timbre_seed_stride = 8;
    static_assert(engine_count <= timbre_seed_stride, "distinct engine streams");
    initialize_modulation_sources(runtime.sources,
        timbre_seed_stride * timbre_index + static_cast<uint32_t>(engine) + 1u);
}

void reset_modulation_envelopes(ModulationRuntime& runtime) {
    for (auto& envelope : runtime.sources.envelopes) envelope = {};
}

void apply_modulation_runtime_action(ModulationRuntime& runtime,
                                     const ModulationSourceControls& controls,
                                     EnvelopeActionKind action,
                                     const ModulationClockPoint& clock) {
    slate::apply_modulation_action(runtime.sources, controls, action, clock);
}

void advance_modulation_runtime(ModulationRuntime& runtime,
                                const ModulationSourceControls& controls,
                                const ModulationClockPoint& clock,
                                uint16_t frames) {
    advance_modulation_sources(runtime.sources, controls, clock, frames);
}

bool update_modulation_runtime(ModulationRuntime& runtime,
                              const ModulationProgram& program,
                              const ModulationSourceControls& controls,
                              const ModulationClockPoint& clock,
                              const ModulationSourceInputs& inputs) {
    if (!program.compatible_with(program.engine_id, program.layout)) return false;
    if (program.route_count == 0) {
        runtime.values = {};
        set_modulation_source_targets(runtime.sources, 0, nullptr);
        runtime.has_level = false;
        runtime.dirty = false;
        return true;
    }
    float sources[SLATE_MODULATION_SOURCE_COUNT];
    modulation_source_values(runtime.sources, controls, clock, inputs, sources,
                             modulation_route_sources(program, all_modulation_destinations_mask));
    runtime.values.present = 0;
    runtime.values.signature = 0;
    runtime.values.cutoff_delta = modulation_zero;
    if (!evaluate_modulation(program, sources, all_modulation_destinations_mask, runtime.values) ||
        !prepare_modulation_level(runtime)) return false;
    apply_source_targets(runtime, program);
    runtime.dirty = false;
    return true;
}

bool note_entry_action(EnvelopeActionKind action) {
    return action == EnvelopeActionKind::trigger || action == EnvelopeActionKind::legato ||
        action == EnvelopeActionKind::connected_note || action == EnvelopeActionKind::slide;
}

bool adopt_note_modulation(ModulationRuntime& runtime, const ModulationProgram& program,
                           const ModulationValues& values) {
    const uint32_t mask = values.present;
    if (mask == 0) return true;
    auto& effective = runtime.values;
    effective.count = program.destination_count;
    bool level_updated = false;
    for (uint32_t remaining = mask; remaining != 0; remaining &= remaining - 1) {
        const uint32_t index = static_cast<uint32_t>(__builtin_ctz(remaining));
        const uint16_t parameter = values.parameters[index];
        effective.parameters[index] = parameter;
        effective.native_values[index] = values.native_values[index];
        effective.signature |= ModulationValues::parameter_signature(parameter);
        if (parameter == SLATE_PARAMETER_OUTPUT_TIMBRE_LEVEL) level_updated = true;
    }
    effective.present |= mask;
    if ((mask & program.cutoff_mask) != 0) effective.cutoff_delta = values.cutoff_delta;
    return !level_updated || prepare_modulation_level(runtime);
}

bool apply_modulation_action_parameters(ModulationRuntime& runtime,
                                        const ModulationProgram& program,
                                        const ModulationSourceControls& controls,
                                        const ModulationClockPoint& clock,
                                        const ModulationSourceInputs& inputs,
                                        EnvelopeActionKind action,
                                        uint32_t mask, ModulationValues& output) {
    if (!program.compatible_with(program.engine_id, program.layout)) return false;
    apply_modulation_action(runtime.sources, controls, action, clock);
    output.clear();
    if (mask == 0) return true;
    float observed[SLATE_MODULATION_SOURCE_COUNT];
    modulation_source_values(runtime.sources, controls, clock, inputs, observed,
                             modulation_route_sources(program, mask));
    return evaluate_modulation(program, observed, mask, output);
}

bool modulation_envelope_action_values(ModulationRuntime& runtime,
                                       const ModulationProgram& program,
                                       const ModulationSourceControls& controls,
                                       const ModulationClockPoint& clock,
                                       const ModulationSourceInputs& inputs,
                                       EnvelopeActionKind action,
                                       ModulationValues& output) {
    if (!program.compatible_with(program.engine_id, program.layout)) return false;
    output.clear();
    uint32_t mask = 0;
    for (const auto& masks : program.envelope_masks) {
        mask |= masks.sustain;
        if (action == EnvelopeActionKind::trigger) mask |= masks.attack | masks.decay;
        else if (action == EnvelopeActionKind::release) mask |= masks.release;
    }
    if (note_entry_action(action)) mask |= program.note_fed_mask;
    if (mask == 0) return true;
    auto observed_inputs = inputs;
    if (action == EnvelopeActionKind::trigger) {
        observed_inputs.amp_envelope = modulation_zero;
        observed_inputs.filter_envelope = modulation_zero;
    }
    float observed[SLATE_MODULATION_SOURCE_COUNT];
    modulation_source_values(runtime.sources, controls, clock, observed_inputs, observed,
                             modulation_route_sources(program, mask));
    return evaluate_modulation(program, observed, mask, output);
}

float modulation_runtime_level(const ModulationRuntime& runtime) {
    return runtime.has_level ? runtime.level.amplitude : modulation_unavailable_level;
}
}
