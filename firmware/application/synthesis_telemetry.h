/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_SYNTHESIS_TELEMETRY_H
#define SLATE_SYNTHESIS_TELEMETRY_H

#include "status.h"

namespace slate {
/* State packs engine, members, held count, resolved key and raw key.
 * Events pack saturated rejection/loss counts and the low control-generation byte. */
constexpr uint32_t telemetry_engine_shift = 0;
constexpr uint32_t telemetry_member_shift = 8;
constexpr uint32_t telemetry_held_shift = 12;
constexpr uint32_t telemetry_selected_shift = 17;
constexpr uint32_t telemetry_raw_key_shift = 25;
constexpr uint32_t telemetry_rejection_shift = 0;
constexpr uint32_t telemetry_input_loss_shift = 16;
constexpr uint32_t telemetry_control_shift = 24;
constexpr uint32_t telemetry_engine_bits = 8;
constexpr uint32_t telemetry_member_bits = 4;
constexpr uint32_t telemetry_held_bits = 5;
constexpr uint32_t telemetry_key_bits = 8;
constexpr uint32_t telemetry_raw_key_bits = 7;
constexpr uint32_t telemetry_rejection_bits = 16;
constexpr uint32_t telemetry_input_loss_bits = 8;
constexpr uint32_t telemetry_control_bits = 8;
constexpr uint32_t telemetry_rejection_pair_upper_shift = 16;
constexpr uint32_t telemetry_no_selected_key = (1u << telemetry_key_bits) - 1u;

constexpr uint32_t telemetry_mask(uint32_t bits) { return (1u << bits) - 1u; }
constexpr uint32_t telemetry_bounded(uint32_t value, uint32_t bits) {
    return value < telemetry_mask(bits) ? value : telemetry_mask(bits);
}
inline void pack_synthesis_telemetry(TimbreRuntimeStatus& status, uint32_t selected_raw_key) {
    status.state_word =
        (telemetry_bounded(status.engine, telemetry_engine_bits) << telemetry_engine_shift) |
        (telemetry_bounded(status.members, telemetry_member_bits) << telemetry_member_shift) |
        (telemetry_bounded(status.held, telemetry_held_bits) << telemetry_held_shift) |
        (telemetry_bounded(status.selected_key, telemetry_key_bits) << telemetry_selected_shift) |
        (telemetry_bounded(selected_raw_key, telemetry_raw_key_bits) << telemetry_raw_key_shift);
    status.event_word =
        (telemetry_bounded(status.rejections, telemetry_rejection_bits) << telemetry_rejection_shift) |
        (telemetry_bounded(status.input_loss, telemetry_input_loss_bits) << telemetry_input_loss_shift) |
        ((status.control_generation & telemetry_mask(telemetry_control_bits)) << telemetry_control_shift);
}
inline void pack_synthesis_rejections(RuntimeStatus& status) {
    status.rejection_pair =
        telemetry_bounded(status.timbre_a.rejections, telemetry_rejection_bits) |
        (telemetry_bounded(status.timbre_b.rejections, telemetry_rejection_bits) <<
         telemetry_rejection_pair_upper_shift);
}
}

#endif
