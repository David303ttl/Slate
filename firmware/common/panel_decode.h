/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_PANEL_DECODE_H
#define SLATE_PANEL_DECODE_H
#include <stdint.h>
#include "elapsed_time.h"
namespace slate {
constexpr uint8_t encoder_phase_mask = 3;
constexpr uint8_t encoder_high_phase_bit = 2;
constexpr int8_t encoder_edges_per_detent = 4;
struct DebouncedButton { bool stable; bool candidate; uint32_t changed_us; };
inline bool debounce_button(DebouncedButton& button, bool pressed, uint32_t now, uint32_t debounce_us) {
    if (pressed != button.candidate) { button.candidate = pressed; button.changed_us = now; }
    if (button.stable == button.candidate || !elapsed(now, button.changed_us, debounce_us)) return false;
    button.stable = button.candidate;
    return true;
}
struct EncoderTransition { int8_t detent; bool invalid; };
inline EncoderTransition decode_encoder(uint8_t& previous, int8_t& edges, uint8_t phase) {
    const uint8_t current = phase & encoder_phase_mask;
    const uint8_t changed = current ^ previous;
    EncoderTransition result{0, changed == encoder_phase_mask};
    if (result.invalid) edges = 0;
    else if (changed != 0) {
        const bool positive = ((previous & 1) ^ ((current & encoder_high_phase_bit) >> 1)) != 0;
        edges = static_cast<int8_t>(edges + (positive ? 1 : -1));
        if (edges > encoder_edges_per_detent || edges < -encoder_edges_per_detent) edges = 0;
        if (current == encoder_phase_mask) {
            if (edges == encoder_edges_per_detent || edges == -encoder_edges_per_detent) result.detent = edges > 0 ? 1 : -1;
            edges = 0;
        }
    }
    previous = current;
    return result;
}
}
#endif
