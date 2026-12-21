/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_SEQUENCER_RUNTIME_H
#define SLATE_SEQUENCER_RUNTIME_H

#include "direct_midi_owner.h"
#include "shared_transport.h"
#include "synthesis_kernel.h"
#include "acid_interpreter.h"
#include "preset_bindings.h"
#include "step_condition.h"

namespace slate {
static_assert(SLATE_PARAMETER_LINEAR_STEP_INDEX_MAXIMUM <= UINT8_MAX, "LINEAR cursor must fit one byte");
constexpr uint8_t linear_phrase_capacity = SLATE_PARAMETER_LINEAR_STEP_INDEX_MAXIMUM;
inline constexpr uint8_t sequencer_event_counters_per_timbre = 2;
inline constexpr size_t sequencer_event_counter_workspace_bytes =
    direct_midi_timbre_count * sequencer_event_counters_per_timbre * sizeof(uint32_t);

enum class LinearStepKind : uint8_t {
    note = SLATE_PARAMETER_LINEAR_STEP_KIND_NOTE,
    rest = SLATE_PARAMETER_LINEAR_STEP_KIND_REST,
    tie = SLATE_PARAMETER_LINEAR_STEP_KIND_TIE
};
enum class CaptureAction : uint8_t {
    arm = SLATE_PARAMETER_LINEAR_CAPTURE_ACTION_ARM,
    rest = SLATE_PARAMETER_LINEAR_CAPTURE_ACTION_REST,
    tie = SLATE_PARAMETER_LINEAR_CAPTURE_ACTION_TIE,
    finish = SLATE_PARAMETER_LINEAR_CAPTURE_ACTION_FINISH,
    cancel = SLATE_PARAMETER_LINEAR_CAPTURE_ACTION_CANCEL
};
enum class LinearPublication : uint8_t { none, content, structural, library };
enum class LinearNoteResult : uint8_t { rejected, root, step };

struct LinearStep {
    LinearStepKind kind;
    int8_t offset;
    uint8_t velocity;
    uint8_t condition = step_condition_always;

    bool operator==(LinearStep other) const {
        return kind == other.kind && offset == other.offset && velocity == other.velocity &&
               condition == other.condition;
    }
};

struct LinearPhrase {
    LinearStep steps[linear_phrase_capacity];
    uint8_t length;
};

enum class SequencerDueKind : uint8_t {
    release, clock_step, euclidean_source, acid_clock_step, acid_euclidean_source, launch
};

enum class LaunchTiming : uint8_t { wrap, now, bar };

enum class ReturnResult : uint8_t { rejected, unchanged, queued, adopted };

struct SequencerDue {
    uint64_t sample;
    SequencerDueKind kind;
    bool release_due;
};

enum class EuclideanAction : uint8_t { none, direct, linear, acid };

static_assert(preset::euclidean_cell_count <= UINT8_MAX, "Euclidean cell index must fit one byte");
constexpr uint8_t euclidean_step_minimum = 1;
constexpr uint8_t euclidean_step_capacity = static_cast<uint8_t>(preset::euclidean_cell_count);

template<uint8_t Default>
struct EuclideanRow {
    uint8_t value[euclidean_step_capacity];

