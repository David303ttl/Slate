/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_PRODUCTION_ENGINES_H
#define SLATE_PRODUCTION_ENGINES_H
#include "acid_engine.h"
#include "fm_engine.h"
#include "kick_engine.h"
#include "sub_engine.h"
#include "wavetable_engine.h"
namespace slate {
using ProductionEngineSet = EngineSet<AcidEngine, SubEngine, WavetableEngine, FmEngine, KickEngine>;
static_assert(engine_controls_bytes == ProductionEngineSet::controls_bytes,
              "Core controls budget must match the largest production engine controls");
static_assert(engine_controls_alignment == ProductionEngineSet::controls_alignment,
              "Core controls alignment must match the largest production engine controls");
static_assert(maximum_engine_banks == ProductionEngineSet::bank_count,
              "Maximum engine banks must match the largest production engine bank count");
using SynthesisKernel = BasicSynthesisKernel<ProductionEngineSet>;
inline bool compatible_engine_pair(EngineId a, EngineId b) {
    return compatible_engine_pair<ProductionEngineSet>(a, b);
}
EngineId selected_engine(uint32_t choice);
int32_t engine_choice(EngineId engine);
bool generated_defaults(const EngineRegistryEntry& engine, slate_parameter_value* values,
                        const slate_parameter_value* compare = nullptr);
bool generated_default(const EngineRegistryEntry& engine, uint16_t index, slate_parameter_value& value);
}
#endif
