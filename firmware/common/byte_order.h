/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_BYTE_ORDER_H
#define SLATE_BYTE_ORDER_H

#include <limits.h>
#include <stdint.h>

namespace slate {
inline uint32_t load_le(const uint8_t* bytes, uint32_t size) {
    uint32_t value = 0;
    for (uint32_t i = 0; i < size; ++i) value |= uint32_t{bytes[i]} << (i * CHAR_BIT);
    return value;
}

inline void store_le(uint8_t* bytes, uint32_t size, uint32_t value) {
    for (uint32_t i = 0; i < size; ++i, value >>= CHAR_BIT) bytes[i] = static_cast<uint8_t>(value);
}

inline uint32_t load_be(const uint8_t* bytes, uint32_t size) {
    uint32_t value = 0;
    for (uint32_t i = 0; i < size; ++i) value = (value << CHAR_BIT) | bytes[i];
    return value;
}

inline void store_be(uint8_t* bytes, uint32_t size, uint32_t value) {
    for (uint32_t i = size; i != 0; --i, value >>= CHAR_BIT) bytes[i - 1] = static_cast<uint8_t>(value);
}

inline uint16_t le16(const uint8_t* bytes) { return static_cast<uint16_t>(load_le(bytes, sizeof(uint16_t))); }
inline uint32_t le32(const uint8_t* bytes) { return load_le(bytes, sizeof(uint32_t)); }
inline uint16_t be16(const uint8_t* bytes) { return static_cast<uint16_t>(load_be(bytes, sizeof(uint16_t))); }
inline uint32_t be32(const uint8_t* bytes) { return load_be(bytes, sizeof(uint32_t)); }
inline void store_le16(uint8_t* bytes, uint16_t value) { store_le(bytes, sizeof(value), value); }
inline void store_le32(uint8_t* bytes, uint32_t value) { store_le(bytes, sizeof(value), value); }
inline void store_be32(uint8_t* bytes, uint32_t value) { store_be(bytes, sizeof(value), value); }
}
#endif
