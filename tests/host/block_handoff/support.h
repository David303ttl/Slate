/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_BLOCK_HANDOFF_TEST_SUPPORT_H
#define SLATE_BLOCK_HANDOFF_TEST_SUPPORT_H
#include "control_test_support.h"
#include "block_handoff.h"
#include "audio_producer.h"
#include "audio_block_timing.h"
#include "clock.h"
#include "midi_test_support.h"
#include "parameter_controls.h"
#include "preset_codec.h"
#include "time_units.h"
#include "wavetable_test_banks.h"
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include "host_test.h"
#include "transport_test_support.h"

namespace slate {
struct BlockHandoffTestAccess {
    static void publish_project_candidate_metadata(BlockHandoff& handoff,
                                                   const preset::Candidate& candidate) {
        handoff.publish_project_candidate_metadata(candidate);
    }
    static void set_linear_revisions(BlockHandoff& handoff, uint8_t timbre,
                                     uint32_t phrase_identity, uint64_t content_revision) {
        handoff.sequencer_.timbres_[timbre].phrase_identity = phrase_identity;
        handoff.sequencer_.timbres_[timbre].content_revision = content_revision;
    }
    static void seed_physical_note(BlockHandoff& handoff, uint8_t timbre_id,
                                   uint8_t source_port, uint8_t source_raw_key) {
        auto& physical = handoff.physical_notes_[timbre_id];
        physical.handle = {1, 1, 0, timbre_id, EngineId::subtractive, 0};
        physical.source_port = source_port;
        physical.source_raw_key = source_raw_key;
        physical.valid = true;
    }
    static void seed_physical_note(BlockHandoff& handoff, uint8_t timbre_id,
                                   uint8_t source_port, uint8_t source_raw_key,
                                   PhysicalVoiceHandle handle) {
        auto& physical = handoff.physical_notes_[timbre_id];
        physical.handle = handle;
        physical.source_port = source_port;
        physical.source_raw_key = source_raw_key;
        physical.valid = true;
    }
    static void apply_retirement(BlockHandoff& handoff, const CoreResult& result) {
        handoff.forget_retired(result);
    }
    static void select_source(BlockHandoff& handoff, uint8_t source_port, uint8_t raw_key) {
        slate_midi_event event{};
        event.generation = 1;
        event.acceptance_sequence = 1;
        event.payload = static_cast<uint16_t>((UINT16_C(100) << SLATE_MIDI_DATA_BITS) | raw_key);
        event.port = source_port;
        event.channel = SLATE_MIDI_CHANNEL_1_INDEX;
        event.kind = SLATE_MIDI_NOTE_ON;
        (void)handoff.input_owner_.accept(event, event.capture_us);
    }
    static DirectInputTransition accept_event(BlockHandoff& handoff,
                                              const slate_midi_event& event,
                                              uint8_t timbre_id) {
        return handoff.input_owner_.accept(event, event.capture_us).timbres[timbre_id];
    }
    static bool physical_valid(const BlockHandoff& handoff, uint8_t timbre_id) {
        return handoff.physical_notes_[timbre_id].valid;
    }
    static PhysicalVoiceHandle physical_handle(const BlockHandoff& handoff, uint8_t timbre_id) {
        return handoff.physical_notes_[timbre_id].handle;
    }
    static uint8_t physical_source_port(const BlockHandoff& handoff, uint8_t timbre_id) {
        return handoff.physical_notes_[timbre_id].source_port;
    }
    static uint8_t physical_source_raw_key(const BlockHandoff& handoff, uint8_t timbre_id) {
        return handoff.physical_notes_[timbre_id].source_raw_key;
    }
    static DirectInputSelection physical_selection(const BlockHandoff& handoff, uint8_t timbre_id) {
        return handoff.input_owner_.selected_physical_note(timbre_id);
    }
    static PhysicalVoiceHandle last_release_handle(const BlockHandoff& handoff) {
        return handoff.test_last_release_handle_;
    }
    static uint16_t last_release_frame_offset(const BlockHandoff& handoff) {
        return handoff.test_last_release_frame_offset_;
    }
    static void release_captured(BlockHandoff& handoff, SynthesisKernel& kernel, uint8_t timbre,
                                 PhysicalVoiceHandle handle) {
        handoff.release_captured(kernel, timbre, handle, 0, SLATE_AUDIO_BLOCK_FRAMES);
    }
    static uint32_t note_admission_count(const BlockHandoff& handoff) {
        return handoff.test_note_admission_count_;
    }
    static ResolvedPitch last_admission_pitch(const BlockHandoff& handoff) {
        return handoff.test_last_admission_pitch_;
    }
    static uint8_t last_admission_velocity(const BlockHandoff& handoff) {
        return handoff.test_last_admission_velocity_;
    }
    static uint8_t last_admission_flags(const BlockHandoff& handoff) {
        return handoff.test_last_admission_flags_;
    }
    static uint16_t last_admission_frame_offset(const BlockHandoff& handoff) {
        return handoff.test_last_admission_frame_offset_;
    }
    static uint16_t rendered_frames_before_last_admission(const BlockHandoff& handoff) {
        return handoff.test_rendered_frames_before_last_admission_;
    }
    static EngineBlockContext render_block(const BlockHandoff& handoff) {
        return handoff.test_render_block_;
    }
    static uint16_t rendered_frames(const BlockHandoff& handoff) {
        return handoff.test_rendered_frames_;
    }
    static uint16_t frame_offset(const BlockHandoff& handoff, uint8_t index) {
        return handoff.events_.frame_offset(index);
    }
    static uint8_t event_port(const BlockHandoff& handoff, uint8_t index) {
        return handoff.events_.event(index).port;
    }
    static uint64_t event_acceptance_sequence(const BlockHandoff& handoff, uint8_t index) {
        return handoff.events_.event(index).acceptance_sequence;
    }
    static uint32_t event_capture_us(const BlockHandoff& handoff, uint8_t index) {
        return handoff.events_.event(index).capture_us;
    }
    static uint64_t capture_time_us(const BlockHandoff& handoff) {
        return handoff.capture_time_us_;
    }
    static uint64_t extend_capture_time(const BlockHandoff& handoff,
                                        uint32_t capture_us) {
        return handoff.extend_capture_time(capture_us);
    }
    static void release(BlockHandoff& handoff, SynthesisKernel& kernel, uint8_t timbre_id) {
        handoff.release_physical(kernel, timbre_id, 0,
                                 static_cast<uint16_t>(SLATE_AUDIO_BLOCK_FRAMES));
    }
    static void set_song_position(BlockHandoff& handoff, uint16_t position) {
        handoff.apply_transport_command(TransportCommand::song_position, handoff.next_sample_, position);
    }
    static void fill_output_samples(BlockHandoff& handoff, float a, float b) {
        for (uint16_t frame = 0; frame < SLATE_AUDIO_BLOCK_FRAMES; ++frame) {
            handoff.samples_[0][frame] = a;
            handoff.samples_[1][frame] = b;
        }
    }
    static void prepare_output_mode(BlockHandoff& handoff) { handoff.prepare_output_mode(); }
    static void convert_output(BlockHandoff& handoff, slate_audio_frame* output) {
        handoff.convert_output(output, true);
    }
};
}  // namespace slate

