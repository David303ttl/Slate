/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_OUTPUT_GAIN_H
#define SLATE_OUTPUT_GAIN_H

#include "block_ramp.h"
#include "audio_cadence.h"
#include "parameters.h"

namespace slate {
struct PreparedGain {
    float decibels;
    float amplitude;
    bool matches(float value) const;
};

bool prepare_output_gain(uint32_t parameter, float decibels, PreparedGain& output);

/* One cooperative-foreground owner. Edits prepare the next block's target;
 * rendering never reads descriptors or changes the adopted nominal ramp. */
class MasterOutputGain {
public:
    void initialize();
    bool set_decibels(float decibels) {
        return prepare_output_gain(SLATE_PARAMETER_OUTPUT_MASTER_GAIN, decibels, target_);
    }
    float decibels() const { return target_.decibels; }
    void begin_block() { ramp_ = {ramp_.target, target_.amplitude}; }
    bool ramping() const { return ramp_.previous != ramp_.target; }
    float steady_value() const { return ramp_.target; }
    float value(uint16_t frame) const { return ramp_.value(frame, SLATE_AUDIO_BLOCK_FRAMES); }
private:
    PreparedGain target_;
    BlockRamp ramp_;
};
}
#endif
