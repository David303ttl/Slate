/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "parameters.h"
#include <assert.h>
#include <math.h>
#include <float.h>
#include <string.h>
#include <limits.h>
#include <stdio.h>

_Static_assert(SLATE_PARAMETER_SCHEMA_VERSION == 1u, "parameter schema tag must be 1");

static const double ZERO_GRID_ALIGNMENT_ULP_COUNT = 4.0;

static void near(float actual, float expected) {
    if (fabsf(actual - expected) > 0.00001f * fmaxf(1, fabsf(expected)))
        fprintf(stderr, "projection: actual %.9g, expected %.9g\n", (double)actual, (double)expected);
    assert(fabsf(actual - expected) <= 0.00001f * fmaxf(1, fabsf(expected)));
}

static void continuous_default(uint32_t id, float minimum, float maximum, float expected,
                               uint8_t update, bool modulatable) {
    const slate_parameter_descriptor *p = &slate_parameters[id];
    assert(p->type == SLATE_PARAMETER_CONTINUOUS && p->minimum == minimum && p->maximum == maximum);
    assert(p->step == 0 && p->update_class == update && p->modulation_destination == modulatable);
    slate_parameter_value value;
    assert(slate_parameter_default(id, SLATE_CONTEXT_SUB_NEUTRAL, &value));
    assert(value.continuous == expected && slate_parameter_validate(id, value));
    value.continuous = minimum - 1; assert(!slate_parameter_validate(id, value));
    value.continuous = maximum + 1; assert(!slate_parameter_validate(id, value));
    value.continuous = NAN; assert(!slate_parameter_validate(id, value));
    value.continuous = INFINITY; assert(!slate_parameter_validate(id, value));
    value.continuous = -INFINITY; assert(!slate_parameter_validate(id, value));
}

static void control_definitions(void) {
    for (uint32_t id = 0; id < SLATE_PARAMETER_COUNT; ++id) {
        const slate_parameter_descriptor *p = &slate_parameters[id];
        if (p->type == SLATE_PARAMETER_CONTINUOUS || p->step != 1) continue;
        for (int32_t x = (int32_t)p->minimum - 1; x <= (int32_t)p->maximum + 1; ++x) {
            slate_parameter_value candidate;
            candidate.discrete = x;
            assert(slate_parameter_validate(id, candidate) ==
                (x >= (int32_t)p->minimum && x <= (int32_t)p->maximum &&
                 (!p->has_fixed_value || (float)x == p->fixed_value)));
        }
    }
    continuous_default(SLATE_PARAMETER_ENGINE_SUB_OSC_SAW_LEVEL, 0, 1, 1, SLATE_PARAMETER_BLOCK_RAMP, true);
    continuous_default(SLATE_PARAMETER_ENGINE_SUB_OSC_PULSE_LEVEL, 0, 1, 0, SLATE_PARAMETER_BLOCK_RAMP, true);
    continuous_default(SLATE_PARAMETER_ENGINE_SUB_OSC_SUB_LEVEL, 0, 1, 0, SLATE_PARAMETER_BLOCK_RAMP, true);
    continuous_default(SLATE_PARAMETER_ENGINE_SUB_OSC_NOISE_LEVEL, 0, 1, 0, SLATE_PARAMETER_BLOCK_RAMP, true);
    continuous_default(SLATE_PARAMETER_ENGINE_SUB_OSC_PULSE_WIDTH, 0, 1, 0.5f, SLATE_PARAMETER_BLOCK_RAMP, true);
    continuous_default(SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_PORTAMENTO_TIME, 0, 5, 0.1f, SLATE_PARAMETER_BLOCK_VALUE, true);
    continuous_default(SLATE_PARAMETER_FILTER_UTILITY_BASE, 0, 1, 0, SLATE_PARAMETER_BLOCK_VALUE, true);
    continuous_default(SLATE_PARAMETER_FILTER_UTILITY_WIDTH, 0, 1, 1, SLATE_PARAMETER_BLOCK_VALUE, true);
    continuous_default(SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF, 0, 1, 0.7f, SLATE_PARAMETER_BLOCK_VALUE, true);
    continuous_default(SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_RESONANCE, 0, 1, 0.15f, SLATE_PARAMETER_BLOCK_VALUE, true);
    continuous_default(SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_TRACK, -1, 1, 0.5f, SLATE_PARAMETER_BLOCK_VALUE, true);
    continuous_default(SLATE_PARAMETER_ENV_FILTER_AMOUNT, -1, 1, 0, SLATE_PARAMETER_BLOCK_VALUE, true);
    continuous_default(SLATE_PARAMETER_ACCENT_LEVEL, 0, 12, 1.9f, SLATE_PARAMETER_BLOCK_VALUE, true);
    continuous_default(SLATE_PARAMETER_ACCENT_FILTER, 0, 1, 0.5f, SLATE_PARAMETER_BLOCK_VALUE, true);
    continuous_default(SLATE_PARAMETER_ENGINE_ACID_SLIDE_TIME, 0, 0.5f, 0.066f, SLATE_PARAMETER_BLOCK_VALUE, true);
    continuous_default(SLATE_PARAMETER_OUTPUT_TIMBRE_LEVEL, -60, 12, 0, SLATE_PARAMETER_BLOCK_RAMP, true);
    slate_parameter_value value;
    const slate_parameter_descriptor *selector = &slate_parameters[SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE];
    assert(selector->operation == SLATE_PARAMETER_OPERATION_ENGINE_SELECTION);
    assert(selector->nrpn_address == SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE_NRPN_ADDRESS &&
           selector->nrpn_engine_mask ==
           (SLATE_PARAMETER_ENGINE_ACID | SLATE_PARAMETER_ENGINE_SUB | SLATE_PARAMETER_ENGINE_WAVETABLE |
            SLATE_PARAMETER_ENGINE_FM | SLATE_PARAMETER_ENGINE_KICK));
    assert(selector->choice_count == SLATE_ENGINE_PARAMETER_ENGINE_COUNT);
    assert(strcmp(selector->choices[SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE_SUB].name, "sub") == 0);
    assert(strcmp(selector->choices[SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE_ACID].name, "acid") == 0);
    assert(strcmp(selector->choices[SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE_WAVETABLE].name, "wavetable") == 0);
    assert(strcmp(selector->choices[SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE_FM].name, "fm") == 0);
    assert(slate_parameter_default(SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE, SLATE_CONTEXT_ACID_INITIAL, &value));
    assert(value.discrete == SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE_SUB);
    assert(selector->persisted && selector->persistence_id == 4u);
    assert(slate_parameters[SLATE_PARAMETER_ENGINE_ACID_OSC_WAVEFORM].persistence_id == 2u);
    assert(slate_parameters[SLATE_PARAMETER_ENGINE_ACID_SLIDE_TIME].persistence_id == 3u);
    const slate_parameter_descriptor *waveform = &slate_parameters[SLATE_PARAMETER_ENGINE_ACID_OSC_WAVEFORM];
    assert(strcmp(waveform->choices[SLATE_PARAMETER_ENGINE_ACID_OSC_WAVEFORM_SAW].name, "saw") == 0);
    assert(strcmp(waveform->choices[SLATE_PARAMETER_ENGINE_ACID_OSC_WAVEFORM_SQUARE].name, "square") == 0);
    assert(strcmp(waveform->choices[SLATE_PARAMETER_ENGINE_ACID_OSC_WAVEFORM_SQUARE].compact_label, "SQR") == 0);
    assert(slate_parameter_default(SLATE_PARAMETER_ENGINE_SUB_OSC_REGISTER, SLATE_CONTEXT_SUB_NEUTRAL, &value));
    assert(value.discrete == SLATE_PARAMETER_ENGINE_SUB_OSC_REGISTER_REGISTER_8);
    const slate_parameter_descriptor *reg = &slate_parameters[SLATE_PARAMETER_ENGINE_SUB_OSC_REGISTER];
    const char *const register_tokens[] = {"REGISTER_16", "REGISTER_8", "REGISTER_4", "REGISTER_2"};
    for (int32_t i = 0; i < 4; ++i) {
        assert(strcmp(reg->choices[i].name, register_tokens[i]) == 0);
        float multiplier;
        assert(slate_parameter_to_physical(SLATE_PARAMETER_ENGINE_SUB_OSC_REGISTER, (float)i, &multiplier));
        near(multiplier, 0.5f * (float)(1u << i));
    }
    assert(slate_parameter_default(SLATE_PARAMETER_ENGINE_SUB_OSC_SUB_SHAPE, SLATE_CONTEXT_SUB_NEUTRAL, &value));
    assert(value.discrete == SLATE_PARAMETER_ENGINE_SUB_OSC_SUB_SHAPE_SUB_1OCT);
    const char *const sub_tokens[] = {"SUB_1OCT", "SUB_2OCT", "SUB_2OCT_NARROW"};
    for (uint32_t i = 0; i < 3; ++i)
        assert(strcmp(slate_parameters[SLATE_PARAMETER_ENGINE_SUB_OSC_SUB_SHAPE].choices[i].name, sub_tokens[i]) == 0);
    assert(slate_parameter_default(SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_TRANSITION, SLATE_CONTEXT_SUB_NEUTRAL, &value));
    assert(value.discrete == SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_TRANSITION_RETRIGGER);
    assert(slate_parameter_default(SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_PORTAMENTO_MODE, SLATE_CONTEXT_SUB_NEUTRAL, &value));
    assert(value.discrete == SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_PORTAMENTO_MODE_OFF);
    assert(slate_parameter_default(SLATE_PARAMETER_ENGINE_SUB_PITCH_BEND_RANGE, SLATE_CONTEXT_SUB_NEUTRAL, &value));
    assert(value.discrete == 2);
    value.discrete = 25; assert(!slate_parameter_validate(SLATE_PARAMETER_ENGINE_SUB_PITCH_BEND_RANGE, value));

    const slate_parameter_descriptor *master = &slate_parameters[SLATE_PARAMETER_OUTPUT_MASTER_GAIN];
    assert(strcmp(master->owner, "global") == 0 && master->engine_mask == 0 && !master->persisted);
    assert(strcmp(master->persistence_scope, "none") == 0 && master->default_count == 1);
    assert(slate_parameter_default(SLATE_PARAMETER_OUTPUT_MASTER_GAIN, SLATE_PARAMETER_RUNTIME_STARTUP, &value));
    assert(value.continuous == 0);
    const slate_parameter_descriptor *receive = &slate_parameters[SLATE_PARAMETER_MIDI_RECEIVE_CHANNEL];
    assert(strcmp(receive->owner, "system") == 0 && receive->engine_mask == 0 && receive->persisted);
    assert(strcmp(receive->persistence_scope, "system_config") == 0);
    assert(slate_parameter_default(SLATE_PARAMETER_MIDI_RECEIVE_CHANNEL, SLATE_PARAMETER_SYSTEM_TARGET_A, &value));
    assert(value.discrete == 1);
    assert(slate_parameter_default(SLATE_PARAMETER_MIDI_RECEIVE_CHANNEL, SLATE_PARAMETER_SYSTEM_TARGET_B, &value));
    assert(value.discrete == 2);
    value.discrete = 0; assert(!slate_parameter_validate(SLATE_PARAMETER_MIDI_RECEIVE_CHANNEL, value));
    value.discrete = 17; assert(!slate_parameter_validate(SLATE_PARAMETER_MIDI_RECEIVE_CHANNEL, value));
    for (uint32_t engine = 0; engine < SLATE_ENGINE_PARAMETER_ENGINE_COUNT; ++engine) {
        const slate_engine_parameter_layout *layout = &slate_engine_parameter_layouts[engine];
        assert(layout->count <= SLATE_ENGINE_PARAMETER_MAX_COUNT);
        for (uint16_t i = 0; i < layout->count; ++i) {
            const slate_parameter_descriptor *p = layout->parameters[i];
            assert(p != master && p != receive && strcmp(p->owner, "timbre") == 0);
            assert(p->operation == SLATE_PARAMETER_OPERATION_VALUE);
        }
    }
    assert(SLATE_ENGINE_PARAMETER_MAX_COUNT < SLATE_PARAMETER_COUNT);
}

