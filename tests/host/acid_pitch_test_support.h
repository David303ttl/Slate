/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_ACID_PITCH_TEST_SUPPORT_H
#define SLATE_ACID_PITCH_TEST_SUPPORT_H

#include "acid_controls.h"
#include "acid_pitch.h"
#include "modulation_program.h"
#include "shared_pitch.h"
#include <cassert>

namespace acid_pitch_test {
using namespace slate;
constexpr uint16_t block_frames = SLATE_AUDIO_BLOCK_FRAMES;

struct Controls {
    slate_parameter_value values[SLATE_ENGINE_PARAMETER_ACID_COUNT]{};
    ModulationProgram modulation{EngineId::acid,
        generated_parameter_layout_for_engine(EngineId::acid), 0};
    PreparedSoundControls sound_slots[2]{};
    uint64_t generation = 1;
    uint8_t active_slot = 0;
    uint8_t candidate_slot = 1;

    Controls() {
        for (uint16_t index = 0; index < modulation.layout->count; ++index) {
            const uint32_t parameter = static_cast<uint32_t>(
                modulation.layout->parameters[index] - slate_parameters);
            assert(slate_parameter_default(parameter, SLATE_CONTEXT_ACID_INITIAL, &values[index]));
        }
    }

    void slide(float seconds) {
        values[SLATE_ENGINE_PARAMETER_ACID_ENGINE_ACID_SLIDE_TIME].continuous = seconds;
        ++generation;
    }

    PreparedControls view(float bend = normalized_pitch_bend_center) {
        candidate_slot = active_slot == 0 ? 1 : 0;
        PreparedControls result{generation, values, SLATE_ENGINE_PARAMETER_ACID_COUNT,
                                &modulation, bend};
        assert(prepare_sound_controls(result, &sound_slots[active_slot], prepare_acid_controls,
                                      sound_slots[candidate_slot]));
        result.sound = &sound_slots[candidate_slot];
        return result;
    }

    void commit() { active_slot = candidate_slot; }
    const PreparedSoundControls& active_sound() const { return sound_slots[active_slot]; }
    const PreparedSoundControls& candidate_sound() const { return sound_slots[candidate_slot]; }
};

inline EngineNoteAction note(uint8_t key, uint8_t flags = 0, uint8_t velocity = 100) {
    return {1, EngineActionKind::note_on, StepKind::none,
            SharedPitchService::from_key(key), NoteVelocity(velocity), flags, 0};
}

inline EngineNoteAction release() {
    return {1, EngineActionKind::note_off, StepKind::none, {}, NoteVelocity{}, 0, 0};
}

struct Harness {
    AcidPitch pitch{};
    Controls controls{};
    uint32_t block_start = 0;
    uint16_t position = 0;
    float pitch_bend = normalized_pitch_bend_center;

    Harness() {
        pitch.reset();
        assert(pitch.prepare_block(controls.view(), block_frames) == EngineOpStatus::applied);
    }

    void begin_block() {
        assert(position == block_frames);
        assert(pitch.prepare_block(controls.view(pitch_bend), block_frames) == EngineOpStatus::applied);
        block_start += block_frames;
        position = 0;
    }

    void begin_block(float bend) {
        pitch_bend = bend;
        begin_block();
    }

    uint32_t next() {
        if (position == block_frames) begin_block();
        uint32_t value = UINT32_MAX;
        span(&value, 1);
        return value;
    }

    void span(uint32_t* output, uint16_t frames) {
        assert(position < block_frames && frames != 0 && frames <= block_frames - position);
        assert(pitch.prepare_span(output, frames, {block_frames, position, block_start}));
        position = static_cast<uint16_t>(position + frames);
    }

    void consume(uint32_t frames) {
        uint32_t output[block_frames];
        while (frames != 0) {
            if (position == block_frames) begin_block();
            const uint16_t available = static_cast<uint16_t>(block_frames - position);
            const uint16_t count = static_cast<uint16_t>(frames < available ? frames : available);
            span(output, count);
            frames -= count;
        }
    }

    EnvelopeActionKind apply(const EngineNoteAction& action) {
        if (position == block_frames) begin_block();
        EnvelopeActionKind result = EnvelopeActionKind::unchanged;
        assert(pitch.apply_action(action, {block_frames, position, block_start}, result) ==
               EngineOpStatus::applied);
        return result;
    }
};
}
#endif
