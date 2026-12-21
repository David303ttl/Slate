/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_ELAPSED_TIME_H
#define SLATE_ELAPSED_TIME_H

#include <stdint.h>

namespace slate {
// Wrap-safe: true once duration has passed since start on a free-running 32-bit counter.
inline bool elapsed(uint32_t now, uint32_t start, uint32_t duration) { return now - start >= duration; }
}  // namespace slate

#endif
