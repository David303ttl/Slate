/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_INSTRUMENT_LIMITS_H
#define SLATE_INSTRUMENT_LIMITS_H
#include <stdint.h>
namespace slate {
constexpr uint8_t voice_allocation_timbre_count = 2;
constexpr uint8_t timbre_bit(uint8_t timbre) { return static_cast<uint8_t>(UINT8_C(1) << timbre); }
constexpr uint8_t all_timbres_mask = (UINT8_C(1) << voice_allocation_timbre_count) - 1;
// Room for Note On, Note Off and one controller update per port/timbre pairing.
constexpr uint32_t maximum_block_due_event_records = 12;
}
#endif
