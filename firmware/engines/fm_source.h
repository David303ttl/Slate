/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_FM_SOURCE_H
#define SLATE_FM_SOURCE_H

#include <cstdint>
#include "acid_square_waveform.h"
#include "audio_cadence.h"
#include "fm_control_values.h"
#include "oscillator_rows.h"

namespace slate {
constexpr uint8_t fm_all_operators = (1u << fm_operator_count) - 1u;
/* Feedback averages the last two taps, which damps the self-oscillation limit cycle. */
constexpr uint8_t fm_feedback_history = 2;

struct FmWaveParams {
    AcidSawSquareShape shape;
    RowBlend rows;
    uint32_t duty;
    float pulse_gain;
};

/* `row_increment` is the operator's largest nominal increment magnitude over the rest of the nominal
 * block. `bank` holds the resident cycle of a WT operator; a null bank is silent. */
struct FmOperatorSpan {
    float envelope_from;
    float envelope_to;
    uint32_t row_increment;
    const WavetableBank* bank;
    float sweep_from = oscillator_bipolar_positive;
    float sweep_step = 0;
};

struct FmSourceScratch {
    float input[fm_operator_count][SLATE_AUDIO_BLOCK_FRAMES];
    float drive[SLATE_AUDIO_BLOCK_FRAMES];
};

bool valid_fm_source_values(const FmSourceValues& values);

/* Four through-zero operators. Each operator reads its own root lane: the played pitch, or a fixed
 * or swept variant of it. A modulator's drive is its envelope-scaled output times its own
 * nominal increment, taken before the output level. Each route scales the drive by its own depth:
 * an immediate route adds it to the destination increment in the same sample; a delayed route adds
 * the mean of the source's two previous drives. Operators joined by a delayed route form a stepped
 * group rendered sample-interleaved; all others render a block at a time. Level, route depth and
 * feedback ramp linearly from the previous span's targets. */
class FmSource {
public:
    void reset();
    void restart_phase(uint8_t operators);
    void restart_noise(uint8_t operators);
    /* roots[op] holds the per-frame unscaled phase increment the operator's ratio multiplies.
     * `decide` opens a row decision interval: a nominal block start or a pitch-changing event. Other
     * spans keep the decision and only drop unsafe rows. `values` must satisfy `valid_fm_source_values`;
     * the caller validates them when they change. */
    bool render(const FmSourceValues& values, const FmOperatorSpan (&operators)[fm_operator_count],
                const float* const (&roots)[fm_operator_count], bool decide,
                uint16_t frames, float* output, FmSourceScratch& scratch);
    uint32_t phase(uint8_t op) const { return phase_[op]; }

private:
    void adopt_targets(const FmSourceValues& values);
    struct Ramp {
        float from;
        float step;
    };
    struct OperatorSpan {
        Ramp envelope;
        Ramp level;
        Ramp sweep;
        float ratio;
        const float* root;
        FmWaveParams wave;
        FmWaveform waveform;
        bool swept;
    };
    using RouteRamps = Ramp[fm_operator_count][fm_operator_count];
    struct RingMemberCommon {
        float* lane;
        const float* root;
        float ratio;
        Ramp envelope;
        Ramp next;
        Ramp sweep;
        bool chained;
    };
    template<class Policy>
    struct RingMember : RingMemberCommon, Policy::Data {};
    struct RingCarry {
        Ramp loop;
        Ramp feedback;
        float older;
        float newer;
        float previous;
        float latest;
        bool looped;
        bool last_active;
    };
    struct OperatorSample {
        float tap;
        float drive;
    };
    template<class Fed, class Sample>
    [[gnu::always_inline]] static inline OperatorSample step_operator(
        float root_sample, float ratio, float input, Ramp envelope, float position,
        Fed fed, Ramp feedback, uint32_t& phase, float& previous, float& latest, Sample&& sample);
    template<class Drive>
    [[gnu::always_inline]] static inline void accumulate_route(float* lane, bool first_write, const Ramp& depth,
                                                               uint16_t frames, Drive&& drive);
    template<class Policy, uint8_t FixedCount, bool Swept, class HasFeedback, class HasExternal>
    [[gnu::always_inline]] static inline void render_ring_loop_body(const RingMember<Policy>* members, uint8_t count,
                                                                    uint8_t fed, uint32_t* phase, uint32_t* noise,
                                                                    RingCarry& ring, uint16_t frames,
                                                                    HasFeedback has_feedback, HasExternal has_external);
    template<class Policy, uint8_t FixedCount, bool Swept>
    [[gnu::always_inline]] static inline void render_ring_loop(const RingMember<Policy>* members, uint8_t count,
                                                               uint8_t fed, uint32_t* phase, uint32_t* noise,
                                                               RingCarry& ring, uint16_t frames, bool external_input);
    template<FmWaveform W, bool Feedback>
    void render_operator(uint8_t op, const OperatorSpan& span, Ramp feedback, uint16_t frames,
                         const float* input, float* output, float* drive);
    void render_group(const FmAlgorithm& algorithm, uint8_t first, uint8_t last, uint8_t needed,
                      const uint8_t (&routed)[fm_operator_count], const OperatorSpan (&spans)[fm_operator_count],
                      const RouteRamps& routes, uint8_t feedback_op, Ramp feedback,
                      uint16_t frames, float* output, FmSourceScratch& scratch, uint8_t& lane_dirty);
    template<class Policy, uint8_t FixedCount, bool Swept>
    [[gnu::noinline]] static void render_ring(const RingMember<Policy>* members, uint8_t count, uint8_t fed,
                                              uint32_t* phases, uint32_t* noises, RingCarry& carry,
                                              uint16_t frames, bool external_input);
    template<class Wave0, class Wave1, bool Swept, class Fed0, class Fed1, class ExternalInput>
    [[gnu::always_inline]] static inline void render_pair_ring_body(
        RingMemberCommon m0, Wave0 w0, RingMemberCommon m1, Wave1 w1,
        Fed0 fed0, Fed1 fed1, ExternalInput external_input,
        uint32_t& phase0, uint32_t& phase1, RingCarry& ring, uint16_t frames);
    template<class Wave0, class Wave1, bool Swept>
    [[gnu::noinline]] static void render_pair_ring(const RingMemberCommon& m0, const Wave0& w0,
                                                   const RingMemberCommon& m1, const Wave1& w1,
                                                   uint8_t fed, uint32_t& phase0, uint32_t& phase1,
                                                   RingCarry& ring, uint16_t frames, bool external_input);
    void clear_drive_history();
    RowBlend select_rows(uint8_t op, FmWaveform wave, const FmOperatorSpan& span, bool decide);
    uint32_t phase_[fm_operator_count];
    uint32_t noise_[fm_operator_count];
    float level_[fm_operator_count];
    float route_[fm_operator_count][fm_operator_count];
    float feedback_;
    float history_[fm_feedback_history];
    float drive_history_[fm_operator_count][fm_feedback_history];
    RowLevel rows_[fm_operator_count];
    uint32_t row_tag_[fm_operator_count];
    uint8_t rows_table_;
    uint8_t rows_held_;
    uint8_t algorithm_;
    uint8_t feedback_operator_;
    bool started_;
};
}
#endif
