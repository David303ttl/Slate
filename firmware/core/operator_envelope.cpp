/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "operator_envelope.h"

namespace slate {
namespace {
constexpr uint8_t linear_shape = 0;
constexpr float silent_level = 0;

OperatorEnvelopeSegment segment(OperatorEnvelope::Stage stage) {
    switch (stage) {
    case OperatorEnvelope::Stage::attack: return operator_envelope_attack;
    case OperatorEnvelope::Stage::decay: return operator_envelope_decay;
    case OperatorEnvelope::Stage::sustain: return operator_envelope_sustain;
    default: return operator_envelope_release;
    }
}

OperatorEnvelope::Stage successor(OperatorEnvelope::Stage stage) {
    switch (stage) {
    case OperatorEnvelope::Stage::quick_release: return OperatorEnvelope::Stage::attack;
    case OperatorEnvelope::Stage::attack: return OperatorEnvelope::Stage::decay;
    case OperatorEnvelope::Stage::decay: return OperatorEnvelope::Stage::sustain;
    case OperatorEnvelope::Stage::sustain: return OperatorEnvelope::Stage::hold;
    default: return OperatorEnvelope::Stage::idle;
    }
}
}

void OperatorEnvelope::enter(Stage stage) {
    stage_ = stage;
    from_ = value_;
    elapsed_ = 0;
}

void OperatorEnvelope::trigger() {
    if (value_ != 0) {
        enter(Stage::quick_release);
        return;
    }
    enter(Stage::attack);
}

void OperatorEnvelope::release() {
    if (stage_ != Stage::idle) enter(Stage::release);
}

float OperatorEnvelope::advance(const OperatorEnvelopeControls& controls, uint32_t frames) {
    for (;;) {
        if (stage_ == Stage::idle) return value_;
        if (stage_ == Stage::hold) {
            value_ = controls.levels[operator_envelope_sustain];
            return value_;
        }
        const bool quick = stage_ == Stage::quick_release;
        const auto index = segment(stage_);
        const uint32_t duration = quick ? operator_envelope_quick_release_samples : controls.samples[index];
        const float target = quick ? silent_level : controls.levels[index];
        const uint32_t remaining = duration > elapsed_ ? duration - elapsed_ : 0;
        if (frames >= remaining) {
            frames -= remaining;
            value_ = target;
            enter(successor(stage_));
            continue;
        }
        elapsed_ += frames;
        const float progress = static_cast<float>(elapsed_) / static_cast<float>(duration);
        value_ = from_ + (target - from_) * envelope_shape_value(quick ? linear_shape : controls.shapes[index], progress);
        return value_;
    }
}
}
