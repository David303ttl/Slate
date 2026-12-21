/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_WORD_SIZE_H
#define SLATE_WORD_SIZE_H
#include <cstdint>
#include <limits>

namespace slate {
constexpr uint8_t word_bits = std::numeric_limits<uint32_t>::digits;
constexpr uint8_t word_bytes = sizeof(uint32_t);
}
#endif
