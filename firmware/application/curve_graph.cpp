/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "curve_graph.h"
#include "display_graph.h"
#include "display_geometry.h"
#include "falling_curve.h"
#include "octave_ratio.h"
namespace {
constexpr uint32_t graph_pixels = slate::curve_graph_rows * slate::display_graph_cell_levels;
constexpr uint32_t top_pixel = graph_pixels - 1u;
constexpr uint32_t segment_minimum_columns = 2;
constexpr uint32_t sustain_columns = 4;
constexpr float pixel_rounding = 0.5f;
constexpr uint32_t rounding_divisor = 2;
constexpr float full_level = 1.0f;
constexpr uint32_t milliseconds_per_second = 1000;
constexpr uint32_t samples_per_millisecond = static_cast<uint32_t>(slate::audio_native_rate_hz) / milliseconds_per_second;
constexpr uint32_t first_step_milliseconds = 10;
constexpr uint32_t second_step_milliseconds = 100;
constexpr uint32_t third_step_milliseconds = milliseconds_per_second;
constexpr uint32_t column_step_samples[] = {first_step_milliseconds * samples_per_millisecond,
                                            second_step_milliseconds * samples_per_millisecond,
                                            third_step_milliseconds * samples_per_millisecond};
constexpr uint32_t segment_maximum_columns =
    segment_minimum_columns + sizeof(column_step_samples) / sizeof(column_step_samples[0]);
constexpr uint32_t envelope_timed_segments = 3;
static_assert(envelope_timed_segments * segment_maximum_columns + sustain_columns <= SLATE_DISPLAY_COLUMNS,
              "envelope graph fits the display width");
constexpr uint32_t kick_fixed_segments = 2;
static_assert(kick_fixed_segments * segment_maximum_columns < SLATE_DISPLAY_COLUMNS, "kick decay keeps a column");

uint32_t segment_columns(uint32_t samples) {
    if (samples == 0) return 0;
    uint32_t columns = segment_minimum_columns;
    for (const uint32_t step : column_step_samples) columns += samples >= step ? 1u : 0u;
    return columns;
}

uint32_t samples(float seconds) {
    return seconds > 0 ? static_cast<uint32_t>(seconds * slate::audio_native_rate_hz + pixel_rounding) : 0u;
}

uint32_t pixel(float value) {
    if (!(value > 0)) return 0;
    const uint32_t level = static_cast<uint32_t>(value * static_cast<float>(top_pixel) + pixel_rounding);
    return level < top_pixel ? level : top_pixel;
}

struct Outline {
    uint8_t pixels[SLATE_DISPLAY_COLUMNS]{};
    uint32_t used{};
    uint32_t origin{};

    template<class Value> void segment(uint32_t columns, float start, Value value) {
        if (columns != 0 && used == 0) origin = pixel(start);
        for (uint32_t index = 1; index <= columns && used < SLATE_DISPLAY_COLUMNS; ++index)
            pixels[used++] = static_cast<uint8_t>(pixel(value(static_cast<float>(index) / static_cast<float>(columns))));
    }

    void hold(uint32_t columns, float level) {
        segment(columns, level, [level](float) { return level; });
    }

    void draw(char* cells, uint32_t first_row) const {
        const auto cell = [cells, first_row](uint32_t row, uint32_t column) -> char& {
            return cells[(first_row + slate::curve_graph_rows - 1u - row) * SLATE_DISPLAY_COLUMNS + column];
        };
        uint32_t previous = origin / slate::display_graph_cell_levels;
        for (uint32_t column = 0; column < SLATE_DISPLAY_COLUMNS; ++column) {
            for (uint32_t row = 0; row < slate::curve_graph_rows; ++row) cell(row, column) = slate::display_graph_blank_cell;
            if (column >= used) continue;
            const uint32_t row = pixels[column] / slate::display_graph_cell_levels;
            cell(row, column) = slate::display_graph_line_cell(pixels[column] % slate::display_graph_cell_levels + 1u);
            const uint32_t low = row < previous ? row : previous;
            const uint32_t high = row < previous ? previous : row;
            for (uint32_t between = low + 1u; between < high; ++between)
                cell(between, column) = slate::display_graph_connector_cell;
            previous = row;
        }
    }
};
}

void slate::render_envelope_graph(char* cells, uint32_t first_row, const EnvelopeControls& controls) {
    Outline outline;
    const float sustain = controls.sustain;
    outline.segment(segment_columns(controls.attack.samples), 0,
                    [](float phase) { return envelope_stage_value<true>(0, full_level, phase); });
    outline.segment(segment_columns(controls.decay.samples), full_level,
                    [sustain](float phase) { return envelope_stage_value<false>(full_level, sustain, phase); });
    outline.hold(sustain_columns, sustain);
    outline.segment(segment_columns(controls.release.samples), sustain,
                    [sustain](float phase) { return envelope_stage_value<false>(sustain, 0, phase); });
    outline.draw(cells, first_row);
}

void slate::render_kick_envelope_graph(char* cells, uint32_t first_row, const KickEnvelopeGraph& envelope) {
    Outline outline;
    const uint32_t attack = segment_columns(samples(envelope.attack));
    const uint32_t hold = segment_columns(samples(envelope.hold));
    const FallingCurve curve = FallingCurve::prepare(envelope.curve);
    outline.segment(attack, 0, [](float phase) { return phase; });
    outline.hold(hold, full_level);
    outline.segment(SLATE_DISPLAY_COLUMNS - attack - hold, full_level,
                    [&curve](float phase) { return curve.weight(phase); });
    outline.draw(cells, first_row);
}

void slate::render_kick_sweep_graph(char* cells, uint32_t first_row, const KickSweepGraph& sweep) {
    Outline outline;
    constexpr float semitones_per_octave = 12.0f;
    constexpr float note_ratio = 1.0f;
    const float octaves = sweep.depth / semitones_per_octave;
    if (!(octaves > 0)) {
        outline.hold(SLATE_DISPLAY_COLUMNS, 0);
        return outline.draw(cells, first_row);
    }
    const float high = octave_ratio(octaves);
    const float middle = octave_ratio(octaves * sweep.knee);
    const float scale = 1 / octaves;
    const FallingCurve curve = FallingCurve::prepare(sweep.curve);
    const uint32_t drop_weight = sweep.knee < full_level ? segment_columns(samples(sweep.drop)) : 0u;
    const uint32_t settle_weight = sweep.knee > 0 ? segment_columns(samples(sweep.settle)) : 0u;
    const uint32_t weights = drop_weight + settle_weight;
    const uint32_t drop = (drop_weight * SLATE_DISPLAY_COLUMNS + weights / rounding_divisor) / weights;
    const auto fall = [&curve, scale](float from, float to) {
        return [&curve, scale, from, to](float phase) { return octave_count(to + (from - to) * curve.weight(phase)) * scale; };
    };
    outline.segment(drop, full_level, fall(high, middle));
    outline.segment(SLATE_DISPLAY_COLUMNS - drop, sweep.knee, fall(middle, note_ratio));
    outline.draw(cells, first_row);
}
