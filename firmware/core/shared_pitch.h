/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_SHARED_PITCH_H
#define SLATE_SHARED_PITCH_H

#include <cstddef>
#include <cstdint>
#include "instrument_limits.h"
#include "pitch_types.h"

namespace slate {
constexpr uint8_t shared_pitch_timbre_count = voice_allocation_timbre_count;

class SharedPitchService {
public:
    void initialize();
    bool set_shape(uint8_t timbre_id, PitchShape shape);
    PitchShape shape(uint8_t timbre_id) const;
    bool resolve(uint8_t timbre_id, int32_t key, ResolvedPitch& result) const;
    static ResolvedPitch from_key(uint8_t key);
    static float key_norm(uint8_t key);
    static bool write_scientific_name(uint8_t key, char* output, size_t capacity);

private:
    static constexpr size_t key_count = static_cast<size_t>(midi_key_max) + 1;
    PitchShape shapes_[shared_pitch_timbre_count];
    uint8_t quantized_[shared_pitch_timbre_count][key_count];
};
}
#endif
