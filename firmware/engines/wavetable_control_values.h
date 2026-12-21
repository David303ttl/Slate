/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_WAVETABLE_CONTROL_VALUES_H
#define SLATE_WAVETABLE_CONTROL_VALUES_H
#include "wavetable_assets.h"
#include "oscillator_phase.h"

namespace slate {
constexpr uint8_t wavetable_oscillator_count = 2;
constexpr uint8_t wavetable_oscillator_1 = 0;
constexpr uint8_t wavetable_oscillator_2 = 1;
constexpr uint8_t wavetable_sub_lane = wavetable_oscillator_count;
constexpr uint8_t wavetable_lane_count = wavetable_oscillator_count + 1;

struct WavetableOscillatorValues {
    WavetableBank bank{};
    float position{};
    float level{};
    float start_phase{};
    float phase_warp{};
    uint8_t warp_mode{};  // SLATE_PARAMETER_ENGINE_WT_OSC1_WARP_MODE_*
};
struct WavetableSubValues {
    float level{};
    uint8_t shape{};         // SLATE_PARAMETER_ENGINE_WT_SUB_SHAPE_*
    uint8_t octave_shift{};  // octaves below the played pitch (halvings of the tuned increment)
    bool direct{};
};
struct WavetableSourceValues {
    WavetableOscillatorValues oscillators[wavetable_oscillator_count];
    WavetableSubValues sub{};
    float fm_depth{};
    float ring_mod{};
};

struct WavetableSoundControls {
    WavetableSourceValues source;
    uint8_t fm_ratio_mode;  // SLATE_PARAMETER_ENGINE_WT_FM_RATIO_*
    float tuning[wavetable_oscillator_count];
    float pitch_offset[wavetable_oscillator_count];
};
}
#endif