static void projections(void) {
    const uint32_t gains[] = {SLATE_PARAMETER_OUTPUT_TIMBRE_LEVEL, SLATE_PARAMETER_OUTPUT_MASTER_GAIN};
    for (size_t i = 0; i < 2; ++i) {
        float gain, back, display;
        assert(slate_parameter_to_physical(gains[i], -10, &gain)); near(gain, 0.316227766f);
        assert(slate_parameter_from_physical(gains[i], gain, &back)); near(back, -10);
        assert(slate_parameter_display_value(gains[i], -10, &display) && display == -10);
        assert(slate_parameter_to_physical(gains[i], 0, &gain) && gain == 1);
        slate_parameter_display_format format;
        assert(slate_parameter_display_format_value(gains[i], -10.04f, &format));
        assert(format.value == -10 && format.decimals == 1 && strcmp(format.unit_suffix, "dB") == 0);
        assert(!format.show_positive_sign);
    }
    float out, back;
    assert(slate_parameter_to_physical(SLATE_PARAMETER_OUTPUT_MASTER_GAIN, -100, &out)); near(out, 0.001f);
    assert(slate_parameter_to_physical(SLATE_PARAMETER_OUTPUT_TIMBRE_LEVEL, -60, &out)); near(out, 0.001f);
    assert(slate_parameter_to_physical(SLATE_PARAMETER_OUTPUT_TIMBRE_LEVEL, 12, &out)); near(out, 3.98107171f);
    assert(slate_parameter_from_physical(SLATE_PARAMETER_OUTPUT_MASTER_GAIN, -1, &out) && out == -60);
    assert(slate_parameter_from_physical(SLATE_PARAMETER_OUTPUT_MASTER_GAIN, 2, &out) && out == 0);
    for (int i = 0; i <= 100; ++i) {
        const float width = i / 100.0f;
        assert(slate_parameter_to_physical(SLATE_PARAMETER_ENGINE_SUB_OSC_PULSE_WIDTH, width, &out));
        near(out, 0.05f + 0.90f * width);
        assert(slate_parameter_from_physical(SLATE_PARAMETER_ENGINE_SUB_OSC_PULSE_WIDTH, out, &back)); near(back, width);
        assert(slate_parameter_display_value(SLATE_PARAMETER_ENGINE_SUB_OSC_PULSE_WIDTH, width, &out));
        near(out, (float)round(5.0 + 90.0 * (double)width));
    }
    assert(slate_parameter_to_physical(SLATE_PARAMETER_FILTER_UTILITY_BASE, 0.5f, &out)); near(out, 614.817046f);
    assert(slate_parameter_from_physical(SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF, 2000, &out)); near(out, 0.672171345f);
    const float precise = 0.1234567f;
    assert(slate_parameter_quantize(SLATE_PARAMETER_ENGINE_SUB_OSC_SAW_LEVEL, precise, &out) && out == precise);
    assert(slate_parameter_display_value(SLATE_PARAMETER_ENGINE_SUB_OSC_SAW_LEVEL, precise, &out) && out == 12);
    assert(slate_parameter_quantize(SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_PORTAMENTO_TIME, precise, &out) && out == precise);
    assert(slate_parameter_display_value(SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_PORTAMENTO_TIME, precise, &out) && out == 0.12f);
    assert(slate_parameter_display_value(SLATE_PARAMETER_ENV_FILTER_AMOUNT, -0.125f, &out) && out == -13);
    assert(slate_parameter_display_value(SLATE_PARAMETER_ENGINE_SUB_OSC_PULSE_WIDTH, 0.5f, &out) && out == 50);
    slate_parameter_display_format format;
    assert(slate_parameter_display_format_value(SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_TRACK, 0.125f, &format));
    assert(format.value == 13 && format.show_positive_sign && strcmp(format.unit_suffix, "%") == 0);
    assert(slate_parameter_display_format_value(SLATE_PARAMETER_ENGINE_ACID_SLIDE_TIME, 0.066f, &format));
    assert(format.value == 66 && format.decimals == 0 && strcmp(format.unit_suffix, "ms") == 0);
}

static void wire_projections(void) {
    const uint8_t resolutions[] = {SLATE_PARAMETER_MIDI_COARSE_VALUE_BITS, SLATE_PARAMETER_MIDI_FINE_VALUE_BITS};
    const uint32_t id = SLATE_PARAMETER_OUTPUT_TIMBRE_LEVEL;
    for (size_t i = 0; i < sizeof(resolutions) / sizeof(resolutions[0]); ++i) {
        const uint8_t bits = resolutions[i];
        const uint16_t maximum = (uint16_t)((1u << bits) - 1u);
        float out;
        assert(slate_parameter_from_wire(id, 0, bits, &out) && out == -60);
        assert(slate_parameter_from_wire(id, maximum, bits, &out) && out == 12);
        out = 99;
        assert(!slate_parameter_from_wire(id, maximum + 1, bits, &out) && out == 99);
        assert(!slate_parameter_from_wire(id, 0, bits + 1, &out) && out == 99);
        assert(!slate_parameter_from_wire(SLATE_PARAMETER_COUNT, 0, bits, &out) && out == 99);
        assert(!slate_parameter_from_wire(id, 0, bits, NULL));
    }
}

