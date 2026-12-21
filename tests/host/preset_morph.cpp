/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "host_test.h"
#include "preset_morph.h"
#include "engine_banks.h"
#include "modulation_program.h"
#include "parameter_controls.h"
#include "production_engines.h"
#include "synthesis_runtime.h"
#include "wavetable_residency.h"
#include "usb_host_port.h"
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>

extern "C" {
uint32_t slate_platform_interrupt_save(void) { return 0; }
void slate_platform_interrupt_restore(uint32_t) {}
uint32_t slate_platform_time_us(void) { return 0; }
void slate_host_port_init(uint32_t) {}
struct slate_host_port slate_host_port_step(uint32_t) { return {0, false, false, true}; }
bool slate_host_link_current(uint32_t) { return false; }
void slate_host_port_reset(bool) {}
bool slate_host_quiescent(void) { return true; }
bool slate_host_submit(const struct slate_host_packet*, const uint8_t*, uint8_t*) { return false; }
bool slate_host_reap(struct slate_host_completion*) { return false; }
void slate_host_cancel(uint32_t) {}
}

namespace {
uint32_t host_now_us = 0;

uint32_t next_interval() { return host_now_us += slate::morph_reblend_interval_us; }


const slate::MorphParameterClasses& morph_classes() {
    static slate::MorphParameterClasses classes{};
    static const bool built = (classes.build(), true);
    static_cast<void>(built);
    return classes;
}
using namespace slate;

preset::Sound default_sound(EngineId engine, uint32_t context) {
    preset::Sound sound{};
    sound.engine = engine;
    const auto* layout = generated_parameter_layout_for_engine(engine);
    assert(layout != nullptr);
    for (uint16_t i = 0; i < layout->count; ++i) {
        const auto pid = static_cast<uint32_t>(layout->parameters[i] - slate_parameters);
        assert(slate_parameter_default(pid, context, &sound.values[i]));
    }
    return sound;
}

void set_field(preset::Sound& sound, uint32_t pid, slate_parameter_value value) {
    const auto* layout = generated_parameter_layout_for_engine(sound.engine);
    assert(layout != nullptr);
    const auto idx = layout->local_indices[pid];
    assert(idx < layout->count);
    sound.values[idx] = value;
}

slate_parameter_value get_field(const preset::Sound& sound, uint32_t pid) {
    const auto* layout = generated_parameter_layout_for_engine(sound.engine);
    assert(layout != nullptr);
    const auto idx = layout->local_indices[pid];
    assert(idx < layout->count);
    return sound.values[idx];
}

bool same_sound_values(const preset::Sound& a, const slate_parameter_value* b, uint16_t count) {
    for (uint16_t i = 0; i < count; ++i) {
        if (std::memcmp(&a.values[i], &b[i], sizeof(slate_parameter_value)) != 0) return false;
    }
    return true;
}

void set_route_row(preset::Sound& sound, uint8_t row, int32_t source, int32_t destination, float depth) {
    slate_parameter_value src{}, dst{};
    src.discrete = source;
    dst.discrete = destination;
    set_field(sound, slate_modulation_route_source_parameters[row], src);
    set_field(sound, slate_modulation_route_destination_parameters[row], dst);
    set_field(sound, slate_modulation_route_depth_parameters[row], {depth});
}

uint8_t morph_route_rows(const slate_engine_parameter_layout* layout, const slate_parameter_value* values,
                         int32_t& source, float& depth) {
    uint8_t count = 0;
    for (uint8_t row = 0; row < SLATE_MODULATION_ROUTE_COUNT; ++row) {
        const auto dst_idx = layout->local_indices[slate_modulation_route_destination_parameters[row]];
        if (dst_idx >= layout->count ||
            values[dst_idx].discrete != SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_MORPH) continue;
        const auto src_idx = layout->local_indices[slate_modulation_route_source_parameters[row]];
        const auto dep_idx = layout->local_indices[slate_modulation_route_depth_parameters[row]];
        source = values[src_idx].discrete;
        depth = values[dep_idx].continuous;
        ++count;
    }
    return count;
}

SLATE_TEST(test_endpoints_all_engines) {
    struct Entry { EngineId id; uint32_t context; uint32_t continuous_param; uint32_t enum_param; };
    const Entry entries[] = {
        {EngineId::acid, SLATE_CONTEXT_ACID_INITIAL, SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF, SLATE_PARAMETER_ENGINE_ACID_OSC_WAVEFORM},
        {EngineId::subtractive, SLATE_CONTEXT_SUB_NEUTRAL, SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF, SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_TYPE},
        {EngineId::wavetable, SLATE_CONTEXT_WAVETABLE_NEUTRAL, SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF, SLATE_PARAMETER_ENGINE_WT_OSC1_FRAME},
        {EngineId::fm, SLATE_CONTEXT_FM_NEUTRAL, SLATE_PARAMETER_ENGINE_FM_OP1_LEVEL, SLATE_PARAMETER_ENGINE_FM_ALGORITHM},
        {EngineId::kick, SLATE_CONTEXT_KICK_NEUTRAL, SLATE_PARAMETER_ENGINE_KICK_SWEEP_DROP, SLATE_PARAMETER_ENGINE_KICK_BODY_HP_MODE},
    };
    for (const auto& e : entries) {
        const auto* layout = generated_parameter_layout_for_engine(e.id);
        assert(layout != nullptr);
        preset::Sound a = default_sound(e.id, e.context);
        preset::Sound b = default_sound(e.id, e.context);
        set_field(b, e.continuous_param, {slate_parameters[e.continuous_param].maximum});
        slate_parameter_value ev{};
        ev.discrete = static_cast<int32_t>(slate_parameters[e.enum_param].maximum);
        set_field(b, e.enum_param, ev);
        set_field(b, SLATE_PARAMETER_ENV_MOD1_ATTACK_DURATION, {slate_parameters[SLATE_PARAMETER_ENV_MOD1_ATTACK_DURATION].maximum});

        MorphPlan plan{};
        build_morph_plan(a, b, morph_classes(), plan);
        assert(plan.sections.any());

        slate_parameter_value out[SLATE_ENGINE_PARAMETER_MAX_COUNT]{};
        bool snap_high = false;
        assert(blend_morph_sound(a, b, plan, 0.0f, snap_high, out));
        assert(!snap_high);
        assert(same_sound_values(a, out, layout->count));

        assert(blend_morph_sound(a, b, plan, 1.0f, snap_high, out));
        assert(snap_high);
        assert(same_sound_values(b, out, layout->count));
    }
}

SLATE_TEST(test_laws_and_hysteresis) {
    preset::Sound a = default_sound(EngineId::subtractive, SLATE_CONTEXT_SUB_NEUTRAL);
    preset::Sound b = default_sound(EngineId::subtractive, SLATE_CONTEXT_SUB_NEUTRAL);
    const auto* layout = generated_parameter_layout_for_engine(EngineId::subtractive);

    const uint32_t atk_id = SLATE_PARAMETER_ENV_AMP_ATTACK_DURATION;
    const auto& atk = slate_parameters[atk_id];
    set_field(a, atk_id, {atk.minimum});
    set_field(b, atk_id, {atk.maximum});

    const uint32_t lpf_id = SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_TYPE;
    slate_parameter_value lpf_a{}, lpf_b{};
    lpf_a.discrete = 0;
    lpf_b.discrete = 1;
    set_field(a, lpf_id, lpf_a);
    set_field(b, lpf_id, lpf_b);

    set_field(a, SLATE_PARAMETER_FILTER_UTILITY_BASE, {200.0f});
    set_field(a, SLATE_PARAMETER_FILTER_UTILITY_WIDTH, {1.0f});
    set_field(b, SLATE_PARAMETER_FILTER_UTILITY_BASE, {4000.0f});
    set_field(b, SLATE_PARAMETER_FILTER_UTILITY_WIDTH, {3.0f});

    MorphPlan plan{};
    build_morph_plan(a, b, morph_classes(), plan);

    slate_parameter_value out[SLATE_ENGINE_PARAMETER_MAX_COUNT]{};
    bool snap = false;
    assert(blend_morph_sound(a, b, plan, 0.50f, snap, out));
    assert(!snap);
    assert(out[layout->local_indices[lpf_id]].discrete == lpf_a.discrete);

    const float ed_a = editor_scale_value_to_index(atk, atk.minimum);
    const float ed_b = editor_scale_value_to_index(atk, atk.maximum);
    const float expected_atk = editor_scale_index_to_value(atk, 0.5f * (ed_a + ed_b));
    assert(std::fabs(out[layout->local_indices[atk_id]].continuous - expected_atk) < 1e-4f);

    // Coupled Utility constrain produces a valid pair.
    const float blended_base = out[layout->local_indices[SLATE_PARAMETER_FILTER_UTILITY_BASE]].continuous;
    const float blended_width = out[layout->local_indices[SLATE_PARAMETER_FILTER_UTILITY_WIDTH]].continuous;
    assert(slate_parameter_validate(SLATE_PARAMETER_FILTER_UTILITY_BASE, {blended_base}));
    assert(slate_parameter_validate(SLATE_PARAMETER_FILTER_UTILITY_WIDTH, {blended_width}));

    // Hysteresis thresholds: upward crossing at >= 0.51, downward crossing at <= 0.49.
    assert(blend_morph_sound(a, b, plan, 0.51f, snap, out));
    assert(snap);
    assert(out[layout->local_indices[lpf_id]].discrete == lpf_b.discrete);
    assert(blend_morph_sound(a, b, plan, 0.50f, snap, out));
    assert(snap);
    assert(out[layout->local_indices[lpf_id]].discrete == lpf_b.discrete);
    assert(blend_morph_sound(a, b, plan, 0.49f, snap, out));
    assert(!snap);
    assert(out[layout->local_indices[lpf_id]].discrete == lpf_a.discrete);
}

SLATE_TEST(test_semantic_mod_routes) {
    preset::Sound a = default_sound(EngineId::subtractive, SLATE_CONTEXT_SUB_NEUTRAL);
    preset::Sound b = default_sound(EngineId::subtractive, SLATE_CONTEXT_SUB_NEUTRAL);
    const auto* layout = generated_parameter_layout_for_engine(EngineId::subtractive);

    const auto set_route = [](preset::Sound& s, uint8_t row, int32_t src, int32_t dst, float depth) {
        slate_parameter_value vs{}, vd{};
        vs.discrete = src;
        vd.discrete = dst;
        set_field(s, slate_modulation_route_source_parameters[row], vs);
        set_field(s, slate_modulation_route_destination_parameters[row], vd);
        set_field(s, slate_modulation_route_depth_parameters[row], {depth});
    };

    const int32_t src_l1 = SLATE_PARAMETER_MOD_ROUTE_01_SOURCE_L1;
    const int32_t src_l2 = SLATE_PARAMETER_MOD_ROUTE_01_SOURCE_L2;
    const int32_t dst_cutoff = SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_LP_CUTOFF;
    const int32_t dst_res = SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_LP_RES;
    const int32_t dst_amp = SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_VCA_GAIN;

    // A has L1->Cutoff at row 0 (+0.4) and L2->Amp at row 1 (+0.5).
    // B has L1->Cutoff at row 5 (-0.6) and L1->Res at row 2 (+0.8). Combined unique <= 8.
    set_route(a, 0, src_l1, dst_cutoff, 0.4f);
    set_route(a, 1, src_l2, dst_amp, 0.5f);
    set_route(b, 5, src_l1, dst_cutoff, -0.6f);
    set_route(b, 2, src_l1, dst_res, 0.8f);

    MorphPlan plan{};
    build_morph_plan(a, b, morph_classes(), plan);
    assert(!plan.routes.over_eight);
    assert(plan.routes.total_count == 3);

    slate_parameter_value out[SLATE_ENGINE_PARAMETER_MAX_COUNT]{};
    bool snap = false;
    assert(blend_morph_sound(a, b, plan, 0.5f, snap, out));
    // Row 0 in blended output carries matched pair (0.4 + (-0.6))*0.5 = -0.1.
    assert(out[layout->local_indices[slate_modulation_route_source_parameters[0]]].discrete == src_l1);
    assert(out[layout->local_indices[slate_modulation_route_destination_parameters[0]]].discrete == dst_cutoff);
    assert(std::fabs(out[layout->local_indices[slate_modulation_route_depth_parameters[0]]].continuous - (-0.1f)) < 1e-5f);
    // Row 1 carries A-only faded to half (+0.25). Row 2 carries B-only faded to half (+0.4).
    assert(std::fabs(out[layout->local_indices[slate_modulation_route_depth_parameters[1]]].continuous - 0.25f) < 1e-5f);
    assert(std::fabs(out[layout->local_indices[slate_modulation_route_depth_parameters[2]]].continuous - 0.4f) < 1e-5f);

    // > 8 distinct routes fallback to midpoint snap crossfade.
    preset::Sound oa = default_sound(EngineId::subtractive, SLATE_CONTEXT_SUB_NEUTRAL);
    preset::Sound ob = default_sound(EngineId::subtractive, SLATE_CONTEXT_SUB_NEUTRAL);
    for (uint8_t r = 0; r < 6; ++r) {
        set_route(oa, r, src_l1, static_cast<int32_t>(r), 0.3f);
        set_route(ob, r, src_l2, static_cast<int32_t>(r + 1), -0.4f);
    }
    build_morph_plan(oa, ob, morph_classes(), plan);
    assert(plan.routes.over_eight);
}

SLATE_TEST(test_store_edit_and_mismatch) {
    MorphStore store{};
    static_assert(sizeof(MorphStore) <= morph_store_max_bytes, "MorphStore exceeds its SRAM2 allocation");
    PresetMorph morph{store};

    SynthesisRuntime synthesis{};
    synthesis.initialize();
    MidiService midi{};
    WavetableResidency residency{};
    const auto pump = [&] {
        slate_audio_frame audio[SLATE_AUDIO_BLOCK_FRAMES]{};
        for (int i = 0; i < 16; ++i) {
            (void)morph.step_foreground(synthesis, residency, next_interval());
            synthesis.render_audio(midi, audio, SLATE_AUDIO_BLOCK_FRAMES);
            if (!synthesis.sound_busy(0) && !morph.staging_active(0) && !morph.plan_pending(0) &&
                morph.published(0) == morph.target(0))
                break;
        }
    };

    preset::Sound a = default_sound(EngineId::subtractive, SLATE_CONTEXT_SUB_NEUTRAL);
    preset::Sound b = default_sound(EngineId::subtractive, SLATE_CONTEXT_SUB_NEUTRAL);
    set_field(b, SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF, {0.95f});
    morph.set_authored_sound(0, a, false, true);
    assert(morph.state(0) == MorphState::unloaded);

    preset::ProgramName bname{"PadB"};
    morph.set_b_sound(0, {1, 3}, bname, b, true);
    assert(morph.state(0) == MorphState::active);
    assert(morph.set_target(0, 0.5f));
    assert(morph.active_for_audio(0));
    assert(morph.edit_authored_parameter(0, SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_RESONANCE, {0.3f}) ==
           ControlStageStatus::staged);
    pump();
    assert(get_field(morph.authored_a(0), SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_RESONANCE).continuous == 0.3f);
    assert(!synthesis.sound_busy(0));

    // Authored A keeps original cutoff while synthesis holds blended cutoff.
    slate_parameter_value val{};
    assert(morph.read_authored_parameter(0, SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF, val));
    const float orig_a_cutoff = get_field(a, SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF).continuous;
    assert(std::fabs(val.continuous - orig_a_cutoff) < 1e-3f);
    const auto* active_cut = control_parameter(synthesis.active_controls(0)->view(),
                                               SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF);
    assert(active_cut != nullptr && active_cut->continuous > orig_a_cutoff);

    // Edit A while m = 0.5 -> updates A and re-blends.
    assert(morph.edit_authored_parameter(0, SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_RESONANCE, {0.4f}) ==
           ControlStageStatus::staged);
    assert(morph.edit_authored_parameter(0, SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_RESONANCE, {0.4f}) ==
           ControlStageStatus::unchanged);
    assert(morph.edit_authored_parameter(0, SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_RESONANCE, {-1.0f}) ==
           ControlStageStatus::invalid_value);
    assert(morph.read_authored_parameter(0, SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_RESONANCE, val));
    assert(std::fabs(val.continuous - 0.4f) < 1e-5f);
    pump();

    // The blend at the authored amount moves toward B while A, the amount and B stay unchanged.
    {
        const auto* sub = generated_parameter_layout_for_engine(EngineId::subtractive);
        slate_parameter_value blended[SLATE_ENGINE_PARAMETER_MAX_COUNT]{};
        const float target = morph.target(0);
        assert(morph.blend_at_target(0, blended));
        assert(blended[sub->local_indices[SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF]].continuous >
               orig_a_cutoff);
        assert(morph.target(0) == target && morph.state(0) == MorphState::active);
        assert(morph.read_authored_parameter(0, SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF, val));
        assert(val.continuous == orig_a_cutoff);
    }

    // Engine mismatch suspends B without crashing; switching back re-enables.
    preset::Sound c_acid = default_sound(EngineId::acid, SLATE_CONTEXT_ACID_INITIAL);
    morph.set_b_sound(0, {0, 5}, bname, c_acid, true);
    assert(morph.state(0) == MorphState::engine_mismatch);
    assert(!morph.active_for_audio(0));
}

SLATE_TEST(test_morph_starts_from_published_a) {
    MorphStore store{};
    PresetMorph morph{store};
    SynthesisRuntime synthesis{};
    synthesis.initialize();
    morph.initialize(synthesis);
    MidiService midi{};
    WavetableResidency residency{};
    const auto pump = [&] {
        slate_audio_frame audio[SLATE_AUDIO_BLOCK_FRAMES]{};
        for (int i = 0; i < 32; ++i) {
            (void)morph.step_foreground(synthesis, residency, next_interval());
            synthesis.render_audio(midi, audio, SLATE_AUDIO_BLOCK_FRAMES);
        }
    };
    constexpr uint32_t resonance = SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_RESONANCE;
    constexpr float live_resonance = 0.7f;
    // An edit that reaches the published sound without updating authored A.
    assert(synthesis.set_parameter(0, resonance, {live_resonance}) == ControlStageStatus::staged);
    pump();
    const auto* active = synthesis.active_controls(0);
    preset::Sound live{};
    live.engine = synthesis.bound_engine(0);
    std::memcpy(live.values, active->values, sizeof(live.values));
    morph.set_b_sound(0, {1, 3}, preset::ProgramName{"Live"}, live, true);
    assert(morph.set_target(0, 0.5f));
    pump();
    assert(morph.published(0) == 0.5f);
    const auto* blended = control_parameter(synthesis.active_controls(0)->view(), resonance);
    assert(blended != nullptr && blended->continuous == live_resonance);
}

SLATE_TEST(test_pinned_morph_routes) {
    const auto* layout = generated_parameter_layout_for_engine(EngineId::subtractive);
    assert(layout != nullptr);
    const int32_t src_l1 = SLATE_PARAMETER_MOD_ROUTE_01_SOURCE_L1;
    const int32_t src_l2 = SLATE_PARAMETER_MOD_ROUTE_01_SOURCE_L2;
    const int32_t dst_morph = SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_MORPH;
    const int32_t dst_cutoff = SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_LP_CUTOFF;
    const auto check_pinned = [&](const slate_parameter_value* values, float expected_depth) {
        int32_t source = -1;
        float depth = 0;
        assert(morph_route_rows(layout, values, source, depth) == 1);
        assert(source == src_l1);
        assert(std::fabs(depth - expected_depth) < 1e-6f);
    };

    preset::Sound a = default_sound(EngineId::subtractive, SLATE_CONTEXT_SUB_NEUTRAL);
    preset::Sound b = default_sound(EngineId::subtractive, SLATE_CONTEXT_SUB_NEUTRAL);
    set_route_row(a, 5, src_l1, dst_morph, 0.6f);
    set_route_row(a, 2, src_l1, dst_cutoff, 0.3f);
    set_route_row(b, 0, src_l2, dst_morph, -0.4f);
    set_route_row(b, 4, src_l1, dst_cutoff, -0.5f);

    MorphPlan plan{};
    build_morph_plan(a, b, morph_classes(), plan);
    assert(plan.routes.has_morph_rows);
    assert(plan.routes.total_count == 2);
    assert(plan.routes.entries[0].destination == dst_morph);
    assert(plan.routes.entries[0].source == src_l1);
    assert(plan.routes.entries[0].depth_a == 0.6f);
    assert(plan.sections.mod_routes);

    slate_parameter_value out[SLATE_ENGINE_PARAMETER_MAX_COUNT]{};
    bool snap = false;
    assert(blend_morph_sound(a, b, plan, 0.0f, snap, out));
    assert(same_sound_values(a, out, layout->count));
    check_pinned(out, 0.6f);
    for (const float m : {0.25f, 0.5f, 0.75f}) {
        snap = false;
        assert(blend_morph_sound(a, b, plan, m, snap, out));
        check_pinned(out, 0.6f);
        uint8_t cutoff_rows = 0;
        for (uint8_t row = 0; row < SLATE_MODULATION_ROUTE_COUNT; ++row) {
            const auto dst_idx = layout->local_indices[slate_modulation_route_destination_parameters[row]];
            if (out[dst_idx].discrete != dst_cutoff) continue;
            const auto dep_idx = layout->local_indices[slate_modulation_route_depth_parameters[row]];
            const float expected = 0.3f + m * (-0.5f - 0.3f);
            assert(std::fabs(out[dep_idx].continuous - expected) < 1e-6f);
            ++cutoff_rows;
        }
        assert(cutoff_rows == 1);
    }
    snap = false;
    assert(blend_morph_sound(a, b, plan, 1.0f, snap, out));
    assert(snap);
    check_pinned(out, 0.6f);
    uint8_t cutoff_rows = 0;
    for (uint8_t row = 0; row < SLATE_MODULATION_ROUTE_COUNT; ++row) {
        const auto dst_idx = layout->local_indices[slate_modulation_route_destination_parameters[row]];
        if (out[dst_idx].discrete != dst_cutoff) continue;
        const auto dep_idx = layout->local_indices[slate_modulation_route_depth_parameters[row]];
        assert(std::fabs(out[dep_idx].continuous - (-0.5f)) < 1e-6f);
        ++cutoff_rows;
    }
    assert(cutoff_rows == 1);

    // Hysteresis spans keep the pinned A row at full depth.
    preset::Sound ha = default_sound(EngineId::subtractive, SLATE_CONTEXT_SUB_NEUTRAL);
    preset::Sound hb = default_sound(EngineId::subtractive, SLATE_CONTEXT_SUB_NEUTRAL);
    set_route_row(ha, 0, src_l1, dst_morph, 0.75f);
    set_route_row(hb, 1, src_l2, dst_morph, -0.2f);
    slate_parameter_value type_a{}, type_b{};
    type_a.discrete = 0;
    type_b.discrete = 1;
    set_field(ha, SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_TYPE, type_a);
    set_field(hb, SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_TYPE, type_b);
    build_morph_plan(ha, hb, morph_classes(), plan);
    bool hs = false;
    assert(blend_morph_sound(ha, hb, plan, 0.50f, hs, out));
    assert(!hs);
    check_pinned(out, 0.75f);
    assert(blend_morph_sound(ha, hb, plan, 0.51f, hs, out));
    assert(hs);
    check_pinned(out, 0.75f);
    assert(blend_morph_sound(ha, hb, plan, 0.50f, hs, out));
    assert(hs);
    check_pinned(out, 0.75f);
    assert(blend_morph_sound(ha, hb, plan, 0.49f, hs, out));
    assert(!hs);
    check_pinned(out, 0.75f);

    // B MORPH row differences alone do not restage the route section.
    preset::Sound ia = default_sound(EngineId::subtractive, SLATE_CONTEXT_SUB_NEUTRAL);
    preset::Sound ib = default_sound(EngineId::subtractive, SLATE_CONTEXT_SUB_NEUTRAL);
    set_route_row(ia, 3, src_l1, dst_cutoff, 0.25f);
    set_route_row(ia, 7, src_l1, dst_morph, 0.4f);
    set_route_row(ib, 1, src_l1, dst_cutoff, 0.25f);
    set_route_row(ib, 0, src_l2, dst_morph, -0.8f);
    build_morph_plan(ia, ib, morph_classes(), plan);
    assert(plan.routes.has_morph_rows);
    assert(!plan.sections.mod_routes);
    assert(plan.routes.total_count == 2);
    snap = false;
    assert(blend_morph_sound(ia, ib, plan, 0.5f, snap, out));
    check_pinned(out, 0.4f);

    // Pinned rows keep their A slots, so blends of matching routes publish A's route rows unchanged.
    const auto route_rows_equal = [&](const slate_parameter_value* lhs, const slate_parameter_value* rhs) {
        for (uint8_t row = 0; row < SLATE_MODULATION_ROUTE_COUNT; ++row)
            for (const auto* parameters : {slate_modulation_route_source_parameters,
                                            slate_modulation_route_destination_parameters,
                                            slate_modulation_route_depth_parameters}) {
                const auto idx = layout->local_indices[parameters[row]];
                if (lhs[idx].discrete != rhs[idx].discrete) return false;
            }
        return true;
    };
    preset::Sound sa = default_sound(EngineId::subtractive, SLATE_CONTEXT_SUB_NEUTRAL);
    set_route_row(sa, 0, src_l1, dst_cutoff, 0.2f);
    set_route_row(sa, 3, src_l2, dst_morph, 0.5f);
    set_route_row(sa, 4, src_l2, dst_cutoff, -0.1f);
    preset::Sound sb = sa;
    set_field(sb, SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF, {0.85f});
    build_morph_plan(sa, sb, morph_classes(), plan);
    assert(!plan.sections.mod_routes);
    for (const float m : {0.5f, 1.0f}) {
        snap = false;
        assert(blend_morph_sound(sa, sb, plan, m, snap, out));
        assert(route_rows_equal(out, sa.values));
    }
    set_route_row(sb, 4, src_l2, dst_cutoff, -0.3f);
    build_morph_plan(sa, sb, morph_classes(), plan);
    assert(plan.sections.mod_routes);
    for (const float m : {0.5f, 1.0f}) {
        snap = false;
        assert(blend_morph_sound(sa, sb, plan, m, snap, out));
        const auto dst_idx = layout->local_indices[slate_modulation_route_destination_parameters[3]];
        const auto dep_idx = layout->local_indices[slate_modulation_route_depth_parameters[3]];
        assert(out[dst_idx].discrete == dst_morph && out[dep_idx].continuous == 0.5f);
    }

    // Pinned rows survive the eight-slot cap and over-eight fade/snap timing.
    preset::Sound oa = default_sound(EngineId::subtractive, SLATE_CONTEXT_SUB_NEUTRAL);
    preset::Sound ob = default_sound(EngineId::subtractive, SLATE_CONTEXT_SUB_NEUTRAL);
    set_route_row(oa, 0, src_l1, dst_morph, 0.9f);
    for (uint8_t i = 0; i < 7; ++i)
        set_route_row(oa, static_cast<uint8_t>(i + 1), src_l1, static_cast<int32_t>(i + 1), 0.2f);
    for (uint8_t i = 0; i < SLATE_MODULATION_ROUTE_COUNT; ++i)
        set_route_row(ob, i, src_l2, static_cast<int32_t>(10 + i), -0.3f);
    build_morph_plan(oa, ob, morph_classes(), plan);
    assert(plan.routes.over_eight);
    assert(plan.routes.total_count == 16);
    assert(plan.routes.entries[0].destination == dst_morph);
    for (const float m : {0.25f, 0.49f, 0.5f, 0.51f, 0.75f, 1.0f}) {
        snap = false;
        assert(blend_morph_sound(oa, ob, plan, m, snap, out));
        const auto dep_idx = layout->local_indices[slate_modulation_route_depth_parameters[0]];
        const auto dst_idx = layout->local_indices[slate_modulation_route_destination_parameters[0]];
        const auto src_idx = layout->local_indices[slate_modulation_route_source_parameters[0]];
        assert(out[dst_idx].discrete == dst_morph);
        assert(out[src_idx].discrete == src_l1);
        assert(std::fabs(out[dep_idx].continuous - 0.9f) < 1e-6f);
    }
}

SLATE_TEST(test_blending_follows_target) {
    MorphStore store{};
    PresetMorph morph{store};
    SynthesisRuntime synthesis{};
    assert(synthesis.initialize());
    preset::Sound a = default_sound(EngineId::subtractive, SLATE_CONTEXT_SUB_NEUTRAL);
    preset::Sound b = a;
    set_field(b, SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF, {0.85f});
    morph.set_authored_sound(0, a, false, true);
    morph.set_b_sound(0, {1, 3}, preset::ProgramName{"B"}, b, true);
    assert(morph.set_target(0, 0.4f));
    slate_parameter_value authored{};
    assert(morph.read_authored_parameter(0, SLATE_PARAMETER_MORPH_AMOUNT, authored));
    assert(authored.continuous == 0.4f && morph.target(0) == 0.4f);
    assert(morph.blending(0));
    assert(morph.set_target(0, 0.0f));
    assert(!morph.blending(0));
    assert(morph.set_target(0, 0.3f));
    morph.set_audition_bypass(0, true);
    assert(!morph.blending(0));
    morph.set_audition_bypass(0, false);
    assert(morph.blending(0));
    morph.set_b_missing(0, {1, 3});
    assert(!morph.active_for_audio(0) && !morph.blending(0));
}

struct MorphRig {
    MorphStore store{};
    PresetMorph morph{store};
    SynthesisRuntime synthesis{};
    MidiService midi{};
    WavetableResidency residency{};
    slate_audio_frame audio[SLATE_AUDIO_BLOCK_FRAMES]{};

