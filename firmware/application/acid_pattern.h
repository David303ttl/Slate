/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_ACID_PATTERN_H
#define SLATE_ACID_PATTERN_H

#include "preset_bindings.h"
#include "instrument_limits.h"
#include "step_condition.h"

namespace slate {
inline constexpr uint8_t acid_pitch_position_capacity = preset::acid_pitch_positions;
inline constexpr uint8_t acid_timing_position_capacity = preset::acid_timing_positions;
inline constexpr uint8_t acid_working_pattern_slot_count = preset::acid_working_slot_count;
inline constexpr uint8_t acid_resident_payload_role_count = preset::acid_payload_role_count;
inline constexpr uint8_t acid_pattern_name_capacity = preset::pattern_name_bytes;
inline constexpr uint8_t acid_metadata_size = preset::acid_pattern_metadata_bytes;
inline constexpr uint8_t acid_active_payload_index = acid_working_pattern_slot_count;
inline constexpr uint8_t acid_staged_payload_index = acid_active_payload_index + 1u;
inline constexpr uint8_t acid_frozen_launch_payload_index = acid_staged_payload_index + 1u;
inline constexpr uint8_t acid_preparation_payload_index = acid_frozen_launch_payload_index + 1u;
inline constexpr uint8_t acid_additional_payload_role_count = preset::acid_additional_role_count;
inline constexpr uint8_t acid_pitch_octave_bits = 2u;
inline constexpr uint8_t acid_pitch_note_bits = 4u;
inline constexpr uint8_t acid_pitch_octave_shift = acid_pitch_note_bits;
inline constexpr uint8_t acid_pitch_accent_shift = acid_pitch_note_bits + acid_pitch_octave_bits;
inline constexpr uint8_t acid_pitch_slide_shift = acid_pitch_accent_shift + 1u;
inline constexpr uint8_t acid_pitch_note_mask = (1u << acid_pitch_note_bits) - 1u;
inline constexpr uint8_t acid_pitch_octave_mask = (1u << acid_pitch_octave_bits) - 1u;
inline constexpr uint8_t acid_pitch_octave_field_mask = acid_pitch_octave_mask << acid_pitch_octave_shift;
inline constexpr uint8_t acid_pitch_boolean_mask = (1u << 1u) - 1u;
inline constexpr uint8_t acid_pitch_accent_mask = 1u << acid_pitch_accent_shift;
inline constexpr uint8_t acid_pitch_slide_mask = 1u << acid_pitch_slide_shift;
inline constexpr uint32_t acid_initial_slot_incarnation = 1u;
inline constexpr uint16_t acid_pattern_payload_bytes =
    acid_pitch_position_capacity + acid_timing_position_capacity + acid_metadata_size;
inline constexpr size_t acid_resident_alignment_padding_bytes = sizeof(uint16_t);
static_assert(acid_pattern_payload_bytes == preset::acid_sequence_payload_bytes,
              "Generated ACID payload bound must match its canonical fields");

struct AcidPatternPayload {
    uint8_t pitch[acid_pitch_position_capacity];
    uint8_t timing[acid_timing_position_capacity];
    uint8_t length;
    uint8_t meter;
    uint8_t grid;
};
static_assert(acid_pitch_position_capacity == acid_timing_position_capacity,
              "ACID pitch and timing capacities must match");
static_assert(sizeof(AcidPatternPayload) == acid_pattern_payload_bytes, "ACID payload must have its canonical byte layout");
static_assert(acid_active_payload_index == acid_working_pattern_slot_count,
              "The active ACID snapshot must follow the working slots");
static_assert(acid_staged_payload_index == acid_active_payload_index + 1u,
              "The staged ACID snapshot must have a fixed role");
static_assert(acid_frozen_launch_payload_index == acid_staged_payload_index + 1u,
              "The frozen launch ACID snapshot must have a fixed role");
static_assert(acid_preparation_payload_index == acid_frozen_launch_payload_index + 1u,
              "The preparation ACID snapshot must have a fixed role");
static_assert(acid_resident_payload_role_count ==
                  acid_working_pattern_slot_count + acid_additional_payload_role_count,
              "ACID payload role count must match the resident layout");
static_assert(acid_preparation_payload_index + 1u == acid_resident_payload_role_count,
              "ACID payload roles must occupy their fixed indices");
static_assert(acid_pitch_position_capacity <= UINT8_MAX && acid_timing_position_capacity <= UINT8_MAX,
              "ACID position indices must fit one byte");

inline slate_parameter_value acid_discrete(int32_t number) {
    slate_parameter_value value{};
    value.discrete = number;
    return value;
}

inline uint8_t acid_pack_pitch(uint8_t note, uint8_t octave, bool accent, bool slide) {
    return static_cast<uint8_t>((note & acid_pitch_note_mask) | (octave << acid_pitch_octave_shift) |
                                (accent ? acid_pitch_accent_mask : 0u) | (slide ? acid_pitch_slide_mask : 0u));
}

// Inclusive integer bounds of a generated step-one parameter without a fixed value. Any other descriptor
// shape rejects every pattern, so a generator change cannot silently weaken the check.
struct AcidFieldRange {
    int32_t minimum;
    int32_t maximum;
    bool plain;
    bool contains(uint32_t value) const {
        return plain && static_cast<int32_t>(value) >= minimum && static_cast<int32_t>(value) <= maximum;
    }
};

inline AcidFieldRange acid_field_range(uint32_t parameter) {
    const auto& descriptor = slate_parameters[parameter];
    return {static_cast<int32_t>(descriptor.minimum), static_cast<int32_t>(descriptor.maximum),
            descriptor.type != SLATE_PARAMETER_CONTINUOUS && descriptor.step == 1 && !descriptor.has_fixed_value};
}

inline bool valid_acid_pattern(const AcidPatternPayload& pattern) {
    const auto note = acid_field_range(SLATE_PARAMETER_ACID_PITCH_NOTE);
    const auto octave = acid_field_range(SLATE_PARAMETER_ACID_PITCH_OCTAVE);
    const auto accent = acid_field_range(SLATE_PARAMETER_ACID_PITCH_ACCENT);
    const auto slide = acid_field_range(SLATE_PARAMETER_ACID_PITCH_SLIDE);
    const auto time_kind = acid_field_range(SLATE_PARAMETER_ACID_TIME_KIND);
    const auto time_condition = acid_field_range(SLATE_PARAMETER_ACID_TIME_CONDITION);
    for (uint8_t position = 0; position < acid_pitch_position_capacity; ++position) {
        const auto pitch = pattern.pitch[position];
        if (!note.contains(pitch & acid_pitch_note_mask) ||
            !octave.contains((pitch >> acid_pitch_octave_shift) & acid_pitch_octave_mask) ||
            !accent.contains((pitch >> acid_pitch_accent_shift) & acid_pitch_boolean_mask) ||
            !slide.contains((pitch >> acid_pitch_slide_shift) & acid_pitch_boolean_mask) ||
            !time_kind.contains(packed_step_kind(pattern.timing[position])) ||
            !time_condition.contains(packed_step_condition(pattern.timing[position])))
            return false;
    }
    return slate_parameter_validate(SLATE_PARAMETER_ACID_LENGTH, acid_discrete(pattern.length)) &&
           slate_parameter_validate(SLATE_PARAMETER_ACID_METER, acid_discrete(pattern.meter)) &&
           slate_parameter_validate(SLATE_PARAMETER_ACID_GRID, acid_discrete(pattern.grid));
}

inline bool initialize_acid_pattern(AcidPatternPayload& pattern) {
    slate_parameter_value note{}, octave{}, accent{}, slide{}, timing{}, condition{}, length{}, meter{}, grid{};
    if (!slate_parameter_default(SLATE_PARAMETER_ACID_PITCH_NOTE, SLATE_PARAMETER_PERFORMANCE_TARGET_A, &note) ||
        !slate_parameter_default(SLATE_PARAMETER_ACID_PITCH_OCTAVE, SLATE_PARAMETER_PERFORMANCE_TARGET_A, &octave) ||
        !slate_parameter_default(SLATE_PARAMETER_ACID_PITCH_ACCENT, SLATE_PARAMETER_PERFORMANCE_TARGET_A, &accent) ||
        !slate_parameter_default(SLATE_PARAMETER_ACID_PITCH_SLIDE, SLATE_PARAMETER_PERFORMANCE_TARGET_A, &slide) ||
        !slate_parameter_default(SLATE_PARAMETER_ACID_TIME_KIND, SLATE_PARAMETER_PERFORMANCE_TARGET_A, &timing) ||
        !slate_parameter_default(SLATE_PARAMETER_ACID_TIME_CONDITION, SLATE_PARAMETER_PERFORMANCE_TARGET_A,
                                 &condition) ||
        !slate_parameter_default(SLATE_PARAMETER_ACID_LENGTH, SLATE_PARAMETER_PERFORMANCE_TARGET_A, &length) ||
        !slate_parameter_default(SLATE_PARAMETER_ACID_METER, SLATE_PARAMETER_PERFORMANCE_TARGET_A, &meter) ||
        !slate_parameter_default(SLATE_PARAMETER_ACID_GRID, SLATE_PARAMETER_PERFORMANCE_TARGET_A, &grid))
        return false;
    const auto pitch = acid_pack_pitch(static_cast<uint8_t>(note.discrete), static_cast<uint8_t>(octave.discrete),
                                       accent.discrete != 0, slide.discrete != 0);
    for (uint8_t position = 0; position < acid_pitch_position_capacity; ++position) {
        pattern.pitch[position] = pitch;
        pattern.timing[position] = pack_step_kind(static_cast<uint8_t>(timing.discrete),
                                                  static_cast<uint8_t>(condition.discrete));
    }
    pattern.length = static_cast<uint8_t>(length.discrete);
    pattern.meter = static_cast<uint8_t>(meter.discrete);
    pattern.grid = static_cast<uint8_t>(grid.discrete);
    return valid_acid_pattern(pattern);
}

inline uint8_t acid_pattern_byte(const AcidPatternPayload& pattern, uint16_t index) {
    if (index < acid_pitch_position_capacity) return pattern.pitch[index];
    index = static_cast<uint16_t>(index - acid_pitch_position_capacity);
    if (index < acid_timing_position_capacity) return pattern.timing[index];
    index = static_cast<uint16_t>(index - acid_timing_position_capacity);
    return index == 0 ? pattern.length : index == 1 ? pattern.meter : pattern.grid;
}

inline void set_acid_pattern_byte(AcidPatternPayload& pattern, uint16_t index, uint8_t value) {
    if (index < acid_pitch_position_capacity) pattern.pitch[index] = value;
    else if ((index = static_cast<uint16_t>(index - acid_pitch_position_capacity)) < acid_timing_position_capacity)
        pattern.timing[index] = value;
    else {
        index = static_cast<uint16_t>(index - acid_timing_position_capacity);
        if (index == 0) pattern.length = value;
        else if (index == 1) pattern.meter = value;
        else pattern.grid = value;
    }
}

struct AcidSlotIdentity {
    uint8_t slot;
    uint32_t incarnation;
    bool valid;
};

struct PatternRevision {
    uint32_t incarnation;
    uint32_t revision;
    uint8_t slot;
    bool valid;
};

struct AcidEditorDraft {
    uint8_t slot;
    uint32_t incarnation;
    uint32_t revision;
    uint8_t position;
    uint8_t original;
    uint8_t value;
    bool active;
};

struct AcidResidentState {
    AcidPatternPayload payloads[acid_resident_payload_role_count];
    uint8_t active_payload_role;
    uint8_t staged_payload_role;
    uint8_t frozen_payload_role;
    uint8_t preparation_payload_role;
    uint32_t slot_incarnation[acid_working_pattern_slot_count];
    uint32_t working_revision[acid_working_pattern_slot_count];
    uint64_t content_revision;
    uint8_t authored_root;
    PatternRevision playing;
    AcidSlotIdentity editor;
    PatternRevision staged;
    PatternRevision queued;
    PatternRevision preparation;
    AcidEditorDraft pitch_draft;
    AcidEditorDraft time_draft;
    bool staged_structural;