static uint16_t nrpn_wire_maximum(uint8_t bits) {
    return (uint16_t)(((uint32_t)1u << bits) - 1u);
}

static uint16_t nrpn_project_position(uint16_t wire, uint16_t last_position, uint16_t wire_maximum) {
    return last_position == 0u ? 0u :
        (uint16_t)(((uint32_t)wire * last_position + wire_maximum / 2u) / wire_maximum);
}

static uint16_t nrpn_encode_position(uint16_t position, uint16_t last_position, uint16_t wire_maximum) {
    return last_position == 0u ? 0u :
        (uint16_t)(((uint32_t)position * wire_maximum + last_position / 2u) / last_position);
}

static int32_t nrpn_choice_index(const slate_parameter_descriptor *parameter, uint16_t code) {
    for (size_t choice = 0; choice < parameter->choice_count; ++choice)
        if (parameter->choices[choice].nrpn_code == code) return (int32_t)choice;
    return -1;
}

static void nrpn_expect_numeric(uint32_t index, uint8_t bits, uint16_t wire, float expected) {
    slate_parameter_value actual;
    actual.discrete = -12345;
    assert(slate_parameter_nrpn_value(index, wire, bits, &actual));
    if (slate_parameters[index].type == SLATE_PARAMETER_CONTINUOUS)
        assert(actual.continuous == expected);
    else
        assert(actual.discrete == (int32_t)expected);
}

static void midi_bindings(void) {
    const uint8_t engine_masks[] = {SLATE_PARAMETER_ENGINE_ACID, SLATE_PARAMETER_ENGINE_SUB,
                                    SLATE_PARAMETER_ENGINE_WAVETABLE, SLATE_PARAMETER_ENGINE_FM,
                                    SLATE_PARAMETER_ENGINE_KICK};
    const uint32_t midi_value_count = (uint32_t)1u << SLATE_PARAMETER_MIDI_COARSE_VALUE_BITS;
    const uint16_t code_scale = (uint16_t)midi_value_count;
    const uint32_t banks[] = {
        SLATE_PARAMETER_ENGINE_WT_OSC1_BANK, SLATE_PARAMETER_ENGINE_WT_OSC2_BANK,
        SLATE_PARAMETER_ENGINE_FM_OP1_BANK, SLATE_PARAMETER_ENGINE_FM_OP2_BANK,
        SLATE_PARAMETER_ENGINE_FM_OP3_BANK, SLATE_PARAMETER_ENGINE_FM_OP4_BANK
    };
    assert(SLATE_PARAMETER_CC_PAIR_COUNT == 2);
    /* A controller bound on every engine never feeds CC A-D. */
    assert(!slate_parameter_cc_eligible_modulation(
        slate_parameters[SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF].cc[0]));
    const slate_parameter_cc_pair *first_pair = &slate_parameter_cc_pairs[0];
    const slate_parameter_cc_pair *second_pair = &slate_parameter_cc_pairs[1];
    assert(slate_parameter_cc_pair_binding(SLATE_PARAMETER_ENGINE_WAVETABLE,
                                           first_pair->high_cc, first_pair->low_cc) == banks[0]);
    assert(slate_parameter_cc_pair_binding(SLATE_PARAMETER_ENGINE_WAVETABLE,
                                           second_pair->high_cc, second_pair->low_cc) == banks[1]);
    assert(slate_parameter_cc_pair_binding(SLATE_PARAMETER_ENGINE_WAVETABLE,
                                           first_pair->high_cc, second_pair->low_cc) == SLATE_PARAMETER_COUNT);
    assert(slate_parameter_cc_pair_binding(SLATE_PARAMETER_ENGINE_WAVETABLE,
                                           first_pair->low_cc, first_pair->high_cc) == SLATE_PARAMETER_COUNT);
    assert(slate_parameter_cc_pair_binding(SLATE_PARAMETER_ENGINE_FM,
                                           first_pair->high_cc, first_pair->low_cc) == SLATE_PARAMETER_COUNT);
    size_t bank_routes = 0;
    size_t nrpn_routes = 0;
    bool saw_different_coarse_projection = false;
    for (uint32_t controller = 0; controller < midi_value_count; ++controller) {
        bool paired = false;
        for (size_t pair = 0; pair < SLATE_PARAMETER_CC_PAIR_COUNT; ++pair)
            paired |= controller == slate_parameter_cc_pairs[pair].high_cc ||
                      controller == slate_parameter_cc_pairs[pair].low_cc;
        bool expected_defined = paired;
        /* WT-only pair controllers remain CC A-D choices for timbres running other engines. */
        if (paired) assert(slate_parameter_cc_eligible_modulation((uint8_t)controller));
        for (uint32_t candidate = 0; candidate < SLATE_PARAMETER_COUNT; ++candidate) {
            const slate_parameter_descriptor *route = &slate_parameters[candidate];
            if (strcmp(route->owner, "timbre") != 0 && strcmp(route->owner, "performance") != 0) continue;
            for (size_t cc = 0; cc < route->cc_count; ++cc)
                expected_defined |= route->cc[cc] == controller;
        }
        assert(slate_parameter_cc_defined((uint8_t)controller) == expected_defined);
        for (size_t engine = 0; engine < sizeof(engine_masks) / sizeof(engine_masks[0]); ++engine) {
            uint32_t expected = SLATE_PARAMETER_COUNT;
            for (uint32_t candidate = 0; candidate < SLATE_PARAMETER_COUNT; ++candidate) {
                const slate_parameter_descriptor *route = &slate_parameters[candidate];
                if (strcmp(route->owner, "timbre") != 0 && strcmp(route->owner, "performance") != 0) continue;
                if (strcmp(route->owner, "timbre") == 0 &&
                    (route->engine_mask & engine_masks[engine]) == 0u) continue;
                for (size_t cc = 0; cc < route->cc_count; ++cc) {
                    if (route->cc[cc] == controller) {
                        assert(expected == SLATE_PARAMETER_COUNT);
                        expected = candidate;
                    }
                }
            }
            assert(slate_parameter_cc_binding(engine_masks[engine], (uint8_t)controller) == expected);
        }
    }
    for (uint32_t index = 0; index < SLATE_PARAMETER_COUNT; ++index) {
        const slate_parameter_descriptor *parameter = &slate_parameters[index];
        if (!parameter->midi_nrpn) continue;
        ++nrpn_routes;
        assert(parameter->nrpn_address < SLATE_PARAMETER_NRPN_NULL_ADDRESS);
        assert(parameter->nrpn_span > 0u && parameter->nrpn_value_bits >= SLATE_PARAMETER_MIDI_COARSE_VALUE_BITS);
        if (strcmp(parameter->name, "engine.selector.engine") == 0)
            assert(parameter->nrpn_engine_mask ==
                   (SLATE_PARAMETER_ENGINE_ACID | SLATE_PARAMETER_ENGINE_SUB | SLATE_PARAMETER_ENGINE_WAVETABLE |
            SLATE_PARAMETER_ENGINE_FM | SLATE_PARAMETER_ENGINE_KICK));
        for (uint16_t offset = 0; offset < parameter->nrpn_span; ++offset) {
            uint32_t resolved_index = SLATE_PARAMETER_COUNT;
            uint16_t resolved_offset = 0u;
            assert(slate_parameter_nrpn_binding((uint16_t)(parameter->nrpn_address + offset),
                                                &resolved_index, &resolved_offset));
            assert(resolved_index == index && resolved_offset == offset);
        }
        if (parameter->type == SLATE_PARAMETER_ENUM || parameter->type == SLATE_PARAMETER_BOOL) {
            for (size_t choice = 0; choice < parameter->choice_count; ++choice) {
                const uint8_t code = parameter->choices[choice].nrpn_code;
                assert(code != SLATE_PARAMETER_NRPN_UNASSIGNED_CHOICE_CODE && code < code_scale);
                assert(nrpn_choice_index(parameter, code) == (int32_t)choice);
            }
            const uint8_t resolutions[] = {SLATE_PARAMETER_MIDI_COARSE_VALUE_BITS,
                                           SLATE_PARAMETER_MIDI_FINE_VALUE_BITS};
            for (size_t resolution = 0; resolution < sizeof(resolutions) / sizeof(resolutions[0]); ++resolution) {
                const uint8_t bits = resolutions[resolution];
                const uint16_t maximum = nrpn_wire_maximum(bits);
                for (uint32_t wire = 0; wire <= maximum; ++wire) {
                    int32_t expected = -1;
                    if (bits == SLATE_PARAMETER_MIDI_COARSE_VALUE_BITS)
                        expected = parameter->type == SLATE_PARAMETER_BOOL
                            ? (wire <= 1u ? (int32_t)wire : -1)
                            : nrpn_choice_index(parameter, (uint16_t)wire);
                    else if (wire % code_scale == 0u) {
                        const uint16_t code = (uint16_t)(wire / code_scale);
                        expected = parameter->type == SLATE_PARAMETER_BOOL
                            ? (code <= 1u ? (int32_t)code : -1)
                            : nrpn_choice_index(parameter, code);
                    }
                    slate_parameter_value actual;
                    actual.discrete = -12345;
                    const bool accepted = slate_parameter_nrpn_value(index, (uint16_t)wire, bits, &actual);
                    assert(accepted == (expected >= 0));
                    assert(accepted ? actual.discrete == expected : actual.discrete == -12345);
                }
            }
            continue;
        }

        bool is_bank = false;
        for (size_t i = 0; i < sizeof(banks) / sizeof(banks[0]); ++i)
            is_bank |= index == banks[i];
        if (is_bank) {
            ++bank_routes;
            assert(parameter->minimum == 0 && parameter->maximum == 255);
            assert(parameter->nrpn_requires_fine && parameter->cc_count == 0);
            for (uint16_t wire = 0; wire < code_scale; ++wire) {
                slate_parameter_value value;
                value.discrete = -1;
                assert(!slate_parameter_cc_value(index, (uint8_t)wire, &value));
                assert(!slate_parameter_nrpn_value(index, wire, SLATE_PARAMETER_MIDI_COARSE_VALUE_BITS, &value));
                assert(value.discrete == -1);
            }
            const uint8_t bits = SLATE_PARAMETER_MIDI_FINE_VALUE_BITS;
            for (uint16_t wire = 0; wire <= nrpn_wire_maximum(bits); ++wire) {
                slate_parameter_value value;
                value.discrete = -1;
                assert(slate_parameter_nrpn_value(index, wire, bits, &value) == (wire <= 255));
                assert(value.discrete == (wire <= 255 ? (int32_t)wire : -1));
            }
            continue;
        }
        uint16_t fine_last = 0u;
        assert(slate_parameter_editor_index(index, parameter->maximum, true, &fine_last));
        const uint8_t resolutions[] = {SLATE_PARAMETER_MIDI_COARSE_VALUE_BITS,
                                       SLATE_PARAMETER_MIDI_FINE_VALUE_BITS};
        for (size_t resolution = 0; resolution < sizeof(resolutions) / sizeof(resolutions[0]); ++resolution) {
            const uint8_t bits = resolutions[resolution];
            if ((parameter->nrpn_requires_fine && bits != SLATE_PARAMETER_MIDI_FINE_VALUE_BITS) ||
                (bits == SLATE_PARAMETER_MIDI_FINE_VALUE_BITS && parameter->nrpn_value_bits != bits)) {
                slate_parameter_value rejected;
                rejected.discrete = -12345;
                assert(!slate_parameter_nrpn_value(index, 0u, bits, &rejected));
                assert(rejected.discrete == -12345);
                continue;
            }
            const uint16_t maximum = nrpn_wire_maximum(bits);
            for (uint32_t wire = 0; wire <= maximum; ++wire) {
                const uint16_t position = nrpn_project_position((uint16_t)wire, fine_last, maximum);
                float expected = -987.0f;
                assert(slate_parameter_editor_value(index, position, true, &expected));
                nrpn_expect_numeric(index, bits, (uint16_t)wire, expected);
                if (bits == SLATE_PARAMETER_MIDI_COARSE_VALUE_BITS &&
                    parameter->nrpn_value_bits == SLATE_PARAMETER_MIDI_FINE_VALUE_BITS &&
                    parameter->editor_step != parameter->editor_fine_step) {
                    uint16_t coarse_last = 0u;
                    float coarse_value = -987.0f;
                    assert(slate_parameter_editor_index(index, parameter->maximum, false, &coarse_last));
                    const uint16_t coarse_position = nrpn_project_position(
                        (uint16_t)wire, coarse_last, maximum);
                    assert(slate_parameter_editor_value(index, coarse_position, false, &coarse_value));
                    saw_different_coarse_projection |= expected != coarse_value;
                }
            }
        }
        const uint8_t full_bits = parameter->nrpn_value_bits;
        const uint16_t full_maximum = nrpn_wire_maximum(full_bits);
        for (uint16_t position = 0; position <= fine_last; ++position) {
            float expected = -987.0f;
            assert(slate_parameter_editor_value(index, position, true, &expected));
            nrpn_expect_numeric(index, full_bits,
                                nrpn_encode_position(position, fine_last, full_maximum), expected);
        }
        if (parameter->editor_zero_position >= 0) {
            float zero = -987.0f;
            const uint16_t position = (uint16_t)parameter->editor_zero_position;
            assert(slate_parameter_editor_value(index, position, true, &zero) && zero == 0.0f);
            nrpn_expect_numeric(index, full_bits,
                                nrpn_encode_position(position, fine_last, full_maximum), 0.0f);
        }
    }
    assert(bank_routes == sizeof(banks) / sizeof(banks[0]));
    assert(nrpn_routes == SLATE_PARAMETER_NRPN_BINDING_COUNT);
    assert(saw_different_coarse_projection);
    uint32_t invalid_index = SLATE_PARAMETER_COUNT;
    uint16_t invalid_offset = 7u;
    assert(!slate_parameter_nrpn_binding(SLATE_PARAMETER_NRPN_NULL_ADDRESS, &invalid_index, &invalid_offset));
    assert(invalid_index == SLATE_PARAMETER_COUNT && invalid_offset == 7u);
    assert(!slate_parameter_nrpn_binding(0u, NULL, &invalid_offset));
    slate_parameter_value invalid_value;
    invalid_value.discrete = -12345;
    assert(!slate_parameter_nrpn_value(SLATE_PARAMETER_OUTPUT_MASTER_GAIN, 0u,
                                       SLATE_PARAMETER_MIDI_COARSE_VALUE_BITS, &invalid_value));
    assert(invalid_value.discrete == -12345);
}