    constexpr EuclideanRow() : value{} {
        for (auto& step : value) step = Default;
    }
    constexpr uint8_t& operator[](uint8_t step) { return value[step]; }
    constexpr const uint8_t& operator[](uint8_t step) const { return value[step]; }
    constexpr const uint8_t* begin() const { return value; }
    constexpr const uint8_t* end() const { return value + euclidean_step_capacity; }
};
inline bool valid_euclidean_step_velocity(uint8_t velocity) {
    const auto& descriptor = slate_parameters[SLATE_PARAMETER_EUCLIDEAN_STEP_VELOCITY];
    return velocity >= descriptor.minimum && velocity <= descriptor.maximum;
}
using EuclideanConditions = EuclideanRow<step_condition_always>;
using EuclideanVelocities = EuclideanRow<SLATE_PARAMETER_EUCLIDEAN_STEP_VELOCITY_DEFAULT_A>;

struct EuclideanSettings {
    uint8_t steps;
    uint8_t pulses;
    uint8_t rotation;
    uint8_t source_division;
    bool density_locked;
    uint8_t reference_steps;
    uint8_t reference_pulses;
    uint8_t velocity_random;
    EuclideanConditions conditions;
    EuclideanVelocities velocities;
};

struct EuclideanPulse {
    uint64_t onset_tick;
    uint16_t loop;
    bool silenced;
    bool row_loops;
};

struct EuclideanPrepared {
    EuclideanSettings controls;
    uint64_t mask;
    uint32_t working_revision;
};

struct EuclideanStaging {
    EuclideanPrepared pending[direct_midi_timbre_count];
    EuclideanPrepared library[direct_midi_timbre_count];
};

struct LibraryPlaybackSource {
    uint8_t kind;
    uint8_t bank;
    uint8_t slot;
    bool valid;
};

bool equal_euclidean_settings(const EuclideanSettings& left, const EuclideanSettings& right);
bool valid_euclidean_settings(const EuclideanSettings& settings);
bool set_euclidean_steps(EuclideanSettings& settings, uint8_t steps);
bool set_euclidean_pulses(EuclideanSettings& settings, uint8_t pulses);
bool set_euclidean_rotation(EuclideanSettings& settings, uint8_t rotation);
bool set_euclidean_density_lock(EuclideanSettings& settings, bool enabled);
bool set_euclidean_condition(EuclideanSettings& settings, uint8_t step, uint8_t condition);
bool set_euclidean_velocity(EuclideanSettings& settings, uint8_t step, uint8_t velocity);
uint8_t randomized_euclidean_velocity(uint8_t velocity, uint8_t amount, uint32_t& state);
bool prepare_euclidean(const EuclideanSettings& settings, uint32_t working_revision,
                       EuclideanPrepared& prepared);

class SequencerRuntime {
public:
    static constexpr size_t event_counter_workspace_bytes() {
        return sequencer_event_counter_workspace_bytes;
    }
#if defined(SLATE_TIMING)
    static constexpr size_t phrase_workspace_bytes() {
        return sizeof(draft_) + direct_midi_timbre_count *
               (sizeof(Timbre::committed) + sizeof(Timbre::pending) + sizeof(Timbre::library_phrase));
    }
#endif
    static constexpr uint8_t no_capture_owner = direct_midi_timbre_count;
    static constexpr uint8_t no_library_role = UINT8_MAX;
    static constexpr uint8_t working_selection_role = no_library_role - 1u;
    static bool valid_step(const LinearStep& step);
    static LinearStep default_note();
    static LinearStep rest_step();
    static bool read_step_field(const LinearStep& step, uint32_t parameter, slate_parameter_value& value);
    static bool set_step_field(LinearStep& step, uint32_t parameter, slate_parameter_value value);

    void initialize(EuclideanStaging* staging = nullptr);
    bool enabled(uint8_t timbre) const;
    bool linear_mode(uint8_t timbre) const;
    bool euclidean_direct_mode(uint8_t timbre) const;
    bool acid_mode(uint8_t timbre) const;
    bool acid_euclidean_trigger(uint8_t timbre) const;
    bool euclidean_source(uint8_t timbre) const;
    bool read_setting(uint8_t timbre, uint32_t parameter, slate_parameter_value& value) const;
    bool write_setting(uint8_t timbre, uint32_t parameter, slate_parameter_value value);
    const EuclideanPrepared* prepared_euclidean(uint8_t timbre) const {
        return timbre < direct_midi_timbre_count ? timbres_[timbre].pending_euclidean : nullptr;
    }