    AcidPatternPayload& active_pattern() { return payloads[active_payload_role]; }
    const AcidPatternPayload& active_pattern() const { return payloads[active_payload_role]; }
    void swap_active_staged() {
        const auto previous = active_payload_role;
        active_payload_role = staged_payload_role;
        staged_payload_role = previous;
    }
    void swap_active_frozen() {
        const auto previous = active_payload_role;
        active_payload_role = frozen_payload_role;
        frozen_payload_role = previous;
    }
    void promote_preparation_to_staged() {
        const auto previous = staged_payload_role;
        staged_payload_role = preparation_payload_role;
        preparation_payload_role = previous;
    }
    void promote_preparation_to_frozen() {
        const auto previous = frozen_payload_role;
        frozen_payload_role = preparation_payload_role;
        preparation_payload_role = previous;
    }
    void reset_payload_roles() {
        active_payload_role = acid_active_payload_index;
        staged_payload_role = acid_staged_payload_index;
        frozen_payload_role = acid_frozen_launch_payload_index;
        preparation_payload_role = acid_preparation_payload_index;
    }
};

inline constexpr size_t acid_resident_state_bytes =
    sizeof(AcidPatternPayload[acid_resident_payload_role_count]) +
    sizeof(uint8_t[acid_additional_payload_role_count]) +
    sizeof(uint32_t[acid_working_pattern_slot_count]) + sizeof(uint32_t[acid_working_pattern_slot_count]) +
    sizeof(PatternRevision[acid_additional_payload_role_count]) + sizeof(AcidSlotIdentity) +
    sizeof(AcidEditorDraft) + sizeof(AcidEditorDraft) + sizeof(uint64_t) + sizeof(uint8_t) + sizeof(bool) +
    acid_resident_alignment_padding_bytes;

inline bool initialize_acid_resident(AcidResidentState& state, uint32_t context) {
    state = {};
    state.reset_payload_roles();
    slate_parameter_value root{};
    if (!slate_parameter_default(SLATE_PARAMETER_ACID_ROOT, context, &root)) return false;
    state.authored_root = static_cast<uint8_t>(root.discrete);
    for (uint8_t slot = 0; slot < acid_working_pattern_slot_count; ++slot) {
        if (!initialize_acid_pattern(state.payloads[slot])) return false;
        state.slot_incarnation[slot] = acid_initial_slot_incarnation;
    }
    for (uint8_t role = acid_active_payload_index; role < acid_resident_payload_role_count; ++role)
        if (!initialize_acid_pattern(state.payloads[role])) return false;
    state.active_pattern() = state.payloads[0];
    state.playing = {state.slot_incarnation[0], state.working_revision[0], 0, true};
    state.editor = {0, state.slot_incarnation[0], true};
    return true;
}

static_assert(sizeof(AcidResidentState::payloads) ==
                  acid_resident_payload_role_count * acid_pattern_payload_bytes,
              "Each timbre needs the fixed 20-payload ACID workspace");
static_assert(sizeof(AcidResidentState) <= acid_resident_state_bytes + alignof(uint64_t),
              "ACID resident bookkeeping must match its fixed fields");
static_assert(voice_allocation_timbre_count * acid_resident_payload_role_count * acid_pattern_payload_bytes ==
                  preset::acid_total_payload_bytes,
              "Dual-timbre ACID payload storage must match the resource envelope");
}

#endif