static void rounding_boundaries(void) {
    for (uint32_t id = 0; id < SLATE_PARAMETER_COUNT; ++id) {
        const slate_parameter_descriptor *p = &slate_parameters[id];
        if (p->has_fixed_value) continue;
        if (p->step > 0) {
            const int count = (int)((p->maximum - p->minimum) / p->step);
            for (int position = 0; position < count; ++position) {
                const float midpoint = (float)(p->minimum + (position + 0.5) * p->step);
                const float values[] = {nextafterf(midpoint, -INFINITY), midpoint, nextafterf(midpoint, INFINITY)};
                for (unsigned i = 0; i < 3; ++i) {
                    const double index = floor(((double)values[i] - p->minimum) / p->step + 0.5);
                    const float expected = (float)(p->minimum + index * p->step);
                    float actual;
                    assert(slate_parameter_quantize(id, values[i], &actual) && actual == expected);
                }
            }
        }
        if (p->editor_positions != NULL) continue;
        for (int fine = 0; fine < 2; ++fine) {
            const float step = fine ? p->editor_fine_step : p->editor_step;
            if (step <= 0) continue;
            uint16_t last;
            assert(slate_parameter_editor_index(id, p->maximum, fine != 0, &last));
            const double zero_position = -(double)p->minimum / (double)step;
            const double nearest_zero_position = round(zero_position);
            const double zero_alignment_tolerance = ZERO_GRID_ALIGNMENT_ULP_COUNT * FLT_EPSILON *
                fmax(1.0, fabs(zero_position));
            const bool aligned_zero = p->minimum <= 0.0f && p->maximum >= 0.0f &&
                nearest_zero_position >= 0.0 && nearest_zero_position <= (double)last &&
                fabs(zero_position - nearest_zero_position) <= zero_alignment_tolerance;
            for (uint16_t position = 0; position < last; ++position) {
                float actual;
                assert(slate_parameter_editor_value(id, position, fine != 0, &actual));
                const float expected = aligned_zero && position == (uint16_t)nearest_zero_position ? 0.0f :
                    (float)(p->minimum + (double)position * step);
                if (actual != expected) fprintf(stderr, "editor value %u position %u fine %d zero %d actual %.9g expected %.9g\n",
                    id, position, fine, p->editor_zero_position, (double)actual, (double)expected);
                assert(actual == expected);
                const float midpoint = (float)(p->minimum + (position + 0.5) * step);
                const float values[] = {nextafterf(midpoint, -INFINITY), midpoint, nextafterf(midpoint, INFINITY)};
                for (unsigned i = 0; i < 3; ++i) {
                    const uint16_t expected_index = (uint16_t)floor(((double)values[i] - p->minimum) / step + 0.5);
                    uint16_t actual_index;
                    assert(slate_parameter_editor_index(id, values[i], fine != 0, &actual_index));
                    if (actual_index != expected_index) fprintf(stderr, "editor %u position %u fine %d input %.9g got %u expected %u\n",
                        id, position, fine, (double)values[i], actual_index, expected_index);
                    assert(actual_index == expected_index);
                }
            }
        }
    }
}

