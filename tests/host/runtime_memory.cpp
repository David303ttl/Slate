/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "host_test.h"
#include <cassert>
#include <cstddef>
#include <cstdint>

extern "C" void* slate_runtime_memset(void* destination, int value, std::size_t count);
extern "C" void* slate_runtime_memcpy(void* destination, const void* source, std::size_t count);

namespace {
constexpr std::size_t alignment_residue_count = 4u;
constexpr std::size_t guard_bytes = 4u;
constexpr std::size_t maximum_tested_bytes = 256u;
constexpr std::size_t maximum_alignment_offset = alignment_residue_count - 1u;
constexpr std::size_t storage_bytes = guard_bytes * 2u + maximum_alignment_offset + maximum_tested_bytes;
constexpr std::uint8_t destination_canary = 0xa5u;
constexpr std::uint8_t source_pattern_seed = 0x17u;
constexpr std::uint8_t source_pattern_step = 0x29u;
constexpr int fill_values[] = {0, 0x5a, 0xff, 0x1ab, -1};
constexpr std::size_t fill_value_count = 5u;

bool verify_zero_length_calls() {
    return slate_runtime_memset(nullptr, 0, 0u) == nullptr
        && slate_runtime_memcpy(nullptr, nullptr, 0u) == nullptr;
}

bool verify_set() {
    for (std::size_t value_index = 0; value_index < fill_value_count; ++value_index) {
        for (std::size_t alignment = 0; alignment < alignment_residue_count; ++alignment) {
            for (std::size_t count = 0; count <= maximum_tested_bytes; ++count) {
                alignas(4) std::uint8_t storage[storage_bytes];
                for (std::size_t index = 0; index < storage_bytes; ++index) {
                    storage[index] = destination_canary;
                }
                auto* destination = storage + guard_bytes + alignment;
                if (slate_runtime_memset(destination, fill_values[value_index], count) != destination) {
                    return false;
                }
                const auto byte = static_cast<std::uint8_t>(fill_values[value_index]);
                for (std::size_t index = 0; index < storage_bytes; ++index) {
                    const bool inside = index >= guard_bytes + alignment
                        && index < guard_bytes + alignment + count;
                    const auto expected = inside ? byte : destination_canary;
                    if (storage[index] != expected) return false;
                }
            }
        }
    }
    return true;
}

std::uint8_t source_pattern(std::size_t index) {
    return static_cast<std::uint8_t>(source_pattern_seed + index * source_pattern_step);
}

bool verify_copy() {
    for (std::size_t source_alignment = 0; source_alignment < alignment_residue_count; ++source_alignment) {
        for (std::size_t destination_alignment = 0;
             destination_alignment < alignment_residue_count; ++destination_alignment) {
            for (std::size_t count = 0; count <= maximum_tested_bytes; ++count) {
                alignas(4) std::uint8_t source[storage_bytes];
                alignas(4) std::uint8_t original_source[storage_bytes];
                alignas(4) std::uint8_t destination_storage[storage_bytes];
                for (std::size_t index = 0; index < storage_bytes; ++index) {
                    source[index] = source_pattern(index);
                    original_source[index] = source[index];
                    destination_storage[index] = destination_canary;
                }
                const auto source_offset = guard_bytes + source_alignment;
                const auto destination_offset = guard_bytes + destination_alignment;
                const auto* input = source + source_offset;
                auto* destination = destination_storage + destination_offset;
                if (slate_runtime_memcpy(destination, input, count) != destination) return false;
                for (std::size_t index = 0; index < storage_bytes; ++index) {
                    if (source[index] != original_source[index]) return false;
                    const bool inside = index >= destination_offset
                        && index < destination_offset + count;
                    const auto expected = inside
                        ? source_pattern(source_offset + index - destination_offset)
                        : destination_canary;
                    if (destination_storage[index] != expected) return false;
                }
            }
        }
    }
    return true;
}
}

SLATE_TEST(zero_length_calls_return_null) {
    assert(verify_zero_length_calls());
}

SLATE_TEST(set_fills_exactly_the_requested_bytes) {
    assert(verify_set());
}

SLATE_TEST(copy_moves_exactly_the_requested_bytes) {
    assert(verify_copy());
}