    const LinearPhrase* accepted_phrase(uint8_t timbre) const;
    const LinearPhrase* committed_phrase(uint8_t timbre) const;
    uint32_t phrase_identity(uint8_t timbre) const { return timbres_[timbre].phrase_identity; }
    uint64_t content_revision(uint8_t timbre) const { return timbres_[timbre].content_revision; }
    // Counts are cumulative since initialize() and wrap modulo 2^32.
    uint32_t source_steps(uint8_t timbre) const {
        return timbre < direct_midi_timbre_count ? timbres_[timbre].source_steps : 0;
    }
    uint32_t consumed_events(uint8_t timbre) const {
        return timbre < direct_midi_timbre_count ? timbres_[timbre].consumed_events : 0;
    }
    uint32_t pending_revision(uint8_t timbre) const { return timbres_[timbre].pending_revision; }
    uint32_t capture_revision(uint8_t timbre) const { return timbres_[timbre].capture_revision; }
    bool can_publish_phrase(uint8_t timbre, const LinearPhrase& phrase) const;
    void publish_phrase(uint8_t timbre, const LinearPhrase& phrase);
    void publish_setting(uint8_t timbre, uint32_t parameter, slate_parameter_value value);
    void publish_euclidean_steps(uint8_t timbre, const uint8_t (&conditions)[euclidean_step_capacity],
                                 const uint8_t (&velocities)[euclidean_step_capacity]);
    uint8_t length(uint8_t timbre) const { return timbre < direct_midi_timbre_count ? timbres_[timbre].committed.length : 0; }
    uint8_t position(uint8_t timbre) const { return timbre < direct_midi_timbre_count ? timbres_[timbre].position : 0; }
    bool pending(uint8_t timbre) const {
        return timbre < direct_midi_timbre_count && timbres_[timbre].pending_class != LinearPublication::none &&
               timbres_[timbre].pending_class != LinearPublication::library;
    }
    LinearPublication pending_class(uint8_t timbre) const {
        return timbre < direct_midi_timbre_count && timbres_[timbre].pending_class != LinearPublication::library ?
                   timbres_[timbre].pending_class : LinearPublication::none;
    }
    bool replace_phrase(uint8_t timbre, const LinearPhrase& phrase);
    bool euclidean_settings(uint8_t timbre, EuclideanSettings& settings) const;
    bool edit_euclidean_step(uint8_t timbre, uint8_t step, uint32_t parameter, slate_parameter_value value);
    bool queue_acid_snapshot(uint8_t timbre, const AcidPatternPayload& pattern,
                             LibraryPlaybackSource source);
    bool queue_linear_snapshot(uint8_t timbre, const LinearPhrase& phrase,
                               LibraryPlaybackSource source, bool running);
    bool queue_euclidean_snapshot(uint8_t timbre, const EuclideanSettings& settings,
                                  LibraryPlaybackSource source, bool running);
    void queue_library_source(uint8_t timbre, LibraryPlaybackSource source) {
        if (timbre < direct_midi_timbre_count) library_queued_[timbre] = source;
    }
    void set_active_library_source(uint8_t timbre, LibraryPlaybackSource source) {
        if (timbre < direct_midi_timbre_count) {
            library_active_[timbre] = source;
            library_queued_[timbre] = {};
        }
    }
    bool library_queue_pending(uint8_t timbre) const;
    bool can_replace_working_linear(uint8_t timbre, bool running) const;
    bool can_replace_working_euclidean(uint8_t timbre, const EuclideanSettings& candidate) const;
    void clear_library_playback(uint8_t timbre);
    void cancel_library_queue(uint8_t timbre);
    LibraryPlaybackSource active_library_source(uint8_t timbre) const {
        return timbre < direct_midi_timbre_count ? library_active_[timbre] : LibraryPlaybackSource{};
    }
    LibraryPlaybackSource queued_library_source(uint8_t timbre) const {
        return timbre < direct_midi_timbre_count ? library_queued_[timbre] : LibraryPlaybackSource{};
    }
    uint32_t euclidean_revision(uint8_t timbre) const {
        return timbre < direct_midi_timbre_count ? timbres_[timbre].euclidean_revision : 0;
    }
    bool edit_step(uint8_t timbre, uint8_t index, LinearStep step, bool running);
    bool insert_step(uint8_t timbre, uint8_t index, bool after, bool running);
    bool delete_step(uint8_t timbre, uint8_t index, bool running);
    bool resize_phrase(uint8_t timbre, uint8_t length, bool running);
    bool edit_structure(uint8_t timbre, uint16_t index, uint32_t identity, uint32_t action,
                       bool running);
    bool edit_step_field(uint8_t timbre, uint16_t index, uint32_t identity, uint32_t parameter,
                         slate_parameter_value value, bool running);
    bool commit_step_draft(uint8_t timbre, uint8_t index, uint32_t identity, LinearStep original,
                           LinearStep step, bool running);

    uint8_t capture_owner() const { return capture_owner_; }
    uint8_t draft_length() const { return draft_.length; }
    bool capture_action(uint8_t timbre, CaptureAction action, bool running);
    void end_capture();
    bool append_note(const DirectInputSelection& selected);

