/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "preset_morph.h"
#include "envelope.h"
#include "modulation_program.h"
#include "modulation_sources.h"
#include "parameter_controls.h"
#include "synthesis_runtime.h"
#include "utility_filter.h"
#include "wavetable_residency.h"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace slate {
namespace {
constexpr float half_interval = 0.5f;
constexpr float half_span_slope = 2.0f;
constexpr uint8_t route_kind_union_fade = 0u;
constexpr uint8_t route_kind_a_only = 1u;
constexpr uint8_t route_kind_b_only = 2u;
constexpr uint8_t route_kind_a_pinned = 3u;
constexpr uint16_t binary_search_divisor = 2u;

bool is_morph_destination(int32_t destination) {
    return destination == SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_MORPH;
}

bool same_param_value(const slate_parameter_descriptor& d, slate_parameter_value a, slate_parameter_value b) {
    return d.type == SLATE_PARAMETER_CONTINUOUS ? a.continuous == b.continuous : a.discrete == b.discrete;
}

bool owns_banks(EngineId engine) {
    return engine_bank_fields(engine).count != 0;
}

bool bank_requests_equal(const WavetableRequest& left, const WavetableRequest& right) {
    if (left.fm != right.fm) return false;
    for (uint8_t lane = 0; lane < maximum_engine_banks; ++lane) {
        const auto& a = left.lanes[lane];
        const auto& b = right.lanes[lane];
        if (a.source != b.source) return false;
        if (a.source == WavetableLaneSource::unused) continue;
        if (a.number != b.number || a.frame != b.frame) return false;
    }
    return true;
}

bool is_pitch_articulation_parameter(uint32_t parameter) {
    switch (parameter) {
    case SLATE_PARAMETER_ENGINE_SUB_PITCH_BEND_RANGE:
    case SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_TRANSITION:
    case SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_PORTAMENTO_MODE:
    case SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_PORTAMENTO_TIME:
    case SLATE_PARAMETER_ENGINE_WT_PITCH_BEND_RANGE:
    case SLATE_PARAMETER_ENGINE_WT_ARTICULATION_TRANSITION:
    case SLATE_PARAMETER_ENGINE_WT_ARTICULATION_PORTAMENTO_MODE:
    case SLATE_PARAMETER_ENGINE_WT_ARTICULATION_PORTAMENTO_TIME:
    case SLATE_PARAMETER_ENGINE_FM_PITCH_BEND_RANGE:
    case SLATE_PARAMETER_ENGINE_FM_ARTICULATION_TRANSITION:
    case SLATE_PARAMETER_ENGINE_FM_ARTICULATION_PORTAMENTO_MODE:
    case SLATE_PARAMETER_ENGINE_FM_ARTICULATION_PORTAMENTO_TIME:
        return true;
    default:
        return false;
    }
}

struct ActiveRoute {
    uint8_t source;
    uint8_t destination;
    float depth;
    uint8_t slot;
};

struct RouteIndices {
    uint16_t source, destination, depth;
};

bool route_indices(const slate_engine_parameter_layout* layout, uint8_t slot, RouteIndices& out) {
    out = {layout->local_indices[slate_modulation_route_source_parameters[slot]],
           layout->local_indices[slate_modulation_route_destination_parameters[slot]],
           layout->local_indices[slate_modulation_route_depth_parameters[slot]]};
    return out.source < layout->count && out.destination < layout->count && out.depth < layout->count;
}

uint8_t collect_active_routes(const slate_engine_parameter_layout* layout, const slate_parameter_value* values,
                              ActiveRoute (&out)[SLATE_MODULATION_ROUTE_COUNT], uint8_t& count,
                              ActiveRoute* morph) {
    count = 0;
    uint8_t morph_count = 0;
    for (uint8_t slot = 0; slot < SLATE_MODULATION_ROUTE_COUNT; ++slot) {
        RouteIndices idx{};
        if (!route_indices(layout, slot, idx)) continue;
        const auto src = static_cast<uint8_t>(values[idx.source].discrete);
        const auto dst = static_cast<uint8_t>(values[idx.destination].discrete);
        const float depth = values[idx.depth].continuous;
        if (src >= SLATE_MODULATION_SOURCE_COUNT || dst == SLATE_MODULATION_DESTINATION_NONE ||
            dst >= SLATE_MODULATION_DESTINATION_COUNT || depth == morph_amount_min) continue;
        if (!is_morph_destination(dst)) out[count++] = {src, dst, depth, slot};
        else if (morph != nullptr) morph[morph_count++] = {src, dst, depth, slot};
        else ++morph_count;
    }
    return morph_count;
}

void write_route_slot(const slate_engine_parameter_layout* layout, slate_parameter_value* values, uint8_t slot,
                      uint8_t source, uint8_t destination, float depth) {
    RouteIndices idx{};
    if (slot >= SLATE_MODULATION_ROUTE_COUNT || !route_indices(layout, slot, idx)) return;
    const auto& depth_descriptor = slate_parameters[slate_modulation_route_depth_parameters[slot]];
    values[idx.source].discrete = source;
    values[idx.destination].discrete = destination;
    values[idx.depth].continuous = std::clamp(depth, depth_descriptor.minimum, depth_descriptor.maximum);
}

void clear_route_slots(const slate_engine_parameter_layout* layout, slate_parameter_value* values) {
    for (uint8_t slot = 0; slot < SLATE_MODULATION_ROUTE_COUNT; ++slot)
        write_route_slot(layout, values, slot, SLATE_MODULATION_SOURCE_COUNT, SLATE_MODULATION_DESTINATION_NONE,
                         morph_amount_min);
}

void copy_route_slots(const slate_engine_parameter_layout* layout, const slate_parameter_value* from,
                      slate_parameter_value* to) {
    for (uint8_t slot = 0; slot < SLATE_MODULATION_ROUTE_COUNT; ++slot) {
        RouteIndices idx{};
        if (!route_indices(layout, slot, idx)) continue;
        to[idx.source] = from[idx.source];
        to[idx.destination] = from[idx.destination];
        to[idx.depth] = from[idx.depth];
    }
}

void write_plan_routes(const slate_engine_parameter_layout* layout, const MorphPlan& plan, float m,
                       bool snap_high, slate_parameter_value* values) {
    clear_route_slots(layout, values);
    bool taken[SLATE_MODULATION_ROUTE_COUNT]{};
    for (uint8_t i = 0; i < plan.routes.total_count; ++i) {
        const auto& entry = plan.routes.entries[i];
        if (entry.kind != route_kind_a_pinned) continue;
        write_route_slot(layout, values, entry.slot, entry.source, entry.destination, entry.depth_a);
        taken[entry.slot] = true;
    }
    uint8_t slot = 0;
    for (uint8_t i = 0; i < plan.routes.total_count; ++i) {
        const auto& entry = plan.routes.entries[i];
        float depth = entry.depth_a;
        if (entry.kind == route_kind_a_pinned) continue;
        if (entry.kind == route_kind_union_fade) {
            depth = m >= morph_amount_max ? entry.depth_b : entry.depth_a + m * (entry.depth_b - entry.depth_a);
        } else if (entry.kind == route_kind_a_only && !snap_high) {
            depth = entry.depth_a * std::max(morph_amount_min, morph_amount_max - half_span_slope * m);
        } else if (entry.kind == route_kind_b_only && snap_high) {
            depth = entry.depth_b * std::max(morph_amount_min, half_span_slope * (m - half_interval));
        } else {
            continue;
        }
        while (slot < SLATE_MODULATION_ROUTE_COUNT && taken[slot]) ++slot;
        if (slot == SLATE_MODULATION_ROUTE_COUNT) break;
        write_route_slot(layout, values, slot++, entry.source, entry.destination, depth);
    }
}
}

