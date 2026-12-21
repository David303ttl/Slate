/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_VELOCITY_RESPONSE_H
#define SLATE_VELOCITY_RESPONSE_H

#include "synthesis_kernel.h"

namespace slate {
struct VelocityResponse {
    float note;
    float cutoff_offset;
    AmplifierGain gain;
    float gain_depth;
    float modulation_gain = 1;
    float accent_multiplier = 1;
    bool has_gain;
    bool has_filter_output;

    void set_accent_multiplier(float multiplier) {
        if (accent_multiplier == multiplier) return;
        accent_multiplier = multiplier;
        if (has_gain) update_gain(gain_depth);
    }

    void accept_shaped_note(EnvelopeActionKind action, float next_note, float depth) {
        if (action == EnvelopeActionKind::release || action == EnvelopeActionKind::tie) return;
        if (next_note == note) {
            prepare_gain(depth);
            return;
        }
        note = next_note;
        update_gain(depth);
    }

    void accept_note(EnvelopeActionKind action, NoteVelocity velocity, float exponent, float depth) {
        if (action == EnvelopeActionKind::release || action == EnvelopeActionKind::tie) return;
        accept_shaped_note(action, velocity.shaped(exponent), depth);
    }

    void prepare_gain(float depth) {
        if (has_gain && gain_depth == depth) return;
        update_gain(depth);
    }

    void set_modulation_gain(float gain) {
        if (gain == modulation_gain) return;
        modulation_gain = gain;
        if (has_gain) update_gain(gain_depth);
    }

    bool prepare_lowpass(SynthesisFilter& filter, const PreparedSoundControls& sound,
                         const SynthesisFilterControls& synthesis, float velocity_vcf_depth,
                         SynthesisFilterPrepared& resolved, float key, float envelope,
                         float cutoff_lfo, uint16_t frames) {
        const float next = velocity_centered_offset(note, velocity_vcf_depth);
        const uint16_t ramp_frames = has_filter_output && next != cutoff_offset ? frames : 0;
        if (!filter.begin_block(synthesis, sound.neutral_lowpass, resolved,
                                key, envelope, cutoff_lfo + next, ramp_frames)) return false;
        cutoff_offset = next;
        return true;
    }

private:
    void update_gain(float depth) {
        const float target = (depth == 0 ? 1 : velocity_gain(note, depth)) *
            accent_multiplier * modulation_gain;
        if (!has_gain) {
            gain.reset(target);
            has_gain = true;
        } else gain.retarget(target);
        gain_depth = depth;
    }
};
}
#endif
