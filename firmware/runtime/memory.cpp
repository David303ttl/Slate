/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include <stddef.h>
#include <stdint.h>
namespace {
constexpr size_t memory_word_bytes = sizeof(uint32_t);
/* Aligned copies of this fixed size compile to inline multi-register loads and stores. */
[[maybe_unused]] constexpr size_t memory_block_bytes = 8u * memory_word_bytes;
constexpr uintptr_t memory_word_alignment_mask = alignof(uint32_t) - 1u;
constexpr uint32_t repeated_byte_multiplier = 0x01010101u;
static_assert((alignof(uint32_t) & memory_word_alignment_mask) == 0u,
              "uint32_t alignment must be a power of two");

bool is_memory_word_aligned(const void* pointer) {
    return (reinterpret_cast<uintptr_t>(pointer) & memory_word_alignment_mask) == 0u;
}
}

/* Fixed-size builtin copies preserve byte object representations without typed aliasing. */
extern "C" void* memset(void* destination, int value, size_t count) {
    if (count == 0u) return destination;

    auto* output = static_cast<unsigned char*>(destination);
    const auto byte = static_cast<uint8_t>(value);
    const uint32_t repeated_byte = static_cast<uint32_t>(byte) * repeated_byte_multiplier;

    while (count != 0u && !is_memory_word_aligned(output)) {
        *output++ = byte;
        --count;
    }
    while (count >= memory_word_bytes) {
        /* Fixed-size builtin copy is alias-safe and cannot recurse into this variable-size routine. */
        __builtin_memcpy(output, &repeated_byte, sizeof(repeated_byte));
        output += memory_word_bytes;
        count -= memory_word_bytes;
    }
    while (count != 0u) {
        *output++ = byte;
        --count;
    }
    return destination;
}
extern "C" void* memcpy(void* destination, const void* source, size_t count) {
    if (count == 0u) return destination;

    auto* output = static_cast<unsigned char*>(destination);
    const auto* input = static_cast<const unsigned char*>(source);

    if (is_memory_word_aligned(output) && is_memory_word_aligned(input)) {
#if !defined(SLATE_USB_STORAGE_DEVICE)  // The bootloader keeps the word loop: its image is replaced only by ROM service.
        while (count >= memory_block_bytes) {
            __builtin_memcpy(__builtin_assume_aligned(output, memory_word_bytes),
                             __builtin_assume_aligned(input, memory_word_bytes), memory_block_bytes);
            output += memory_block_bytes;
            input += memory_block_bytes;
            count -= memory_block_bytes;
        }
#endif
        while (count >= memory_word_bytes) {
            uint32_t word;
            __builtin_memcpy(&word, input, sizeof(word));
            __builtin_memcpy(output, &word, sizeof(word));
            output += memory_word_bytes;
            input += memory_word_bytes;
            count -= memory_word_bytes;
        }
    }
    while (count != 0u) {
        *output++ = *input++;
        --count;
    }
    return destination;
}
