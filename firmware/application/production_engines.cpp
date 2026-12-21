/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "production_engines.h"
#include "binary32_integer.h"
#include <cstring>

namespace {
static_assert(slate::engine_count == slate::ProductionEngineSet::count,
              "Every executable engine needs generated metadata");

bool continuous(const slate_engine_parameter_layout& layout, uint16_t index) {
    constexpr uint16_t word_bits = 32;
    return (layout.continuous_words[index / word_bits] >> (index % word_bits)) & 1u;
}
}

const slate::EngineRegistryEntry* slate::compiled_engine(EngineId id) { return ProductionEngineSet::find(id); }
size_t slate::compiled_engine_count() { return ProductionEngineSet::count; }

slate::EngineId slate::selected_engine(uint32_t choice) {
    return choice < engine_count ? static_cast<EngineId>(choice) : EngineId::unbound;
}

int32_t slate::engine_choice(EngineId engine) {
    return valid_engine_id(engine) ? static_cast<int32_t>(engine) : -1;
}

bool slate::generated_defaults(const EngineRegistryEntry& engine, slate_parameter_value* values,
                               const slate_parameter_value* compare) {
    const auto& layout = *engine.parameter_layout;
    if (compare != nullptr)
        for (uint16_t index = 0; index < layout.count; ++index) {
            const uint32_t initial = layout.default_bits[index];
            if (static_cast<uint32_t>(compare[index].discrete) != initial &&
                !(continuous(layout, index) && binary32_from_word(initial) == compare[index].continuous)) return false;
        }
    if (values != nullptr) std::memcpy(values, layout.default_bits, layout.count * sizeof(*values));
    return true;
}

bool slate::generated_default(const EngineRegistryEntry& engine, uint16_t index, slate_parameter_value& value) {
    if (index >= engine.parameter_layout->count) return false;
    value.discrete = static_cast<int32_t>(engine.parameter_layout->default_bits[index]);
    return true;
}
