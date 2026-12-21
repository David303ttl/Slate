/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_MODULATION_ROUTES_H
#define SLATE_MODULATION_ROUTES_H

#include <cstdint>
#include "fm_algorithms.h"

namespace slate {
bool modulation_source_available(uint8_t engine_mask, int32_t source);
bool modulation_destination_available(uint8_t engine_mask, int32_t destination);
bool modulation_route_pair_available(uint8_t engine_mask, int32_t source, int32_t destination);

inline const FmAlgorithm* fm_algorithm_choice(int32_t choice) {
    return choice < 0 || choice >= fm_algorithm_count ? nullptr : &fm_algorithms[choice];
}
bool is_fm_route_parameter(uint16_t parameter);
bool algorithm_uses_fm_route(const FmAlgorithm* algorithm, uint16_t parameter);

bool modulation_destination_available_for_algorithm(uint8_t engine_mask, int32_t destination,
                                                    const FmAlgorithm* algorithm);
bool modulation_route_available_for_algorithm(uint8_t engine_mask, int32_t source, int32_t destination,
                                              const FmAlgorithm* algorithm);

/* Source choices a route selector offers beside the row's destination. An unavailable stored
 * destination does not restrict them, so the route can be repaired. */
bool modulation_source_offered(uint8_t engine_mask, int32_t source, int32_t destination,
                               const FmAlgorithm* algorithm);
bool modulation_destination_offered(uint8_t engine_mask, int32_t source, int32_t destination,
                                    const FmAlgorithm* algorithm);
}
#endif
