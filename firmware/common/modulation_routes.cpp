/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "modulation_routes.h"
#include "parameters.h"

namespace slate {
namespace {
bool envelope_source(uint8_t source) {
    return source == SLATE_MODULATION_SOURCE_MOD_ENV_1 ||
           source == SLATE_MODULATION_SOURCE_MOD_ENV_2 ||
           source == SLATE_MODULATION_SOURCE_AMP_ENV ||
           source == SLATE_MODULATION_SOURCE_FILTER_ENV;
}
}

bool modulation_source_available(uint8_t engine_mask, int32_t source) {
    if (source < 0 || static_cast<uint32_t>(source) > SLATE_MODULATION_SOURCE_COUNT) return false;
    return static_cast<uint32_t>(source) == SLATE_MODULATION_SOURCE_COUNT ||
        (slate_modulation_sources[source].engine_mask & engine_mask) != 0;
}

bool modulation_destination_available(uint8_t engine_mask, int32_t destination) {
    if (destination < 0 || static_cast<uint32_t>(destination) >= SLATE_MODULATION_DESTINATION_COUNT)
        return false;
    const uint32_t parameter = slate_modulation_destination_parameters[
        static_cast<uint32_t>(destination)];
    if (parameter >= SLATE_PARAMETER_COUNT) return false;
    const auto& descriptor = slate_parameters[parameter];
    if (!descriptor.modulation_destination ||
        descriptor.modulation_kind == SLATE_MODULATION_DESTINATION_NONE) return false;
    return descriptor.midi_scope == SLATE_PARAMETER_MIDI_SCOPE_PERFORMANCE ||
        (descriptor.engine_mask & engine_mask) != 0;
}

bool modulation_route_pair_available(uint8_t engine_mask, int32_t source, int32_t destination) {
    if (source < 0 || destination < 0) return false;
    if (static_cast<uint32_t>(source) > SLATE_MODULATION_SOURCE_COUNT ||
        static_cast<uint32_t>(destination) > SLATE_MODULATION_DESTINATION_COUNT) return false;
    if (static_cast<uint32_t>(source) == SLATE_MODULATION_SOURCE_COUNT ||
        static_cast<uint32_t>(destination) == SLATE_MODULATION_DESTINATION_COUNT) return true;
    if (!modulation_source_available(engine_mask, source) ||
        !modulation_destination_available(engine_mask, destination)) return false;
    return !envelope_source(static_cast<uint8_t>(source)) ||
        (!slate_modulation_destination_is_envelope[static_cast<uint32_t>(destination)] &&
         slate_modulation_destination_capture[static_cast<uint32_t>(destination)] < SLATE_MODULATION_CAPTURE_HIT);
}

bool is_fm_route_parameter(uint16_t parameter) {
    return fm_route_field(parameter) != nullptr;
}

bool algorithm_uses_fm_route(const FmAlgorithm* algorithm, uint16_t parameter) {
    const auto* field = fm_route_field(parameter);
    if (!algorithm || !field) return false;
    const auto destinations = algorithm->destinations[field->source] | algorithm->delayed[field->source];
    return (destinations & (1u << field->destination)) != 0;
}

bool modulation_destination_available_for_algorithm(uint8_t engine_mask, int32_t destination,
                                                    const FmAlgorithm* algorithm) {
    if (!modulation_destination_available(engine_mask, destination)) return false;
    if (engine_mask != SLATE_PARAMETER_ENGINE_FM) return true;
    const uint16_t parameter = slate_modulation_destination_parameters[static_cast<uint32_t>(destination)];
    return !is_fm_route_parameter(parameter) || algorithm_uses_fm_route(algorithm, parameter);
}

bool modulation_route_available_for_algorithm(uint8_t engine_mask, int32_t source, int32_t destination,
                                              const FmAlgorithm* algorithm) {
    return modulation_route_pair_available(engine_mask, source, destination) &&
        (engine_mask != SLATE_PARAMETER_ENGINE_FM ||
         static_cast<uint32_t>(destination) == SLATE_MODULATION_DESTINATION_COUNT ||
         modulation_destination_available_for_algorithm(engine_mask, destination, algorithm));
}

bool modulation_source_offered(uint8_t engine_mask, int32_t source, int32_t destination,
                               const FmAlgorithm* algorithm) {
    return modulation_source_available(engine_mask, source) &&
        (static_cast<uint32_t>(destination) == SLATE_MODULATION_DESTINATION_COUNT ||
         !modulation_destination_available_for_algorithm(engine_mask, destination, algorithm) ||
         modulation_route_available_for_algorithm(engine_mask, source, destination, algorithm));
}

bool modulation_destination_offered(uint8_t engine_mask, int32_t source, int32_t destination,
                                    const FmAlgorithm* algorithm) {
    return static_cast<uint32_t>(destination) == SLATE_MODULATION_DESTINATION_COUNT ||
        (modulation_destination_available_for_algorithm(engine_mask, destination, algorithm) &&
         (static_cast<uint32_t>(source) == SLATE_MODULATION_SOURCE_COUNT ||
          modulation_route_available_for_algorithm(engine_mask, source, destination, algorithm)));
}
}