static void editor_laws(void) {
    const uint32_t controls[] = {SLATE_PARAMETER_ENGINE_SUB_OSC_SAW_LEVEL, SLATE_PARAMETER_FILTER_UTILITY_BASE,
        SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_TRACK, SLATE_PARAMETER_ENGINE_SUB_OSC_PULSE_WIDTH,
        SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_PORTAMENTO_TIME, SLATE_PARAMETER_ENGINE_SUB_PITCH_BEND_RANGE,
        SLATE_PARAMETER_ENGINE_SUB_OSC_SUB_SHAPE, SLATE_PARAMETER_OUTPUT_TIMBRE_LEVEL,
        SLATE_PARAMETER_OUTPUT_MASTER_GAIN, SLATE_PARAMETER_MIDI_RECEIVE_CHANNEL, SLATE_PARAMETER_ENV_AMP_ATTACK_DURATION};
    for (size_t i = 0; i < sizeof(controls)/sizeof(controls[0]); ++i) for (int fine = 0; fine < 2; ++fine) {
        const uint32_t id = controls[i];
        const slate_parameter_descriptor *p = &slate_parameters[id];
        uint16_t last, position;
        float out;
        assert(slate_parameter_editor_index(id, p->maximum, fine != 0, &last));
        assert(slate_parameter_editor_value(id, 0, fine != 0, &out) && out == p->minimum);
        assert(slate_parameter_editor_value(id, last, fine != 0, &out) && out == p->maximum);
        for (uint16_t j = 0; j <= last; ++j) {
            assert(slate_parameter_editor_value(id, j, fine != 0, &out));
            slate_parameter_value projected;
            if (p->type == SLATE_PARAMETER_CONTINUOUS) projected.continuous = out;
            else projected.discrete = (int32_t)out;
            assert(slate_parameter_validate(id, projected));
            assert(slate_parameter_editor_index(id, out, fine != 0, &position) && position == j);
        }
        assert(slate_parameter_editor_step(id, p->minimum, INT32_MAX, fine != 0, &out) && out == p->maximum);
        assert(slate_parameter_editor_step(id, p->maximum, INT32_MIN, fine != 0, &out) && out == p->minimum);
        assert(slate_parameter_editor_index(id, p->maximum+1, fine != 0, &position) && position == last);
        out = 99;
        assert(!slate_parameter_editor_step(id, NAN, 1, fine != 0, &out) && out == 99);
        assert(!slate_parameter_editor_value(id, last+1, fine != 0, &out) && out == 99);
    }
    float out;
    assert(slate_parameter_editor_step(SLATE_PARAMETER_OUTPUT_MASTER_GAIN, -10, 1, false, &out) && out == -9);
    assert(slate_parameter_editor_step(SLATE_PARAMETER_OUTPUT_TIMBRE_LEVEL, -10, 1, true, &out)); near(out, -9.9f);
    assert(slate_parameter_editor_step(SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_PORTAMENTO_TIME, 0.1f, 1, false, &out)); near(out, 0.11f);
    assert(slate_parameters[SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_PORTAMENTO_TIME].editor_positions == NULL);
    const float precise = 0.1234567f;
    assert(slate_parameter_editor_step(SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_PORTAMENTO_TIME, precise, 0, false, &out) && out == precise);
    assert(slate_parameter_editor_step(SLATE_PARAMETER_ENV_AMP_ATTACK_DURATION, precise, 0, false, &out) && out == precise);
}

static void binding_for_engine(uint16_t page, uint8_t engine, uint8_t slot, uint32_t id) {
    const slate_parameter_ui *ui = slate_parameter_page_binding(page, engine, slot,
                                  SLATE_PARAMETER_ANY_PROVIDER);
    assert(ui != NULL && ui->parameter_index == id);
}

static void binding(uint16_t page, uint8_t slot, uint32_t id) {
    binding_for_engine(page, SLATE_PARAMETER_ENGINE_SUB, slot, id);
}

static void kick_editor_scales(void) {
    static const struct { uint32_t id; float from, next; } steps[] = {
        {SLATE_PARAMETER_ENGINE_KICK_PUNCH_ATTACK, 0, 0.0001f},
        {SLATE_PARAMETER_ENGINE_KICK_BODY_ATTACK, 0.0128f, 0.014f},
        {SLATE_PARAMETER_ENGINE_KICK_CLICK_DECAY, 0.0005f, 0.0006f},
        {SLATE_PARAMETER_ENGINE_KICK_SWEEP_DROP, 0.004f, 0.0041f},
        {SLATE_PARAMETER_ENGINE_KICK_BODY_DECAY, 0.65f, 0.66f},
        {SLATE_PARAMETER_ENGINE_KICK_BODY_DECAY, 2, 2.05f},
        {SLATE_PARAMETER_ENGINE_KICK_CLICK_TONE, 300, 310},
        {SLATE_PARAMETER_ENGINE_KICK_CLICK_TONE, 3000, 3050},
        {SLATE_PARAMETER_ENGINE_KICK_CLICK_HP, 0, 30},
        {SLATE_PARAMETER_ENGINE_KICK_SWEEP_DEPTH, 36, 36.1f},
    };
    for (size_t i = 0; i < sizeof(steps) / sizeof(*steps); ++i) {
        const slate_parameter_descriptor *p = &slate_parameters[steps[i].id];
        float value;
        assert(slate_parameter_editor_step(steps[i].id, steps[i].from, 1, false, &value));
        assert(fabsf(value - steps[i].next) <= 1e-5f * steps[i].next);
        assert(slate_parameter_editor_value(steps[i].id, 0, false, &value) && value == p->minimum);
        assert(slate_parameter_editor_step(steps[i].id, p->minimum, INT32_MAX, false, &value) && value == p->maximum);
    }
    static const struct { float seconds, value; uint8_t decimals; const char *unit; } times[] = {
        {0, 0, 1, "ms"}, {0.0005f, 0.5f, 1, "ms"}, {0.0099f, 9.9f, 1, "ms"}, {0.00996f, 10, 0, "ms"},
        {0.0128f, 13, 0, "ms"}, {0.2f, 200, 0, "ms"}, {2.05f, 2.05f, 2, "s"}, {10, 10, 1, "s"},
    };
    for (size_t i = 0; i < sizeof(times) / sizeof(*times); ++i) {
        slate_parameter_display_format format;
        const uint32_t id = times[i].seconds < 0.1f ? SLATE_PARAMETER_ENGINE_KICK_BODY_ATTACK :
                                                      SLATE_PARAMETER_ENGINE_KICK_BODY_DECAY;
        assert(slate_parameter_display_format_value(id, times[i].seconds, &format));
        assert(format.value == times[i].value && format.decimals == times[i].decimals &&
               strcmp(format.unit_suffix, times[i].unit) == 0);
    }
    {
        static const float valid_hp[] = {0.0f, 30.0f, 12000.0f};
        static const float invalid_hp[] = {-1.0f, 1.0f, 15.0f, 29.9f, 12001.0f};
        for (size_t i = 0; i < sizeof(valid_hp) / sizeof(*valid_hp); ++i) {
            slate_parameter_value v = {.continuous = valid_hp[i]};
            assert(slate_parameter_validate(SLATE_PARAMETER_ENGINE_KICK_CLICK_HP, v));
        }
        for (size_t i = 0; i < sizeof(invalid_hp) / sizeof(*invalid_hp); ++i) {
            slate_parameter_value v = {.continuous = invalid_hp[i]};
            assert(!slate_parameter_validate(SLATE_PARAMETER_ENGINE_KICK_CLICK_HP, v));
        }
    }
}

