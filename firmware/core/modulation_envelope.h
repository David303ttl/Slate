/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_MODULATION_ENVELOPE_H
#define SLATE_MODULATION_ENVELOPE_H

#include "modulation_program.h"

namespace slate {
inline uint32_t modulated_envelope_mask(const ModulationProgram& program, const ModulationValues& values,
                                        uint8_t role, EnvelopeActionKind action = EnvelopeActionKind::unchanged) {
    const auto& masks = program.envelope_masks[role];
    uint32_t mask = masks.sustain;
    if (action == EnvelopeActionKind::trigger) mask |= masks.attack | masks.decay;
    else if (action == EnvelopeActionKind::release) mask |= masks.release;
    return mask & values.present;
}

inline EnvelopeControls modulated_envelope_controls(const EnvelopeControls& base, const ModulationProgram& program,
                                                    const ModulationValues& values, uint8_t role,
                                                    EnvelopeActionKind action = EnvelopeActionKind::unchanged) {
    const auto& masks = program.envelope_masks[role];
    EnvelopeControls result = base;
    const uint32_t sustain = masks.sustain & values.present;
    if (sustain != 0) result.sustain = values.native_values[__builtin_ctz(sustain)];
    if (action == EnvelopeActionKind::trigger) {
        const uint32_t attack = masks.attack & values.present;
        if (attack != 0) result.attack = prepare_envelope_timing(values.native_values[__builtin_ctz(attack)]);
        const uint32_t decay = masks.decay & values.present;
        if (decay != 0) result.decay = prepare_envelope_timing(values.native_values[__builtin_ctz(decay)]);
    } else if (action == EnvelopeActionKind::release) {
        const uint32_t release = masks.release & values.present;
        if (release != 0) result.release = prepare_envelope_timing(values.native_values[__builtin_ctz(release)]);
    }
    return result;
}

inline bool envelope_decay_modulated(const ModulationProgram& program, uint8_t role) {
    const auto& masks = program.envelope_masks[role];
    return (masks.decay | masks.sustain) != 0;
}

struct ModulatedEnvelopeDecay {
    const ModulationRuntime& runtime;
    const ModulationProgram& program;
    const ModulationSourceControls& source_controls;
    const EngineBlockContext& block;
    ModulationSourceInputs inputs;
    uint8_t role;

    EnvelopeDecayCapture capture() const {
        return envelope_decay_modulated(program, role) ? EnvelopeDecayCapture{this, resolve}
                                                       : EnvelopeDecayCapture{};
    }

private:
    static void resolve(const void* context, uint16_t elapsed, EnvelopeTiming& timing, float& sustain) {
        const auto& capture = *static_cast<const ModulatedEnvelopeDecay*>(context);
        const auto& masks = capture.program.envelope_masks[capture.role];
        const uint32_t mask = masks.decay | masks.sustain;
        if (mask == 0) return;

        auto sources = capture.runtime.sources;
        const auto& block = capture.block;
        advance_modulation_sources(sources, capture.source_controls, block.clock, elapsed,
                                   modulation_route_sources(capture.program, mask));
        const auto clock = block.clock_window == nullptr ? block.clock :
            block.clock_window->at(static_cast<uint16_t>(block.frame_offset + elapsed));
        float observed[SLATE_MODULATION_SOURCE_COUNT];
        modulation_source_values(sources, capture.source_controls, clock, capture.inputs, observed,
                                 modulation_route_sources(capture.program, mask));
        ModulationValues effective;
        effective.clear();
        if (!evaluate_modulation(capture.program, observed, mask, effective)) return;
        if (masks.decay != 0)
            timing = prepare_envelope_timing(effective.native_values[__builtin_ctz(masks.decay)]);
        if (masks.sustain != 0) sustain = effective.native_values[__builtin_ctz(masks.sustain)];
    }
};
}
#endif
