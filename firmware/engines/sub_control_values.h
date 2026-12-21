/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_SUB_CONTROL_VALUES_H
#define SLATE_SUB_CONTROL_VALUES_H
#include <cstddef>
#include <cstdint>
#include "engine_controls.h"

namespace slate {
constexpr uint8_t sub_source_lane_count = 4;
constexpr size_t sub_source_controls_bytes = 80;
struct SubSourceRamp {
    float previous;
    float target;
    uint16_t start_frame;

    float value(uint16_t frame, uint16_t frames) const {
        if (frame + 1u == frames) return target;
        if (start_frame != 0) {
            if (frame <= start_frame) return previous;
            const uint16_t ramp_frames = frames - start_frame - 1u;
            return previous + (target - previous) * static_cast<float>(frame - start_frame) /
                static_cast<float>(ramp_frames);
        }
        return previous + (target - previous) * static_cast<float>(frame + 1u) /
            static_cast<float>(frames);
    }
    void settle() {
        previous = target;
        start_frame = 0;
    }
};
class SubSourceSpan;
class SubSource;
struct PhaseIncrementSpan;
class SubSourceControls {
public:
    void reset() { *this = {}; }
    /* Once per SLATE_AUDIO_BLOCK_FRAMES block, including silent blocks. The previous
     * block has elapsed independently of the existence of a physical member. */
    bool prepare_block(const PreparedControls& controls, uint16_t frames);
    void settle_block();
    void carry(uint64_t generation) {
        settle_block();
        generation_ = generation;
    }
    bool modulate_width(const SubSourceControls& base, float target, uint16_t frame_offset);
    bool modulate_levels(const SubSourceControls& base,
                         const float targets[sub_source_lane_count], uint16_t frame_offset);
    void copy_level_targets(float targets[sub_source_lane_count]) const {
        const SubSourceRamp* const lanes[sub_source_lane_count]{&saw_, &pulse_, &sub_, &noise_};
        for (uint8_t lane = 0; lane < sub_source_lane_count; ++lane) targets[lane] = lanes[lane]->target;
    }
    float width_target() const { return width_.target; }
    bool prepare_span(const PhaseIncrementSpan& increments, uint16_t frames,
                      const EngineBlockContext& block, SubSourceSpan& output) const;
    bool width_transitioning() const { return width_.previous != width_.target; }
private:
    friend class SubSource;
    void prepare_duty();
    void retarget_duty(uint16_t frame_offset);
    uint64_t generation_;
    SubSourceRamp saw_;
    SubSourceRamp pulse_;
    SubSourceRamp sub_;
    SubSourceRamp noise_;
    SubSourceRamp width_;
    uint32_t duty_target_;
    int32_t duty_step_;
    uint8_t shape_;
    bool direct_;
    bool gains_moving_;
};
}
#endif
