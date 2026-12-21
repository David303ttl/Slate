/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_PROGRAM_RANDOMIZER_H
#define SLATE_PROGRAM_RANDOMIZER_H

#include "control_preparation.h"
#include "engine_banks.h"
#include "instrument_limits.h"
#include "preset_codec.h"
#include "utility_filter.h"

namespace slate {
struct SynthesisRuntime;
class PresetMorph;

inline constexpr uint8_t randomize_amount_max_percent = 100;
inline constexpr uint8_t randomize_amount_default_percent = 25;
inline constexpr uint16_t randomize_parameters_per_slice = 4;
inline constexpr uint8_t randomize_default_groups = SLATE_RANDOMIZE_GROUP_OSC | SLATE_RANDOMIZE_GROUP_FILTER |
                                                    SLATE_RANDOMIZE_GROUP_ENV | SLATE_RANDOMIZE_GROUP_MOD;
inline constexpr uint8_t randomize_all_groups = (1u << SLATE_RANDOMIZE_GROUP_COUNT) - 1u;
inline constexpr uint32_t randomize_stream_salts[timbre_count] = {0x6A09E667u, 0xBB67AE85u};

enum class RandomMode : uint8_t { mutate, full, undo };
enum class RandomStatus : uint8_t { started, busy, unavailable };

struct RandomSettings {
    uint8_t groups{randomize_default_groups};
    RandomMode mode{RandomMode::mutate};
    uint8_t amount_percent{randomize_amount_default_percent};
};

class ProgramRandomizer {
public:
    RandomSettings& settings(uint8_t timbre) { return timbres_[timbre].settings; }
    const RandomSettings& settings(uint8_t timbre) const { return timbres_[timbre].settings; }
    RandomStatus begin(uint8_t timbre, const SynthesisRuntime& synthesis, const PresetMorph& morph);
    bool step_foreground(SynthesisRuntime& synthesis, PresetMorph& morph);
    bool active() const { return job_.phase != Phase::idle; }
    bool active(uint8_t timbre) const { return active() && job_.timbre == timbre; }
    bool can_undo(uint8_t timbre, const SynthesisRuntime& synthesis, const PresetMorph& morph) const;
    bool failed(uint8_t timbre) const { return timbres_[timbre].failed; }

private:
    enum class Phase : uint8_t { idle, generate, constrain, utility, stage, settle };
    struct Timbre {
        RandomSettings settings{};
        uint32_t stream{};
        bool has_undo{};
        bool failed{};
        uint32_t undo_incarnation{};
        uint64_t undo_revision{};
        preset::Sound undo{};
    };
    struct Job {
        Phase phase{Phase::idle};
        uint8_t timbre{};
        RandomMode mode{};
        uint16_t cursor{};
        uint32_t stream{};
        uint32_t incarnation{};
        uint64_t revision{};
        SectionMask sections{};
        int16_t loudest{-1};
        bool utility_ready{};
        bool blending{};
        UtilityFilterPrepared utility{};
        // Source bank selector values: a roll keeps every bank reference.
        int32_t bank_selectors[maximum_engine_banks]{};
    };
    bool current(const SynthesisRuntime& synthesis, const PresetMorph& morph) const;
    void generate_slice();
    void constrain();
    void constrain_utility();
    bool stage(SynthesisRuntime& synthesis, PresetMorph& morph);
    void finish(bool succeeded, const SynthesisRuntime& synthesis, const PresetMorph& morph);
    uint32_t draw();

    Timbre timbres_[timbre_count]{};
    preset::Sound candidate_{};
    Job job_{};
};
inline constexpr uint32_t program_randomizer_max_bytes = 3072u;
static_assert(sizeof(ProgramRandomizer) <= program_randomizer_max_bytes, "ProgramRandomizer exceeds its SRAM1 allocation");
}
#endif
