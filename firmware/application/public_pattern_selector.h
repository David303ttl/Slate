/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_PUBLIC_PATTERN_SELECTOR_H
#define SLATE_PUBLIC_PATTERN_SELECTOR_H

#include "preset_lifecycle.h"
#include "public_sysex_format.h"

namespace slate {
struct PatternSelector {
    preset::Kind kind;
    uint8_t timbre, slot;
};

inline public_sysex::Status read_pattern_selector(const uint8_t* wire, PatternSelector& selector) {
    const auto kind = static_cast<preset::Kind>(wire[public_sysex::pattern_identity_kind_offset]);
    if (!preset::pattern_kind(kind)) return public_sysex::Status::invalid;
    const auto timbre = wire[public_sysex::pattern_identity_timbre_offset];
    const auto slot_wire = wire[public_sysex::pattern_identity_slot_offset];
    if (timbre >= timbre_count || slot_wire == 0 || slot_wire > PresetLifecycle::pattern_resident_count(kind))
        return public_sysex::Status::invalid;
    selector = {kind, timbre, static_cast<uint8_t>(slot_wire - 1u)};
    return public_sysex::Status::ok;
}
}  // namespace slate

#endif