    MorphRig() { assert(synthesis.initialize()); morph.initialize(synthesis); }
    template<typename Done> void pump(Done done) {
        for (int i = 0; i < 512; ++i) {
            if (done()) return;
            (void)morph.step_foreground(synthesis, residency, next_interval());
            synthesis.render_audio(midi, audio, SLATE_AUDIO_BLOCK_FRAMES);
        }
        assert(done());
    }
    void settle(float published) {
        pump([&] {
            return !morph.plan_pending(0) && !synthesis.sound_busy(0) && !morph.staging_active(0) &&
                   !store.timbres[0].needs_reblend && morph.published(0) == published;
        });
    }
};

SLATE_TEST(test_amount_quantum_and_rate_limit) {
    MorphRig rig;
    auto& morph = rig.morph;
    auto& state = rig.store.timbres[0];
    preset::Sound a = default_sound(EngineId::subtractive, SLATE_CONTEXT_SUB_NEUTRAL);
    preset::Sound b = a;
    set_field(b, SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF, {0.85f});
    morph.set_authored_sound(0, a, false, true);
    morph.set_b_sound(0, {1, 3}, preset::ProgramName{"B"}, b, true);
    assert(morph.set_target(0, 0.5f));
    rig.settle(0.5f);

    assert(morph.set_target(0, 0.5f + morph_reblend_quantum * 0.5f));
    assert(!morph.step_timbre(0, rig.synthesis, rig.residency, next_interval()));
    assert(state.published_m == 0.5f && !morph.staging_active(0));

    assert(morph.set_target(0, 0.6f));
    assert(!morph.step_timbre(0, rig.synthesis, rig.residency, state.next_reblend_us - 1u));
    assert(!morph.staging_active(0));
    assert(morph.step_timbre(0, rig.synthesis, rig.residency, next_interval()));
    assert(morph.staging_active(0) && state.staging_m == 0.6f && state.span.amount == 0.6f);
    rig.settle(0.6f);
}

float evaluated(const ModulationProgram& program, float lfo, uint16_t parameter) {
    float sources[SLATE_MODULATION_SOURCE_COUNT]{};
    sources[SLATE_PARAMETER_MOD_ROUTE_01_SOURCE_L1] = lfo;
    ModulationValues values{};
    values.clear();
    assert(evaluate_modulation(program, sources, all_modulation_destinations_mask, values));
    float native = -1.0f;
    assert(find_modulation_value(values, parameter, native));
    return native;
}

SLATE_TEST(test_morph_route_moves_targets) {
    MorphRig rig;
    auto& morph = rig.morph;
    auto& synthesis = rig.synthesis;
    const auto cutoff = SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF;
    const auto saw = SLATE_PARAMETER_ENGINE_SUB_OSC_SAW_LEVEL;
    preset::Sound a = default_sound(EngineId::subtractive, SLATE_CONTEXT_SUB_NEUTRAL);
    set_route_row(a, 0, SLATE_PARAMETER_MOD_ROUTE_01_SOURCE_L1, SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_MORPH, 1.0f);
    set_field(a, cutoff, {0.2f});
    set_field(a, saw, {0.25f});
    preset::Sound b = a;
    set_field(b, cutoff, {0.9f});
    set_field(b, saw, {0.75f});
    slate_parameter_value rate = get_field(a, SLATE_PARAMETER_MOD_LFO_1_RATE);
    rate.continuous *= 2.0f;
    set_field(b, SLATE_PARAMETER_MOD_LFO_1_RATE, rate);
    slate_parameter_value type = get_field(a, SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_TYPE);
    type.discrete ^= 1u;
    set_field(b, SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_TYPE, type);
    morph.set_authored_sound(0, a, false, true);
    morph.set_b_sound(0, {1, 3}, preset::ProgramName{"B"}, b, true);
    rig.settle(0.0f);

    const auto& span = morph.span(0);
    assert(span.engine == EngineId::subtractive && span.count == 2u);
    for (uint8_t i = 0; i < span.count; ++i) assert(span.targets[i].parameter == cutoff || span.targets[i].parameter == saw);
    const auto& program = synthesis.active_controls(0)->modulation;
    assert(program.morph_revision == span.revision && program.morph_amount == 0.0f);
    assert(__builtin_popcount(program.morph_target_mask) == 2);
    assert(std::fabs(evaluated(program, 0.0f, cutoff) - 0.2f) < 1e-5f);
    assert(std::fabs(evaluated(program, -1.0f, cutoff) - 0.2f) < 1e-5f);
    assert(std::fabs(evaluated(program, 1.0f, cutoff) - 0.9f) < 1e-5f);
    assert(std::fabs(evaluated(program, 1.0f, saw) - 0.75f) < 1e-5f);
    assert(std::fabs(evaluated(program, 0.5f, saw) - 0.5f) < 1e-5f);

    assert(morph.set_target(0, 0.5f));
    rig.settle(0.5f);
    const auto& half = synthesis.active_controls(0)->modulation;
    assert(half.morph_amount == 0.5f && half.morph_revision == span.revision);
    const float base = get_field(a, saw).continuous + 0.5f * (0.75f - 0.25f);
    assert(std::fabs(evaluated(half, 0.0f, saw) - base) < 1e-5f);
    assert(std::fabs(evaluated(half, -1.0f, saw) - 0.25f) < 1e-5f);
    assert(std::fabs(evaluated(half, 1.0f, saw) - 0.75f) < 1e-5f);
    assert(std::fabs(evaluated(half, 1.0f, cutoff) - 0.9f) < 1e-5f);
    assert(std::fabs(evaluated(half, -1.0f, cutoff) - 0.2f) < 1e-5f);

    const uint32_t revision = span.revision;
    morph.clear_b(0);
    rig.settle(0.0f);
    assert(span.engine == EngineId::unbound && span.revision != revision);
    assert(synthesis.active_controls(0)->modulation.morph_target_mask == 0u);
}
}  // namespace