SectionMask parameter_section_mask(const slate_engine_parameter_layout* layout, uint32_t parameter) {
    SectionMask mask{};
    if (envelope_parameter(layout, parameter)) {
        mask.envelopes = true;
        return mask;
    }
    if (modulation_source_input(parameter)) {
        mask.mod_sources = true;
        return mask;
    }
    if (modulation_route_field(parameter)) {
        mask.mod_routes = true;
        return mask;
    }
    switch (parameter) {
    case SLATE_PARAMETER_FILTER_UTILITY_BASE:
    case SLATE_PARAMETER_FILTER_UTILITY_WIDTH:
        mask.utility = true;
        return mask;
    case SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF:
    case SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_RESONANCE:
    case SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_TRACK:
    case SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_TYPE:
    case SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_DRIVE:
    case SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_DRIVE_TYPE:
    case SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_BASS_COMP:
    case SLATE_PARAMETER_ENV_FILTER_AMOUNT:
        mask.filter = true;
        return mask;
    case SLATE_PARAMETER_OUTPUT_TIMBRE_LEVEL:
    case SLATE_PARAMETER_ACCENT_LEVEL:
    case SLATE_PARAMETER_ACCENT_FILTER:
    case SLATE_PARAMETER_ENGINE_PITCH_OFFSET:
    case SLATE_PARAMETER_VCA_GAIN:
    case SLATE_PARAMETER_ENGINE_SUB_VELOCITY_VCA_DEPTH:
    case SLATE_PARAMETER_ENGINE_SUB_VELOCITY_VCF_DEPTH:
    case SLATE_PARAMETER_ENGINE_SUB_VELOCITY_CURVE:
        mask.level = true;
        return mask;
    default:
        break;
    }
    if (is_pitch_articulation_parameter(parameter)) {
        mask.engine_pitch = true;
        return mask;
    }
    if (layout != nullptr) {
        for (const auto& bank_slot_entry : slate_parameter_bank_selectors) {
            if (bank_slot_entry.parameter_index == parameter) {
                mask.banks = true;
                mask.engine_source = true;
                return mask;
            }
        }
    }
    mask.engine_source = true;
    return mask;
}

namespace {
constexpr uint8_t class_category_mask = 0x0fu;
constexpr uint8_t class_bank_slot = 0x10u;
enum class MorphCategory : uint8_t {
    envelopes = 1, mod_sources, mod_routes, filter, utility, level, engine_pitch, engine_source, banks,
};

MorphCategory section_category(const SectionMask& m) {
    if (m.envelopes) return MorphCategory::envelopes;
    if (m.mod_sources) return MorphCategory::mod_sources;
    if (m.mod_routes) return MorphCategory::mod_routes;
    if (m.filter) return MorphCategory::filter;
    if (m.utility) return MorphCategory::utility;
    if (m.level) return MorphCategory::level;
    if (m.engine_pitch) return MorphCategory::engine_pitch;
    if (m.banks) return MorphCategory::banks;
    return MorphCategory::engine_source;
}

SectionMask category_sections(uint8_t bits) {
    SectionMask m{};
    switch (static_cast<MorphCategory>(bits & class_category_mask)) {
    case MorphCategory::envelopes: m.envelopes = true; break;
    case MorphCategory::mod_sources: m.mod_sources = true; break;
    case MorphCategory::mod_routes: m.mod_routes = true; break;
    case MorphCategory::filter: m.filter = true; break;
    case MorphCategory::utility: m.utility = true; break;
    case MorphCategory::level: m.level = true; break;
    case MorphCategory::engine_pitch: m.engine_pitch = true; break;
    case MorphCategory::banks: m.banks = true; m.engine_source = true; break;
    case MorphCategory::engine_source: m.engine_source = true; break;
    }
    return m;
}
}

