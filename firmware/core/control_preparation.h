/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_CONTROL_PREPARATION_H
#define SLATE_CONTROL_PREPARATION_H

#include <cstddef>
#include <type_traits>
#include "envelope.h"
#include "utility_filter.h"
#include "synthesis_filter.h"
#include "output_gain.h"
#include "modulation_sources.h"
#include "wavetable_set.h"

namespace slate {
inline constexpr size_t engine_controls_fixed_bytes = 408;
inline constexpr size_t engine_controls_bytes =
    engine_controls_fixed_bytes + maximum_engine_banks * sizeof(WavetableBank);
inline constexpr size_t engine_controls_alignment = alignof(uint64_t);

enum class PortamentoMode : uint8_t { off, on, automatic };
struct ArticulatedPitchConfiguration {
    float register_multiplier;
    uint32_t portamento_frames;
    bool legato;
    PortamentoMode portamento_mode;
    uint8_t bend_range;
};

/* Owned by the same active/pending slot as the generated values. No reader
 * retains this view beyond the nominal block that selected the slot. */
struct PreparedSoundControls {
    PreparedEnvelopeControls envelopes;
    uint64_t engine_generation;
    alignas(engine_controls_alignment) unsigned char engine_storage[engine_controls_bytes];
    ArticulatedPitchConfiguration pitch;
    UtilityFilterPrepared utility;
    SynthesisFilterControls synthesis;
    SynthesisFilterPrepared neutral_lowpass;
    ModulationSourceControls modulation_sources;
    float accent_level_db;
    float accent_gain;
    float accent_filter;
    float pitch_offset;
    float velocity_vca_depth;
    float velocity_vcf_depth;
    float velocity_exponent;
    float vca_gain;
    PreparedGain timbre_level;
};

template<class Controls, class Sound>
auto& engine_controls(Sound& sound) {
    static_assert(std::is_same_v<std::remove_const_t<Sound>, PreparedSoundControls>, "prepared sound controls only");
    static_assert(std::is_trivially_copyable_v<Controls> && sizeof(Controls) <= engine_controls_bytes &&
                  alignof(Controls) <= engine_controls_alignment, "engine controls exceed the prepared storage");
    using Result = std::conditional_t<std::is_const_v<Sound>, const Controls, Controls>;
    return *reinterpret_cast<Result*>(sound.engine_storage);
}

/* The cached controls have already passed the common engine and layout checks. A non-null delta
 * means only delta differs from the cached values and output holds the cached pitch, utility,
 * synthesis and neutral lowpass controls. output also holds the cached engine controls when its
 * engine_generation equals the cached one. */
using EngineControlPreparation = bool (*)(const PreparedControls&, const PreparedControls*,
                                          const ParameterDelta*, PreparedSoundControls&);
/* False when delta holds only fields that the common preparation alone consumes; the cached pitch,
 * utility, synthesis and neutral lowpass controls in output then remain valid. */
bool engine_inputs_changed(const PreparedControls& input, const ParameterDelta* delta);
bool engine_filter_changed(const ParameterDelta* delta);
bool engine_source_changed(const PreparedControls& input, const ParameterDelta* delta);
enum class PreparationPart : uint8_t { whole, head, sources, common, engine };
struct SectionMask {
    bool envelopes{};
    bool mod_sources{};
    bool mod_routes{};
    bool filter{};
    bool utility{};
    bool level{};
    bool engine_pitch{};
    bool engine_source{};
    bool banks{};

    constexpr bool any() const {
        return envelopes || mod_sources || mod_routes || filter || utility ||
               level || engine_pitch || engine_source || banks;
    }
    static constexpr SectionMask all() {
        return {true, true, true, true, true, true, true, true, true};
    }
    constexpr SectionMask& operator|=(const SectionMask& other) {
        envelopes |= other.envelopes;
        mod_sources |= other.mod_sources;
        mod_routes |= other.mod_routes;
        filter |= other.filter;
        utility |= other.utility;
        level |= other.level;
        engine_pitch |= other.engine_pitch;
        engine_source |= other.engine_source;
        banks |= other.banks;
        return *this;
    }
    constexpr SectionMask operator|(const SectionMask& other) const {
        SectionMask merged = *this;
        merged |= other;
        return merged;
    }
};
bool prepare_sound_controls(const PreparedControls& input, const PreparedSoundControls* active,
                            EngineControlPreparation prepare_engine, PreparedSoundControls& output,
                            const PreparedControls* cached = nullptr,
                            const UtilityFilterPrepared* preprepared_utility = nullptr,
                            const PreparedGain* preprepared_level = nullptr,
                            const ParameterDelta* delta = nullptr,
                            PreparationPart part = PreparationPart::whole,
                            const SectionMask* sections = nullptr);
}
#endif
