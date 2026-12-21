/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_CONTROL_TEST_SUPPORT_H
#define SLATE_CONTROL_TEST_SUPPORT_H
#include "synthesis_kernel.h"
#include "sub_controls.h"

inline bool prepare_fixture_controls(const slate::PreparedControls& input,
    const slate::PreparedControls* cached, const slate::ParameterDelta* delta,
    slate::PreparedSoundControls& output) {
    return input.modulation->engine_id != slate::EngineId::subtractive ||
        slate::prepare_sub_controls(input, cached, delta, output);
}

template<class Kernel>
inline bool render_mono_for_test(Kernel& kernel, float* output, uint16_t frames,
                                 const slate::EngineBlockContext& block) {
    float output_a[SLATE_AUDIO_BLOCK_FRAMES]{};
    float output_b[SLATE_AUDIO_BLOCK_FRAMES]{};
    const bool mixed = kernel.render_block(output_a, output_b, frames, block);
    for (uint16_t frame = 0; frame < frames; ++frame)
        output[frame] = output_a[frame] + output_b[frame];
    return mixed;
}
#endif