void MorphParameterClasses::build() {
    for (const auto& engine : engine_metadata) {
        const auto* layout = &slate_engine_parameter_layouts[engine.layout_index];
        for (uint16_t i = 0; i < layout->count; ++i) {
            const auto param = static_cast<uint32_t>(layout->parameters[i] - slate_parameters);
            bits[engine.layout_index][i] = static_cast<uint8_t>(
                static_cast<uint8_t>(section_category(parameter_section_mask(layout, param))) |
                (engine_bank_slot(engine.id, param) != no_engine_bank ? class_bank_slot : uint8_t{0}));
        }
        const auto& fields = engine_bank_fields(engine.id);
        for (uint8_t slot = 0; slot < fields.count; ++slot)
            for (const uint16_t local : {fields.selectors[slot], fields.values[slot], fields.frames[slot]})
                if (local < layout->count) bits[engine.layout_index][local] |= morph_class_bank_request;
    }
}

float editor_scale_value_to_index(const slate_parameter_descriptor& descriptor, float value) {
    const uint16_t count = descriptor.editor_position_count;
    const float* positions = descriptor.editor_positions;
    if (positions == nullptr || count <= 1u) return morph_amount_min;
    if (value <= positions[0]) return morph_amount_min;
    if (value >= positions[count - 1u]) return static_cast<float>(count - 1u);
    uint16_t low = 0;
    uint16_t high = static_cast<uint16_t>(count - 1u);
    while (low + 1u < high) {
        const uint16_t mid = static_cast<uint16_t>(low + (high - low) / binary_search_divisor);
        if (positions[mid] <= value) low = mid;
        else high = mid;
    }
    const float span = positions[low + 1u] - positions[low];
    const float frac = span > morph_amount_min ? (value - positions[low]) / span : morph_amount_min;
    return static_cast<float>(low) + std::clamp(frac, morph_amount_min, morph_amount_max);
}

float editor_scale_index_to_value(const slate_parameter_descriptor& descriptor, float index) {
    const uint16_t count = descriptor.editor_position_count;
    const float* positions = descriptor.editor_positions;
    if (positions == nullptr || count == 0u) return descriptor.minimum;
    if (count == 1u || index <= morph_amount_min) return positions[0];
    const float max_idx = static_cast<float>(count - 1u);
    if (index >= max_idx) return positions[count - 1u];
    const auto base = static_cast<uint16_t>(index);
    if (base >= count - 1u) return positions[count - 1u];
    const float frac = index - static_cast<float>(base);
    float result = positions[base] + frac * (positions[base + 1u] - positions[base]);
    result = std::clamp(result, descriptor.minimum, descriptor.maximum);
    if (descriptor.active_minimum > descriptor.minimum &&
        result > descriptor.minimum && result < descriptor.active_minimum) {
        result = descriptor.active_minimum;
    }
    return result;
}

bool build_morph_plan_step(const preset::Sound& a, const preset::Sound& b, const MorphParameterClasses& table,
                           MorphPlan& plan, uint16_t parameters) {
    if (a.engine != b.engine) return true;
    const auto* layout = generated_parameter_layout_for_engine(a.engine);
    if (layout == nullptr) return true;
    const uint8_t* classes = table.bits[layout - slate_engine_parameter_layouts];
    plan.engine = a.engine;

    const uint16_t end = static_cast<uint16_t>(std::min<uint32_t>(layout->count, plan.cursor + parameters));
    for (uint16_t i = plan.cursor; i < end; ++i) {
        if (a.values[i].discrete == b.values[i].discrete) continue;
        const auto* d = layout->parameters[i];
        if (same_param_value(*d, a.values[i], b.values[i])) continue;
        const uint8_t bits = classes[i];
        if ((bits & class_category_mask) == static_cast<uint8_t>(MorphCategory::mod_routes)) {
            plan.route_fields_differ = true;
            continue;
        }
        if (plan.diff_count < SLATE_ENGINE_PARAMETER_MAX_COUNT)
            plan.diff_indices[plan.diff_count++] = i;
        plan.sections |= category_sections(bits);
        if (d->morph_kind == SLATE_PARAMETER_MORPH_EDITOR_SCALE &&
            plan.scale_count < morph_editor_scale_capacity) {
            plan.scale_entries[plan.scale_count++] = {
                i,
                editor_scale_value_to_index(*d, a.values[i].continuous),
                editor_scale_value_to_index(*d, b.values[i].continuous)
            };
        } else if (d->morph_kind == SLATE_PARAMETER_MORPH_SNAP) {
            plan.has_snap_diff = true;
        }
        if ((bits & class_bank_slot) != 0) plan.has_bank_diff = true;
    }
    plan.cursor = end;
    if (end < layout->count) return false;

    ActiveRoute routes_a[SLATE_MODULATION_ROUTE_COUNT]{};
    ActiveRoute routes_b[SLATE_MODULATION_ROUTE_COUNT]{};
    ActiveRoute pinned[SLATE_MODULATION_ROUTE_COUNT]{};
    uint8_t count_a = 0;
    uint8_t count_b = 0;
    const uint8_t pinned_count = collect_active_routes(layout, a.values, routes_a, count_a, pinned);
    const uint8_t dropped_b = collect_active_routes(layout, b.values, routes_b, count_b, nullptr);
    plan.routes.has_morph_rows = pinned_count > 0 || dropped_b > 0;
    plan.routes.morph_routed = pinned_count > 0;
    bool used_b[SLATE_MODULATION_ROUTE_COUNT]{};
    bool used_a[SLATE_MODULATION_ROUTE_COUNT]{};

    for (uint8_t i = 0; i < pinned_count && plan.routes.total_count < morph_mod_route_union_capacity; ++i) {
        plan.routes.entries[plan.routes.total_count++] = {
            pinned[i].source, pinned[i].destination, route_kind_a_pinned, pinned[i].slot,
            pinned[i].depth, pinned[i].depth
        };
    }

    uint8_t matched_count = 0;
    for (uint8_t ia = 0; ia < count_a; ++ia) {
        for (uint8_t ib = 0; ib < count_b; ++ib) {
            if (used_b[ib]) continue;
            if (routes_a[ia].source == routes_b[ib].source &&
                routes_a[ia].destination == routes_b[ib].destination) {
                used_a[ia] = true;
                used_b[ib] = true;
                if (plan.routes.total_count < morph_mod_route_union_capacity)
                    plan.routes.entries[plan.routes.total_count++] = {
                        routes_a[ia].source, routes_a[ia].destination, route_kind_union_fade, 0,
                        routes_a[ia].depth, routes_b[ib].depth
                    };
                ++matched_count;
                break;
            }
        }
    }
    const uint8_t unmatched_a = static_cast<uint8_t>(count_a - matched_count);
    const uint8_t unmatched_b = static_cast<uint8_t>(count_b - matched_count);
    const uint8_t unique_total =
        static_cast<uint8_t>(pinned_count + matched_count + unmatched_a + unmatched_b);
    plan.routes.over_eight = unique_total > SLATE_MODULATION_ROUTE_COUNT;
    const uint8_t kind_a = plan.routes.over_eight ? route_kind_a_only : route_kind_union_fade;
    const uint8_t kind_b = plan.routes.over_eight ? route_kind_b_only : route_kind_union_fade;

    for (uint8_t ia = 0; ia < count_a; ++ia) {
        if (used_a[ia]) continue;
        if (plan.routes.total_count < morph_mod_route_union_capacity)
            plan.routes.entries[plan.routes.total_count++] = {
                routes_a[ia].source, routes_a[ia].destination, kind_a, 0, routes_a[ia].depth, morph_amount_min
            };
    }
    for (uint8_t ib = 0; ib < count_b; ++ib) {
        if (used_b[ib]) continue;
        if (plan.routes.total_count < morph_mod_route_union_capacity)
            plan.routes.entries[plan.routes.total_count++] = {
                routes_b[ib].source, routes_b[ib].destination, kind_b, 0, morph_amount_min, routes_b[ib].depth
            };
    }
    if (plan.route_fields_differ || count_a > 0 || count_b > 0) {
        bool identical_active = count_a == count_b;
        for (uint8_t i = 0; identical_active && i < count_a; ++i) {
            identical_active = routes_a[i].source == routes_b[i].source &&
                               routes_a[i].destination == routes_b[i].destination &&
                               routes_a[i].depth == routes_b[i].depth;
        }
        if (!identical_active) plan.sections.mod_routes = true;
    }
    return true;
}