static void kick_bindings(void) {
    const uint8_t engine = SLATE_PARAMETER_ENGINE_KICK;
    const uint16_t tune = SLATE_PARAMETER_PAGE_SOUND_KICK_TUNE;
    const uint16_t pitch[] = {SLATE_PARAMETER_ENGINE_KICK_TUNE_NOTE, SLATE_PARAMETER_ENGINE_KICK_TUNE_FREQUENCY,
                              SLATE_PARAMETER_ENGINE_KICK_TRANSPOSE};
    const slate_parameter_gesture gestures[] = {SLATE_PARAMETER_GESTURE_TURN, SLATE_PARAMETER_GESTURE_ALTERNATE,
                                                 SLATE_PARAMETER_GESTURE_THIRD};
    assert(slate_parameter_pages[tune].alternate_selector == SLATE_PARAMETER_ENGINE_KICK_TUNING_MODE);
    for (size_t i = 0; i < sizeof(pitch) / sizeof(pitch[0]); ++i) {
        const slate_parameter_ui *ui = slate_parameter_page_gesture_binding(tune, engine, 2,
            SLATE_PARAMETER_ANY_PROVIDER, gestures[i]);
        assert(ui && ui->parameter_index == pitch[i]);
    }
    const uint16_t shortcuts[] = {
        SLATE_PARAMETER_ENGINE_KICK_BODY_LEVEL, SLATE_PARAMETER_ENGINE_KICK_PUNCH_LEVEL,
        SLATE_PARAMETER_ENGINE_KICK_CLICK_LEVEL, SLATE_PARAMETER_ENGINE_KICK_CLICK_TONE,
        SLATE_PARAMETER_ENGINE_KICK_SWEEP_DEPTH, SLATE_PARAMETER_ENGINE_KICK_SWEEP_SETTLE,
        SLATE_PARAMETER_ENGINE_KICK_PUNCH_DECAY, SLATE_PARAMETER_ENGINE_KICK_BODY_DECAY,
        SLATE_PARAMETER_ENGINE_KICK_TUNE_NOTE, SLATE_PARAMETER_ENGINE_KICK_PUNCH_SHAPE,
        SLATE_PARAMETER_ENGINE_KICK_CLICK_BALANCE, SLATE_PARAMETER_ENGINE_KICK_BODY_HARMONICS
    };
    for (uint8_t i = 0; i < sizeof(shortcuts) / sizeof(shortcuts[0]); ++i) {
        assert(slate_parameter_cc_binding(engine, i < 8 ? 20 + i : 112 + i - 8) == shortcuts[i]);
        if (i < 8)
            binding_for_engine(i < 4 ? SLATE_PARAMETER_PAGE_PERF_KICK_MIX : SLATE_PARAMETER_PAGE_PERF_KICK_HIT,
                               engine, i % 4 + 1, shortcuts[i]);
    }
    binding_for_engine(SLATE_PARAMETER_PAGE_SOUND_KICK_CLICK_EQ, engine, 1, shortcuts[3]);
    binding_for_engine(SLATE_PARAMETER_PAGE_ENV_KICK_SWEEP, engine, 1, shortcuts[4]);
    binding_for_engine(SLATE_PARAMETER_PAGE_ENV_KICK_SWEEP, engine, 4, shortcuts[5]);
    binding_for_engine(SLATE_PARAMETER_PAGE_ENV_KICK_PUNCH_EG, engine, 2, shortcuts[6]);
    binding_for_engine(SLATE_PARAMETER_PAGE_ENV_KICK_BODY_EG, engine, 3, shortcuts[7]);
    slate_parameter_value initial;
    assert(slate_parameter_default(pitch[0], SLATE_CONTEXT_KICK_NEUTRAL, &initial) && initial.discrete == 29);
    assert(slate_parameter_default(pitch[1], SLATE_CONTEXT_KICK_NEUTRAL, &initial));
    near(initial.continuous, 43.65f);
    assert(slate_parameter_default(SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF, SLATE_CONTEXT_KICK_NEUTRAL,
                                   &initial) && initial.continuous == 1);
    assert(slate_parameter_default(SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_TRACK, SLATE_CONTEXT_KICK_NEUTRAL,
                                   &initial) && initial.continuous == 0);
    assert(slate_parameter_default(SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_RESONANCE, SLATE_CONTEXT_KICK_NEUTRAL,
                                   &initial) && initial.continuous == 0);
}

