/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_ENGINE_BANKS_H
#define SLATE_ENGINE_BANKS_H

#include <cstdint>
#include "control_preparation.h"
#include "engine_controls.h"
#include "parameter_controls.h"
#include "wavetable_set.h"

namespace slate {
constexpr int8_t no_engine_bank = -1;

struct EngineBankFields {
    uint8_t count;
    bool required;
    uint16_t parameters[maximum_engine_banks];
    uint16_t frame_parameters[maximum_engine_banks];
    uint16_t values[maximum_engine_banks];
    uint16_t frames[maximum_engine_banks];
    uint16_t selectors[maximum_engine_banks];
    int32_t selector_choice;
    WavetableBank* (*prepared)(PreparedSoundControls&, uint8_t slot);
};
constexpr uint16_t no_bank_selector = UINT16_MAX;
constexpr int32_t no_selector_choice = 0;
inline constexpr EngineBankFields no_bank_fields{};

inline bool bank_referenced(const EngineBankFields& fields, uint8_t slot, const slate_parameter_value* values) {
    return fields.selectors[slot] == no_bank_selector || values[fields.selectors[slot]].discrete == fields.selector_choice;
}

inline int8_t bank_slot(const EngineBankFields& fields, uint32_t parameter) {
    for (uint8_t slot = 0; slot < fields.count; ++slot)
        if (fields.parameters[slot] == parameter) return static_cast<int8_t>(slot);
    return no_engine_bank;
}

inline int8_t bank_selection_slot(const EngineBankFields& fields, uint32_t parameter) {
    for (uint8_t slot = 0; slot < fields.count; ++slot)
        if (fields.parameters[slot] == parameter || fields.frame_parameters[slot] == parameter)
            return static_cast<int8_t>(slot);
    return no_engine_bank;
}

constexpr uint8_t bank_slot_mask(uint8_t slot) { return static_cast<uint8_t>(1u << slot); }

inline WavetableBank* prepared_bank(const EngineBankFields& fields, PreparedSoundControls& sound, uint8_t slot) {
    return slot < fields.count ? fields.prepared(sound, slot) : nullptr;
}
inline const WavetableBank* prepared_bank(const EngineBankFields& fields, const PreparedSoundControls& sound,
                                          uint8_t slot) {
    return prepared_bank(fields, const_cast<PreparedSoundControls&>(sound), slot);
}

inline bool bank_answers(const EngineBankFields& fields, uint8_t slot, const slate_parameter_value* values,
                         const WavetableBank& bank) {
    return bank.answers(values[fields.values[slot]].discrete, values[fields.frames[slot]].discrete) &&
        (bank.pcm != nullptr ? fields.required || bank.frames == 1 : !fields.required);
}

inline bool bank_enables(const EngineBankFields& fields, const PreparedSoundControls& sound, uint32_t parameter) {
    for (const auto& condition : slate_parameter_bank_conditions) {
        if (condition.parameter_index != parameter) continue;
        const auto slot = bank_slot(fields, condition.bank_parameter);
        const auto* bank = slot == no_engine_bank ? nullptr : prepared_bank(fields, sound, static_cast<uint8_t>(slot));
        return bank != nullptr && bank->pcm != nullptr && bank->kind == condition.required_kind;
    }
    return true;
}

inline uint8_t selected_bank_frames(const EngineBankFields& fields, const PreparedSoundControls& sound,
                                    uint32_t parameter) {
    for (uint8_t slot = 0; slot < fields.count; ++slot) {
        if (fields.frame_parameters[slot] != parameter) continue;
        const auto& bank = *prepared_bank(fields, sound, slot);
        return bank.pcm != nullptr && bank.kind == wavetable_format::single_kind ? bank.source_frames : 0;
    }
    return 0;
}
}
#endif