void build_morph_plan(const preset::Sound& a, const preset::Sound& b, const MorphParameterClasses& table,
                      MorphPlan& plan) {
    plan = {};
    while (!build_morph_plan_step(a, b, table, plan, SLATE_ENGINE_PARAMETER_MAX_COUNT)) {}
}

bool blend_morph_base(const preset::Sound& a, const preset::Sound& b, const MorphPlan& plan, float& m,
                      bool& snap_high, slate_parameter_value* out_values, bool& interpolated) {
    interpolated = false;
    if (out_values == nullptr) return false;
    const auto* layout = generated_parameter_layout_for_engine(a.engine);
    if (layout == nullptr) return false;
    if (!std::isfinite(m)) m = morph_amount_min;
    m = std::clamp(m, morph_amount_min, morph_amount_max);

    if (a.engine != b.engine || m <= morph_amount_min) {
        snap_high = false;
        std::memcpy(out_values, a.values, layout->count * sizeof(*out_values));
        return true;
    }
    if (m >= morph_amount_max) {
        snap_high = true;
        std::memcpy(out_values, b.values, layout->count * sizeof(*out_values));
        // B's MORPH rows are ignored: matching routes come from A, differing routes from the plan.
        if (!plan.routes.has_morph_rows) return true;
        if (plan.sections.mod_routes) write_plan_routes(layout, plan, m, snap_high, out_values);
        else copy_route_slots(layout, a.values, out_values);
        return true;
    }

    if (snap_high) {
        if (m <= morph_snap_fall_threshold) snap_high = false;
    } else {
        if (m >= morph_snap_rise_threshold) snap_high = true;
    }

    std::memcpy(out_values, a.values, layout->count * sizeof(*out_values));

    for (uint16_t k = 0; k < plan.diff_count; ++k) {
        const uint16_t idx = plan.diff_indices[k];
        const auto* d = layout->parameters[idx];
        if (d->morph_kind == SLATE_PARAMETER_MORPH_NATIVE) {
            const float va = a.values[idx].continuous;
            const float vb = b.values[idx].continuous;
            float blended = std::clamp(va + m * (vb - va), d->minimum, d->maximum);
            if (d->active_minimum > d->minimum && blended > d->minimum && blended < d->active_minimum)
                blended = d->active_minimum;
            out_values[idx].continuous = blended;
        } else if (d->morph_kind == SLATE_PARAMETER_MORPH_SNAP) {
            out_values[idx] = snap_high ? b.values[idx] : a.values[idx];
        }
    }
    if (plan.sections.mod_routes) write_plan_routes(layout, plan, m, snap_high, out_values);
    interpolated = true;
    return true;
}

void blend_morph_scales(EngineId engine, const MorphPlan& plan, float m, slate_parameter_value* out_values,
                        uint8_t first, uint8_t end) {
    const auto* layout = generated_parameter_layout_for_engine(engine);
    for (uint8_t s = first; s < end && s < plan.scale_count; ++s) {
        const auto& entry = plan.scale_entries[s];
        const auto* d = layout->parameters[entry.local_index];
        const float interp_index = entry.index_a + m * (entry.index_b - entry.index_a);
        out_values[entry.local_index].continuous = editor_scale_index_to_value(*d, interp_index);
    }
}

