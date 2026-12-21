/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
/* Generated from definitions/dsp/scales.json. Do not edit. */
#ifndef SLATE_GENERATED_SCALES_H
#define SLATE_GENERATED_SCALES_H
#include <cstdint>
namespace slate {
/* Root-relative pitch-class mask by `pitch.scale` choice index; bit n is n semitones above the root. */
constexpr uint8_t scale_count = 23;
inline constexpr uint16_t scale_pitch_class_masks[scale_count] = {
    UINT16_C(0xFFF) /* 0 Chromatic */,
    UINT16_C(0xAB5) /* 1 Major */,
    UINT16_C(0x5AD) /* 2 Natural Minor */,
    UINT16_C(0x9AD) /* 3 Harmonic Minor */,
    UINT16_C(0xAAD) /* 4 Melodic Minor */,
    UINT16_C(0x6AD) /* 5 Dorian */,
    UINT16_C(0x5AB) /* 6 Phrygian */,
    UINT16_C(0xAD5) /* 7 Lydian */,
    UINT16_C(0x6B5) /* 8 Mixolydian */,
    UINT16_C(0x56B) /* 9 Locrian */,
    UINT16_C(0x295) /* 10 Major Pentatonic */,
    UINT16_C(0x4A9) /* 11 Minor Pentatonic */,
    UINT16_C(0x4E9) /* 12 Blues */,
    UINT16_C(0x29D) /* 13 Major Blues */,
    UINT16_C(0x9B5) /* 14 Harmonic Major */,
    UINT16_C(0x5B3) /* 15 Phrygian Dominant */,
    UINT16_C(0x9B3) /* 16 Double Harmonic */,
    UINT16_C(0x9CD) /* 17 Hungarian Minor */,
    UINT16_C(0x555) /* 18 Whole Tone */,
    UINT16_C(0xB6D) /* 19 Diminished W-H */,
    UINT16_C(0x6DB) /* 20 Diminished H-W */,
    UINT16_C(0x18D) /* 21 Hirajoshi */,
    UINT16_C(0x4A3) /* 22 In Sen */
};
}
#endif
