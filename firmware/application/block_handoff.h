/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_BLOCK_HANDOFF_H
#define SLATE_BLOCK_HANDOFF_H

#include <array>
#include "midi_service.h"
#include "direct_midi_owner.h"
#include "audio_output.h"
#include "production_engines.h"
#include "pending_direct_input.h"
#include "block_input_events.h"
#include "output_safety.h"
#include "output_gain.h"
#include "shared_transport.h"
#include "sequencer_runtime.h"
#include "acid_pattern.h"
#include "generated_midi.h"

namespace slate {
namespace preset { enum class Kind : uint8_t; struct Candidate; }
inline constexpr uint8_t acid_adoption_payload_count = timbre_count * preset::acid_working_slot_count;

struct MusicalRevision {
    uint64_t sound[timbre_count];
    uint64_t linear[timbre_count];
    uint64_t acid[timbre_count];
    uint8_t playing_slot[timbre_count];
    uint64_t project;
    uint32_t binding[timbre_count];
    uint32_t pending[timbre_count];
    uint32_t capture[timbre_count];
    uint64_t mute_revision[timbre_count];
    bool matches(const MusicalRevision& other, uint8_t mask, bool performance, bool recalling = false) const;
};

enum class ReplacementStatus : uint8_t { idle, ready, fading, adopted, changed, fault };
enum class PatternLaunchStatus : uint8_t { staged, skipped, busy, rejected };
enum class PatternLoadMode : uint8_t { replace_working, playback_only };

#if defined(SLATE_TIMING)
struct MidiPerformanceEditPortMetrics {
    uint32_t completed;
    uint32_t max_accept_us;
};
#endif

#if defined(SLATE_BLOCK_HANDOFF_TESTING)
enum class BlockHandoffTestPhase : uint8_t {
    recovery_release,
    lifecycle_reconciled,
    before_controls_adopted,
    controls_adopted,
    block_prepared,
    fallback_admission,
    events_collected,
    events_applied,
    render_span
};
using BlockHandoffTestObserver = void (*)(void*, BlockHandoffTestPhase);
#endif

class BlockHandoff {
public:
    void initialize(EuclideanStaging* staging = nullptr, GeneratedMidi* generated = nullptr);
    void panic(MidiService& midi, SynthesisKernel& kernel);
    void render(MidiService& midi, SynthesisKernel& kernel, ControlPublication& controls,
                slate_audio_frame* output, uint16_t frames, uint32_t block_start_us = 0,
                MidiEditDispatcher* edits = nullptr, bool* buffer_silent = nullptr);
    void service_recovery_without_render(MidiService& midi, SynthesisKernel& kernel,
                                         uint32_t now_us);
    uint8_t input_count() const { return events_.size(); }
#if defined(SLATE_TIMING)
    MidiPerformanceEditPortMetrics performance_edit_metrics(uint8_t port) const { return performance_edits_[port]; }
#endif
    DirectInputMetrics input_metrics(uint8_t timbre_id) const { return input_owner_.metrics(timbre_id); }
    PitchBendValue pitch_bend(uint8_t timbre_id) const {
        return input_owner_.pitch_bend(timbre_id);
    }
    OutputSafetyCounters output_safety_counters() const { return output_safety_.counters(); }
#if defined(SLATE_TIMING)
    bool set_output_tone(uint32_t buses, uint32_t frequency_hz, float peak);
    float output_tone_peak(uint8_t channel) const { return tone_.output_peaks[channel]; }
#endif
    bool set_master_gain_decibels(float decibels) { return master_gain_.set_decibels(decibels); }
    float master_gain_decibels() const { return master_gain_.decibels(); }
    bool timbre_muted(uint8_t timbre) const { return timbre < timbre_count && timbre_muted_[timbre]; }
    void set_output_split(bool split) { output_split_ = split; }
    bool output_split() const { return output_split_; }
    bool set_receive_channel(uint8_t timbre_id, uint8_t channel);
    bool set_assigned_cc(uint8_t slot, uint8_t controller) {
        return input_owner_.set_assigned_cc(slot, controller);
    }
    uint8_t assigned_cc(uint8_t slot) const { return input_owner_.assigned_cc(slot); }
    const SharedTransport& transport() const { return transport_; }
    uint64_t next_sample() const { return next_sample_; }
    bool set_transport_setting(uint32_t parameter, slate_parameter_value value, uint32_t now_us);
    bool pattern_mode_matches(uint8_t timbre, preset::Kind kind) const;
    // candidate must be fully validated by the record decoder before this bounded staging call.
    PatternLaunchStatus load_pattern(uint8_t timbre, preset::Kind kind, PatternLoadMode mode,
                                     uint8_t resident_slot, PatternRevision expected,
                                     const preset::Candidate& candidate,
                                     LibraryPlaybackSource source = {});
    LibraryPlaybackSource active_library_source(uint8_t timbre) const {
        return sequencer_.active_library_source(timbre);
    }
    LibraryPlaybackSource queued_library_source(uint8_t timbre) const {
        return sequencer_.queued_library_source(timbre);
    }
    void retire_midi_groups(uint8_t port, uint16_t disabled);
    bool set_out_channel(uint8_t timbre, uint8_t channel) { return generated_->set_channel(timbre, channel); }
    uint8_t out_channel(uint8_t timbre) const { return generated_->channel(timbre); }
    GeneratedMidi& generated_midi() { return *generated_; }
    bool startup_midi_action(const slate_midi_event& event) const;
    void command_transport(TransportCommand command) {
        if (!edits_blocked()) apply_transport_command(command, next_sample_);
    }
    const SequencerRuntime& sequencer() const { return sequencer_; }
    const AcidResidentState* acid_resident(uint8_t timbre) const {
        return sequencer_.acid_resident(timbre);
    }
    uint8_t acid_playhead(uint8_t timbre) const { return sequencer_.acid_playhead(timbre); }
    LinearPublication acid_pending_class(uint8_t timbre) const {
        return sequencer_.acid_pending_class(timbre);
    }
    bool read_performance_setting(uint8_t timbre, uint32_t parameter, slate_parameter_value& value) const;
    bool capture_project_timbre(preset::Candidate& candidate, uint8_t timbre, uint8_t payload_index) const;
    bool validate_project_candidate(const preset::Candidate& candidate) const;
    bool begin_project_candidate_adoption(preset::Candidate& candidate);
    bool project_candidate_fenced(const preset::Candidate& candidate) const;
    bool project_candidate_staged(const preset::Candidate& candidate) const;
    bool stage_project_payload(preset::Candidate& candidate, uint8_t payload_index);
    bool rollback_project_payload(preset::Candidate& candidate, uint8_t payload_index);
    void cancel_project_candidate_adoption(preset::Candidate& candidate);
    bool set_acid_working_pattern(uint8_t timbre, PatternRevision expected,
                                  const AcidPatternPayload& pattern);
    bool edit_acid_pattern_field(uint8_t timbre, PatternRevision expected, uint8_t position,
                                 uint32_t parameter, slate_parameter_value value) {
        return !edits_blocked() &&
               sequencer_.edit_acid_pattern_field(timbre, expected, position, parameter, value);
    }
    bool copy_acid_working_pattern(uint8_t timbre, uint8_t slot, AcidPatternPayload& pattern) const {
        return sequencer_.copy_acid_working_pattern(timbre, slot, pattern);
    }
    bool acid_slot_identity(uint8_t timbre, uint8_t slot, AcidSlotIdentity& identity) const {
        return sequencer_.acid_slot_identity(timbre, slot, identity);
    }
    bool acid_slot_revision(uint8_t timbre, uint8_t slot, PatternRevision& revision) const {
        return sequencer_.acid_slot_revision(timbre, slot, revision);
    }
    bool select_acid_editor_slot(uint8_t timbre, PatternRevision expected) {
        return !edits_blocked() && sequencer_.select_acid_editor_slot(timbre, expected);
    }
    bool begin_acid_pitch_draft(uint8_t timbre, uint8_t position) {
        return !edits_blocked() && sequencer_.begin_acid_pitch_draft(timbre, position);
    }
    bool begin_acid_time_draft(uint8_t timbre, uint8_t position) {
        return !edits_blocked() && sequencer_.begin_acid_time_draft(timbre, position);
    }
    bool set_acid_pitch_draft(uint8_t timbre, uint32_t parameter, slate_parameter_value value) {
        return !edits_blocked() && sequencer_.set_acid_pitch_draft(timbre, parameter, value);
    }
    bool set_acid_time_draft(uint8_t timbre, uint32_t parameter, slate_parameter_value value) {
        return !edits_blocked() && sequencer_.set_acid_time_draft(timbre, parameter, value);
    }
    bool commit_acid_pitch_draft(uint8_t timbre) {
        return !edits_blocked() && sequencer_.commit_acid_pitch_draft(timbre);
    }
    bool commit_acid_time_draft(uint8_t timbre) {
        return !edits_blocked() && sequencer_.commit_acid_time_draft(timbre);
    }
    void discard_acid_pitch_draft(uint8_t timbre) { sequencer_.discard_acid_pitch_draft(timbre); }
    void discard_acid_time_draft(uint8_t timbre) { sequencer_.discard_acid_time_draft(timbre); }
    bool clear_acid_working_slot(uint8_t timbre, PatternRevision expected);
    bool return_to_working(uint8_t timbre);
    bool queue_acid_slot(uint8_t timbre, PatternRevision expected);
    bool requeue_acid_slot(uint8_t timbre, PatternRevision expected);
    bool cancel_acid_queue(uint8_t timbre, PatternRevision expected) {
        return !edits_blocked() && sequencer_.cancel_acid_queue(timbre, expected);
    }
    bool set_linear_setting(uint8_t timbre, uint32_t parameter, slate_parameter_value value);
    bool edit_euclidean_step(uint8_t timbre, uint8_t step, uint32_t parameter, slate_parameter_value value) {
        return !edits_blocked() && sequencer_.edit_euclidean_step(timbre, step, parameter, value);
    }
    bool replace_linear_phrase(uint8_t timbre, const LinearPhrase& phrase) {
        return !edits_blocked() && !transport_.running() && sequencer_.replace_phrase(timbre, phrase);
    }
    bool edit_linear_step(uint8_t timbre, uint8_t index, LinearStep step) {
        return !edits_blocked() && sequencer_.edit_step(timbre, index, step, transport_.running());
    }
    bool edit_linear_step_field(uint8_t timbre, uint16_t index, uint32_t phrase_identity,
                                uint32_t parameter, slate_parameter_value value) {
        return !edits_blocked() &&
               sequencer_.edit_step_field(timbre, index, phrase_identity, parameter, value,
                                          transport_.running());
    }
    bool insert_linear_step(uint8_t timbre, uint8_t index, bool after) {
        return !edits_blocked() && sequencer_.insert_step(timbre, index, after, transport_.running());
    }
    bool delete_linear_step(uint8_t timbre, uint8_t index) {
        return !edits_blocked() && sequencer_.delete_step(timbre, index, transport_.running());
    }
    bool resize_linear_phrase(uint8_t timbre, uint8_t length) {
        return !edits_blocked() && sequencer_.resize_phrase(timbre, length, transport_.running());
    }
    bool edit_linear_structure(uint8_t timbre, uint16_t index, uint32_t phrase_identity,
                               uint32_t action) {
        return !edits_blocked() &&
               sequencer_.edit_structure(timbre, index, phrase_identity, action, transport_.running());
    }
    bool commit_linear_step(uint8_t timbre, uint8_t index, uint32_t identity, LinearStep original, LinearStep step) {
        return !edits_blocked() &&
               sequencer_.commit_step_draft(timbre, index, identity, original, step, transport_.running());
    }
    bool capture_action(uint8_t timbre, CaptureAction action);
    bool rearm_linear_note(uint8_t timbre) {
        if (edits_blocked() || !sequencer_.note_trigger(timbre)) return false;
        sequencer_.rearm_note(timbre);
        pending_cleanup_mask_ |= timbre_bit(timbre);
        sequencer_.fence(timbre, transport_, next_sample_);
        return true;
    }
    MusicalRevision musical_revision(const SynthesisKernel& kernel, const ControlPublication& controls) const;
    void queue_replacement(const preset::Candidate& candidate, bool performance, MusicalRevision& revision);
    void cancel_replacement(SynthesisKernel& kernel, ControlPublication& controls);
    ReplacementStatus replacement_status() const { return replacement_status_; }
    bool root_override(uint8_t timbre, uint8_t& key) const {
        return timbre < direct_midi_timbre_count &&
               sequencer_.root_override(timbre, input_owner_.selected_note(timbre), key);
    }
    bool resolve_linear_pitch(uint8_t timbre, int32_t semitone_offset, ResolvedPitch& pitch) const;
    bool gate_open(uint8_t timbre) const {
        return timbre < direct_midi_timbre_count && physical_notes_[timbre].valid;
    }
    uint8_t receive_channel(uint8_t timbre_id) const {
        return input_owner_.receive_channel(timbre_id);
    }
    uint32_t receive_route_generation(uint8_t timbre_id) const {
        return input_owner_.receive_route_generation(timbre_id);
    }
    uint32_t receive_channel_generation(uint8_t channel) const {
        return input_owner_.receive_channel_generation(channel);
    }
    bool capture_matches_binding(uint8_t timbre, uint32_t capture_us) const {
        return input_owner_.accepts_capture(timbre, extend_capture_time(capture_us));
    }
#if defined(SLATE_BLOCK_HANDOFF_TESTING)
    void set_test_observer(void* context, BlockHandoffTestObserver observer) {
        test_observer_context_ = context;
        test_observer_ = observer;
    }
    uint32_t test_note_admission_count() const { return test_note_admission_count_; }
    uint16_t test_last_admission_frame_offset() const { return test_last_admission_frame_offset_; }
    uint16_t test_last_release_frame_offset() const { return test_last_release_frame_offset_; }
#endif
private:
#if defined(SLATE_BLOCK_HANDOFF_TESTING)
    friend struct BlockHandoffTestAccess;
    void observe_test_phase(BlockHandoffTestPhase phase) {
        if (test_observer_ != nullptr) test_observer_(test_observer_context_, phase);
    }
#endif
    struct PhysicalNoteBinding {
        PhysicalVoiceHandle handle;
        uint8_t source_port;
        uint8_t source_raw_key;
        bool valid;
        bool generated;
    };

