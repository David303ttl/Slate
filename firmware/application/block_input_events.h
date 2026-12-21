/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_BLOCK_INPUT_EVENTS_H
#define SLATE_BLOCK_INPUT_EVENTS_H
#include "midi_edit_dispatcher.h"
#include "instrument_limits.h"
namespace slate {
static_assert(maximum_block_due_event_records <= SLATE_MIDI_EVENTS_PER_PORT, "block input capacity");
constexpr uint32_t block_input_capacity = maximum_block_due_event_records + midi_performance_edit_capacity;
static_assert(block_input_capacity <= UINT8_MAX, "block event index capacity");

class BlockInputEvents {
public:
    void clear() { count_ = musical_count_ = edit_count_ = 0; }
    uint8_t size() const { return count_; }
    uint8_t musical_count() const { return musical_count_; }
    const slate_midi_event& event(uint8_t index) const { return events_[index]; }
    uint16_t frame_offset(uint8_t index) const { return offsets_[index]; }
    const MidiPerformanceEdit* edit(uint8_t index) const {
        return edit_indices_[index] == midi_performance_edit_capacity ? nullptr : &edits_[edit_indices_[index]];
    }
    void insert_musical(const slate_midi_event& event, uint16_t offset) {
        insert(event, offset, midi_performance_edit_capacity);
        ++musical_count_;
    }
    void insert_edit(const MidiPerformanceEdit& edit, uint16_t offset) {
        edits_[edit_count_] = edit;
        insert(edit.source, offset, edit_count_++);
    }
private:
    void insert(const slate_midi_event& event, uint16_t offset, uint8_t edit_index) {
        uint8_t insertion = count_;
        // Equal-sample events retain the merged parser acceptance order.
        while (insertion != 0 &&
               (offsets_[insertion - 1u] > offset ||
                (offsets_[insertion - 1u] == offset &&
                 events_[insertion - 1u].acceptance_sequence > event.acceptance_sequence))) {
            events_[insertion] = events_[insertion - 1u];
            offsets_[insertion] = offsets_[insertion - 1u];
            edit_indices_[insertion] = edit_indices_[insertion - 1u];
            --insertion;
        }
        events_[insertion] = event;
        offsets_[insertion] = offset;
        edit_indices_[insertion] = edit_index;
        ++count_;
    }
    slate_midi_event events_[block_input_capacity];
    MidiPerformanceEdit edits_[midi_performance_edit_capacity];
    uint16_t offsets_[block_input_capacity];
    uint8_t edit_indices_[block_input_capacity];
    uint8_t count_;
    uint8_t musical_count_;
    uint8_t edit_count_;
};
}
#endif