    void observe_root(uint8_t timbre, const DirectInputSelection& selected);
    void retire_root(uint8_t timbre, uint8_t port, const DirectInputSelection& survivor);
    void clear_root(uint8_t timbre);
    bool root_override(uint8_t timbre, const DirectInputSelection& selected, uint8_t& key) const;
    uint8_t playback_root(uint8_t timbre, const DirectInputSelection& selected) const;
    LinearNoteResult note_on(uint8_t timbre, const DirectInputSelection& selected,
                             const SharedTransport& transport, uint64_t sample, LinearStep& step,
                             bool* pattern_launch = nullptr);
    void retire_note_root(uint8_t timbre, uint8_t port);
    void clear_note_root(uint8_t timbre);
    void rearm_note(uint8_t timbre);
    bool note_session_root(uint8_t timbre, uint8_t& key) const;
    bool note_trigger(uint8_t timbre) const {
        return timbre < direct_midi_timbre_count && linear_mode(timbre) &&
               timbres_[timbre].settings.trigger == SLATE_PARAMETER_SEQUENCER_TRIGGER_NOTE;
    }

    void arm_launch(uint8_t timbre, LaunchMode mode, const SharedTransport& transport, uint64_t sample);
    void apply_launch(uint8_t timbre, const SharedTransport& transport, uint64_t sample);
    ReturnResult return_to_working(uint8_t timbre, bool running);
    bool launch_staged(uint8_t timbre) const;
    bool playing_library_snapshot(uint8_t timbre) const;

