/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_BYTES_EQUAL_H
#define SLATE_BYTES_EQUAL_H

#include <stddef.h>
#include <stdint.h>

namespace slate {
inline bool bytes_equal(const uint8_t* left, const uint8_t* right, size_t bytes) {
    for (size_t i = 0; i < bytes; ++i)
        if (left[i] != right[i]) return false;
    return true;
}

inline bool all_zero(const uint8_t* bytes, size_t count) {
    for (size_t i = 0; i < count; ++i)
        if (bytes[i] != 0) return false;
    return true;
}
}
#endif
