/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
/* Generated from firmware/generated/midi/editor_catalog.json. Do not edit. */
#ifndef SLATE_GENERATED_EDITOR_CATALOG_H
#define SLATE_GENERATED_EDITOR_CATALOG_H
#include "parameters.h"
#include <stddef.h>
#include <stdint.h>
namespace slate::editor_catalog {
inline constexpr uint8_t sha256[32]{0x2c, 0x3a, 0x02, 0x4f, 0x06, 0x9c, 0xdc, 0x18, 0x68, 0x90, 0x87, 0x7f, 0x54, 0xcf, 0x19, 0xb8, 0x46, 0xab, 0xb5, 0xcc, 0xfc, 0x35, 0xa0, 0xe4, 0xb6, 0xd9, 0x12, 0x75, 0xdf, 0xeb, 0xad, 0x76};
enum class ScalarScope : uint8_t { device = 0, timbre = 1 };
struct Scalar {
    uint16_t address;
    uint16_t parameter;
    ScalarScope scope;
};
inline constexpr size_t scalar_count = 26u;
inline constexpr int32_t automation_root_unit = 0;
inline constexpr size_t automation_unit_count = 13u;
inline constexpr size_t automation_lane_count = 514u;
inline constexpr Scalar scalars[scalar_count]{
    {16384u, SLATE_PARAMETER_OUTPUT_MODE, ScalarScope::device},
    {16385u, SLATE_PARAMETER_OUTPUT_MASTER_GAIN, ScalarScope::device},
    {16386u, SLATE_PARAMETER_TRANSPORT_CLOCK_SOURCE, ScalarScope::device},
    {16387u, SLATE_PARAMETER_PRESET_STARTUP_PROJECT, ScalarScope::device},
    {16388u, SLATE_PARAMETER_SYSTEM_SCREENSAVER, ScalarScope::device},
    {16389u, SLATE_PARAMETER_MIDI_DIN_RX, ScalarScope::device},
    {16390u, SLATE_PARAMETER_MIDI_DIN_TX, ScalarScope::device},
    {16391u, SLATE_PARAMETER_MIDI_DIN_RX_GROUPS, ScalarScope::device},
    {16392u, SLATE_PARAMETER_MIDI_DIN_TX_GROUPS, ScalarScope::device},
    {16393u, SLATE_PARAMETER_MIDI_DIN_TX_THRU_SOURCE, ScalarScope::device},
    {16394u, SLATE_PARAMETER_MIDI_USB_RX, ScalarScope::device},
    {16395u, SLATE_PARAMETER_MIDI_USB_TX, ScalarScope::device},
    {16396u, SLATE_PARAMETER_MIDI_USB_RX_GROUPS, ScalarScope::device},
    {16397u, SLATE_PARAMETER_MIDI_USB_TX_GROUPS, ScalarScope::device},
    {16398u, SLATE_PARAMETER_MIDI_USB_TX_THRU_SOURCE, ScalarScope::device},
    {16399u, SLATE_PARAMETER_MIDI_SOURCE_CC_A, ScalarScope::device},
    {16400u, SLATE_PARAMETER_MIDI_SOURCE_CC_B, ScalarScope::device},
    {16401u, SLATE_PARAMETER_MIDI_SOURCE_CC_C, ScalarScope::device},
    {16402u, SLATE_PARAMETER_MIDI_SOURCE_CC_D, ScalarScope::device},
    {16403u, SLATE_PARAMETER_MIDI_RECEIVE_CHANNEL, ScalarScope::timbre},
    {16404u, SLATE_PARAMETER_MIDI_PROGRAM_RECEIVE, ScalarScope::timbre},
    {16405u, SLATE_PARAMETER_MIDI_PATTERN_RECEIVE, ScalarScope::timbre},
    {16406u, SLATE_PARAMETER_TRANSPORT_LAUNCH, ScalarScope::device},
    {16407u, SLATE_PARAMETER_MIDI_DIN_TX_GENERATED, ScalarScope::device},
    {16408u, SLATE_PARAMETER_MIDI_USB_TX_GENERATED, ScalarScope::device},
    {16409u, SLATE_PARAMETER_MIDI_OUT_CHANNEL, ScalarScope::timbre}
};
constexpr const Scalar* find_scalar(uint16_t address) {
    if (scalar_count == 0u || address < scalars[0].address) return nullptr;
    const size_t offset = static_cast<size_t>(address - scalars[0].address);
    if (offset < scalar_count && scalars[offset].address == address) return &scalars[offset];
    for (size_t index = 0; index < scalar_count; ++index)
        if (scalars[index].address == address) return &scalars[index];
    return nullptr;
}
}
#endif