    void apply_transport_command(TransportCommand command, uint64_t sample, uint16_t song_position = 0);
    void close_generated_block(uint16_t frames);
    void clear_timbre_input(uint8_t timbre);
    void fence_binding_input(uint8_t timbre);
    uint8_t advance_replacements(SynthesisKernel& kernel, ControlPublication& controls, MidiEditDispatcher* edits);
    bool performance_fading() const {
        return replacement_ != nullptr && replacement_status_ == ReplacementStatus::fading;
    }
    bool edits_blocked() const {
        return performance_fading() || project_adoption_.active();
    }
    uint8_t advance_engine_bindings(SynthesisKernel& kernel, ControlPublication& controls,
                                    MidiEditDispatcher* edits);
    bool plays_input(uint8_t timbre) const { return !sequencer_.enabled(timbre) || sequencer_.capture_owner() == timbre; }
    bool may_admit_notes(const MidiService& midi) const;
    uint8_t performance_cleanup_mask() const;
    void reconcile_performance(SynthesisKernel& kernel, uint16_t frame_offset, uint16_t frames);
    struct RenderSpan {
        SynthesisKernel& kernel;
        const ModulationClockWindow* clock_window;
        uint32_t block_start_us;
        uint16_t frames;
        uint8_t fading;
        uint16_t rendered_frames{};
        uint16_t sequence_frame{};
        bool mixed{};
        uint8_t pending_note_on_mask{};
        uint16_t pending_frame_offset{};
        DirectInputTransition pending_note_ons[direct_midi_timbre_count]{};
    };
    uint8_t prepare_render(MidiService& midi, MidiInputBoundary& input_boundary, SynthesisKernel& kernel,
                           ControlPublication& controls, uint16_t frames, MidiEditDispatcher* edits,
                           bool& sequence_fence_active);
    void render_until(RenderSpan& span, uint16_t frame_offset);
    void render_due_before(RenderSpan& span, uint16_t limit);
    void sync_performance(RenderSpan& span, uint16_t frame_offset);
    void check_clock_loss(RenderSpan& span);
    void flush_note_ons(RenderSpan& span);
    void apply_event_edit(RenderSpan& span, MidiService& midi, const slate_midi_event& event,
                          const MidiPerformanceEdit& edit, uint16_t event_frame_offset);
    uint8_t apply_input_event(RenderSpan& span, const slate_midi_event& event, uint16_t event_frame_offset,
                              bool note_on);
    void apply_sequencer_due(SynthesisKernel& kernel, uint8_t timbre, SequencerDue due, uint16_t frames);
    enum class StepOutcome : uint8_t { ignored, applied, rejected };
    StepOutcome apply_step_action(SynthesisKernel& kernel, uint8_t timbre, const EngineNoteAction& action,
                                  uint16_t frame_offset, uint16_t frames, bool launched);
    void apply_acid_event(SynthesisKernel& kernel, uint8_t timbre, const AcidInterpretedEvent& event,
                          uint16_t frame_offset, uint16_t frames, bool launched);
    void apply_linear_step(SynthesisKernel& kernel, uint8_t timbre, LinearStep step,
                           uint16_t frame_offset, uint16_t frames);
    void admit_note(SynthesisKernel& kernel, uint8_t timbre, ResolvedPitch pitch, uint8_t velocity,
                    uint16_t frame_offset, uint16_t frames, const DirectInputSelection* source);
    void apply_transition(SynthesisKernel& kernel, uint8_t timbre_id,
                          const DirectInputTransition& transition, uint16_t frame_offset,
                          uint16_t frames);
    void release_physical(SynthesisKernel& kernel, uint8_t timbre_id,
                          uint16_t frame_offset, uint16_t frames);
    void release_captured(SynthesisKernel& kernel, uint8_t timbre, PhysicalVoiceHandle handle,
                          uint16_t frame_offset, uint16_t frames);
    void release_pattern_owner(SynthesisKernel& kernel, uint8_t timbre,
                                uint16_t frame_offset, uint16_t frames);
    void forget_retired(const CoreResult& result);
    void refresh_physical_handles(const SynthesisKernel& kernel);
    void reconcile_recovery(MidiService& midi, const MidiInputBoundary& boundary,
                            SynthesisKernel& kernel, uint16_t frames,
                            bool controls_prepared, uint16_t frame_offset = 0);
    void finish_deferred_recovery(MidiService& midi, const MidiInputBoundary& boundary,
                                  SynthesisKernel& kernel, uint16_t frames);
    void apply_pending_input_releases(SynthesisKernel& kernel, uint16_t frames);
    void collect_events(MidiService& midi, const MidiInputBoundary& boundary,
                        const MidiBlockWindow& window, MidiEditDispatcher* edits);
    bool set_linear_setting_at(uint8_t timbre, uint32_t parameter, slate_parameter_value value, uint64_t sample);
    bool write_pitch_setting(uint8_t timbre, uint32_t parameter, slate_parameter_value value);
    uint8_t apply_performance_edit(const MidiPerformanceEdit& edit, const SynthesisKernel& kernel, uint64_t sample);
    void observe_capture_time(uint32_t now_us);
    uint64_t extend_capture_time(uint32_t capture_us) const;
    bool selected_clock_port(uint8_t port) const;
    void publish_project_candidate_metadata(const preset::Candidate& candidate);
    void accept_transport_event(const slate_midi_event& event, uint32_t block_start_us,
                                uint16_t frame_offset);
    void prepare_output_mode();
    void convert_output(slate_audio_frame* output, bool mixed, bool* buffer_silent = nullptr);
    template<bool TrackPeak>
    void convert_output_samples(slate_audio_frame* output, bool mixed, bool* buffer_silent);