void constrain_blend_utility(EngineId engine, slate_parameter_value* out_values) {
    const auto* layout = generated_parameter_layout_for_engine(engine);
    const uint16_t base_idx = layout->local_indices[SLATE_PARAMETER_FILTER_UTILITY_BASE];
    const uint16_t width_idx = layout->local_indices[SLATE_PARAMETER_FILTER_UTILITY_WIDTH];
    if (base_idx >= layout->count || width_idx >= layout->count) return;
    UtilityFilterPrepared utility{};
    UtilityFilterRequest request{out_values[base_idx].continuous, out_values[width_idx].continuous};
    if (utility.constrain(request)) {
        out_values[base_idx].continuous = request.base;
        out_values[width_idx].continuous = request.width;
    }
}

bool blend_morph_sound(const preset::Sound& a, const preset::Sound& b, const MorphPlan& plan,
                       float m, bool& snap_high, slate_parameter_value* out_values) {
    bool interpolated = false;
    if (!blend_morph_base(a, b, plan, m, snap_high, out_values, interpolated)) return false;
    if (interpolated) {
        blend_morph_scales(a.engine, plan, m, out_values, 0, plan.scale_count);
        constrain_blend_utility(a.engine, out_values);
    }
    return true;
}

void PresetMorph::initialize(SynthesisRuntime& synthesis) {
    store_.classes.build();
    for (uint8_t t = 0; t < timbre_count; ++t) {
        store_.timbres[t] = {};
        store_.timbres[t].a_revision = 1u;
        synthesis.set_morph_span(t, &store_.timbres[t].span);
        sync_authored_from_snapshot(t, synthesis, false);
    }
    std::memset(store_.blend_scratch, 0, sizeof(store_.blend_scratch));
}

void PresetMorph::sync_authored_from_snapshot(uint8_t timbre, const SynthesisRuntime& synthesis, bool mark_a_dirty) {
    if (timbre >= timbre_count) return;
    const auto* active = synthesis.active_controls(timbre);
    const auto engine = synthesis.bound_engine(timbre);
    const auto* layout = generated_parameter_layout_for_engine(engine);
    if (active == nullptr || layout == nullptr) return;
    auto& state = store_.timbres[timbre];
    state.authored_a = {};
    state.authored_a.engine = engine;
    std::memcpy(state.authored_a.values, active->values, layout->count * sizeof(slate_parameter_value));
    if (mark_a_dirty) ++state.a_revision;
    rebuild_plan_and_bank_status(timbre);
}

bool PresetMorph::active_for_audio(uint8_t timbre) const {
    if (timbre >= timbre_count) return false;
    const auto& t = store_.timbres[timbre];
    return t.b_loaded && !t.engine_mismatch && !t.b_missing && !t.b_banks_pending && !t.audition_bypass;
}

PreparedControls PresetMorph::editable_view(uint8_t timbre, const ControlSnapshot& published) const {
    auto view = published.view();
    if (active_for_audio(timbre) && store_.timbres[timbre].authored_a.engine == published.modulation.engine_id)
        view.values = store_.timbres[timbre].authored_a.values;
    return view;
}

MorphState PresetMorph::state(uint8_t timbre) const {
    if (timbre >= timbre_count) return MorphState::unloaded;
    const auto& t = store_.timbres[timbre];
    if (!t.b_address.linked()) return MorphState::unloaded;
    if (t.b_missing) return MorphState::missing;
    if (!t.b_loaded) return MorphState::unloaded;
    if (t.engine_mismatch) return MorphState::engine_mismatch;
    return MorphState::active;
}

bool PresetMorph::read_authored_parameter(uint8_t timbre, uint32_t parameter, slate_parameter_value& value) const {
    if (timbre >= timbre_count || parameter >= SLATE_PARAMETER_COUNT) return false;
    if (parameter == SLATE_PARAMETER_MORPH_AMOUNT) {
        value.continuous = store_.timbres[timbre].target_m;
        return true;
    }
    const auto& a = store_.timbres[timbre].authored_a;
    const auto* layout = generated_parameter_layout_for_engine(a.engine);
    if (layout == nullptr) return false;
    const uint16_t index = layout->local_indices[parameter];
    if (index >= layout->count) return false;
    value = a.values[index];
    return true;
}

ControlStageStatus PresetMorph::edit_authored_parameter(uint8_t timbre, uint32_t parameter, slate_parameter_value value,
                                                        const UtilityFilterPrepared* preprepared_utility) {
    if (timbre >= timbre_count || parameter >= SLATE_PARAMETER_COUNT) return ControlStageStatus::invalid_value;
    if (!slate_parameter_validate(parameter, value)) return ControlStageStatus::invalid_value;
    auto& state = store_.timbres[timbre];
    const auto* layout = generated_parameter_layout_for_engine(state.authored_a.engine);
    if (layout == nullptr) return ControlStageStatus::invalid_value;
    const uint16_t index = layout->local_indices[parameter];
    if (index >= layout->count) return ControlStageStatus::invalid_value;

    const auto* d = layout->parameters[index];
    if (same_param_value(*d, state.authored_a.values[index], value)) return ControlStageStatus::unchanged;

    state.authored_a.values[index] = value;
    if (SynthesisRuntime::is_utility_parameter(parameter)) {
        const uint16_t base_idx = layout->local_indices[SLATE_PARAMETER_FILTER_UTILITY_BASE];
        const uint16_t width_idx = layout->local_indices[SLATE_PARAMETER_FILTER_UTILITY_WIDTH];
        if (base_idx < layout->count && width_idx < layout->count) {
            if (preprepared_utility != nullptr && preprepared_utility->ready()) {
                const auto req = preprepared_utility->request();
                state.authored_a.values[base_idx].continuous = req.base;
                state.authored_a.values[width_idx].continuous = req.width;
            } else {
                UtilityFilterPrepared utility{};
                UtilityFilterRequest req{state.authored_a.values[base_idx].continuous,
                                         state.authored_a.values[width_idx].continuous};
                if (utility.constrain(req)) {
                    state.authored_a.values[base_idx].continuous = req.base;
                    state.authored_a.values[width_idx].continuous = req.width;
                }
            }
        }
    }
    ++state.a_revision;
    state.dirty_sections |= category_sections(store_.classes.bits[layout - slate_engine_parameter_layouts][index]);
    if (state.b_loaded && !state.engine_mismatch) {
        state.plan.cursor = 0;
        state.plan_stale = true;
        if ((store_.classes.bits[layout - slate_engine_parameter_layouts][index] & morph_class_bank_request) != 0)
            state.b_banks_distinct = owns_banks(state.authored_a.engine) &&
                !bank_requests_equal(engine_bank_request(state.authored_a.engine, state.authored_a.values),
                                     engine_bank_request(state.morph_b.engine, state.morph_b.values));
        if (state.target_m > morph_amount_min || state.published_m > morph_amount_min) {
            state.staging_active = false;
            state.needs_reblend = true;
        }
    }
    return ControlStageStatus::staged;
}

