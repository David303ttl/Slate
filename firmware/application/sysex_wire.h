/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_SYSEX_WIRE_H
#define SLATE_SYSEX_WIRE_H

#include <climits>
#include <stdint.h>
#include "midi_wire.h"

/* SysEx data encoding shared by the public and diagnostic protocols: 14-bit words as two seven-bit
 * bytes, payload groups of seven octets behind a mask of their high bits, and a CRC-16 sent as three
 * seven-bit parts. */
namespace slate {
constexpr uint16_t sysex_crc_initial = UINT16_MAX;
constexpr uint16_t sysex_crc_polynomial = 0x1021;
constexpr uint16_t sysex_crc_update(uint16_t crc, uint8_t byte) {
    constexpr unsigned upper_tap = 12, lower_tap = 5;
    constexpr unsigned fold_shift = CHAR_BIT / 2;
    static_assert(sysex_crc_polynomial == (1 << upper_tap | 1 << lower_tap | 1));
    unsigned folded = (crc >> CHAR_BIT) ^ byte;
    folded ^= folded >> fold_shift;
    return static_cast<uint16_t>((static_cast<unsigned>(crc) << CHAR_BIT) ^
                                 (folded << upper_tap) ^ (folded << lower_tap) ^ folded);
}

namespace sysex_wire {
constexpr uint8_t data_bits = SLATE_MIDI_DATA_BITS;
constexpr uint8_t data_mask = SLATE_MIDI_DATA_MASK;
constexpr uint8_t group_bytes = data_bits;
constexpr uint8_t crc_parts = 3;
constexpr uint8_t trailer_bytes = crc_parts + 1;
static_assert(crc_parts * data_bits >= sizeof(uint16_t) * CHAR_BIT, "CRC parts cover the CRC");

constexpr uint32_t packed_size(uint32_t raw_bytes) { return raw_bytes + (raw_bytes + group_bytes - 1) / group_bytes; }

inline uint16_t load_word14(const uint8_t* wire) { return static_cast<uint16_t>(wire[0] | (wire[1] << data_bits)); }
inline void store_word14(uint8_t* wire, uint16_t value) {
    wire[0] = static_cast<uint8_t>(value & data_mask);
    wire[1] = static_cast<uint8_t>((value >> data_bits) & data_mask);
}

inline uint16_t crc(const uint8_t* wire, uint32_t count, uint16_t value = sysex_crc_initial) {
    for (uint32_t i = 0; i < count; ++i) value = sysex_crc_update(value, wire[i]);
    return value;
}
inline void store_crc(uint8_t* wire, uint16_t value) {
    for (uint8_t part = 0; part < crc_parts; ++part, value >>= data_bits)
        wire[part] = static_cast<uint8_t>(value & data_mask);
}
inline bool crc_matches(const uint8_t* wire, uint16_t value) {
    for (uint8_t part = 0; part < crc_parts; ++part, value >>= data_bits)
        if (wire[part] != (value & data_mask)) return false;
    return true;
}

inline uint32_t pack_group(const uint8_t* raw, uint32_t count, uint8_t* wire) {
    uint8_t mask = 0;
    for (uint32_t i = 0; i < count; ++i) {
        mask = static_cast<uint8_t>(mask | ((raw[i] >> data_bits) << i));
        wire[i + 1] = static_cast<uint8_t>(raw[i] & data_mask);
    }
    wire[0] = mask;
    return count + 1;
}

inline bool unpack_group(const uint8_t* wire, uint32_t count, uint8_t* raw) {
    const uint8_t mask = wire[0];
    if ((mask >> count) != 0) return false;
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t byte = wire[i + 1];
        if ((byte >> data_bits) != 0) return false;
        raw[i] = static_cast<uint8_t>(byte | (((mask >> i) & 1u) << data_bits));
    }
    return true;
}
}
}
#endif