namespace {
using namespace slate;

constexpr uint32_t usb_service_passes = SLATE_MIDI_PORT_COUNT;

inline void usb_packet(slate::MidiService& midi, uint8_t cin, uint8_t status, uint8_t key,
                uint8_t velocity, uint32_t capture_us) {
    const uint8_t packet[SLATE_MIDI_USB_PACKET_BYTES] = {cin, status, key, velocity};
    slate_midi_capture_usb(packet, 1, capture_us);
    for (uint32_t pass = 0; pass < usb_service_passes; ++pass)
        slate::service_midi(midi, capture_us);
}

inline void usb_note(slate::MidiService& midi, uint8_t key, uint32_t capture_us = 0) {
    usb_packet(midi, SLATE_MIDI_USB_CHANNEL_FIRST + 1, SLATE_MIDI_NOTE_ON,
               key, 100, capture_us);
}

inline void usb_note_off(slate::MidiService& midi, uint8_t key, uint32_t capture_us = 0) {
    usb_packet(midi, SLATE_MIDI_USB_CHANNEL_FIRST, SLATE_MIDI_NOTE_OFF,
               key, 0, capture_us);
}

inline void din_note(slate::MidiService& midi, uint8_t key, uint32_t capture_us = 0) {
    const uint8_t message[3] = {SLATE_MIDI_NOTE_ON, key, 100};
    for (uint8_t byte : message) {
        slate_midi_capture_din(byte, capture_us);
        for (uint32_t pass = 0; pass < usb_service_passes; ++pass)
            slate::service_midi(midi, capture_us);
    }
}

inline void din_note_off(slate::MidiService& midi, uint8_t key, uint32_t capture_us = 0) {
    const uint8_t message[3] = {SLATE_MIDI_NOTE_OFF, key, 0};
    for (uint8_t byte : message) {
        slate_midi_capture_din(byte, capture_us);
        for (uint32_t pass = 0; pass < usb_service_passes; ++pass)
            slate::service_midi(midi, capture_us);
    }
}

inline void render(slate::BlockHandoff& handoff, slate::MidiService& midi,
            slate::SynthesisKernel& kernel, slate::ControlPublication& controls,
            uint32_t block_start_us = 0) {
    slate_audio_frame frames[SLATE_AUDIO_BLOCK_FRAMES]{};
    handoff.render(midi, kernel, controls, frames, SLATE_AUDIO_BLOCK_FRAMES, block_start_us);
    for (const auto& frame : frames)
        assert(frame.left == SLATE_AUDIO_SILENCE && frame.right == SLATE_AUDIO_SILENCE);
}

struct RenderSpanTrace {
    const slate::BlockHandoff* handoff;
    uint16_t next_offset;
    uint8_t count;
    const uint16_t* expected_offsets;
    uint8_t expected_count;
};

inline void observe_render_span(void* context, slate::BlockHandoffTestPhase phase) {
    if (phase != slate::BlockHandoffTestPhase::render_span) return;
    auto& trace = *static_cast<RenderSpanTrace*>(context);
    assert(trace.count < trace.expected_count);
    const auto block = slate::BlockHandoffTestAccess::render_block(*trace.handoff);
    assert(block.frames == SLATE_AUDIO_BLOCK_FRAMES &&
           block.frame_offset == trace.expected_offsets[trace.count] &&
           block.frame_offset == trace.next_offset);
    ++trace.count;
    const uint16_t expected_end = trace.count < trace.expected_count
        ? trace.expected_offsets[trace.count] : SLATE_AUDIO_BLOCK_FRAMES;
    trace.next_offset = slate::BlockHandoffTestAccess::rendered_frames(*trace.handoff);
    assert(trace.next_offset == expected_end);
}

struct LinearRenderFixture {
    static constexpr uint32_t origin_us = 1200;
    static constexpr uint32_t tempo_bpm = 300;
    MidiService midi{};
    SynthesisKernel kernel{};
    ControlPublication controls{};
    BlockHandoff handoff{};
    slate_audio_frame audio[SLATE_AUDIO_BLOCK_FRAMES]{};
    uint64_t origin_sample{};