bool same_sections(const SectionMask& l, const SectionMask& r) {
    return l.envelopes == r.envelopes && l.mod_sources == r.mod_sources && l.mod_routes == r.mod_routes &&
           l.filter == r.filter && l.utility == r.utility && l.level == r.level &&
           l.engine_pitch == r.engine_pitch && l.engine_source == r.engine_source && l.banks == r.banks;
}

SLATE_TEST(test_parameter_classes_match_classification) {
    for (const auto& engine : engine_metadata) {
        const auto* layout = generated_parameter_layout_for_engine(engine.id);
        for (uint16_t i = 0; i < layout->count; ++i) {
            const auto param = static_cast<uint32_t>(layout->parameters[i] - slate_parameters);
            if (modulation_route_field(param)) continue;
            preset::Sound a{};
            a.engine = engine.id;
            preset::Sound b = a;
            if (layout->parameters[i]->type == SLATE_PARAMETER_CONTINUOUS) b.values[i].continuous = 1.0f;
            else b.values[i].discrete = 1u;
            MorphPlan plan{};
            build_morph_plan(a, b, morph_classes(), plan);
            assert(plan.diff_count == 1u && plan.diff_indices[0] == i);
            assert(same_sections(plan.sections, parameter_section_mask(layout, param)));
            assert(plan.has_bank_diff == (engine_bank_slot(engine.id, param) != no_engine_bank));
        }
    }
    // Only flagged parameters can change a bank request.
    for (const auto& engine : engine_metadata) {
        const auto* layout = generated_parameter_layout_for_engine(engine.id);
        const auto& fields = engine_bank_fields(engine.id);
        preset::Sound a{};
        for (uint8_t slot = 0; slot < fields.count; ++slot)
            if (fields.selectors[slot] < layout->count) a.values[fields.selectors[slot]].discrete = fields.selector_choice;
        for (uint16_t i = 0; i < layout->count; ++i) {
            preset::Sound b = a;
            b.values[i].discrete = a.values[i].discrete + 1;
            const auto left = engine_bank_request(engine.id, a.values);
            const auto right = engine_bank_request(engine.id, b.values);
            bool same = left.fm == right.fm;
            for (uint8_t lane = 0; lane < maximum_engine_banks; ++lane)
                same = same && left.lanes[lane].source == right.lanes[lane].source &&
                       left.lanes[lane].number == right.lanes[lane].number &&
                       left.lanes[lane].frame == right.lanes[lane].frame;
            if (!same) assert((morph_classes().bits[engine.layout_index][i] & morph_class_bank_request) != 0);
        }
    }
}
