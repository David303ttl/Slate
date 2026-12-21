/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_PRESET_LAYOUT_H
#define SLATE_PRESET_LAYOUT_H

#include <climits>
#include "byte_order.h"
#include "bytes_equal.h"
#include "preset_bindings.h"

namespace slate::preset {
enum class Kind : uint8_t {
    program = 1, project = 2, config = 3,
    acid_pattern = acid_pattern_record_kind, linear_pattern = linear_pattern_record_kind,
    euclidean_pattern = euclidean_pattern_record_kind,
    bank_name = 7
};

constexpr const char* pattern_file(Kind kind) {
    for (const auto& layout : pattern_kinds)
        if (layout.kind == static_cast<uint8_t>(kind)) return layout.file;
    return nullptr;
}
constexpr bool pattern_kind(Kind kind) { return pattern_file(kind) != nullptr; }
constexpr bool banked_kind(Kind kind) {
    return kind == Kind::program || kind == Kind::bank_name || pattern_kind(kind);
}
inline constexpr uint8_t pattern_kind_count = sizeof(pattern_kinds) / sizeof(pattern_kinds[0]);
constexpr uint8_t pattern_kind_index(Kind kind) {
    for (uint8_t index = 0; index < pattern_kind_count; ++index)
        if (pattern_kinds[index].kind == static_cast<uint8_t>(kind)) return index;
    return 0;
}
constexpr uint32_t pattern_kind_mask() {
    uint32_t mask = 0;
    for (const auto& layout : pattern_kinds) mask |= uint32_t{1} << layout.kind;
    return mask;
}
constexpr const char* kind_file(Kind kind) {
    return kind == Kind::config ? config_file : kind == Kind::program ? program_file :
           kind == Kind::project ? project_file : kind == Kind::bank_name ? bank_name_file : pattern_file(kind);
}
constexpr uint16_t slot_count(Kind kind) {
    return kind == Kind::config || kind == Kind::project || kind == Kind::bank_name ? 1 : slot_max;
}

constexpr uint16_t config_slot = 0;
constexpr uint16_t project_record_slot = 1;
constexpr uint16_t bank_name_slot = 1;
constexpr uint16_t local_max_bytes(Kind kind) {
    if (kind == Kind::config) return config_local_max_bytes;
    if (kind == Kind::program) return program_local_max_bytes;
    if (kind == Kind::bank_name) return bank_name_local_max_bytes;
    if (kind == Kind::project) return project_local_max_bytes;
    if (kind == Kind::linear_pattern) return linear_pattern_local_max_bytes;
    if (kind == Kind::euclidean_pattern) return euclidean_pattern_local_max_bytes;
    return kind == Kind::acid_pattern ? acid_pattern_local_max_bytes : 0;
}
constexpr uint8_t local_length_offset = 12;
inline uint16_t local_record_bytes(Kind kind, const uint8_t* header) {
    if (all_zero(header, local_header_bytes)) return 0;
    const auto payload = load_le(header + local_length_offset, sizeof(uint32_t));
    const auto maximum = local_max_bytes(kind);
    const uint32_t capacity = maximum - local_header_bytes;
    return payload <= capacity ? static_cast<uint16_t>(local_header_bytes + payload) : maximum;
}
}
#endif
