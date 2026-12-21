/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "host_test.h"
#include "output_continuity.h"
#include <cassert>
#include <cmath>
#include <initializer_list>

SLATE_TEST(voice_handoff_ramps_to_the_new_signal) {
    slate::OutputContinuity handoff;
    handoff.initialize();
    handoff.begin(1.0f, slate::voice_handoff_frames);
    for (uint16_t frame = 0; frame < slate::voice_handoff_frames; ++frame) {
        const float sample = handoff.apply(0.0f);
        assert(sample >= 0.0f && sample <= 1.0f);
        if (frame == 0) assert(sample == 1.0f);
        if (frame == slate::voice_handoff_frames - 1) assert(sample == 0.0f);
    }
    assert(!handoff.active());
}

SLATE_TEST(handoff_interpolates_for_every_duration) {
    slate::OutputContinuity handoff;
    handoff.initialize();
    for (const uint16_t duration : {uint16_t(0), uint16_t(1), uint16_t(2), uint16_t(32), uint16_t(64)}) {
        handoff.begin(.75f, duration);
        for (uint16_t frame = 0; frame < duration; ++frame) {
            const float progress = duration == 1 ? 1 : static_cast<float>(frame) / (duration - 1);
            const float sample = handoff.apply(-.5f);
            assert(std::fabs(sample - (.75f + (-.5f - .75f) * progress)) <= 0x1p-22f);
            if (frame + 1 == duration) assert(sample == -.5f);
        }
        assert(!handoff.active());
        const float steady = handoff.apply(-.5f);
        assert(steady == -.5f);
    }
}

SLATE_TEST(binding_fade_ramps_to_silence) {
    slate::OutputFade fade;
    fade.initialize();
    fade.begin();
    for (uint16_t frame = 0; frame < slate::binding_fade_frames; ++frame) {
        const float sample = fade.apply(1.0f);
        assert(sample >= 0.0f && sample <= 1.0f);
        if (frame == 0) assert(sample == 1.0f);
        if (frame == slate::binding_fade_frames - 1) assert(sample == 0.0f);
    }
    assert(!fade.active());
}