static void editor_metadata(void) {
    binding(SLATE_PARAMETER_PAGE_SOUND_SUB_MIX, 1, SLATE_PARAMETER_ENGINE_SUB_OSC_SAW_LEVEL);
    binding(SLATE_PARAMETER_PAGE_SOUND_SUB_MIX, 2, SLATE_PARAMETER_ENGINE_SUB_OSC_PULSE_LEVEL);
    binding(SLATE_PARAMETER_PAGE_SOUND_SUB_MIX, 3, SLATE_PARAMETER_ENGINE_SUB_OSC_SUB_LEVEL);
    binding(SLATE_PARAMETER_PAGE_SOUND_SUB_MIX, 4, SLATE_PARAMETER_ENGINE_SUB_OSC_NOISE_LEVEL);
    binding(SLATE_PARAMETER_PAGE_SOUND_SUB_OSC, 1, SLATE_PARAMETER_ENGINE_SUB_OSC_PULSE_WIDTH);
    binding(SLATE_PARAMETER_PAGE_SOUND_SUB_OSC, 2, SLATE_PARAMETER_ENGINE_SUB_OSC_SUB_SHAPE);
    binding(SLATE_PARAMETER_PAGE_SOUND_SUB_OSC, 3, SLATE_PARAMETER_ENGINE_SUB_OSC_REGISTER);
    binding(SLATE_PARAMETER_PAGE_SOUND_SUB_OSC, 4, SLATE_PARAMETER_ENGINE_SUB_OSC_SUB_DIRECT);
    binding(SLATE_PARAMETER_PAGE_SOUND_SUB_ART, 1, SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_TRANSITION);
    binding(SLATE_PARAMETER_PAGE_SOUND_SUB_ART, 2, SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_PORTAMENTO_MODE);
    binding(SLATE_PARAMETER_PAGE_SOUND_SUB_ART, 3, SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_PORTAMENTO_TIME);
    binding(SLATE_PARAMETER_PAGE_SOUND_SUB_ART, 4, SLATE_PARAMETER_ENGINE_SUB_PITCH_BEND_RANGE);
    binding_for_engine(SLATE_PARAMETER_PAGE_SOUND_ACID_OSC, SLATE_PARAMETER_ENGINE_ACID, 1,
                       SLATE_PARAMETER_ENGINE_ACID_OSC_WAVEFORM);
    binding_for_engine(SLATE_PARAMETER_PAGE_SOUND_ACID_OSC, SLATE_PARAMETER_ENGINE_ACID, 2,
                       SLATE_PARAMETER_ENGINE_ACID_SLIDE_TIME);
    binding_for_engine(SLATE_PARAMETER_PAGE_PERF_DYNAMICS, SLATE_PARAMETER_ENGINE_ACID, 3,
                       SLATE_PARAMETER_ACCENT_LEVEL);
    binding_for_engine(SLATE_PARAMETER_PAGE_PERF_DYNAMICS, SLATE_PARAMETER_ENGINE_ACID, 4,
                       SLATE_PARAMETER_ACCENT_FILTER);
    assert(slate_parameter_page_binding(SLATE_PARAMETER_PAGE_SOUND_ACID_OSC, SLATE_PARAMETER_ENGINE_ACID, 4,
                                        SLATE_PARAMETER_ANY_PROVIDER) == NULL);
    binding_for_engine(SLATE_PARAMETER_PAGE_ENV_FILTER_AD, SLATE_PARAMETER_ENGINE_ACID, 2,
                       SLATE_PARAMETER_ENV_FILTER_DECAY_DURATION);
    binding_for_engine(SLATE_PARAMETER_PAGE_SOUND_SYNTH_FILTER, SLATE_PARAMETER_ENGINE_ACID, 1,
                       SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF);
    binding_for_engine(SLATE_PARAMETER_PAGE_SOUND_SYNTH_FILTER, SLATE_PARAMETER_ENGINE_ACID, 4,
                       SLATE_PARAMETER_ENV_FILTER_AMOUNT);
    assert(slate_parameter_page_binding(SLATE_PARAMETER_PAGE_SOUND_UTILITY, SLATE_PARAMETER_ENGINE_ACID, 1,
                                        SLATE_PARAMETER_ANY_PROVIDER) == NULL);
    binding(SLATE_PARAMETER_PAGE_SOUND_UTILITY, 1, SLATE_PARAMETER_FILTER_UTILITY_BASE);
    binding(SLATE_PARAMETER_PAGE_SOUND_UTILITY, 2, SLATE_PARAMETER_FILTER_UTILITY_WIDTH);
    binding(SLATE_PARAMETER_PAGE_SOUND_SYNTH_FILTER, 1, SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF);
    binding(SLATE_PARAMETER_PAGE_SOUND_SYNTH_FILTER, 2, SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_RESONANCE);
    binding(SLATE_PARAMETER_PAGE_SOUND_SYNTH_FILTER, 3, SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_TRACK);
    binding(SLATE_PARAMETER_PAGE_SOUND_SYNTH_FILTER, 4, SLATE_PARAMETER_ENV_FILTER_AMOUNT);
    binding(SLATE_PARAMETER_PAGE_MOD_LFO_1, 1, SLATE_PARAMETER_MOD_LFO_1_TIMEBASE);
    binding(SLATE_PARAMETER_PAGE_MOD_LFO_1, 2, SLATE_PARAMETER_MOD_LFO_1_RATE);
    binding(SLATE_PARAMETER_PAGE_MOD_LFO_1, 3, SLATE_PARAMETER_MOD_LFO_1_SHAPE);
    binding(SLATE_PARAMETER_PAGE_MOD_LFO_1, 4, SLATE_PARAMETER_MOD_LFO_1_RUN_MODE);
    {
        const slate_parameter_ui *division = slate_parameter_page_gesture_binding(SLATE_PARAMETER_PAGE_MOD_LFO_1,
            SLATE_PARAMETER_ENGINE_SUB, 2, SLATE_PARAMETER_ANY_PROVIDER, SLATE_PARAMETER_GESTURE_ALTERNATE);
        assert(division != NULL && division->parameter_index == SLATE_PARAMETER_MOD_LFO_1_DIVISION);
        assert(slate_parameter_pages[SLATE_PARAMETER_PAGE_MOD_LFO_1].alternate_selector ==
               SLATE_PARAMETER_MOD_LFO_1_TIMEBASE);
        assert(slate_parameter_pages[SLATE_PARAMETER_PAGE_SOUND_WT_OSC1].alternate_selector == SLATE_PARAMETER_COUNT);
        assert(slate_parameter_pages[SLATE_PARAMETER_PAGE_SOUND_WT_OSC2].alternate_selector == SLATE_PARAMETER_COUNT);
        assert(slate_parameter_pages[SLATE_PARAMETER_PAGE_SOUND_SUB_MIX].alternate_selector == SLATE_PARAMETER_COUNT);
    }
    binding(SLATE_PARAMETER_PAGE_MOD_ENV_1, 1, SLATE_PARAMETER_ENV_MOD1_ATTACK_DURATION);
    binding(SLATE_PARAMETER_PAGE_MOD_ENV_2, 4, SLATE_PARAMETER_ENV_MOD2_RELEASE_DURATION);
    binding(SLATE_PARAMETER_PAGE_ENV_AMP_AD, 3, SLATE_PARAMETER_ENV_AMP_SUSTAIN_RAMP_TARGET);
    binding(SLATE_PARAMETER_PAGE_ENV_AMP_AD, 4, SLATE_PARAMETER_ENV_AMP_RELEASE_DURATION);
    binding(SLATE_PARAMETER_PAGE_ENV_FILTER_AD, 3, SLATE_PARAMETER_ENV_FILTER_SUSTAIN_RAMP_TARGET);
    binding(SLATE_PARAMETER_PAGE_ENV_FILTER_AD, 4, SLATE_PARAMETER_ENV_FILTER_RELEASE_DURATION);
    binding(SLATE_PARAMETER_PAGE_PERF_DYNAMICS, 1, SLATE_PARAMETER_ENGINE_SUB_VELOCITY_VCA_DEPTH);
    binding(SLATE_PARAMETER_PAGE_PERF_DYNAMICS, 2, SLATE_PARAMETER_ENGINE_SUB_VELOCITY_VCF_DEPTH);
    binding(SLATE_PARAMETER_PAGE_PERF_OUTPUT, 1, SLATE_PARAMETER_OUTPUT_TIMBRE_LEVEL);
    binding(SLATE_PARAMETER_PAGE_PERF_OUTPUT, 2, SLATE_PARAMETER_OUTPUT_TIMBRE_MUTE);
    binding(SLATE_PARAMETER_PAGE_SETUP_GENERAL, 3, SLATE_PARAMETER_SYSTEM_SCREENSAVER);
    binding(SLATE_PARAMETER_PAGE_SETUP_GENERAL, 4, SLATE_PARAMETER_OUTPUT_MODE);
    binding(SLATE_PARAMETER_PAGE_SOUND_FILTER, 1, SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_TYPE);
    binding_for_engine(SLATE_PARAMETER_PAGE_PERF_OUTPUT, SLATE_PARAMETER_ENGINE_SUB, 4,
                       SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE);
    binding_for_engine(SLATE_PARAMETER_PAGE_PERF_OUTPUT, SLATE_PARAMETER_ENGINE_ACID, 4,
                       SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE);
    assert(slate_parameter_pages[SLATE_PARAMETER_PAGE_SEQ_TRANSPORT].section == SLATE_PARAMETER_SECTION_SEQ);
    {
        const slate_parameter_page *operator_page = &slate_parameter_pages[SLATE_PARAMETER_PAGE_ENV_FM_OP_AD];
        assert(operator_page->family == SLATE_PARAMETER_FAMILY_FM_OPERATOR && operator_page->family_members == 4u);
        assert(strcmp(operator_page->label, "OP# A/D") == 0 && operator_page->section == SLATE_PARAMETER_SECTION_ENV);
        assert(slate_parameter_pages[SLATE_PARAMETER_PAGE_SOUND_FM_LEVEL].family == SLATE_PARAMETER_FAMILY_COUNT);
        static const uint16_t fine_tuning[] = {
            SLATE_PARAMETER_ENGINE_FM_OP1_FINE_TUNING, SLATE_PARAMETER_ENGINE_FM_OP2_FINE_TUNING,
            SLATE_PARAMETER_ENGINE_FM_OP3_FINE_TUNING, SLATE_PARAMETER_ENGINE_FM_OP4_FINE_TUNING};
        for (uint8_t member = 1; member <= 4u; ++member) {
            const slate_parameter_ui *fine = slate_parameter_page_member_binding(SLATE_PARAMETER_PAGE_SOUND_FM_OP,
                SLATE_PARAMETER_ENGINE_FM, 2, SLATE_PARAMETER_ANY_PROVIDER, SLATE_PARAMETER_GESTURE_TURN, member, NULL);
            assert(fine != NULL && fine->member == member && fine->parameter_index == fine_tuning[member - 1u]);
        }
        assert(slate_parameter_page_gesture_binding(SLATE_PARAMETER_PAGE_SOUND_FM_OP, SLATE_PARAMETER_ENGINE_FM, 2,
                                                    SLATE_PARAMETER_ANY_PROVIDER, SLATE_PARAMETER_GESTURE_TURN) == NULL);
        binding_for_engine(SLATE_PARAMETER_PAGE_SOUND_FM_LEVEL, SLATE_PARAMETER_ENGINE_FM, 3,
                           SLATE_PARAMETER_ENGINE_FM_OP3_LEVEL);
    }
    assert(strcmp(slate_parameter_pages[SLATE_PARAMETER_PAGE_SOUND_ACID_OSC].label, "VOICE") == 0);
    assert((slate_parameter_pages[SLATE_PARAMETER_PAGE_SOUND_SYNTH_FILTER].engine_mask &
            SLATE_PARAMETER_ENGINE_ACID) != 0u);
    slate_parameter_value acid_type;
    assert(slate_parameter_default(SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_TYPE, SLATE_CONTEXT_ACID_INITIAL, &acid_type));
    assert(acid_type.discrete == SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_TYPE_DIODE18);
    assert((slate_parameter_pages[SLATE_PARAMETER_PAGE_PERF_DYNAMICS].engine_mask &
            SLATE_PARAMETER_ENGINE_WAVETABLE) != 0u);
    for (uint16_t i = 0; i < SLATE_PARAMETER_PAGE_COUNT; ++i) {
        const slate_parameter_page *page = &slate_parameter_pages[i];
        assert(strcmp(page->name, "sound.engine") != 0 && strcmp(page->label, "FILT AMT") != 0);
        if (page->section == SLATE_PARAMETER_SECTION_SOUND)
            assert(slate_parameter_pages[SLATE_PARAMETER_PAGE_SOUND_SUB_MIX].order <= page->order);
    }
    const slate_parameter_descriptor *filter_amount = &slate_parameters[SLATE_PARAMETER_ENV_FILTER_AMOUNT];
    for (size_t index = 0; index < filter_amount->ui_count; ++index)
        assert(slate_parameter_pages[filter_amount->ui[index].page_index].section != SLATE_PARAMETER_SECTION_ENV);
    const slate_parameter_ui *wavetable_amount = slate_parameter_page_binding(SLATE_PARAMETER_PAGE_SOUND_SYNTH_FILTER,
        SLATE_PARAMETER_ENGINE_WAVETABLE, 4, SLATE_PARAMETER_ANY_PROVIDER);
    assert(wavetable_amount != NULL && wavetable_amount->parameter_index == SLATE_PARAMETER_ENV_FILTER_AMOUNT);
    binding(SLATE_PARAMETER_PAGE_SYSTEM_AUDIO, 1, SLATE_PARAMETER_OUTPUT_MASTER_GAIN);
    binding(SLATE_PARAMETER_PAGE_MIDI_RECEIVE, 1, SLATE_PARAMETER_MIDI_RECEIVE_CHANNEL);
    assert(strcmp(slate_parameter_pages[SLATE_PARAMETER_PAGE_SYSTEM_AUDIO].state_label, "RUNTIME") == 0);
    assert(strcmp(slate_parameter_pages[SLATE_PARAMETER_PAGE_MIDI_RECEIVE].state_label, "SYSTEM") == 0);
    for (uint16_t i = 0; i < SLATE_PARAMETER_PAGE_COUNT; ++i) {
        assert(strlen(slate_parameter_pages[i].label) <= 16);
        assert(slate_parameter_pages[i].action == SLATE_PARAMETER_ACTION_PAGES);
    }
    for (uint32_t i = 0; i < SLATE_PARAMETER_COUNT; ++i) {
        const slate_parameter_descriptor *p = &slate_parameters[i];
        assert(strlen(p->compact_label) <= SLATE_PARAMETER_COMPACT_LABEL_MAXIMUM_CHARACTERS);
        assert(p->midi_public_editor == p->midi_nrpn);
        for (uint32_t prior = 0; p->persisted && prior < i; ++prior)
            assert(!slate_parameters[prior].persisted ||
                   slate_parameters[prior].persistence_id != p->persistence_id);
        for (size_t u = 0; u < p->ui_count; ++u)
            assert(p->ui[u].parameter_index == i && p->ui[u].slot >= 1 && p->ui[u].slot <= 4);
    }
}

