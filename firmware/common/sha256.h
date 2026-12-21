/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_SHA256_H
#define SLATE_SHA256_H
#include <stdint.h>
namespace slate {
constexpr uint32_t sha256_word_count = 8;
constexpr uint32_t sha256_block_bytes = 64;
constexpr uint32_t sha256_digest_bytes = 32;
struct Sha256 { uint32_t state[sha256_word_count]; uint8_t block[sha256_block_bytes]; uint64_t bytes; uint32_t used; };
void sha256_init(Sha256& context);
void sha256_update(Sha256& context, const uint8_t* input, uint32_t bytes);
void sha256_finish(Sha256& context, uint8_t* digest);
}
#endif
