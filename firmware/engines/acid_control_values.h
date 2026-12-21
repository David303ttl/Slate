/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_ACID_CONTROL_VALUES_H
#define SLATE_ACID_CONTROL_VALUES_H

#include <cstdint>

namespace slate {
struct AcidSoundControls {
    uint32_t slide_frames;
    float slide_response;
    uint8_t waveform;
};
}
#endif
