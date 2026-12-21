/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_AUDIO_CADENCE_H
#define SLATE_AUDIO_CADENCE_H
#include <stdint.h>
#define SLATE_CORE_CLOCK_HZ UINT32_C(168000000)
#define SLATE_AUDIO_BLOCK_FRAMES UINT32_C(32)
#define SLATE_AUDIO_FRAME_CYCLES UINT32_C(3997)
#define SLATE_AUDIO_BLOCK_CYCLES (SLATE_AUDIO_BLOCK_FRAMES * SLATE_AUDIO_FRAME_CYCLES)
#ifdef __cplusplus
namespace slate {
constexpr float audio_native_rate_hz =
    static_cast<float>(SLATE_CORE_CLOCK_HZ) / SLATE_AUDIO_FRAME_CYCLES;
}
#endif
#endif