void PresetMorph::sync_authored_utility(uint8_t timbre, const SynthesisRuntime& synthesis) {
    if (timbre >= timbre_count) return;
    const auto* pending = synthesis.pending_controls(timbre);
    const auto* snapshot = pending != nullptr ? pending : synthesis.active_controls(timbre);
    if (snapshot == nullptr) return;
    const auto* layout = snapshot->modulation.layout;
    if (layout == nullptr || layout->engine_mask != generated_parameter_layout_for_engine(store_.timbres[timbre].authored_a.engine)->engine_mask)
        return;
    const uint16_t base_idx = layout->local_indices[SLATE_PARAMETER_FILTER_UTILITY_BASE];
    const uint16_t width_idx = layout->local_indices[SLATE_PARAMETER_FILTER_UTILITY_WIDTH];
    if (base_idx < layout->count && width_idx < layout->count) {
        store_.timbres[timbre].authored_a.values[base_idx] = snapshot->values[base_idx];
        store_.timbres[timbre].authored_a.values[width_idx] = snapshot->values[width_idx];
    }
}

void PresetMorph::forget_b_sound(TimbreMorphState& state) {
    state.b_loaded = false;
    state.engine_mismatch = false;
    state.b_missing = false;
    state.b_banks_distinct = false;
    state.b_banks_pending = false;
    state.b_name = {};
    state.plan = {};
    state.plan_stale = false;
}

bool PresetMorph::set_target(uint8_t timbre, float amount) {
    if (timbre >= timbre_count || !std::isfinite(amount)) return false;
    amount = std::clamp(amount, morph_amount_min, morph_amount_max);
    auto& state = store_.timbres[timbre];
    if (state.target_m == amount) return false;
    state.target_m = amount;
    ++state.morph_revision;
    return true;
}

void PresetMorph::adopt_project_sound(uint8_t timbre, const preset::Sound& sound, preset::CatalogAddress b_address,
                                      float amount) {
    if (timbre >= timbre_count) return;
    auto& state = store_.timbres[timbre];
    state.authored_a = sound;
    state.pending_blend_generation = 0;
    state.published_m = morph_amount_min;
    state.snap_high = false;
    state.b_address = b_address;
    state.target_m = std::isfinite(amount) ? std::clamp(amount, morph_amount_min, morph_amount_max) : morph_amount_min;
    forget_b_sound(state);
    state.staging_active = false;
    state.dirty_sections = SectionMask::all();
}

void PresetMorph::set_b_sound(uint8_t timbre, preset::CatalogAddress address, const preset::ProgramName& name,
                              const preset::Sound& sound, bool mark_dirty) {
    if (timbre >= timbre_count) return;
    auto& state = store_.timbres[timbre];
    state.b_address = address;
    state.b_name = name;
    state.morph_b = sound;
    state.b_loaded = true;
    state.b_missing = false;
    state.staging_active = false;
    state.dirty_sections = SectionMask::all();
    if (mark_dirty) ++state.morph_revision;
    rebuild_plan_and_bank_status(timbre);
    if (!state.engine_mismatch && state.target_m > morph_amount_min) state.needs_reblend = true;
}

void PresetMorph::set_b_missing(uint8_t timbre, preset::CatalogAddress address) {
    if (timbre >= timbre_count) return;
    auto& state = store_.timbres[timbre];
    state.b_address = address;
    forget_b_sound(state);
    state.b_missing = address.linked();
    if (state.published_m > morph_amount_min) state.needs_reblend = true;
}

void PresetMorph::clear_b(uint8_t timbre, bool mark_dirty) {
    if (timbre >= timbre_count) return;
    auto& state = store_.timbres[timbre];
    const bool had_anything = state.b_address.linked() || state.b_loaded || state.target_m != morph_amount_min;
    state.b_address = {};
    forget_b_sound(state);
    state.morph_b = {};
    state.target_m = morph_amount_min;
    state.staging_active = false;
    state.dirty_sections = SectionMask::all();
    if (state.published_m > morph_amount_min) state.needs_reblend = true;
    if (mark_dirty && had_anything) ++state.morph_revision;
}

void PresetMorph::set_authored_sound(uint8_t timbre, const preset::Sound& sound, bool mark_a_dirty,
                                     bool reset_published_m) {
    if (timbre >= timbre_count) return;
    auto& state = store_.timbres[timbre];
    state.authored_a = sound;
    state.pending_blend_generation = 0;
    if (mark_a_dirty) ++state.a_revision;
    if (reset_published_m) {
        state.published_m = morph_amount_min;
        state.snap_high = false;
    }
    state.staging_active = false;
    state.dirty_sections = SectionMask::all();
    rebuild_plan_and_bank_status(timbre);
    if (state.b_loaded && !state.engine_mismatch && state.target_m > morph_amount_min)
        state.needs_reblend = true;
}

