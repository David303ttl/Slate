/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_CURVE_GRAPH_H
#define SLATE_CURVE_GRAPH_H
#include "envelope.h"
#include <stdint.h>
namespace slate {
constexpr uint32_t curve_graph_rows = 3;

struct KickEnvelopeGraph {
    float attack, hold, decay, curve;
};

struct KickSweepGraph {
    float depth, knee, drop, settle, curve;
};

void render_envelope_graph(char* cells, uint32_t first_row, const EnvelopeControls& controls);
void render_kick_envelope_graph(char* cells, uint32_t first_row, const KickEnvelopeGraph& envelope);
void render_kick_sweep_graph(char* cells, uint32_t first_row, const KickSweepGraph& sweep);
}
#endif
