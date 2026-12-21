/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_SUB_SOURCE_H
#define SLATE_SUB_SOURCE_H

#include "sub_control_values.h"
#include "articulated_pitch.h"
#include "direct_route.h"
#include "oscillator_rows.h"

namespace slate {
constexpr uint8_t sub_divider_period = 4;
constexpr uint8_t sub_divider_mask = sub_divider_period - 1;
constexpr uint8_t sub_shape_transition_frames = SLATE_AUDIO_BLOCK_FRAMES;
constexpr float sub_source_mix_scale = 1.0f / sub_source_lane_count;
constexpr size_t sub_source_state_bytes = 24;

struct SubSourceGains { float saw; float pulse; float sub; float noise; };

struct PreparedSubSourceFrame {
    uint32_t increment;
    SubSourceGains gains;
};

class SubSourceSpan {
public:
    uint16_t frames() const { return frames_; }
    PreparedSubSourceFrame frame(const PhaseIncrementSpan& trajectory, uint16_t index) const {
        auto cursor = trajectory.cursor();
        uint32_t increment = trajectory.target();
        for (uint16_t frame = 0; frame <= index; ++frame)
            increment = trajectory.next(frame, cursor);
        return {increment, gains_[index * gain_stride_]};
    }
    uint32_t duty_phase_at(uint16_t index) const {
        return duty_ + static_cast<uint32_t>(duty_step_) * index;
    }
    float duty_at(uint16_t index) const {
        return static_cast<float>(duty_phase_at(index)) * oscillator_phase_to_cycles;
    }
private:
    friend class SubSourceControls;
    friend class SubSource;
    SubSourceGains gains_[SLATE_AUDIO_BLOCK_FRAMES];
    uint32_t duty_;
    int32_t duty_step_;
    uint16_t frames_;
    uint8_t shape_;
    bool direct_;
    uint8_t gain_stride_;
};
constexpr size_t sub_source_span_bytes = sizeof(SubSourceSpan);

/* One physical/engine binding. Note actions, Release and successor logical
 * handles do not initialize this state. Only rendered samples advance it. */
class SubSource {
public:
    bool initialize(const VoiceInitializationContext& identity, const SubSourceControls& controls);
    /* Use the trajectory validated when preparing this span. A non-null `direct` receives the sub
     * lane while the sound routes it Direct or is still crossfading away from it; otherwise the
     * lane is summed into `output` and `direct->active` is false. */
    bool render(const SubSourceSpan& span, const PhaseIncrementSpan& trajectory, const RowHint& hint,
                float* output, DirectLane* direct = nullptr);
    uint32_t phase_word() const { return phase_; }
    uint32_t noise_word() const { return noise_; }
    uint8_t divider() const { return divider_; }
    const RowLevel& rows() const { return rows_; }
    bool transitioning() const { return shape_position_ < sub_shape_transition_frames; }
private:
    void publish_oscillator(uint32_t phase, uint32_t divider, uint32_t noise_word);
    template<bool moving_pitch>
    bool render_prepared(const SubSourceSpan& span, const PhaseIncrementSpan& trajectory,
                         float* output, float* direct, const PackedRowBlend& rows);
    template<bool steady_gains_only, bool sub_sine, bool moving_pitch>
    [[gnu::noinline]] void render_full_row(const SubSourceSpan& span, float* output, uint16_t offset, uint16_t end,
                                           const PhaseIncrementSpan& trajectory, PhaseIncrementCursor& pitch,
                                           const PackedSawRow& row);
    template<bool sub_sine, bool moving_pitch>
    [[gnu::noinline]] void render_full_row_fade(const SubSourceSpan& span, float* output, uint16_t offset,
                                                uint16_t end, const PhaseIncrementSpan& trajectory,
                                                PhaseIncrementCursor& pitch, const PackedRowBlend& rows);
    [[gnu::noinline]] void render_general_span(const SubSourceSpan& span, float* output, float* direct,
                                               uint16_t offset, uint16_t end, const PhaseIncrementSpan& trajectory,
                                               PhaseIncrementCursor& pitch, const PackedRowBlend& rows);
    [[gnu::noinline]] void render_transition_span(const SubSourceSpan& span, float* output, float* direct,
                                                  uint16_t offset, uint16_t end, const PhaseIncrementSpan& trajectory,
                                                  PhaseIncrementCursor& pitch, const PackedRowBlend& rows);
    uint32_t phase_;
    uint32_t noise_;
    float direct_weight_;
    RowLevel rows_;
    uint8_t divider_;
    uint8_t shape_;
    uint8_t target_shape_;
    uint8_t shape_position_;
};
static_assert(sizeof(SubSource) == sub_source_state_bytes, "bounded SUB source history");
static_assert(sizeof(SubSourceControls) == sub_source_controls_bytes, "bounded SUB source controls");
static_assert(std::is_trivially_copyable<SubSource>::value &&
              std::is_trivially_copyable<SubSourceControls>::value, "explicit SUB source lifetime");
}
#endif