    void start();
    void set_row_loops(uint16_t loop);
    uint16_t row_loop(uint8_t timbre) const;
    void fence(uint8_t timbre, const SharedTransport& transport, uint64_t sample);
    void retime(uint8_t timbre, const SharedTransport& transport, uint64_t sample);
    void reconcile_clock(const SharedTransport& transport, uint64_t sample);
    bool due(uint8_t timbre, const SharedTransport& transport, const TransportWindow& window,
             SequencerDue& result) const;
    LinearStep take_step(uint8_t timbre, const SharedTransport& transport, bool* pattern_launch = nullptr);
    EuclideanAction take_euclidean_step(uint8_t timbre, const SharedTransport& transport, LinearStep& step,
                                       EuclideanPulse& pulse, bool* pattern_launch = nullptr);
    uint8_t euclidean_position(uint8_t timbre) const {
        return timbre < direct_midi_timbre_count ? timbres_[timbre].euclidean_position : 0;
    }
    uint8_t acid_playhead(uint8_t timbre) const {
        return timbre < direct_midi_timbre_count ? acid_interpreters_[timbre].last_timing_position : UINT8_MAX;
    }
    const AcidResidentState* acid_resident(uint8_t timbre) const {
        return timbre < direct_midi_timbre_count ? &acid_residents_[timbre] : nullptr;
    }
    LinearPublication acid_pending_class(uint8_t timbre) const {
        if (timbre >= direct_midi_timbre_count || !acid_residents_[timbre].staged.valid)
            return LinearPublication::none;
        return acid_residents_[timbre].staged_structural ?
            LinearPublication::structural : LinearPublication::content;
    }
    bool copy_acid_working_pattern(uint8_t timbre, uint8_t slot, AcidPatternPayload& pattern) const;
    bool acid_slot_identity(uint8_t timbre, uint8_t slot, AcidSlotIdentity& identity) const;
    bool acid_slot_revision(uint8_t timbre, uint8_t slot, PatternRevision& revision) const;
    bool edit_acid_pattern_field(uint8_t timbre, PatternRevision expected, uint8_t position,
                                 uint32_t parameter, slate_parameter_value value);
    bool load_acid_working_pattern(uint8_t timbre, uint8_t slot, const AcidPatternPayload& pattern,
                                   PatternRevision expected);
    bool set_acid_working_pattern(uint8_t timbre, PatternRevision expected,
                                  const AcidPatternPayload& pattern);
    bool select_acid_editor_slot(uint8_t timbre, PatternRevision expected);
    bool begin_acid_pitch_draft(uint8_t timbre, uint8_t position);
    bool begin_acid_time_draft(uint8_t timbre, uint8_t position);
    bool set_acid_pitch_draft(uint8_t timbre, uint32_t parameter, slate_parameter_value value);
    bool set_acid_time_draft(uint8_t timbre, uint32_t parameter, slate_parameter_value value);
    bool commit_acid_pitch_draft(uint8_t timbre);
    bool commit_acid_time_draft(uint8_t timbre);
    void discard_acid_pitch_draft(uint8_t timbre);
    void discard_acid_time_draft(uint8_t timbre);
    bool clear_acid_working_slot(uint8_t timbre, PatternRevision expected);
    bool queue_acid_slot(uint8_t timbre, PatternRevision expected);
    bool requeue_acid_slot(uint8_t timbre, PatternRevision expected);
    bool cancel_acid_queue(uint8_t timbre, PatternRevision expected);
    bool adopt_acid_queue_stopped(uint8_t timbre);
    void cancel_acid_mode_transactions(uint8_t timbre);
    void observe_acid_root(uint8_t timbre, const DirectInputSelection& selected);
    void retire_acid_root(uint8_t timbre, uint8_t port, const DirectInputSelection& physical_survivor);
    void clear_acid_root(uint8_t timbre);
    uint8_t acid_playback_root(uint8_t timbre, const DirectInputSelection& physical) const;
    bool take_acid_event(uint8_t timbre, const SharedTransport& transport, GridPosition onset,
                         const SharedPitchService& pitch_service, uint8_t root, uint32_t engine_generation,
                         AcidInterpretedEvent& event, bool& launched);
    bool take_euclidean_acid_event(uint8_t timbre, const EuclideanPulse& pulse,
                                   const SharedPitchService& pitch_service, uint8_t root,
                                   uint32_t engine_generation, AcidInterpretedEvent& event,
                                   bool& launched);
    void schedule_release(uint8_t timbre, PhysicalVoiceHandle handle);
    void schedule_acid_release(uint8_t timbre, PhysicalVoiceHandle handle, GridPosition deadline);
    PhysicalVoiceHandle take_release(uint8_t timbre);
    void release_acid_articulation(uint8_t timbre);
    bool load_working_linear_pattern(uint8_t timbre, const LinearPhrase& phrase, bool running,
                                     bool& adopted_immediately);
    bool load_working_euclidean_pattern(uint8_t timbre, const EuclideanSettings& settings, bool running,
                                       bool& adopted_immediately);
    void reset_acid_interpreter(uint8_t timbre);
    bool set_acid_authored_root(uint8_t timbre, uint8_t root);
    void publish_acid_project_timbre(uint8_t timbre, uint8_t authored_root, uint8_t playing_slot);
    void swap_acid_working_slot(uint8_t timbre, uint8_t slot, AcidPatternPayload& stored) {
        if (timbre >= direct_midi_timbre_count || slot >= acid_working_pattern_slot_count) return;
        const auto resident = acid_residents_[timbre].payloads[slot];
        acid_residents_[timbre].payloads[slot] = stored;
        stored = resident;
    }

private:
#if defined(SLATE_BLOCK_HANDOFF_TESTING)
    friend struct BlockHandoffTestAccess;
#endif
    struct Settings {
        uint8_t mode;
        uint8_t division;
        uint8_t gate_percent;
        uint8_t latch;
        uint8_t record_root;
        uint8_t playback_root;
        uint8_t trigger;
        uint8_t euclidean_mute;
    };
    struct Root {
        uint8_t key;
        uint8_t port;
    };
    struct AcidRoot {
        uint8_t key;
        uint8_t port;
        bool valid;
    };
    struct Timbre {
        LinearPhrase committed;
        LinearPhrase pending;
        LinearPhrase library_phrase;
        PhysicalVoiceHandle release_handle;
        uint64_t next_step_tick;
        uint64_t next_source_tick;
        uint64_t source_anchor;
        uint64_t launch_tick;
        uint64_t content_revision;
        uint32_t phrase_identity;
        uint32_t pending_revision;
        uint32_t capture_revision;
        Settings settings;
        Root latched;
        Root note_session;
        EuclideanSettings euclidean;
        EuclideanPrepared prepared_euclidean;
        EuclideanPrepared* pending_euclidean;
        EuclideanPrepared* library_euclidean;
        uint32_t euclidean_revision;
        LinearPublication pending_class;
        uint8_t cursor;
        uint8_t position;
        uint8_t euclidean_position;
        uint8_t library_phrase_active_role;
        uint8_t library_phrase_queued_role;
        uint8_t library_euclidean_active_role;
        uint8_t library_euclidean_queued_role;
        bool continuation;
        bool phrase_wrap_pending;
        bool euclidean_wrap_pending;
        bool release_overdue;
        bool launch_overdue;
        LaunchTiming launch_timing;
        GridPosition release_position;
        AcidRoot acid_last_root;
        uint32_t source_steps;
        uint32_t consumed_events;
        uint32_t chance_state;
        uint32_t velocity_state;
        uint16_t phrase_loop;
        uint16_t acid_loop;
        // The Euclidean pass is derived from the transport; this is its offset and pending reset target.
        uint16_t euclidean_loop;
        uint16_t euclidean_loop_target;
        bool euclidean_loop_reset;
    };
    static_assert(sequencer_event_counter_workspace_bytes == direct_midi_timbre_count *
                      (sizeof(Timbre::source_steps) + sizeof(Timbre::consumed_events)),
                  "Event counter workspace must match its resident fields");

