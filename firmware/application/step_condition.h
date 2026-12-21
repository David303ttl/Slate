/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_STEP_CONDITION_H
#define SLATE_STEP_CONDITION_H

#include <cstdint>
#include "instrument_limits.h"
#include "noise_generator.h"
#include "parameters.h"

namespace slate {
inline constexpr uint8_t step_condition_loop_maximum = 8;
inline constexpr uint8_t step_condition_always = SLATE_PARAMETER_LINEAR_STEP_CONDITION_LOOP_1_OF_1;
inline constexpr uint32_t step_condition_percent_scale = 100;

constexpr uint16_t step_condition_gcd(uint16_t a, uint16_t b) { return b == 0 ? a : step_condition_gcd(b, a % b); }
constexpr uint16_t step_condition_lcm(uint8_t through) {
    uint16_t cycle = 1;
    for (uint16_t b = 1; b <= through; ++b) cycle = static_cast<uint16_t>(cycle / step_condition_gcd(cycle, b) * b);
    return cycle;
}
// The shared loop count wraps here so every A:B stays regular across the wrap.
inline constexpr uint16_t step_condition_loop_cycle = step_condition_lcm(step_condition_loop_maximum);

struct StepConditionRule {
    uint8_t loop;
    uint8_t of;
    uint32_t threshold;
};

inline constexpr uint8_t step_condition_canonical[] = {
    SLATE_PARAMETER_LINEAR_STEP_CONDITION_LOOP_1_OF_1, SLATE_PARAMETER_LINEAR_STEP_CONDITION_LOOP_1_OF_2,
    SLATE_PARAMETER_LINEAR_STEP_CONDITION_LOOP_2_OF_2, SLATE_PARAMETER_LINEAR_STEP_CONDITION_LOOP_1_OF_3,
    SLATE_PARAMETER_LINEAR_STEP_CONDITION_LOOP_2_OF_3, SLATE_PARAMETER_LINEAR_STEP_CONDITION_LOOP_3_OF_3,
    SLATE_PARAMETER_LINEAR_STEP_CONDITION_LOOP_1_OF_4, SLATE_PARAMETER_LINEAR_STEP_CONDITION_LOOP_2_OF_4,
    SLATE_PARAMETER_LINEAR_STEP_CONDITION_LOOP_3_OF_4, SLATE_PARAMETER_LINEAR_STEP_CONDITION_LOOP_4_OF_4,
    SLATE_PARAMETER_LINEAR_STEP_CONDITION_LOOP_1_OF_5, SLATE_PARAMETER_LINEAR_STEP_CONDITION_LOOP_2_OF_5,
    SLATE_PARAMETER_LINEAR_STEP_CONDITION_LOOP_3_OF_5, SLATE_PARAMETER_LINEAR_STEP_CONDITION_LOOP_4_OF_5,
    SLATE_PARAMETER_LINEAR_STEP_CONDITION_LOOP_5_OF_5, SLATE_PARAMETER_LINEAR_STEP_CONDITION_LOOP_1_OF_6,
    SLATE_PARAMETER_LINEAR_STEP_CONDITION_LOOP_2_OF_6, SLATE_PARAMETER_LINEAR_STEP_CONDITION_LOOP_3_OF_6,
    SLATE_PARAMETER_LINEAR_STEP_CONDITION_LOOP_4_OF_6, SLATE_PARAMETER_LINEAR_STEP_CONDITION_LOOP_5_OF_6,
    SLATE_PARAMETER_LINEAR_STEP_CONDITION_LOOP_6_OF_6, SLATE_PARAMETER_LINEAR_STEP_CONDITION_LOOP_1_OF_7,
    SLATE_PARAMETER_LINEAR_STEP_CONDITION_LOOP_2_OF_7, SLATE_PARAMETER_LINEAR_STEP_CONDITION_LOOP_3_OF_7,
    SLATE_PARAMETER_LINEAR_STEP_CONDITION_LOOP_4_OF_7, SLATE_PARAMETER_LINEAR_STEP_CONDITION_LOOP_5_OF_7,
    SLATE_PARAMETER_LINEAR_STEP_CONDITION_LOOP_6_OF_7, SLATE_PARAMETER_LINEAR_STEP_CONDITION_LOOP_7_OF_7,
    SLATE_PARAMETER_LINEAR_STEP_CONDITION_LOOP_1_OF_8, SLATE_PARAMETER_LINEAR_STEP_CONDITION_LOOP_2_OF_8,
    SLATE_PARAMETER_LINEAR_STEP_CONDITION_LOOP_3_OF_8, SLATE_PARAMETER_LINEAR_STEP_CONDITION_LOOP_4_OF_8,
    SLATE_PARAMETER_LINEAR_STEP_CONDITION_LOOP_5_OF_8, SLATE_PARAMETER_LINEAR_STEP_CONDITION_LOOP_6_OF_8,
    SLATE_PARAMETER_LINEAR_STEP_CONDITION_LOOP_7_OF_8, SLATE_PARAMETER_LINEAR_STEP_CONDITION_LOOP_8_OF_8,
    SLATE_PARAMETER_LINEAR_STEP_CONDITION_CHANCE_10, SLATE_PARAMETER_LINEAR_STEP_CONDITION_CHANCE_25,
    SLATE_PARAMETER_LINEAR_STEP_CONDITION_CHANCE_33, SLATE_PARAMETER_LINEAR_STEP_CONDITION_CHANCE_50,
    SLATE_PARAMETER_LINEAR_STEP_CONDITION_CHANCE_67, SLATE_PARAMETER_LINEAR_STEP_CONDITION_CHANCE_75,
    SLATE_PARAMETER_LINEAR_STEP_CONDITION_CHANCE_90,
};
inline constexpr uint8_t step_condition_codes = sizeof(step_condition_canonical) / sizeof(step_condition_canonical[0]);
inline constexpr uint8_t step_condition_chance_codes = 7;
inline constexpr uint8_t step_condition_loop_codes = step_condition_codes - step_condition_chance_codes;
inline constexpr uint8_t step_condition_chance_percent[step_condition_chance_codes] = {10, 25, 33, 50, 67, 75, 90};

constexpr uint8_t step_condition_loop_position(uint8_t a, uint8_t b) {
    uint8_t position = 0;
    for (uint8_t of = 1; of < b; ++of) position = static_cast<uint8_t>(position + of);
    return static_cast<uint8_t>(position + a - 1);
}

struct StepConditionRules {
    StepConditionRule rule[step_condition_codes];
    bool consistent;
};
constexpr StepConditionRules make_step_condition_rules() {
    StepConditionRules rules{};
    uint64_t assigned = 0;
    const auto assign = [&](uint8_t position, StepConditionRule rule) {
        const auto code = step_condition_canonical[position];
        if (code >= step_condition_codes) return;
        assigned |= uint64_t{1} << code;
        rules.rule[code] = rule;
    };
    for (uint8_t b = 1; b <= step_condition_loop_maximum; ++b)
        for (uint8_t a = 1; a <= b; ++a)
            assign(step_condition_loop_position(a, b), {static_cast<uint8_t>(a - 1u), b, 0});
    for (uint8_t chance = 0; chance < step_condition_chance_codes; ++chance) {
        const uint64_t percent = step_condition_chance_percent[chance];
        assign(static_cast<uint8_t>(step_condition_loop_codes + chance),
               {0, 0, static_cast<uint32_t>(percent * (uint64_t{UINT32_MAX} + 1u) / step_condition_percent_scale)});
    }
    rules.consistent = assigned == (uint64_t{1} << step_condition_codes) - 1u;
    return rules;
}
inline constexpr StepConditionRules step_condition_rules = make_step_condition_rules();
static_assert(step_condition_rules.consistent, "The COND catalog must list every generated code once");

constexpr bool valid_step_condition(uint8_t code) { return code < step_condition_codes; }

inline constexpr uint8_t step_kind_bits = 2;
inline constexpr uint8_t step_kind_mask = (1u << step_kind_bits) - 1u;
static_assert((SLATE_PARAMETER_LINEAR_STEP_KIND_TIE | SLATE_PARAMETER_ACID_TIME_KIND_TIE |
               SLATE_PARAMETER_LINEAR_STEP_KIND_NOTE | SLATE_PARAMETER_ACID_TIME_KIND_NOTE |
               SLATE_PARAMETER_LINEAR_STEP_KIND_REST | SLATE_PARAMETER_ACID_TIME_KIND_REST) <= step_kind_mask,
              "Step kinds must fit their bits");
static_assert(step_condition_codes - 1 <= (UINT8_MAX >> step_kind_bits), "COND must fit above the step kind");
constexpr uint8_t pack_step_kind(uint8_t kind, uint8_t condition) {
    return static_cast<uint8_t>(kind | condition << step_kind_bits);
}
constexpr uint8_t packed_step_kind(uint8_t packed) { return packed & step_kind_mask; }
constexpr uint8_t packed_step_condition(uint8_t packed) { return packed >> step_kind_bits; }

inline constexpr uint32_t step_condition_chance_seeds[voice_allocation_timbre_count] = {0x9E3779B9u, 0x7F4A7C15u};

inline bool step_condition_passes(uint8_t code, uint16_t loop, uint32_t& chance_state) {
    if (code == step_condition_always) return true;
    const auto& rule = step_condition_rules.rule[code];
    if (rule.of != 0) return loop % rule.of == rule.loop;
    chance_state = noise_advance(noise_seed(chance_state));
    return chance_state < rule.threshold;
}

struct StepGate {
    uint16_t loop;
    uint32_t* chance;
    bool silenced;

    bool passes(uint8_t code) const { return !silenced && step_condition_passes(code, loop, *chance); }
};
}

#endif
