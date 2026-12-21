/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_PRESET_MORPH_H
#define SLATE_PRESET_MORPH_H

#include "control_preparation.h"
#include "instrument_limits.h"
#include "modulation_routes.h"
#include "preset_codec.h"

namespace slate {
class Fat32;
enum class ControlStageStatus : uint8_t;
struct SynthesisRuntime;
class WavetableResidency;

inline constexpr float morph_amount_min = 0.0f;
inline constexpr float morph_amount_max = 1.0f;
inline constexpr float morph_snap_rise_threshold = 0.51f;
inline constexpr float morph_snap_fall_threshold = 0.49f;
inline constexpr float morph_reblend_quantum = 1.0f / 1024.0f;
inline constexpr uint32_t morph_reblend_interval_us = 10000u;
inline constexpr uint8_t morph_editor_scale_capacity = 48;
inline constexpr uint8_t morph_mod_route_union_capacity = 2 * SLATE_MODULATION_ROUTE_COUNT;

enum class MorphState : uint8_t {
    unloaded = 0,
    active = 1,
    engine_mismatch = 2,
    missing = 3
};

struct MorphScaleEntry {
    uint16_t local_index;
    float index_a;
    float index_b;
};

struct MorphRouteEntry {
    uint8_t source;
    uint8_t destination;
    uint8_t kind; /* 0: matched or <=8 union fade; 1: A-only (>8); 2: B-only (>8); 3: A-pinned MORPH row */
    uint8_t slot;
    float depth_a;
    float depth_b;
};

struct MorphRoutePlan {
    uint8_t total_count;
    bool over_eight;
    bool has_morph_rows;
    bool morph_routed;
    MorphRouteEntry entries[morph_mod_route_union_capacity];
};

struct MorphPlan {
    EngineId engine{EngineId::unbound};
    SectionMask sections{};
    uint16_t diff_count{};
    uint16_t diff_indices[SLATE_ENGINE_PARAMETER_MAX_COUNT]{};
    uint8_t scale_count{};
    MorphScaleEntry scale_entries[morph_editor_scale_capacity]{};
    bool has_snap_diff{};
    bool has_bank_diff{};
    MorphRoutePlan routes{};
    uint16_t cursor{};
    bool route_fields_differ{};
};

struct TimbreMorphState {
    preset::Sound authored_a{};
    preset::Sound morph_b{};
    preset::CatalogAddress b_address{};
    preset::ProgramName b_name{};
    float target_m{};
    float published_m{};
    uint32_t next_reblend_us{};
    float staging_m{};
    uint64_t a_revision{};
    uint64_t morph_revision{};
    uint64_t adopted_blend_revisions{};
    uint64_t pending_blend_generation{};
    SectionMask dirty_sections{};
    MorphPlan plan{};
    uint32_t plan_serial{};
    uint32_t span_serial{};
    MorphSpan span{};
    bool b_loaded{};
    bool engine_mismatch{};
    bool b_missing{};
    bool b_banks_distinct{};
    bool b_banks_pending{};
    bool snap_high{};
    bool staging_active{};
    bool audition_bypass{};
    bool needs_reblend{};
    bool plan_stale{};
    bool blend_scales_pending{};
    uint8_t blend_scale_cursor{};
};

// Bounded SRAM2 morph storage (.sram2_bss on target). Zero-initialized before construction.
inline constexpr uint8_t morph_class_bank_request = 0x20u;
struct MorphParameterClasses {
    uint8_t bits[SLATE_ENGINE_PARAMETER_ENGINE_COUNT][SLATE_ENGINE_PARAMETER_MAX_COUNT]{};
    void build();
};

struct MorphStore {
    TimbreMorphState timbres[timbre_count]{};
    MorphParameterClasses classes{};
    slate_parameter_value blend_scratch[SLATE_ENGINE_PARAMETER_MAX_COUNT]{};
};

inline constexpr uint16_t morph_plan_parameters_per_slice = 32u;
inline constexpr uint8_t morph_blend_scales_per_slice = 12u;
inline constexpr uint32_t morph_store_max_bytes = 9216u;
static_assert(sizeof(MorphStore) <= morph_store_max_bytes, "MorphStore exceeds its SRAM2 allocation");

SectionMask parameter_section_mask(const slate_engine_parameter_layout* layout, uint32_t parameter);
float editor_scale_value_to_index(const slate_parameter_descriptor& descriptor, float value);
float editor_scale_index_to_value(const slate_parameter_descriptor& descriptor, float index);
bool build_morph_plan_step(const preset::Sound& a, const preset::Sound& b, const MorphParameterClasses& classes,
                           MorphPlan& plan, uint16_t parameters);
void build_morph_plan(const preset::Sound& a, const preset::Sound& b, const MorphParameterClasses& classes,
                      MorphPlan& plan);
bool blend_morph_sound(const preset::Sound& a, const preset::Sound& b, const MorphPlan& plan,
                       float m, bool& snap_high, slate_parameter_value* out_values);
bool blend_morph_base(const preset::Sound& a, const preset::Sound& b, const MorphPlan& plan, float& m,
                      bool& snap_high, slate_parameter_value* out_values, bool& interpolated);
void blend_morph_scales(EngineId engine, const MorphPlan& plan, float m, slate_parameter_value* out_values,
                        uint8_t first, uint8_t end);
void constrain_blend_utility(EngineId engine, slate_parameter_value* out_values);

class PresetMorph {
public:
    explicit PresetMorph(MorphStore& store) : store_(store) {}

    void initialize(SynthesisRuntime& synthesis);
    void sync_authored_from_snapshot(uint8_t timbre, const SynthesisRuntime& synthesis, bool mark_a_dirty = true);