    explicit LinearRenderFixture(EngineId engine_id = EngineId::subtractive) {
        slate_midi_capture_init();
        initialize_midi(midi);
        kernel.initialize();
        controls.initialize();
        handoff.initialize();
        for (uint8_t timbre = 0; timbre < timbre_count; ++timbre) {
            const auto engine_id_for_timbre = timbre == 0 ? engine_id : EngineId::subtractive;
            const auto& engine = *ProductionEngineSet::find(engine_id_for_timbre);
            slate_parameter_value values[SLATE_ENGINE_PARAMETER_MAX_COUNT]{};
            assert(generated_defaults(engine, values));
            if (engine_id_for_timbre == EngineId::subtractive)
                values[SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_ARTICULATION_TRANSITION].discrete =
                    SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_TRANSITION_LEGATO;
            assert(kernel.request_binding(timbre, engine.id) == CoreStatus::applied);
            const auto status = controls.stage(timbre, engine, values, engine.parameter_layout->count, nullptr, nullptr, 0,
                                               &test::default_wavetable_set());
            assert(status == ControlStageStatus::staged || status == ControlStageStatus::unchanged);
        }
        transport_setting(SLATE_PARAMETER_TRANSPORT_INTERNAL_TEMPO, tempo_bpm);
    }
    void transport_setting(uint32_t parameter, int32_t number) {
        slate_parameter_value value{};
        value.discrete = number;
        assert(handoff.set_transport_setting(parameter, value, now()));
    }
    void setting(uint8_t timbre, uint32_t parameter, int32_t number) {
        slate_parameter_value value{};
        value.discrete = number;
        assert(handoff.set_linear_setting(timbre, parameter, value));
    }
    PatternRevision acid_revision(uint8_t timbre, uint8_t slot) const {
        PatternRevision revision{};
        assert(handoff.acid_slot_revision(timbre, slot, revision));
        return revision;
    }
    PatternRevision linear_revision(uint8_t timbre) const {
        const auto* phrase = handoff.sequencer().accepted_phrase(timbre);
        const LinearPhrase empty{};
        return {handoff.sequencer().phrase_identity(timbre),
                preset::phrase_crc32(phrase != nullptr ? *phrase : empty), 0, true};
    }
    bool load_linear_pattern(const LinearPhrase& phrase, LibraryPlaybackSource source = {}) {
        preset::Candidate candidate{};
        candidate.phrases[0] = phrase;
        return handoff.load_pattern(0, preset::Kind::linear_pattern, PatternLoadMode::replace_working,
                                    0, linear_revision(0), candidate, source) == PatternLaunchStatus::staged;
    }
    void set_acid_pattern(uint8_t timbre, uint8_t slot, const AcidPatternPayload& pattern) {
        assert(handoff.set_acid_working_pattern(timbre, acid_revision(timbre, slot), pattern));
    }
    void enable(uint8_t timbre, int32_t division = SLATE_PARAMETER_LINEAR_DIVISION_FRACTION_1_96) {
        setting(timbre, SLATE_PARAMETER_LINEAR_MODE, SLATE_PARAMETER_LINEAR_MODE_LINEAR);
        setting(timbre, SLATE_PARAMETER_LINEAR_DIVISION, division);
    }
    uint32_t now() const {
        return origin_us + static_cast<uint32_t>(handoff.next_sample() * SLATE_AUDIO_FRAME_CYCLES /
                                                 core_cycles_per_microsecond);
    }
    void block() { handoff.render(midi, kernel, controls, audio, SLATE_AUDIO_BLOCK_FRAMES, now()); }
    void wait_for(uint32_t capture_us) {
        while (now() < capture_us) block();
    }
    void start() {
        origin_sample = handoff.next_sample();
        handoff.command_transport(TransportCommand::start);
    }
    uint64_t sample(uint32_t tick) const {
        const uint64_t numerator = uint64_t{tick} * SLATE_CORE_CLOCK_HZ * 60;
        const uint64_t denominator = uint64_t{192} * tempo_bpm * SLATE_AUDIO_FRAME_CYCLES;
        return origin_sample + (numerator + denominator - 1) / denominator;
    }
    void before(uint64_t sample) {
        while (handoff.next_sample() + SLATE_AUDIO_BLOCK_FRAMES <= sample) block();
    }
    void through(uint32_t tick) {
        before(sample(tick));
        block();
    }
    uint32_t timestamp(uint64_t sample) const {
        assert(sample >= handoff.next_sample() && sample < handoff.next_sample() + SLATE_AUDIO_BLOCK_FRAMES);
        const auto cycles = (sample - handoff.next_sample()) * SLATE_AUDIO_FRAME_CYCLES;
        return now() + static_cast<uint32_t>((cycles + core_cycles_per_microsecond - 1) / core_cycles_per_microsecond);
    }
    void usb_realtime(uint8_t command) { usb_packet(midi, SLATE_MIDI_USB_SINGLE_BYTE, command, 0, 0, now()); }
    void usb_cc(uint8_t controller, uint8_t value) { usb_packet(midi, 0x0b, 0xb0, controller, value, now()); }
    uint64_t articulation(uint8_t timbre) const { return kernel.primary_handle(timbre).slot_incarnation; }
    uint32_t admissions() const { return BlockHandoffTestAccess::note_admission_count(handoff); }
    uint8_t key() const { return BlockHandoffTestAccess::last_admission_pitch(handoff).key; }
    bool audible() const {
        for (const auto& frame : audio)
            if (frame.left != SLATE_AUDIO_SILENCE || frame.right != SLATE_AUDIO_SILENCE) return true;
        return false;
    }
};

constexpr LinearStep note{LinearStepKind::note, 0, 100};

constexpr LinearStep higher_note{LinearStepKind::note, 7, 104};

constexpr LinearStep rest{LinearStepKind::rest, SLATE_PARAMETER_LINEAR_STEP_OFFSET_DEFAULT_A,
                          SLATE_PARAMETER_LINEAR_STEP_VELOCITY_DEFAULT_A};

constexpr LinearStep tie{LinearStepKind::tie, SLATE_PARAMETER_LINEAR_STEP_OFFSET_DEFAULT_A,
                         SLATE_PARAMETER_LINEAR_STEP_VELOCITY_DEFAULT_A};

inline slate_parameter_value discrete_value(int32_t value) {
    slate_parameter_value result{};
    result.discrete = value;
    return result;
}
}  // namespace
#endif