    static uint8_t Settings::*setting_member(uint32_t parameter);
    static bool euclidean_parameter(uint32_t parameter);
    bool write_euclidean(uint8_t timbre, uint32_t parameter, slate_parameter_value value);
    bool adopt_euclidean(uint8_t timbre, const EuclideanSettings& candidate);
    static uint32_t gate_ticks(const Timbre& state);
    static const LinearPhrase& playback_phrase(const Timbre& state);
    static const EuclideanPrepared& playback_euclidean(const Timbre& state);
    static void release_euclidean_pending_if_unborrowed(Timbre& state);
    LinearStep advance_step(Timbre& state, bool* working_launch);
    static LinearStep gated(LinearStep step, const StepGate& gate);
    static void publish_euclidean(Timbre& state);
    static void prepare_published_euclidean(Timbre& state);
    const LinearStep* accepted_step(uint8_t timbre, uint16_t index, uint32_t identity) const;
    static void adopt(Timbre& state, const LinearPhrase& phrase);
    bool accept_structural_edit(uint8_t timbre, const LinearPhrase& phrase, bool running);
    static void publish_pending(Timbre& state, bool preserve_cursor);
    bool append_step(LinearStep step);
    bool stage_acid_edit(uint8_t timbre, uint8_t slot);
    void publish_acid_edit(uint8_t timbre);
    bool adopt_linear_queued(uint8_t timbre, Timbre& state);
    bool adopt_euclidean_queued(uint8_t timbre, Timbre& state);
    bool launch_overdue_at(const Timbre& state, const SharedTransport& transport, uint64_t first_sample) const;
    static bool bar_launch_waiting(const Timbre& state) { return state.launch_timing == LaunchTiming::bar; }
    bool publish_acid_wrap(uint8_t timbre, bool& launched);
    bool queue_acid_slot_internal(uint8_t timbre, PatternRevision expected, bool replace);
    bool take_acid_event_internal(uint8_t timbre, GridPosition onset, const SharedPitchService& pitch_service,
                                  uint8_t root, uint32_t engine_generation, const StepGate& gate,
                                  AcidInterpretedEvent& event, bool& launched, bool source_step_counted,
                                  bool row_loops);
    static uint16_t euclidean_pass(const Timbre& state, uint64_t onset_tick);
    static uint16_t condition_loop(const SharedTransport& transport, uint64_t tick, uint16_t row_loop) {
        return transport.row_loops(tick) ? row_loop : transport.loop_index(tick);
    }
    static bool acid_payload_equal(const AcidPatternPayload& left, const AcidPatternPayload& right);
    bool acid_draft_current(uint8_t timbre, const AcidEditorDraft& draft) const;

    Timbre timbres_[direct_midi_timbre_count];
    LinearPhrase draft_;
    uint8_t capture_owner_;
    AcidResidentState acid_residents_[direct_midi_timbre_count];
    AcidInterpreterState acid_interpreters_[direct_midi_timbre_count];
    LibraryPlaybackSource library_active_[direct_midi_timbre_count]{};
    LibraryPlaybackSource library_queued_[direct_midi_timbre_count]{};
#if !defined(__arm__)
    EuclideanStaging owned_staging_{};
#endif
};
}
#endif
