/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_WAVETABLE_SOURCE_H
#define SLATE_WAVETABLE_SOURCE_H

#include <cmath>
#include <cstddef>
#include "direct_route.h"
#include "wavetable_control_values.h"
#include "oscillator_rows.h"

namespace slate {
constexpr size_t wavetable_source_state_max_bytes = 360;
constexpr uint8_t wavetable_ramp_slots_per_oscillator = 3;

struct WavetablePhaseFrame { uint32_t increments[wavetable_lane_count]; };
struct WavetableSourceScratch {
    WavetablePhaseFrame carrier_pitch[SLATE_AUDIO_BLOCK_FRAMES];
    float modulator[SLATE_AUDIO_BLOCK_FRAMES];
};

/* Largest tuned increments of each oscillator and the sub over the rest of the nominal block; the carrier
 * includes its FM sweep, see fm_peak_increment. Zero selects the richest row. `decide` opens a sub row
 * decision interval (a nominal block start or a pitch-target change). */
struct WavetableRowHint {
    uint32_t increment[wavetable_oscillator_count];
    uint32_t sub;
    bool decide;
};

/* Largest carrier increment under FM: the tuned carrier plus |index| tuned modulator increments, limited
 * to the oscillator increment ceiling. */
inline uint32_t fm_peak_increment(uint32_t carrier, uint32_t modulator, float index) {
    const float peak = static_cast<float>(carrier) + std::fabs(index) * static_cast<float>(modulator);
    constexpr float ceiling = static_cast<float>(oscillator_maximum_signed_increment);
    return peak >= ceiling ? oscillator_maximum_signed_increment : static_cast<uint32_t>(peak);
}

struct WavetableSourceActivity {
    bool oscillator_level[wavetable_oscillator_count]{};
    bool fm_depth{};
    bool ring_mod{};
};

class WavetableSource {
public:
    WavetableBank committed_bank(uint8_t oscillator) const { return committed_[oscillator].descriptor; }
    uint8_t committed_row(uint8_t oscillator) const { return committed_[oscillator].level; }
    bool transitioning() const { return fading_[0] || fading_[1]; }
    bool bank_transitioning(uint8_t oscillator) const { return bank_fading_[oscillator]; }

    bool begin_block(const WavetableSourceValues& values, bool sounding,
                     const WavetableSourceActivity& activity = {}, const WavetableRowHint& hint = {});
    bool retarget_block(const WavetableSourceValues& values, uint16_t frame_offset);
    void restart_phase(const WavetableSourceValues& values);
    /* Pitch is one frame for a constant span or an array starting at frame_offset. A non-null
     * `direct` receives the sub oscillator while it is routed Direct or crossfading away from it;
     * otherwise the sub is summed into `output` and `direct->active` is false. */
    bool render(const WavetablePhaseFrame* pitch, float* output, uint16_t frames, uint16_t frame_offset,
                bool constant_pitch, WavetableSourceScratch& scratch, DirectLane* direct = nullptr,
                const WavetableRowHint& hint = {});

private:
    struct FrameBlend { const uint8_t* row; int32_t fraction; };
    struct FrameSelection {
        uint32_t byte_offset;
        int32_t fraction;

        FrameBlend view(const uint8_t* pcm) const { return {pcm + byte_offset, fraction}; }
    };
    struct ControlRamp {
        float previous;
        float target;
    };
    struct FrameRamp {
        int32_t position;
        int32_t step;
        int32_t remainder;
        int32_t error;
        uint16_t denominator;

        void advance();
    };
    struct LaneSpan;
    struct Bank {
        WavetableBank descriptor;
        const uint8_t* pcm;
        FrameSelection steady;
        uint16_t samples;
        uint8_t level;
        uint8_t phase_shift;
        uint8_t fraction_shift;

        FrameRamp ramp(ControlRamp position, uint8_t start_frame, uint16_t frame_offset) const;
        FrameSelection blend(int32_t position) const;
        FrameSelection select(float position) const;
        void prepare(const WavetableBank& bank, uint8_t stored_row);
        void move_to(uint8_t stored_row);
        void keep_safe(uint32_t magnitude);
        WavetableCycleTaps taps(uint32_t phase) const;
        static int32_t lookup(WavetableCycleTaps cycle, FrameBlend blend);
        static int32_t morph(WavetableCycleTaps cycle, FrameBlend blend, uint32_t cycle_samples);
        int32_t sample(WavetableCycleTaps cycle, FrameBlend blend) const;
        void render_fixed(FrameBlend blend, LaneSpan& span) const;
    };
    struct Oscillator { ControlRamp position; ControlRamp level; ControlRamp phase_warp; uint32_t phase; };
    Bank committed_[wavetable_oscillator_count]{};
    Bank retiring_[wavetable_oscillator_count]{};
    Oscillator oscillators_[wavetable_oscillator_count]{};
    struct SubOscillator {
        ControlRamp level;
        uint32_t phase;
        float direct_weight;
        RowLevel rows = row_level_unheld;
        uint8_t level_start_frame;
        uint8_t shape;
        bool direct;
    };
    SubOscillator sub_{};
    ControlRamp fm_depth_{};
    ControlRamp ring_mod_{};
    uint8_t ramp_start_frames_[wavetable_oscillator_count * wavetable_ramp_slots_per_oscillator]{};
    uint32_t row_magnitude_[wavetable_oscillator_count]{};
    uint16_t next_frame_{};
    bool fading_[wavetable_oscillator_count]{};
    bool bank_fading_[wavetable_oscillator_count]{};
    uint8_t fm_start_frame_{};
    uint8_t ring_start_frame_{};
    uint8_t phase_warp_start_frames_[wavetable_oscillator_count]{};
    uint8_t warp_modes_[wavetable_oscillator_count]{};
    bool retriggered_{};

    void guard_rows(const WavetableRowHint& hint);
    void adopt_rows(const WavetableRowHint& hint);
    void render_span(const WavetablePhaseFrame* pitch, float* output, uint16_t frames,
                     uint16_t frame_offset, uint16_t pitch_step, WavetableSourceScratch& scratch);
    void render_sub(const WavetablePhaseFrame* pitch, float* output, DirectLane* direct, uint16_t frames,
                    uint16_t frame_offset, uint16_t pitch_step, const WavetableRowHint& hint);
    uint8_t ramp_start_frame(uint8_t oscillator, bool level) const;
    void set_ramp_start_frame(uint8_t oscillator, bool level, uint8_t frame);
    static float ramp_value(ControlRamp ramp, uint8_t start_frame, uint16_t frame);
    static void retarget_ramp(ControlRamp& ramp, uint8_t& start_frame, float target, uint16_t frame_offset);
};

static_assert(sizeof(WavetableSource) <= wavetable_source_state_max_bytes);
}
#endif