    bool has_authored_sound(uint8_t timbre) const {
        return timbre < timbre_count && store_.timbres[timbre].authored_a.engine != EngineId::unbound;
    }
    const preset::Sound& authored_a(uint8_t timbre) const { return store_.timbres[timbre].authored_a; }
    const preset::Sound& morph_b(uint8_t timbre) const { return store_.timbres[timbre].morph_b; }
    preset::CatalogAddress b_address(uint8_t timbre) const { return store_.timbres[timbre].b_address; }
    const preset::ProgramName& b_name(uint8_t timbre) const { return store_.timbres[timbre].b_name; }
    float target(uint8_t timbre) const { return store_.timbres[timbre].target_m; }
    PreparedControls editable_view(uint8_t timbre, const ControlSnapshot& published) const;
    float published(uint8_t timbre) const { return store_.timbres[timbre].published_m; }
    bool b_loaded(uint8_t timbre) const { return store_.timbres[timbre].b_loaded; }
    bool engine_mismatch(uint8_t timbre) const { return store_.timbres[timbre].engine_mismatch; }
    bool b_missing(uint8_t timbre) const { return store_.timbres[timbre].b_missing; }
    bool b_banks_distinct(uint8_t timbre) const { return store_.timbres[timbre].b_banks_distinct; }
    bool b_banks_pending(uint8_t timbre) const { return store_.timbres[timbre].b_banks_pending; }
    bool snap_high(uint8_t timbre) const { return store_.timbres[timbre].snap_high; }
    bool active_for_audio(uint8_t timbre) const;
    bool blending(uint8_t timbre) const {
        return active_for_audio(timbre) &&
               (target(timbre) > morph_amount_min || published(timbre) > morph_amount_min);
    }
    bool staging_active(uint8_t timbre) const { return store_.timbres[timbre].staging_active; }
    bool reblend_pending(uint8_t timbre) const { return store_.timbres[timbre].needs_reblend; }
    bool audition_bypassed(uint8_t timbre) const { return store_.timbres[timbre].audition_bypass; }
    MorphState state(uint8_t timbre) const;

    uint64_t a_revision(uint8_t timbre) const { return store_.timbres[timbre].a_revision; }
    uint64_t morph_revision(uint8_t timbre) const { return store_.timbres[timbre].morph_revision; }
    uint64_t effective_a_revision(uint8_t timbre, uint64_t synth_sound_revision) const {
        const auto& st = store_.timbres[timbre];
        const uint64_t adopted = st.adopted_blend_revisions +
            (st.pending_blend_generation != 0 && synth_sound_revision >= st.pending_blend_generation ? 1u : 0u);
        const uint64_t direct_edits = synth_sound_revision >= adopted ? synth_sound_revision - adopted : 0u;
        return st.a_revision + direct_edits;
    }
    const MorphPlan& plan(uint8_t timbre) const { return store_.timbres[timbre].plan; }
    const MorphSpan& span(uint8_t timbre) const { return store_.timbres[timbre].span; }
    bool plan_pending(uint8_t timbre) const { return store_.timbres[timbre].plan_stale; }
    slate_parameter_value* scratch_values() { return store_.blend_scratch; }

    bool read_authored_parameter(uint8_t timbre, uint32_t parameter, slate_parameter_value& value) const;
    ControlStageStatus edit_authored_parameter(uint8_t timbre, uint32_t parameter, slate_parameter_value value,
                                               const UtilityFilterPrepared* preprepared_utility = nullptr);
    void sync_authored_utility(uint8_t timbre, const SynthesisRuntime& synthesis);

    bool set_target(uint8_t timbre, float amount);
    void adopt_project_sound(uint8_t timbre, const preset::Sound& sound, preset::CatalogAddress b_address,
                             float amount);
    void set_b_sound(uint8_t timbre, preset::CatalogAddress address, const preset::ProgramName& name,
                     const preset::Sound& sound, bool mark_dirty = true);
    void set_b_missing(uint8_t timbre, preset::CatalogAddress address);
    void clear_b(uint8_t timbre, bool mark_dirty = true);
    void clear_b_banks_pending(uint8_t timbre) { store_.timbres[timbre].b_banks_pending = false; }

    void set_authored_sound(uint8_t timbre, const preset::Sound& sound, bool mark_a_dirty = true,
                            bool reset_published_m = true);
    void set_audition_bypass(uint8_t timbre, bool bypass);

    /* A bank edit on an active morph stages authored A with the edit at amount zero; finish_bank_edit restores the blend. */
    bool bank_edit_applies(uint8_t timbre) const {
        const auto& t = store_.timbres[timbre];
        return timbre < timbre_count && t.b_loaded && !t.engine_mismatch && !t.b_missing && !t.audition_bypass;
    }
    ControlStageStatus stage_bank_edit(uint8_t timbre, uint32_t parameter, slate_parameter_value value,
                                       SynthesisRuntime& synthesis, const WavetableSet* banks);
    void finish_bank_edit(uint8_t timbre);

    bool blend_at_target(uint8_t timbre, slate_parameter_value* out) const;
    bool step_foreground(SynthesisRuntime& synthesis, WavetableResidency& residency, uint32_t now_us);
    bool step_timbre(uint8_t timbre, SynthesisRuntime& synthesis, WavetableResidency& residency, uint32_t now_us);

private:
    static void forget_b_sound(TimbreMorphState& state);
    void rebuild_plan_and_bank_status(uint8_t timbre);
    void refresh_span(uint8_t timbre);
    bool adopt_published_a(uint8_t timbre, const SynthesisRuntime& synthesis);
    MorphStore& store_;
};
}
#endif