    BlockInputEvents events_;
    float samples_[timbre_count][SLATE_AUDIO_BLOCK_FRAMES];
    BlockRamp output_mode_ramp_;
    bool timbre_muted_[timbre_count];
    uint64_t mute_revision_[timbre_count];
    bool output_split_;
    DirectMidiInputOwner input_owner_;
    SharedPitchService pitch_;
    PhysicalNoteBinding physical_notes_[direct_midi_timbre_count];
    GeneratedMidi* generated_;
#if !defined(__arm__)
    GeneratedMidi owned_generated_{};
#endif
    PendingDirectInput pending_;
    OutputSafety output_safety_;
    MasterOutputGain master_gain_;
    uint64_t capture_time_us_;
    SharedTransport transport_;
    SequencerRuntime sequencer_;
    struct ProjectAdoption {
        preset::Candidate* candidate{};
        uint8_t payloads_staged{};
        bool fenced{};
        bool release_pending{};
        bool was_running{};
        bool resume_pending{};

        void reset() { *this = {}; }
        bool active() const { return candidate != nullptr; }
        bool candidate_fenced(const preset::Candidate& target) const {
            return candidate == &target && fenced;
        }
        bool candidate_staged(const preset::Candidate& target) const {
            return candidate_fenced(target) && payloads_staged == acid_adoption_payload_count;
        }
        bool can_begin(bool capture_idle, bool candidate_valid) const {
            return !active() && capture_idle && candidate_valid;
        }
        void begin(preset::Candidate& target) {
            *this = {};
            candidate = &target;
        }
        bool can_stage_payload(const preset::Candidate& target, uint8_t payload_index) const {
            return candidate == &target && fenced && payload_index == payloads_staged &&
                payload_index < acid_adoption_payload_count;
        }
        void record_payload_staged() { ++payloads_staged; }
        bool can_rollback_payload(const preset::Candidate& target, uint8_t payload_index) const {
            return candidate == &target && payload_index < acid_adoption_payload_count &&
                payloads_staged == payload_index + 1u;
        }
        void record_payload_rolled_back() { --payloads_staged; }
        void cancel(const preset::Candidate& target) {
            if (candidate != &target || payloads_staged != 0) return;
            candidate = nullptr;
            release_pending = fenced;
            resume_pending = fenced && was_running;
            was_running = false;
        }
        bool consume_release_resume(bool& resume_transport) {
            if (candidate != nullptr || !release_pending) return false;
            release_pending = false;
            fenced = false;
            resume_transport = resume_pending;
            resume_pending = false;
            return true;
        }
        bool begin_audio_fence(bool transport_running) {
            if (candidate == nullptr || fenced) return false;
            was_running = transport_running;
            return true;
        }
        void mark_fenced() {
            if (candidate != nullptr) fenced = true;
        }
    } project_adoption_{};
    uint64_t performance_generation_;
    uint64_t next_sample_;
    uint64_t clock_source_since_us_;
    uint8_t pending_cleanup_mask_;
    uint8_t replacement_fading_mask_;
    ReplacementStatus replacement_status_;
    MusicalRevision* replacement_revision_;
    const preset::Candidate* replacement_;
#if defined(SLATE_TIMING)
    struct OutputTone {
        uint32_t remaining_blocks;
        uint32_t phase;
        uint32_t phase_increment;
        uint32_t buses;
        float peak;
        float output_peaks[timbre_count];
    } tone_;
    MidiPerformanceEditPortMetrics performance_edits_[SLATE_MIDI_PORT_COUNT];
#endif
#if defined(SLATE_BLOCK_HANDOFF_TESTING)
    void* test_observer_context_;
    BlockHandoffTestObserver test_observer_;
    PhysicalVoiceHandle test_last_release_handle_;
    ResolvedPitch test_last_admission_pitch_;
    uint32_t test_note_admission_count_;
    uint8_t test_last_admission_velocity_;
    uint8_t test_last_admission_flags_;
    uint16_t test_rendered_frames_;
    uint16_t test_last_admission_frame_offset_;
    uint16_t test_last_release_frame_offset_;
    uint16_t test_rendered_frames_before_last_admission_;
    EngineBlockContext test_render_block_;
#endif
};
}
#endif
