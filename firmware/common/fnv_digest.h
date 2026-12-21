/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_FNV_DIGEST_H
#define SLATE_FNV_DIGEST_H

#include <stddef.h>
#include <stdint.h>

namespace slate {
/* 32-bit FNV-1a: identity checks and fixture digests, not a cryptographic hash. */
constexpr uint32_t fnv_offset = 2166136261u, fnv_prime = 16777619u;
inline uint32_t digest_bytes(uint32_t digest, const uint8_t* bytes, size_t count) {
    for (size_t byte = 0; byte < count; ++byte) digest = (digest ^ bytes[byte]) * fnv_prime;
    return digest;
}
}
#endif