void PresetMorph::set_audition_bypass(uint8_t timbre, bool bypass) {
    if (timbre >= timbre_count) return;
    auto& state = store_.timbres[timbre];
    if (state.audition_bypass == bypass) return;
    state.audition_bypass = bypass;
    state.staging_active = false;
    state.pending_blend_generation = 0;
    state.dirty_sections = SectionMask::all();
    if (!bypass && state.b_loaded && !state.engine_mismatch) {
        state.published_m = morph_amount_min;
        state.snap_high = false;
        if (state.b_banks_distinct) state.b_banks_pending = true;
        if (state.target_m > morph_amount_min) state.needs_reblend = true;
    }
}

ControlStageStatus PresetMorph::stage_bank_edit(uint8_t timbre, uint32_t parameter, slate_parameter_value value,
                                                SynthesisRuntime& synthesis, const WavetableSet* banks) {
    auto& state = store_.timbres[timbre];
    const auto* engine = ProductionEngineSet::find(state.authored_a.engine);
    if (engine == nullptr) return ControlStageStatus::engine_unavailable;
    const auto& layout = *engine->parameter_layout;
    const uint16_t index = layout.local_indices[parameter];
    if (index >= layout.count) return ControlStageStatus::invalid_value;
    std::memcpy(store_.blend_scratch, state.authored_a.values, layout.count * sizeof(slate_parameter_value));
    store_.blend_scratch[index] = value;
    state.staging_active = false;
    uint8_t bank_transition_mask = 0;
    for (uint8_t slot = 0; slot < engine->banks->count; ++slot)
        if (synthesis.bank_transition_active(timbre, slot)) bank_transition_mask |= bank_slot_mask(slot);
    return synthesis.stage_morph(timbre, state.authored_a.engine, store_.blend_scratch, layout.count,
                                 SectionMask::all(), nullptr, bank_transition_mask, banks, true);
}

void PresetMorph::finish_bank_edit(uint8_t timbre) {
    auto& state = store_.timbres[timbre];
    if (!state.b_loaded || state.engine_mismatch) return;
    state.published_m = morph_amount_min;
    state.snap_high = false;
    state.staging_active = false;
    state.dirty_sections = SectionMask::all();
    state.b_banks_pending = state.b_banks_distinct && !state.audition_bypass;
    if (state.target_m > morph_amount_min) state.needs_reblend = true;
}

bool PresetMorph::blend_at_target(uint8_t timbre, slate_parameter_value* out) const {
    if (timbre >= timbre_count || !active_for_audio(timbre)) return false;
    const auto& state = store_.timbres[timbre];
    if (state.plan_stale) return false;
    bool snap = state.snap_high;
    return blend_morph_sound(state.authored_a, state.morph_b, state.plan, state.target_m, snap, out);
}

void PresetMorph::rebuild_plan_and_bank_status(uint8_t timbre) {
    auto& state = store_.timbres[timbre];
    if (!state.b_loaded) {
        state.engine_mismatch = false;
        state.b_banks_distinct = false;
        state.b_banks_pending = false;
        state.plan = {};
        state.plan_stale = false;
        return;
    }
    state.engine_mismatch = state.morph_b.engine != state.authored_a.engine;
    if (state.engine_mismatch) {
        state.b_banks_distinct = false;
        state.b_banks_pending = false;
        state.plan = {};
        state.plan_stale = false;
        if (state.published_m > morph_amount_min) state.needs_reblend = true;
        return;
    }
    state.plan.cursor = 0;
    state.plan_stale = true;
    state.b_banks_distinct = owns_banks(state.authored_a.engine) &&
        !bank_requests_equal(engine_bank_request(state.authored_a.engine, state.authored_a.values),
                             engine_bank_request(state.morph_b.engine, state.morph_b.values));
    state.b_banks_pending = state.b_banks_distinct && !state.audition_bypass;
}

void PresetMorph::refresh_span(uint8_t timbre) {
    auto& state = store_.timbres[timbre];
    const uint32_t serial = active_for_audio(timbre) && !state.plan_stale && state.plan.routes.morph_routed
        ? state.plan_serial : 0u;
    if (serial == state.span_serial) return;
    const bool was_active = state.span_serial != 0;
    state.span_serial = serial;
    auto& span = state.span;
    span.engine = EngineId::unbound;
    span.count = 0;
    span.amount = state.published_m;
    ++span.revision;
    if (serial != 0) {
        const auto* layout = generated_parameter_layout_for_engine(state.authored_a.engine);
        float distances[modulation_destination_capacity]{};
        for (uint16_t k = 0; k < state.plan.diff_count; ++k) {
            const uint16_t local = state.plan.diff_indices[k];
            const auto parameter = static_cast<uint32_t>(layout->parameters[local] - slate_parameters);
            MorphTarget target{};
            if (!prepare_morph_target(layout->engine_mask, parameter, state.authored_a.values[local],
                                      state.morph_b.values[local], target)) continue;
            const auto& descriptor = slate_parameters[parameter];
            const float distance = std::fabs(target.b - target.a) /
                (descriptor.composition_maximum - descriptor.composition_minimum);
            uint8_t slot = span.count;
            while (slot > 0 && distances[slot - 1] < distance) --slot;
            if (slot == modulation_destination_capacity) continue;
            const uint8_t last = std::min<uint8_t>(span.count, modulation_destination_capacity - 1);
            for (uint8_t i = last; i > slot; --i) {
                span.targets[i] = span.targets[i - 1];
                distances[i] = distances[i - 1];
            }
            span.targets[slot] = target;
            distances[slot] = distance;
            if (span.count < modulation_destination_capacity) ++span.count;
        }
        span.engine = state.authored_a.engine;
    }
    if (serial != 0 || was_active) state.needs_reblend = true;
}

bool PresetMorph::step_foreground(SynthesisRuntime& synthesis, WavetableResidency& residency, uint32_t now_us) {
    for (uint8_t t = 0; t < timbre_count; ++t)
        if (!store_.timbres[t].staging_active) refresh_span(t);
    for (uint8_t t = 0; t < timbre_count; ++t)
        if (store_.timbres[t].staging_active) return step_timbre(t, synthesis, residency, now_us);
    for (uint8_t t = 0; t < timbre_count; ++t)
        if (step_timbre(t, synthesis, residency, now_us)) return true;
    return false;
}

