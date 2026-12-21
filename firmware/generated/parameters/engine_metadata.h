/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
// Generated from definitions/parameters; do not edit.
#ifndef SLATE_GENERATED_ENGINE_METADATA_H
#define SLATE_GENERATED_ENGINE_METADATA_H

#include "parameters.h"
#include <cstdint>

namespace slate {

/* Engine identity: the position in `engines`. It is the engine selector choice, parameter layout index, mask bit
 * position and the engine reported by live status and program catalog replies. */
enum class EngineId : uint8_t {
    subtractive = 0u,
    acid = 1u,
    wavetable = 2u,
    fm = 3u,
    kick = 4u,
    unbound = UINT8_MAX
};

inline constexpr uint8_t engine_count = SLATE_ENGINE_PARAMETER_ENGINE_COUNT;
inline constexpr EngineId default_engine = EngineId::subtractive;

struct EngineMetadata {
    EngineId id;
    const char* name;
    uint8_t layout_index;
    uint8_t mask;
    uint8_t default_context;
    bool single_instance;
};

inline constexpr EngineMetadata engine_metadata[engine_count] = {
    {EngineId::subtractive, "sub", static_cast<uint8_t>(SLATE_ENGINE_PARAMETER_ENGINE_SUB), static_cast<uint8_t>(SLATE_PARAMETER_ENGINE_SUB), static_cast<uint8_t>(SLATE_CONTEXT_SUB_NEUTRAL), false},
    {EngineId::acid, "acid", static_cast<uint8_t>(SLATE_ENGINE_PARAMETER_ENGINE_ACID), static_cast<uint8_t>(SLATE_PARAMETER_ENGINE_ACID), static_cast<uint8_t>(SLATE_CONTEXT_ACID_INITIAL), false},
    {EngineId::wavetable, "wavetable", static_cast<uint8_t>(SLATE_ENGINE_PARAMETER_ENGINE_WAVETABLE), static_cast<uint8_t>(SLATE_PARAMETER_ENGINE_WAVETABLE), static_cast<uint8_t>(SLATE_CONTEXT_WAVETABLE_NEUTRAL), true},
    {EngineId::fm, "fm", static_cast<uint8_t>(SLATE_ENGINE_PARAMETER_ENGINE_FM), static_cast<uint8_t>(SLATE_PARAMETER_ENGINE_FM), static_cast<uint8_t>(SLATE_CONTEXT_FM_NEUTRAL), true},
    {EngineId::kick, "kick", static_cast<uint8_t>(SLATE_ENGINE_PARAMETER_ENGINE_KICK), static_cast<uint8_t>(SLATE_PARAMETER_ENGINE_KICK), static_cast<uint8_t>(SLATE_CONTEXT_KICK_NEUTRAL), false},
};

constexpr bool valid_engine_id(EngineId id) {
    return static_cast<uint8_t>(id) < engine_count;
}

constexpr const EngineMetadata* engine_metadata_for(EngineId id) {
    return valid_engine_id(id) ? &engine_metadata[static_cast<uint8_t>(id)] : nullptr;
}

constexpr bool engine_name_equals(const char* left, const char* right) {
    while (*left != '\0' && *left == *right) {
        ++left;
        ++right;
    }
    return *left == *right;
}

constexpr const EngineMetadata* engine_metadata_for_name(const char* name) {
    if (name == nullptr) return nullptr;
    for (const auto& entry : engine_metadata)
        if (engine_name_equals(entry.name, name)) return &entry;
    return nullptr;
}

constexpr const slate_engine_parameter_layout* generated_parameter_layout_for_engine(EngineId id) {
    const auto* entry = engine_metadata_for(id);
    return entry == nullptr ? nullptr : &slate_engine_parameter_layouts[entry->layout_index];
}

}
#endif
