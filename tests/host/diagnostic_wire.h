/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_TEST_DIAGNOSTIC_WIRE_H
#define SLATE_TEST_DIAGNOSTIC_WIRE_H
#include "diagnostic_format.h"
#include "midi_service.h"
#include <climits>
#include <cstdint>
#include <vector>

namespace slate::test {
// Writes the CRC trailer over the model through the payload of a complete request frame.
inline void seal_diagnostic_request(uint8_t* frame, uint32_t size) {
    using namespace slate::diagnostic_format;
    uint16_t crc = crc_initial;
    for (uint32_t index = model_offset; index < size - trailer_bytes; ++index) {
        crc ^= static_cast<uint16_t>(frame[index]) << CHAR_BIT;
        for (uint32_t bit = 0; bit < CHAR_BIT; ++bit)
            crc = static_cast<uint16_t>((crc << 1) ^ ((crc & crc_high_bit) != 0 ? crc_polynomial : 0));
    }
    for (uint32_t part = 0; part < crc_parts; ++part)
        frame[size - trailer_bytes + part] =
            static_cast<uint8_t>((crc >> (part * SLATE_MIDI_DATA_BITS)) & SLATE_MIDI_DATA_MASK);
}

// A sealed diagnostic request: identity, transaction, zero sequence and the payload packed in 7-bit groups.
inline std::vector<uint8_t> diagnostic_request(uint16_t transaction, const std::vector<uint8_t>& payload) {
    using namespace slate::diagnostic_format;
    std::vector<uint8_t> frame{SLATE_MIDI_SYSEX_START, prototype_manufacturer, model, device, major, minor, command,
                               static_cast<uint8_t>(transaction & SLATE_MIDI_DATA_MASK),
                               static_cast<uint8_t>(transaction >> SLATE_MIDI_DATA_BITS), 0, 0,
                               static_cast<uint8_t>(payload.size() & SLATE_MIDI_DATA_MASK),
                               static_cast<uint8_t>(payload.size() >> SLATE_MIDI_DATA_BITS)};
    for (size_t origin = 0; origin < payload.size(); origin += pack_group_bytes) {
        const size_t mask = frame.size();
        frame.push_back(0);
        for (size_t byte = origin; byte < payload.size() && byte < origin + pack_group_bytes; ++byte) {
            frame[mask] |= static_cast<uint8_t>((payload[byte] >> SLATE_MIDI_DATA_BITS) << (byte - origin));
            frame.push_back(payload[byte] & SLATE_MIDI_DATA_MASK);
        }
    }
    frame.resize(frame.size() + crc_parts);
    frame.push_back(SLATE_MIDI_SYSEX_END);
    seal_diagnostic_request(frame.data(), static_cast<uint32_t>(frame.size()));
    return frame;
}

inline std::vector<uint8_t> diagnostic_request(uint16_t transaction, DiagnosticOperation operation) {
    return diagnostic_request(transaction, {static_cast<uint8_t>(operation)});
}

// A parameter read or write: operation, timbre, then the parameter and value as little-endian words.
inline std::vector<uint8_t> diagnostic_parameter_request(uint16_t transaction, DiagnosticOperation operation,
                                                         uint8_t timbre, uint32_t parameter, uint32_t value_bits) {
    std::vector<uint8_t> payload{static_cast<uint8_t>(operation), timbre};
    for (const uint32_t word : {parameter, value_bits})
        for (uint32_t byte = 0; byte < diagnostic_format::word_bytes; ++byte)
            payload.push_back(static_cast<uint8_t>(word >> (byte * CHAR_BIT)));
    return diagnostic_request(transaction, payload);
}
}
#endif