bool PresetMorph::adopt_published_a(uint8_t timbre, const SynthesisRuntime& synthesis) {
    auto& state = store_.timbres[timbre];
    const auto* active = synthesis.active_controls(timbre);
    const auto* layout = generated_parameter_layout_for_engine(state.authored_a.engine);
    if (active == nullptr || layout == nullptr || synthesis.bound_engine(timbre) != state.authored_a.engine)
        return false;
    bool differs = false;
    for (uint16_t i = 0; i < layout->count && !differs; ++i)
        differs = state.authored_a.values[i].discrete != active->values[i].discrete;
    if (!differs) return false;
    std::memcpy(state.authored_a.values, active->values, layout->count * sizeof(slate_parameter_value));
    rebuild_plan_and_bank_status(timbre);
    return true;
}

bool PresetMorph::step_timbre(uint8_t timbre, SynthesisRuntime& synthesis, WavetableResidency& residency,
                              uint32_t now_us) {
    if (timbre >= timbre_count) return false;
    auto& state = store_.timbres[timbre];
    if (state.pending_blend_generation != 0 &&
        synthesis.sound_revision(timbre) >= state.pending_blend_generation) {
        ++state.adopted_blend_revisions;
        state.pending_blend_generation = 0;
    }
    if (state.plan_stale) {
        if (state.plan.cursor == 0) state.plan = {};
        state.plan_stale = !build_morph_plan_step(state.authored_a, state.morph_b, store_.classes, state.plan,
                                                  morph_plan_parameters_per_slice);
        if (!state.plan_stale) {
            if (++state.plan_serial == 0u) state.plan_serial = 1u;
            refresh_span(timbre);
        }
        return true;
    }
    if (state.audition_bypass) return false;

    const float desired_m = active_for_audio(timbre) ? state.target_m : morph_amount_min;
    if (!state.staging_active) {
        if (!state.needs_reblend &&
            (std::fabs(desired_m - state.published_m) < morph_reblend_quantum ||
             static_cast<int32_t>(now_us - state.next_reblend_us) < 0))
            return false;
        if (synthesis.sound_busy(timbre)) return false;
        // A pending authored edit can already be newer than the zero-amount snapshot.
        if (!state.needs_reblend && state.published_m == morph_amount_min && desired_m > morph_amount_min &&
            adopt_published_a(timbre, synthesis))
            return true;
        state.staging_m = desired_m;
        bool interpolated = false;
        if (!blend_morph_base(state.authored_a, state.morph_b, state.plan, state.staging_m,
                              state.snap_high, store_.blend_scratch, interpolated))
            return false;
        state.next_reblend_us = now_us + morph_reblend_interval_us;
        state.span.amount = state.staging_m;
        state.staging_active = true;
        state.blend_scales_pending = interpolated;
        state.blend_scale_cursor = 0;
        return true;
    }
    if (state.blend_scales_pending) {
        const uint8_t end = static_cast<uint8_t>(std::min<uint32_t>(
            state.blend_scale_cursor + morph_blend_scales_per_slice, state.plan.scale_count));
        blend_morph_scales(state.authored_a.engine, state.plan, state.staging_m, store_.blend_scratch,
                           state.blend_scale_cursor, end);
        state.blend_scale_cursor = end;
        if (end == state.plan.scale_count) {
            constrain_blend_utility(state.authored_a.engine, store_.blend_scratch);
            state.blend_scales_pending = false;
        }
        return true;
    }

    const auto* engine = ProductionEngineSet::find(state.authored_a.engine);
    if (engine == nullptr) {
        state.staging_active = false;
        state.span.amount = state.published_m;
        return false;
    }

    const WavetableSet* banks = nullptr;
    uint8_t bank_transition_mask = 0;
    const bool use_b_banks = state.b_banks_distinct && state.snap_high && active_for_audio(timbre);
    const bool other_holds_b_banks = store_.timbres[timbre ^ 1].b_banks_distinct;
    const bool should_release_morph = owns_banks(state.authored_a.engine) && !state.b_banks_distinct &&
        !other_holds_b_banks && residency.morph_holding();
    if (owns_banks(state.authored_a.engine)) {
        if (state.b_banks_distinct || should_release_morph) {
            if (residency.retiring()) return false;
            banks = &residency.morph_banks(use_b_banks);
        } else {
            banks = &residency.published();
        }
        for (uint8_t slot = 0; slot < engine->banks->count; ++slot)
            if (synthesis.bank_transition_active(timbre, slot))
                bank_transition_mask |= bank_slot_mask(slot);
    }

    const SectionMask sections = state.plan.sections | state.dirty_sections;
    const auto status = synthesis.stage_morph(timbre, state.authored_a.engine, store_.blend_scratch,
                                              engine->parameter_layout->count, sections, nullptr,
                                              bank_transition_mask, banks, true);
    if (status == ControlStageStatus::prepare_pending) {
        state.staging_active = true;
        return true;
    }
    if (status == ControlStageStatus::bank_busy) return false;

    state.staging_active = false;
    if (status != ControlStageStatus::staged && status != ControlStageStatus::unchanged)
        state.span.amount = state.published_m;
    if (status == ControlStageStatus::staged || status == ControlStageStatus::unchanged) {
        if (status == ControlStageStatus::staged)
            state.pending_blend_generation = synthesis.pending_sound_revision(timbre);
        state.published_m = state.staging_m;
        state.needs_reblend = false;
        state.dirty_sections = {};
        if (owns_banks(state.authored_a.engine)) {
            if (state.b_banks_distinct && status == ControlStageStatus::staged) {
                residency.switch_published_morph(use_b_banks);
            } else if (should_release_morph) {
                residency.release_morph();
            }
        }
        return status == ControlStageStatus::staged;
    }
    return false;
}
}
