/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_DECIMAL_TEXT_H
#define SLATE_DECIMAL_TEXT_H

#include <stddef.h>
#include <stdint.h>

namespace slate {
constexpr uint32_t decimal_radix = 10;

inline void write_decimal_digits(char* digits, uint32_t count, uint32_t value) {
    for (; count != 0; value /= decimal_radix) digits[--count] = static_cast<char>('0' + value % decimal_radix);
}

/* Writes value unpadded in at most width cells that end before end. Returns its first digit, or nullptr
 * when value needs more than width cells. */
inline char* write_decimal_before(char* end, uint32_t value, uint32_t width = UINT32_MAX) {
    do {
        if (width-- == 0) return nullptr;
        *--end = static_cast<char>('0' + value % decimal_radix);
        value /= decimal_radix;
    } while (value != 0);
    return end;
}

template<size_t Size>
size_t write_decimal_text(uint32_t value, char (&text)[Size]) {
    static_assert(Size > 1u);
    char* const end = text + Size - 1u;
    const char* start = write_decimal_before(end, value, Size - 1u);
    const size_t length = start != nullptr ? static_cast<size_t>(end - start) : Size;
    if (length >= Size) {
        text[0] = 0;
        return 0;
    }
    for (size_t index = 0; index < length; ++index) text[index] = start[index];
    text[length] = 0;
    return length;
}

inline bool read_decimal_digits(const uint8_t* digits, uint32_t count, uint32_t& value) {
    value = 0;
    for (uint32_t i = 0; i < count; ++i) {
        if (digits[i] < '0' || digits[i] >= '0' + decimal_radix) return false;
        value = value * decimal_radix + (digits[i] - '0');
    }
    return true;
}
}
#endif