static void modulation_bindings(void) {
    assert(SLATE_MODULATION_ROUTE_COUNT == 8 && SLATE_MODULATION_SEQUENCE_STEP_COUNT == 16);
    for (uint16_t route = 0; route < SLATE_MODULATION_ROUTE_COUNT; ++route) {
        const uint16_t fields[] = {slate_modulation_route_source_parameters[route],
            slate_modulation_route_destination_parameters[route], slate_modulation_route_depth_parameters[route]};
        for (size_t field = 0; field < sizeof(fields) / sizeof(fields[0]); ++field) {
            const uint32_t id = fields[field];
            const slate_parameter_descriptor *p = &slate_parameters[id];
            uint32_t resolved = SLATE_PARAMETER_COUNT;
            uint16_t offset = UINT16_MAX;
            assert(p->persisted && p->nrpn_span == 1 && p->cc_count == 0);
            assert(slate_parameter_nrpn_binding(p->nrpn_address, &resolved, &offset));
            assert(resolved == id && offset == 0);
        }
        slate_parameter_value value;
        assert(slate_parameter_default(fields[0], SLATE_CONTEXT_SUB_NEUTRAL, &value));
        assert(value.discrete == SLATE_MODULATION_SOURCE_COUNT);
        assert(slate_parameter_default(fields[1], SLATE_CONTEXT_SUB_NEUTRAL, &value));
        assert(value.discrete == SLATE_MODULATION_DESTINATION_COUNT);
        continuous_default(fields[2], -1, 1, 0, SLATE_PARAMETER_BLOCK_VALUE, false);
    }
    for (uint16_t step = 0; step < SLATE_MODULATION_SEQUENCE_STEP_COUNT; ++step) {
        const uint32_t id = slate_modulation_sequence_step_parameters[step];
        const slate_parameter_descriptor *p = &slate_parameters[id];
        uint32_t resolved = SLATE_PARAMETER_COUNT;
        uint16_t offset = UINT16_MAX;
        assert(p->persisted && p->nrpn_span == 1 && p->cc_count == 0);
        assert(slate_parameter_nrpn_binding(p->nrpn_address, &resolved, &offset));
        assert(resolved == id && offset == 0);
    }
}

static void composition_laws(void) {
    const uint32_t samples = 4096u;
    for (uint32_t id = 0; id < SLATE_PARAMETER_COUNT; ++id) {
        const slate_parameter_descriptor *p = &slate_parameters[id];
        float native = 0.0f, physical = 0.0f;
        if (!p->modulation_destination) {
            assert(!slate_parameter_composition_to_physical(id, 0.0f, &native, &physical));
            continue;
        }
        assert(!slate_parameter_composition_to_physical(id, NAN, &native, &physical));
        const float span = p->composition_maximum - p->composition_minimum;
        for (uint32_t sample = 0; sample <= samples; ++sample) {
            /* Include compositions beyond both ends to cover clamping. */
            const float composition = p->composition_minimum - span +
                3.0f * span * (float)sample / (float)samples;
            float expected_native = 0.0f, expected_physical = 0.0f;
            assert(slate_parameter_from_composition(id, composition, &expected_native));
            assert(slate_parameter_to_physical(id, expected_native, &expected_physical));
            assert(slate_parameter_composition_to_physical(id, composition, &native, &physical));
            assert(memcmp(&native, &expected_native, sizeof(native)) == 0);
            assert(memcmp(&physical, &expected_physical, sizeof(physical)) == 0);
        }
    }
}

/* Record codecs match tokens by the generated size; it must equal the NUL-terminated name length. */
static void choice_tokens(void) {
    for (uint32_t index = 0; index < SLATE_PARAMETER_COUNT; ++index) {
        const slate_parameter_descriptor *parameter = &slate_parameters[index];
        for (size_t choice = 0; choice < parameter->choice_count; ++choice) {
            const slate_parameter_choice *entry = &parameter->choices[choice];
            assert(entry->name_size != 0u && strlen(entry->name) == entry->name_size);
        }
    }
}

int main(void) {
    choice_tokens();
    control_definitions();
    projections();
    wire_projections();
    assert(slate_parameters[SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF].morph_kind == SLATE_PARAMETER_MORPH_NATIVE);
    assert(slate_parameters[SLATE_PARAMETER_ENV_AMP_ATTACK_DURATION].morph_kind == SLATE_PARAMETER_MORPH_EDITOR_SCALE);
    assert(slate_parameters[SLATE_PARAMETER_ENGINE_SUB_OSC_REGISTER].morph_kind == SLATE_PARAMETER_MORPH_SNAP);
    assert(slate_parameters[SLATE_PARAMETER_MORPH_AMOUNT].morph_kind == SLATE_PARAMETER_MORPH_NONE);
    assert(slate_parameters[SLATE_PARAMETER_MORPH_AMOUNT].cc_count == 1u &&
           slate_parameters[SLATE_PARAMETER_MORPH_AMOUNT].cc[0] == 106u);
    midi_bindings();
    editor_laws();
    rounding_boundaries();
    kick_editor_scales();
    kick_bindings();
    editor_metadata();
    modulation_bindings();
    composition_laws();
    const uint32_t engine_slots[] = {
        SLATE_ENGINE_PARAMETER_ENGINE_ACID,
        SLATE_ENGINE_PARAMETER_ENGINE_SUB,
        SLATE_ENGINE_PARAMETER_ENGINE_WAVETABLE,
        SLATE_ENGINE_PARAMETER_ENGINE_FM,
        SLATE_ENGINE_PARAMETER_ENGINE_KICK
    };
    const uint8_t engine_masks[] = {
        SLATE_PARAMETER_ENGINE_ACID,
        SLATE_PARAMETER_ENGINE_SUB,
        SLATE_PARAMETER_ENGINE_WAVETABLE,
        SLATE_PARAMETER_ENGINE_FM,
        SLATE_PARAMETER_ENGINE_KICK
    };
    assert(SLATE_ENGINE_PARAMETER_ENGINE_COUNT == sizeof(engine_slots) / sizeof(engine_slots[0]));
    for (size_t engine = 0; engine < sizeof(engine_slots) / sizeof(engine_slots[0]); ++engine) {
        const slate_engine_parameter_layout *layout = &slate_engine_parameter_layouts[engine_slots[engine]];
        assert(layout->engine_mask == engine_masks[engine]);
        size_t local = 0;
        for (uint32_t parameter_index = 0; parameter_index < SLATE_PARAMETER_COUNT; ++parameter_index) {
            const slate_parameter_descriptor *parameter = &slate_parameters[parameter_index];
            if (strcmp(parameter->owner, "timbre") == 0 &&
                parameter->operation == SLATE_PARAMETER_OPERATION_VALUE &&
                (parameter->engine_mask & layout->engine_mask) != 0u) {
                assert(local < layout->count);
                assert(layout->parameters[local] == parameter);
                ++local;
            }
        }
        assert(local == layout->count);
        assert((layout->count == 0u) == (layout->parameters == NULL));
    }
    return 0;
}
