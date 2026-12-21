/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "block_handoff.h"
#include "preset_codec.h"
#include "engine_metadata.h"
#include "audio_block_timing.h"
#include "interrupts.h"
#include "integer_division.h"
#include "saturating_counter.h"
#include "cycles.h"
#include "timing.h"
#if defined(SLATE_GAIN_ANALYSIS)
#include "gain_observer.h"
#endif
#if defined(SLATE_TIMING)
#include "timebase.h"
#include "timing_profile.h"
#include "clock.h"
#endif

namespace {
constexpr uint32_t pitch_parameters[] = {
    SLATE_PARAMETER_PITCH_TRANSPOSE_OCTAVE, SLATE_PARAMETER_PITCH_TRANSPOSE_SEMITONE,
    SLATE_PARAMETER_PITCH_SCALE_ROOT, SLATE_PARAMETER_PITCH_SCALE
};

bool pitch_parameter(uint32_t parameter) {
    for (const auto pitch : pitch_parameters)
        if (parameter == pitch) return true;
    return false;
}

constexpr uint64_t capture_time_initial_epoch_us = UINT64_C(1) << 32;
constexpr uint32_t capture_time_half_range_us = UINT32_C(0x80000000);
constexpr float mix_output_blend = 0.0f;
constexpr float split_output_blend = 1.0f;
constexpr int32_t startup_mute_values[slate::timbre_count]{
    SLATE_PARAMETER_OUTPUT_TIMBRE_MUTE_DEFAULT_A,
    SLATE_PARAMETER_OUTPUT_TIMBRE_MUTE_DEFAULT_B};
constexpr bool startup_output_split =
    SLATE_PARAMETER_OUTPUT_MODE_DEFAULT_STARTUP == SLATE_PARAMETER_OUTPUT_MODE_SPLIT;
constexpr float startup_output_blend = startup_output_split ? split_output_blend : mix_output_blend;

#if defined(SLATE_TIMING)
constexpr uint32_t tone_minimum_hz = 20;
constexpr uint32_t tone_maximum_hz = 18000;
constexpr uint32_t tone_timeout_seconds = 4;
constexpr uint32_t tone_timeout_blocks = tone_timeout_seconds * SLATE_CORE_CLOCK_HZ / SLATE_AUDIO_BLOCK_CYCLES;
constexpr uint32_t quarter_turn = UINT32_C(1) << 30;
constexpr uint32_t half_turn = quarter_turn * 2;
constexpr float phase_units_per_turn = 0x1p32f;
constexpr float radians_per_quarter_turn = 1.570796327f;
constexpr float sine_cubic = -1.0f / 6.0f;
constexpr float sine_fifth = 1.0f / 120.0f;
constexpr float sine_seventh = -1.0f / 5040.0f;
constexpr float sine_ninth = 1.0f / 362880.0f;
constexpr float sine_eleventh = -1.0f / 39916800.0f;

float output_tone_sine(uint32_t phase) {
    const uint32_t positive_phase = phase & (half_turn - 1);
    const uint32_t folded = positive_phase <= quarter_turn ? positive_phase : half_turn - positive_phase;
    const float radians = static_cast<float>(folded) * (radians_per_quarter_turn / quarter_turn);
    const float square = radians * radians;
    const float value = radians * (slate::unity_output_gain + square * (sine_cubic + square * (sine_fifth +
        square * (sine_seventh + square * (sine_ninth + square * sine_eleventh)))));
    return phase < half_turn ? value : -value;
}
#endif

bool same_handle(const slate::PhysicalVoiceHandle& left,
                 const slate::PhysicalVoiceHandle& right) {
    return left.slot_incarnation == right.slot_incarnation &&
           left.engine_generation == right.engine_generation &&
           left.slot_index == right.slot_index && left.timbre_id == right.timbre_id &&
           left.engine_id == right.engine_id && left.reserved == right.reserved;
}
}

void slate::BlockHandoff::initialize(EuclideanStaging* staging, GeneratedMidi* generated) {
#if !defined(__arm__)
    if (generated == nullptr) generated = &owned_generated_;
#endif
    generated_ = generated;
#if defined(SLATE_TIMING)
    tone_ = {};
#endif
    events_.clear();
    capture_time_us_ = 0;
    transport_.initialize();
    sequencer_.initialize(staging);
    pitch_.initialize();
    for (uint8_t timbre = 0; timbre < timbre_count; ++timbre)
        for (const auto parameter : pitch_parameters) {
            slate_parameter_value value{};
            if (slate_parameter_default(parameter, timbre, &value)) (void)write_pitch_setting(timbre, parameter, value);
        }
    project_adoption_.reset();
    performance_generation_ = transport_.generation();
    pending_cleanup_mask_ = 0;
    replacement_fading_mask_ = 0;
    replacement_status_ = ReplacementStatus::idle;
    replacement_revision_ = nullptr;
    replacement_ = nullptr;
    next_sample_ = 0;
    clock_source_since_us_ = 0;
    input_owner_.initialize();
    output_safety_.initialize();
    master_gain_.initialize();
    output_mode_ramp_ = {startup_output_blend, startup_output_blend};
    output_split_ = startup_output_split;
    for (uint8_t timbre = 0; timbre < timbre_count; ++timbre) {
        timbre_muted_[timbre] = startup_mute_values[timbre] != 0;
        mute_revision_[timbre] = 0;
        for (uint16_t frame = 0; frame < SLATE_AUDIO_BLOCK_FRAMES; ++frame)
            samples_[timbre][frame] = 0;
    }
    for (auto& voice : physical_notes_) voice = {};
    *generated_ = {};
    pending_.reset();
#if defined(SLATE_TIMING)
    for (auto& port : performance_edits_) port = {};
#endif
#if defined(SLATE_BLOCK_HANDOFF_TESTING)
    test_observer_context_ = nullptr;
    test_observer_ = nullptr;
    test_last_release_handle_ = {};
    test_last_admission_pitch_ = {};
    test_note_admission_count_ = 0;
    test_last_admission_velocity_ = 0;
    test_last_admission_flags_ = 0;
    test_rendered_frames_ = 0;
    test_last_admission_frame_offset_ = 0;
    test_last_release_frame_offset_ = 0;
    test_rendered_frames_before_last_admission_ = 0;
    test_render_block_ = {};
#endif
}

void slate::BlockHandoff::panic(MidiService& midi, SynthesisKernel& kernel) {
    discard_midi_input(midi);
    apply_transport_command(TransportCommand::stop, next_sample_);
    input_owner_.clear_performance_input();
    for (uint8_t timbre = 0; timbre < direct_midi_timbre_count; ++timbre) {
        sequencer_.clear_root(timbre);
        sequencer_.clear_acid_root(timbre);
        sequencer_.cancel_library_queue(timbre);
        sequencer_.cancel_acid_mode_transactions(timbre);
        sequencer_.release_acid_articulation(timbre);
    }
    pending_.reset();
    events_.clear();
    for (auto& voice : physical_notes_) voice = {};
    kernel.silence_members();
}

void slate::BlockHandoff::observe_capture_time(uint32_t now_us) {
    if (capture_time_us_ == 0) {
        capture_time_us_ = capture_time_initial_epoch_us + now_us;
        return;
    }
    capture_time_us_ += static_cast<uint32_t>(now_us -
                                              static_cast<uint32_t>(capture_time_us_));
}

uint64_t slate::BlockHandoff::extend_capture_time(uint32_t capture_us) const {
    if (capture_time_us_ == 0) return capture_time_initial_epoch_us + capture_us;
    const uint32_t observed_us = static_cast<uint32_t>(capture_time_us_);
    const uint32_t forward_us = capture_us - observed_us;
    if (forward_us < capture_time_half_range_us) return capture_time_us_ + forward_us;
    return capture_time_us_ - static_cast<uint32_t>(observed_us - capture_us);
}

bool slate::BlockHandoff::read_performance_setting(uint8_t timbre, uint32_t parameter,
                                                    slate_parameter_value& value) const {
    if (timbre >= timbre_count) return false;
    const auto& acid = *sequencer_.acid_resident(timbre);
    switch (parameter) {
    case SLATE_PARAMETER_OUTPUT_TIMBRE_MUTE:
        value.discrete = timbre_muted_[timbre] ? 1 : 0;
        return true;
    case SLATE_PARAMETER_ACID_ROOT:
        value.discrete = acid.authored_root;
        return true;
    case SLATE_PARAMETER_ACID_PLAYING_SLOT:
        if (!acid.playing.valid) return false;
        value.discrete = static_cast<int32_t>(acid.playing.slot < acid_working_pattern_slot_count ?
            acid.playing.slot : acid.editor.valid && acid.editor.slot < acid_working_pattern_slot_count ?
            acid.editor.slot : 0) + 1;
        return true;
    case SLATE_PARAMETER_PITCH_TRANSPOSE_OCTAVE: value.discrete = pitch_.shape(timbre).transpose_octaves; return true;
    case SLATE_PARAMETER_PITCH_TRANSPOSE_SEMITONE: value.discrete = pitch_.shape(timbre).transpose_semitones; return true;
    case SLATE_PARAMETER_PITCH_SCALE_ROOT: value.discrete = pitch_.shape(timbre).scale_root; return true;
    case SLATE_PARAMETER_PITCH_SCALE: value.discrete = pitch_.shape(timbre).scale; return true;
    default:
        return sequencer_.read_setting(timbre, parameter, value);
    }
}

bool slate::BlockHandoff::capture_project_timbre(preset::Candidate& candidate, uint8_t timbre,
                                                      uint8_t payload_index) const {
    if (timbre >= timbre_count || payload_index >= preset::acid_working_slot_count) return false;
    if (payload_index == 0) {
        const auto* phrase = sequencer_.committed_phrase(timbre);
        if (phrase != nullptr) candidate.phrases[timbre] = *phrase;
        else candidate.phrases[timbre] = {};
        for (const auto& field : preset::performance_timbre) {
            if (!read_performance_setting(timbre, field.parameter,
                                          candidate.project_part[timbre][field.index]) ||
                !slate_parameter_validate(field.parameter, candidate.project_part[timbre][field.index]))
                return false;
        }
        EuclideanSettings euclidean{};
        if (!sequencer_.euclidean_settings(timbre, euclidean)) return false;
        for (uint8_t step = 0; step < euclidean_step_capacity; ++step) {
            candidate.euclidean_conditions[timbre][step] = euclidean.conditions[step];
            candidate.euclidean_velocities[timbre][step] = euclidean.velocities[step];
        }
    }
    const auto& pattern = sequencer_.acid_resident(timbre)->payloads[payload_index];
    if (!valid_acid_pattern(pattern)) return false;
    candidate.acid_working_patterns[timbre][payload_index] = pattern;
    return true;
}

bool slate::BlockHandoff::validate_project_candidate(const preset::Candidate& candidate) const {
    if (!preset::valid_project_euclidean_settings(candidate)) return false;
    for (uint8_t timbre = 0; timbre < timbre_count; ++timbre) {
        const auto& resident = *sequencer_.acid_resident(timbre);
        if (resident.content_revision == UINT64_MAX) return false;
        for (uint8_t slot = 0; slot < preset::acid_working_slot_count; ++slot)
            if (resident.slot_incarnation[slot] == UINT32_MAX) return false;
        for (const auto& field : preset::performance_timbre) {
            if (field.parameter != SLATE_PARAMETER_ACID_ROOT &&
                field.parameter != SLATE_PARAMETER_ACID_PLAYING_SLOT &&
                field.parameter != SLATE_PARAMETER_OUTPUT_TIMBRE_MUTE) continue;
            if (!slate_parameter_validate(field.parameter, candidate.project_part[timbre][field.index]))
                return false;
            if (field.parameter == SLATE_PARAMETER_OUTPUT_TIMBRE_MUTE &&
                mute_revision_[timbre] == UINT64_MAX &&
                (candidate.project_part[timbre][field.index].discrete != 0) != timbre_muted_[timbre])
                return false;
        }
    }
    return true;
}

bool slate::BlockHandoff::begin_project_candidate_adoption(preset::Candidate& candidate) {
    if (!project_adoption_.can_begin(sequencer_.capture_owner() == SequencerRuntime::no_capture_owner,
                                     validate_project_candidate(candidate)))
        return false;
    project_adoption_.begin(candidate);
    return true;
}

bool slate::BlockHandoff::project_candidate_fenced(const preset::Candidate& candidate) const {
    return project_adoption_.candidate_fenced(candidate);
}

bool slate::BlockHandoff::project_candidate_staged(const preset::Candidate& candidate) const {
    return project_adoption_.candidate_staged(candidate);
}

bool slate::BlockHandoff::stage_project_payload(preset::Candidate& candidate, uint8_t payload_index) {
    if (!project_adoption_.can_stage_payload(candidate, payload_index)) return false;
    const auto timbre = static_cast<uint8_t>(payload_index / preset::acid_working_slot_count);
    const auto slot = static_cast<uint8_t>(payload_index % preset::acid_working_slot_count);
    sequencer_.swap_acid_working_slot(timbre, slot, candidate.acid_working_patterns[timbre][slot]);
    project_adoption_.record_payload_staged();
    return true;
}

bool slate::BlockHandoff::rollback_project_payload(preset::Candidate& candidate, uint8_t payload_index) {
    if (!project_adoption_.can_rollback_payload(candidate, payload_index)) return false;
    const auto timbre = static_cast<uint8_t>(payload_index / preset::acid_working_slot_count);
    const auto slot = static_cast<uint8_t>(payload_index % preset::acid_working_slot_count);
    sequencer_.swap_acid_working_slot(timbre, slot, candidate.acid_working_patterns[timbre][slot]);
    project_adoption_.record_payload_rolled_back();
    return true;
}

void slate::BlockHandoff::cancel_project_candidate_adoption(preset::Candidate& candidate) {
    project_adoption_.cancel(candidate);
}

void slate::BlockHandoff::publish_project_candidate_metadata(const preset::Candidate& candidate) {
    for (uint8_t timbre = 0; timbre < timbre_count; ++timbre) {
        uint8_t authored_root = sequencer_.acid_resident(timbre)->authored_root;
        uint8_t playing_slot = 0;
        for (const auto& field : preset::performance_timbre) {
            if (field.parameter == SLATE_PARAMETER_ACID_ROOT)
                authored_root = static_cast<uint8_t>(candidate.project_part[timbre][field.index].discrete);
            else if (field.parameter == SLATE_PARAMETER_ACID_PLAYING_SLOT)
                playing_slot = static_cast<uint8_t>(candidate.project_part[timbre][field.index].discrete - 1);
            else if (field.parameter == SLATE_PARAMETER_OUTPUT_TIMBRE_MUTE) {
                const bool muted = candidate.project_part[timbre][field.index].discrete != 0;
                if (timbre_muted_[timbre] != muted) {
                    timbre_muted_[timbre] = muted;
                    ++mute_revision_[timbre];
                }
            }
        }
        sequencer_.publish_acid_project_timbre(timbre, authored_root, playing_slot);
    }
    project_adoption_.reset();
}

bool slate::BlockHandoff::set_acid_working_pattern(uint8_t timbre, PatternRevision expected,
                                                    const AcidPatternPayload& pattern) {
    if (timbre >= timbre_count || expected.slot >= preset::acid_working_slot_count || edits_blocked() ||
        !valid_acid_pattern(pattern)) return false;
    return sequencer_.set_acid_working_pattern(timbre, expected, pattern);
}

bool slate::BlockHandoff::clear_acid_working_slot(uint8_t timbre, PatternRevision expected) {
    return timbre < timbre_count && !edits_blocked() &&
           sequencer_.clear_acid_working_slot(timbre, expected);
}

bool slate::BlockHandoff::queue_acid_slot(uint8_t timbre, PatternRevision expected) {
    if (timbre >= timbre_count || edits_blocked() ||
        !sequencer_.queue_acid_slot(timbre, expected)) return false;
    if (!transport_.running() && sequencer_.adopt_acid_queue_stopped(timbre))
        pending_cleanup_mask_ |= timbre_bit(timbre);
    sequencer_.arm_launch(timbre, transport_.launch(), transport_, next_sample_);
    return true;
}

bool slate::BlockHandoff::requeue_acid_slot(uint8_t timbre, PatternRevision expected) {
    if (timbre >= timbre_count || edits_blocked() ||
        !sequencer_.requeue_acid_slot(timbre, expected)) return false;
    if (!transport_.running() && sequencer_.adopt_acid_queue_stopped(timbre))
        pending_cleanup_mask_ |= timbre_bit(timbre);
    sequencer_.arm_launch(timbre, transport_.launch(), transport_, next_sample_);
    return true;
}

bool slate::BlockHandoff::pattern_mode_matches(uint8_t timbre, preset::Kind kind) const {
    if (timbre >= timbre_count) return false;
    switch (kind) {
    case preset::Kind::acid_pattern: return sequencer_.acid_mode(timbre);
    case preset::Kind::linear_pattern: return sequencer_.linear_mode(timbre);
    case preset::Kind::euclidean_pattern: return sequencer_.euclidean_source(timbre);
    default: return false;
    }
}

slate::PatternLaunchStatus slate::BlockHandoff::load_pattern(
    uint8_t timbre, preset::Kind kind, PatternLoadMode mode, uint8_t resident_slot,
    PatternRevision expected, const preset::Candidate& candidate, LibraryPlaybackSource source) {
    if (timbre >= timbre_count ||
        (mode != PatternLoadMode::replace_working && mode != PatternLoadMode::playback_only))
        return PatternLaunchStatus::rejected;
    if (!pattern_mode_matches(timbre, kind)) return PatternLaunchStatus::skipped;
    if (edits_blocked()) return PatternLaunchStatus::busy;
    if ((mode == PatternLoadMode::playback_only && !source.valid) ||
        (source.valid && (source.kind != static_cast<uint8_t>(kind) || source.bank >= preset::bank_count ||
                          source.slot == 0 || source.slot > preset::slot_max)))
        return PatternLaunchStatus::rejected;

    if (mode == PatternLoadMode::playback_only && sequencer_.library_queue_pending(timbre))
        return PatternLaunchStatus::busy;

    const auto expected_matches = [&] {
        if (!expected.valid || expected.slot != resident_slot) return false;
        switch (kind) {
        case preset::Kind::acid_pattern: {
            PatternRevision current{};
            return sequencer_.acid_slot_revision(timbre, resident_slot, current) &&
                   current.incarnation == expected.incarnation && current.revision == expected.revision;
        }
        case preset::Kind::linear_pattern: {
            const auto* phrase = sequencer_.accepted_phrase(timbre);
            const LinearPhrase empty{};
            return resident_slot == 0 && expected.incarnation == sequencer_.phrase_identity(timbre) &&
                   expected.revision == preset::phrase_crc32(phrase != nullptr ? *phrase : empty);
        }
        case preset::Kind::euclidean_pattern: {
            EuclideanSettings settings{};
            return resident_slot == 0 && sequencer_.euclidean_settings(timbre, settings) &&
                   expected.incarnation == sequencer_.euclidean_revision(timbre) &&
                   expected.revision == preset::euclidean_crc32(settings);
        }
        default: return false;
        }
    };

    EuclideanSettings euclidean{};
    if (kind == preset::Kind::acid_pattern) {
        if (mode == PatternLoadMode::replace_working) {
            if (resident_slot >= acid_working_pattern_slot_count || !expected_matches())
                return PatternLaunchStatus::rejected;
            const auto* resident = sequencer_.acid_resident(timbre);
            if (resident == nullptr) return PatternLaunchStatus::rejected;
            if (resident->content_revision == UINT64_MAX ||
                resident->slot_incarnation[resident_slot] == UINT32_MAX) return PatternLaunchStatus::rejected;
            if ((resident->queued.valid && resident->queued.slot != UINT8_MAX) ||
                resident->preparation.valid ||
                (resident->pitch_draft.active && resident->pitch_draft.slot == resident_slot) ||
                (resident->time_draft.active && resident->time_draft.slot == resident_slot))
                return PatternLaunchStatus::busy;
        }
    } else if (kind == preset::Kind::linear_pattern) {
        if (mode == PatternLoadMode::playback_only) {
            if (candidate.phrases[0].length == 0 || candidate.phrases[0].length > linear_phrase_capacity)
                return PatternLaunchStatus::rejected;
        } else if (resident_slot != 0 || !expected_matches() ||
                   candidate.phrases[0].length == 0 || candidate.phrases[0].length > linear_phrase_capacity) {
            return PatternLaunchStatus::rejected;
        } else if (!sequencer_.can_replace_working_linear(timbre, transport_.running())) {
            return PatternLaunchStatus::rejected;
        }
    } else if (kind == preset::Kind::euclidean_pattern) {
        if (!preset::read_euclidean_rhythm(candidate, 0, euclidean)) return PatternLaunchStatus::rejected;
        if (mode == PatternLoadMode::replace_working &&
            (resident_slot != 0 || !expected_matches() ||
             !sequencer_.can_replace_working_euclidean(timbre, euclidean)))
            return PatternLaunchStatus::rejected;
    }
    else return PatternLaunchStatus::rejected;

    bool staged = false;
    bool adopted_immediately = false;
    if (mode == PatternLoadMode::playback_only) {
        switch (kind) {
        case preset::Kind::acid_pattern:
            staged = sequencer_.queue_acid_snapshot(timbre, candidate.pattern, source);
            if (staged) sequencer_.queue_library_source(timbre, source);
            if (staged && !transport_.running()) staged = sequencer_.adopt_acid_queue_stopped(timbre);
            break;
        case preset::Kind::linear_pattern:
            staged = sequencer_.queue_linear_snapshot(timbre, candidate.phrases[0], source, transport_.running());
            break;
        case preset::Kind::euclidean_pattern:
            staged = sequencer_.queue_euclidean_snapshot(timbre, euclidean, source, transport_.running());
            break;
        default: break;
        }
        if (!staged) return PatternLaunchStatus::busy;
        if (!sequencer_.queued_library_source(timbre).valid) {
            pending_cleanup_mask_ |= timbre_bit(timbre);
            sequencer_.retime(timbre, transport_, next_sample_);
        } else {
            sequencer_.arm_launch(timbre, transport_.launch(), transport_, next_sample_);
        }
        return PatternLaunchStatus::staged;
    }

    switch (kind) {
    case preset::Kind::acid_pattern: {
        sequencer_.cancel_library_queue(timbre);
        if (!sequencer_.load_acid_working_pattern(timbre, resident_slot, candidate.pattern, expected))
            return PatternLaunchStatus::rejected;
        const PatternRevision loaded{sequencer_.acid_resident(timbre)->slot_incarnation[resident_slot], 0,
                                     resident_slot, true};
        staged = sequencer_.queue_acid_slot(timbre, loaded);
        if (!staged) return PatternLaunchStatus::busy;
        sequencer_.queue_library_source(timbre, source);
        if (!transport_.running()) {
            staged = sequencer_.adopt_acid_queue_stopped(timbre);
            adopted_immediately = staged;
        }
        break;
    }
    case preset::Kind::linear_pattern:
        sequencer_.cancel_library_queue(timbre);
        staged = sequencer_.load_working_linear_pattern(timbre, candidate.phrases[0], transport_.running(),
                                                        adopted_immediately);
        if (staged) {
            if (adopted_immediately) sequencer_.set_active_library_source(timbre, source);
            else sequencer_.queue_library_source(timbre, source);
        }
        break;
    case preset::Kind::euclidean_pattern:
        sequencer_.cancel_library_queue(timbre);
        staged = sequencer_.load_working_euclidean_pattern(timbre, euclidean, transport_.running(),
                                                           adopted_immediately);
        if (staged) {
            if (adopted_immediately) sequencer_.set_active_library_source(timbre, source);
            else sequencer_.queue_library_source(timbre, source);
        }
        break;
    default: return PatternLaunchStatus::rejected;
    }
    if (!staged) return PatternLaunchStatus::busy;
    if (adopted_immediately) {
        pending_cleanup_mask_ |= timbre_bit(timbre);
        sequencer_.retime(timbre, transport_, next_sample_);
    } else {
        sequencer_.arm_launch(timbre, transport_.launch(), transport_, next_sample_);
    }
    return PatternLaunchStatus::staged;
}

bool slate::BlockHandoff::return_to_working(uint8_t timbre) {
    if (timbre >= timbre_count || edits_blocked()) return false;
    const auto result = sequencer_.return_to_working(timbre, transport_.running());
    if (result == ReturnResult::rejected) return false;
    if (result == ReturnResult::adopted) {
        pending_cleanup_mask_ |= timbre_bit(timbre);
        sequencer_.retime(timbre, transport_, next_sample_);
    } else if (result == ReturnResult::queued) {
        sequencer_.arm_launch(timbre, transport_.launch(), transport_, next_sample_);
    }
    return true;
}

bool slate::BlockHandoff::set_transport_setting(uint32_t parameter, slate_parameter_value value, uint32_t now_us) {
    if (project_adoption_.active() ||
        (performance_fading() && parameter == SLATE_PARAMETER_TRANSPORT_INTERNAL_TEMPO)) return false;
    const auto previous_source = transport_.source();
    if (!transport_.write_setting(parameter, value, next_sample_)) return false;
    if (parameter == SLATE_PARAMETER_TRANSPORT_LOOP) sequencer_.set_row_loops(static_cast<uint16_t>(value.discrete - 1));
    if (previous_source != transport_.source()) clock_source_since_us_ = extend_capture_time(now_us);
    return true;
}

void slate::BlockHandoff::clear_timbre_input(uint8_t timbre) {
    input_owner_.clear_note_input(timbre);
    sequencer_.clear_root(timbre);
    sequencer_.clear_note_root(timbre);
    pending_.discard_transition(timbre);
    pending_cleanup_mask_ |= timbre_bit(timbre);
}

void slate::BlockHandoff::fence_binding_input(uint8_t timbre) {
    if (sequencer_.capture_owner() == timbre) sequencer_.end_capture();
    clear_timbre_input(timbre);
    physical_notes_[timbre] = {};
    (void)sequencer_.take_release(timbre);
}

bool slate::MusicalRevision::matches(const MusicalRevision& other, uint8_t mask, bool performance,
                                     bool recalling) const {
    if (performance && project != other.project) return false;
    for (uint8_t timbre = 0; timbre < timbre_count; ++timbre) {
        if ((mask & timbre_bit(timbre)) == 0) continue;
        if (sound[timbre] != other.sound[timbre] || binding[timbre] != other.binding[timbre] ||
            (performance && (linear[timbre] != other.linear[timbre] || acid[timbre] != other.acid[timbre] ||
                             mute_revision[timbre] != other.mute_revision[timbre] ||
                             pending[timbre] != other.pending[timbre] ||
                             playing_slot[timbre] != other.playing_slot[timbre])) ||
            (recalling && capture[timbre] != other.capture[timbre])) return false;
    }
    return true;
}

slate::MusicalRevision slate::BlockHandoff::musical_revision(const SynthesisKernel& kernel,
                                                           const ControlPublication& controls) const {
    MusicalRevision revision{};
    revision.project = transport_.project_revision();
    for (uint8_t timbre = 0; timbre < timbre_count; ++timbre) {
        revision.sound[timbre] = controls.active(timbre)->generation;
        revision.binding[timbre] = kernel.bound_generation(timbre);
        revision.linear[timbre] = sequencer_.content_revision(timbre);
        const auto* resident = sequencer_.acid_resident(timbre);
        revision.acid[timbre] = resident->content_revision;
        revision.playing_slot[timbre] = resident->playing.valid && resident->playing.slot < acid_working_pattern_slot_count ?
            resident->playing.slot : resident->editor.valid && resident->editor.slot < acid_working_pattern_slot_count ?
            resident->editor.slot : 0;
        revision.pending[timbre] = sequencer_.pending_revision(timbre);
        revision.capture[timbre] = sequencer_.capture_revision(timbre);
        revision.mute_revision[timbre] = mute_revision_[timbre];
    }
    return revision;
}

void slate::BlockHandoff::queue_replacement(const preset::Candidate& candidate, bool performance,
                                            MusicalRevision& revision) {
    if (performance && !project_candidate_staged(candidate)) {
        replacement_status_ = ReplacementStatus::fault;
        return;
    }
    replacement_revision_ = &revision;
    replacement_ = performance ? &candidate : nullptr;
    replacement_status_ = ReplacementStatus::ready;
}

void slate::BlockHandoff::cancel_replacement(SynthesisKernel& kernel, ControlPublication& controls) {
    kernel.discard_replacements(controls);
    replacement_ = nullptr;
    replacement_revision_ = nullptr;
    replacement_status_ = ReplacementStatus::changed;
}

uint8_t slate::BlockHandoff::advance_replacements(SynthesisKernel& kernel, ControlPublication& controls,
                                                   MidiEditDispatcher* edits) {
#if defined(SLATE_TIMING)
    ProfileProbe probe(SLATE_TIMING_PRESET_ADOPTION);
#endif
    const uint8_t mask = kernel.replacement_mask();
    if (replacement_status_ == ReplacementStatus::ready) {
        const bool current = replacement_revision_->matches(musical_revision(kernel, controls), mask,
                                                              replacement_ != nullptr, true);
        if (!current ||
            (replacement_ != nullptr && transport_.generation() == UINT64_MAX) ||
            !kernel.start_replacements()) {
            cancel_replacement(kernel, controls);
            if (current) replacement_status_ = ReplacementStatus::fault;
            return 0;
        }
        replacement_fading_mask_ = mask;
        replacement_status_ = ReplacementStatus::fading;
        for (uint8_t timbre = 0; timbre < timbre_count; ++timbre)
            if ((mask & timbre_bit(timbre)) != 0) {
                fence_binding_input(timbre);
                if (edits != nullptr) edits->fence_channel(receive_channel(timbre));
            }
    }
    const auto status = kernel.finish_replacements(controls);
    if (status == CoreStatus::binding_transition_active) return mask;
    replacement_fading_mask_ = 0;
    if (status == CoreStatus::applied && replacement_ != nullptr) {
        static_assert(preset::project_shared[0].parameter == SLATE_PARAMETER_TRANSPORT_INTERNAL_TEMPO,
                      "The first shared Project field is the internal tempo");
        transport_.publish_stopped_tempo(replacement_->project_common[preset::project_shared[0].index],
                                         next_sample_);
        transport_.publish_loop_settings(
            *preset::setting(*replacement_, preset::Kind::project, SLATE_PARAMETER_TRANSPORT_LOOP_BARS,
                             preset::shared_target),
            *preset::setting(*replacement_, preset::Kind::project, SLATE_PARAMETER_TRANSPORT_START_LOOP,
                             preset::shared_target));
        clock_source_since_us_ = capture_time_us_;
        publish_project_candidate_metadata(*replacement_);
        for (uint8_t timbre = 0; timbre < timbre_count; ++timbre) {
            for (const auto& field : preset::performance_timbre) {
                if (field.parameter == SLATE_PARAMETER_ACID_ROOT ||
                    field.parameter == SLATE_PARAMETER_ACID_PLAYING_SLOT ||
                    field.parameter == SLATE_PARAMETER_OUTPUT_TIMBRE_MUTE) continue;
                const auto value = replacement_->project_part[timbre][field.index];
                if (!write_pitch_setting(timbre, field.parameter, value))
                    sequencer_.publish_setting(timbre, field.parameter, value);
            }
            sequencer_.publish_euclidean_steps(timbre, replacement_->euclidean_conditions[timbre],
                                               replacement_->euclidean_velocities[timbre].value);
            sequencer_.publish_phrase(timbre, replacement_->phrases[timbre]);
        }
    }
    if (status == CoreStatus::applied) *replacement_revision_ = musical_revision(kernel, controls);
    replacement_revision_ = nullptr;
    replacement_ = nullptr;
    replacement_status_ = status == CoreStatus::applied ? ReplacementStatus::adopted : ReplacementStatus::fault;
    for (uint8_t timbre = 0; timbre < timbre_count; ++timbre)
        if ((mask & timbre_bit(timbre)) != 0) {
            input_owner_.fence_input(timbre, capture_time_us_);
            sequencer_.retime(timbre, transport_, next_sample_);
            if (edits != nullptr) edits->fence_channel(receive_channel(timbre));
        }
#if defined(SLATE_TIMING)
    if (status == CoreStatus::applied) timing_block_flags(profile_control_publication);
#endif
    return 0;
}

uint8_t slate::BlockHandoff::advance_engine_bindings(SynthesisKernel& kernel,
                                                     ControlPublication& controls,
                                                     MidiEditDispatcher* edits) {
    const auto replacements = kernel.replacement_mask();
    uint8_t fading = replacement_status_ == ReplacementStatus::ready ||
                     replacement_status_ == ReplacementStatus::fading ? advance_replacements(kernel, controls, edits) : 0;
    for (uint8_t timbre = 0; timbre < timbre_count; ++timbre) {
        if ((replacements & timbre_bit(timbre)) != 0) continue;
        if (!kernel.binding_transition_pending(timbre)) continue;
        if (!kernel.binding_transition_active(timbre)) {
            if (kernel.begin_binding_transition(timbre, true, controls) != CoreStatus::applied)
                continue;
            fence_binding_input(timbre);
        }
        const auto status = kernel.finish_binding_transition(timbre, controls);
        if (status == CoreStatus::binding_transition_active) fading |= timbre_bit(timbre);
        else if (status == CoreStatus::applied) {
#if defined(SLATE_TIMING)
            timing_block_flags(profile_control_publication);
#endif
            input_owner_.fence_input(timbre, capture_time_us_);
            sequencer_.fence(timbre, transport_, next_sample_);
            if (edits != nullptr) edits->fence_channel(receive_channel(timbre));
        }
    }
    return fading;
}

bool slate::BlockHandoff::set_linear_setting(uint8_t timbre, uint32_t parameter, slate_parameter_value value) {
    return set_linear_setting_at(timbre, parameter, value, next_sample_);
}

bool slate::BlockHandoff::set_linear_setting_at(uint8_t timbre, uint32_t parameter, slate_parameter_value value,
                                                 uint64_t sample) {
    if (edits_blocked()) return false;
    if (timbre >= timbre_count) return false;
    if (parameter == SLATE_PARAMETER_ACID_PLAYING_SLOT) return false;
    if (parameter == SLATE_PARAMETER_OUTPUT_TIMBRE_MUTE) {
        if (!slate_parameter_validate(parameter, value)) return false;
        const bool muted = value.discrete != 0;
        if (timbre_muted_[timbre] == muted) return true;
        if (mute_revision_[timbre] == UINT64_MAX) return false;
        timbre_muted_[timbre] = muted;
        ++mute_revision_[timbre];
        return true;
    }
    if (parameter == SLATE_PARAMETER_ACID_ROOT) {
        if (!slate_parameter_validate(parameter, value)) return false;
        return sequencer_.set_acid_authored_root(timbre, static_cast<uint8_t>(value.discrete));
    }
    if (pitch_parameter(parameter)) return write_pitch_setting(timbre, parameter, value);
    slate_parameter_value before{};
    if (!sequencer_.read_setting(timbre, parameter, before) || !sequencer_.write_setting(timbre, parameter, value))
        return false;
    if (before.discrete == value.discrete) return true;
    switch (parameter) {
    case SLATE_PARAMETER_LINEAR_MODE:
        clear_timbre_input(timbre);
        sequencer_.fence(timbre, transport_, sample);
        break;
    case SLATE_PARAMETER_SEQUENCER_TRIGGER:
        pending_cleanup_mask_ |= timbre_bit(timbre);
        sequencer_.fence(timbre, transport_, sample);
        break;
    case SLATE_PARAMETER_LINEAR_DIVISION:
        sequencer_.retime(timbre, transport_, sample);
        break;
    case SLATE_PARAMETER_LINEAR_LATCH:
        if (sequencer_.enabled(timbre) && sequencer_.capture_owner() != timbre)
            sequencer_.observe_root(timbre, input_owner_.selected_note(timbre));
        break;
    default: break;
    }
    return true;
}

bool slate::BlockHandoff::write_pitch_setting(uint8_t timbre, uint32_t parameter, slate_parameter_value value) {
    if (!pitch_parameter(parameter) || !slate_parameter_validate(parameter, value)) return false;
    auto shape = pitch_.shape(timbre);
    switch (parameter) {
    case SLATE_PARAMETER_PITCH_TRANSPOSE_OCTAVE: shape.transpose_octaves = static_cast<int8_t>(value.discrete); break;
    case SLATE_PARAMETER_PITCH_TRANSPOSE_SEMITONE: shape.transpose_semitones = static_cast<int8_t>(value.discrete); break;
    case SLATE_PARAMETER_PITCH_SCALE_ROOT: shape.scale_root = static_cast<uint8_t>(value.discrete); break;
    default: shape.scale = static_cast<uint8_t>(value.discrete); break;
    }
    return pitch_.set_shape(timbre, shape);
}

uint8_t slate::BlockHandoff::apply_performance_edit(const MidiPerformanceEdit& edit, const SynthesisKernel& kernel,
                                                    uint64_t sample) {
    if (project_adoption_.active()) return 0;
    const auto& descriptor = slate_parameters[edit.parameter];
    const bool global = descriptor.midi_scope == SLATE_PARAMETER_MIDI_SCOPE_GLOBAL;
    uint8_t completed = 0;
    for (uint8_t timbre = 0; timbre < direct_midi_timbre_count; ++timbre) {
        const auto& target = edit.targets[timbre];
        if ((edit.target_mask & timbre_bit(timbre)) == 0) {
            if (global && receive_channel(timbre) == edit.source.channel) return 0;
            continue;
        }
        if (kernel.binding_transition_active(timbre) ||
            !capture_matches_binding(timbre, edit.source.capture_us) ||
            target.route_generation != receive_route_generation(timbre) ||
            target.binding_generation != kernel.bound_generation(timbre)) {
            if (global) return 0;
            continue;
        }
        if (global) continue;
        bool accepted = false;
        const auto domain = descriptor.nrpn_index_domain;
        if (domain == SLATE_PARAMETER_NRPN_INDEX_DOMAIN_LINEAR_CELL)
            accepted = edit_linear_step_field(timbre, edit.index, target.phrase_identity,
                                              edit.parameter, edit.value);
        else if (domain == SLATE_PARAMETER_NRPN_INDEX_DOMAIN_EUCLIDEAN_CELL)
            accepted = edit.index < euclidean_step_capacity &&
                       edit_euclidean_step(timbre, static_cast<uint8_t>(edit.index), edit.parameter, edit.value);
        else if (domain == SLATE_PARAMETER_NRPN_INDEX_DOMAIN_ACID_SLOT ||
                 domain == SLATE_PARAMETER_NRPN_INDEX_DOMAIN_ACID_PITCH_CELL ||
                 domain == SLATE_PARAMETER_NRPN_INDEX_DOMAIN_ACID_TIME_CELL) {
            const auto stride = descriptor.nrpn_index_slot_stride;
            const auto slot = stride == 0 ? acid_working_pattern_slot_count : edit.index / stride;
            PatternRevision current{};
            if (stride != 0 && slot == target.acid_slot.slot && target.acid_slot.valid &&
                acid_slot_revision(timbre, target.acid_slot.slot, current) &&
                current.incarnation == target.acid_slot.incarnation)
                accepted = edit_acid_pattern_field(timbre, current,
                    static_cast<uint8_t>(edit.index % stride), edit.parameter, edit.value);
        } else if (domain == SLATE_PARAMETER_NRPN_INDEX_DOMAIN_NONE && descriptor.nrpn_span == 1u)
            accepted = set_linear_setting_at(timbre, edit.parameter, edit.value, sample);
        if (accepted) ++completed;
    }
    return global ? static_cast<uint8_t>(transport_.write_setting(edit.parameter, edit.value, sample)) : completed;
}

bool slate::BlockHandoff::capture_action(uint8_t timbre, CaptureAction action) {
    if (timbre >= timbre_count || project_adoption_.active() ||
        (replacement_fading_mask_ & timbre_bit(timbre)) != 0) return false;
    const auto before = sequencer_.capture_owner();
    if (!sequencer_.capture_action(timbre, action, transport_.running())) return false;
    if (before != sequencer_.capture_owner()) clear_timbre_input(timbre);
    return true;
}

void slate::BlockHandoff::apply_transport_command(TransportCommand command, uint64_t sample, uint16_t song_position) {
    const bool was_running = transport_.running();
    if (command == TransportCommand::start || (command == TransportCommand::resume && !transport_.running())) {
        const auto capture = sequencer_.capture_owner();
        if (capture != SequencerRuntime::no_capture_owner) {
            sequencer_.end_capture();
            clear_timbre_input(capture);
        }
        if (command == TransportCommand::start) {
            sequencer_.start();
            sequencer_.set_row_loops(transport_.first_loop());
        }
    }
    transport_.command(command, sample, song_position);
    if (command == TransportCommand::song_position && transport_.running())
        sequencer_.reconcile_clock(transport_, sample);
    generated_->transport(command, was_running, transport_, sample, song_position);
}

uint8_t slate::BlockHandoff::performance_cleanup_mask() const {
    uint8_t mask = pending_cleanup_mask_;
    if (performance_generation_ != transport_.generation()) {
        for (uint8_t timbre = 0; timbre < direct_midi_timbre_count; ++timbre)
            if (physical_notes_[timbre].valid && physical_notes_[timbre].generated) mask |= timbre_bit(timbre);
    }
    return mask;
}

void slate::BlockHandoff::reconcile_performance(SynthesisKernel& kernel, uint16_t frame_offset, uint16_t frames) {
    const bool fenced = performance_generation_ != transport_.generation();
    if (!fenced && pending_cleanup_mask_ == 0) return;
    const auto mask = performance_cleanup_mask();
    for (uint8_t timbre = 0; timbre < direct_midi_timbre_count; ++timbre) {
        if ((mask & timbre_bit(timbre)) != 0) release_physical(kernel, timbre, frame_offset, frames);
        if (fenced) {
            sequencer_.fence(timbre, transport_, next_sample_ + frame_offset);
        }
    }
    pending_cleanup_mask_ = 0;
    performance_generation_ = transport_.generation();
}

bool slate::BlockHandoff::selected_clock_port(uint8_t port) const {
    return (port == SLATE_MIDI_DIN && transport_.source() == ClockSource::din) ||
           (port == SLATE_MIDI_USB && transport_.source() == ClockSource::usb);
}

bool slate::BlockHandoff::startup_midi_action(const slate_midi_event& event) const {
    if (event.kind == SLATE_MIDI_START || event.kind == SLATE_MIDI_CONTINUE)
        return selected_clock_port(event.port) && extend_capture_time(event.capture_us) >= clock_source_since_us_;
    if (event.kind != SLATE_MIDI_NOTE_ON) return false;
    for (uint8_t timbre = 0; timbre < timbre_count; ++timbre)
        if (event.channel == receive_channel(timbre) && capture_matches_binding(timbre, event.capture_us)) return true;
    return false;
}

void slate::BlockHandoff::retire_midi_groups(uint8_t port, uint16_t disabled) {
    using Group = preset::MidiGroup;
    if (selected_clock_port(port)) {
        if ((disabled & midi_group_bit(Group::transport)) != 0 && transport_.running())
            apply_transport_command(TransportCommand::stop, next_sample_);
        if ((disabled & midi_group_bit(Group::clock)) != 0) transport_.retire_clock(next_sample_);
    }
    const auto retired = input_owner_.retire_groups(port, disabled);
    for (uint8_t timbre = 0; timbre < timbre_count; ++timbre) {
        const auto& transition = retired.timbres[timbre];
        if ((disabled & midi_group_bit(Group::notes)) != 0) {
            sequencer_.retire_root(timbre, port, transition.selection);
            sequencer_.retire_note_root(timbre, port);
            sequencer_.retire_acid_root(timbre, port, input_owner_.selected_physical_note(timbre));
        }
        if (transition.selection_changed && plays_input(timbre)) pending_.defer_transition(timbre, transition);
    }
}

void slate::BlockHandoff::accept_transport_event(const slate_midi_event& event,
                                                 uint32_t block_start_us, uint16_t frame_offset) {
    if (performance_fading() || !selected_clock_port(event.port) ||
        extend_capture_time(event.capture_us) < clock_source_since_us_)
        return;

    // Only complete messages in the normalized block window can affect an unrendered sample.
    const uint64_t eligible_sample = next_sample_ + frame_offset;
    switch (event.kind) {
    case SLATE_MIDI_CLOCK: {
        uint64_t capture_sample = eligible_sample;
        const int32_t age_us = static_cast<int32_t>(block_start_us - event.capture_us);
        if (age_us > 0) {
            const auto age_cycles = uint64_t{static_cast<uint32_t>(age_us)} * core_cycles_per_microsecond;
            const auto age_samples = divide_u64_constant<SLATE_AUDIO_FRAME_CYCLES>(age_cycles).whole;
            capture_sample = age_samples < next_sample_ ? next_sample_ - age_samples : 0;
        }
        if (transport_.observe_clock({event.capture_us, capture_sample, eligible_sample})) {
            if (performance_generation_ == transport_.generation())
                sequencer_.reconcile_clock(transport_, eligible_sample);
        }
        break;
    }
    case SLATE_MIDI_START: apply_transport_command(TransportCommand::start, eligible_sample); break;
    case SLATE_MIDI_STOP: apply_transport_command(TransportCommand::stop, eligible_sample); break;
    case SLATE_MIDI_CONTINUE: apply_transport_command(TransportCommand::resume, eligible_sample); break;
    case SLATE_MIDI_SONG_POSITION:
        apply_transport_command(TransportCommand::song_position, eligible_sample, event.payload);
        break;
    default: break;
    }
}

bool slate::BlockHandoff::set_receive_channel(uint8_t timbre_id, uint8_t channel) {
    DirectInputTransition transition{};
    if (!input_owner_.set_receive_channel(timbre_id, channel, transition)) return false;
    if (transition.receive_channel_changed) {
        sequencer_.clear_root(timbre_id);
        sequencer_.clear_acid_root(timbre_id);
    }
    if (transition.selection_changed || transition.receive_channel_changed)
        pending_.defer_transition(timbre_id, transition);
    return true;
}

void slate::BlockHandoff::forget_retired(const CoreResult& result) {
    const auto& retired = result.retired_handle;
    if (retired.slot_incarnation == 0 || retired.timbre_id >= direct_midi_timbre_count) return;
    auto& owner = physical_notes_[retired.timbre_id];
    if (owner.valid && same_handle(owner.handle, retired)) owner.valid = false;
}

void slate::BlockHandoff::refresh_physical_handles(const SynthesisKernel& kernel) {
    for (uint8_t timbre = 0; timbre < direct_midi_timbre_count; ++timbre) {
        auto& physical = physical_notes_[timbre];
        if (!physical.valid) continue;
        const PhysicalVoiceHandle primary = kernel.primary_handle(timbre);
        if (physical.generated) {
            if (!same_handle(primary, physical.handle)) {
                physical.valid = false;
                (void)sequencer_.take_release(timbre);
            }
            continue;
        }
        if (!input_owner_.selected_source_matches(timbre, physical.source_port,
                                                 physical.source_raw_key)) {
            physical.valid = false;
            continue;
        }
        if (primary.slot_incarnation == 0 ||
            primary.engine_id != physical.handle.engine_id ||
            primary.engine_generation != physical.handle.engine_generation) {
            physical.valid = false;
            continue;
        }
        physical.handle.slot_incarnation = primary.slot_incarnation;
    }
}

void slate::BlockHandoff::release_physical(SynthesisKernel& kernel, uint8_t timbre_id,
                                            uint16_t frame_offset, uint16_t frames) {
    const auto& physical = physical_notes_[timbre_id];
    if (physical.valid) release_captured(kernel, timbre_id, physical.handle, frame_offset, frames);
}

void slate::BlockHandoff::release_captured(SynthesisKernel& kernel, uint8_t timbre_id,
                                          PhysicalVoiceHandle handle, uint16_t frame_offset, uint16_t frames) {
    auto& physical = physical_notes_[timbre_id];
    if (!physical.valid || !same_handle(physical.handle, handle) || frame_offset >= frames) return;
#if defined(SLATE_TIMING)
    ProfileProbe probe(SLATE_TIMING_NOTE_ACTION);
#endif
    EngineNoteAction note_off{};
    note_off.engine_generation = handle.engine_generation;
    note_off.kind = EngineActionKind::note_off;
    note_off.step_kind = StepKind::none;
    const TimedEngineNoteAction timed{note_off, frame_offset, static_cast<uint32_t>(next_sample_),
                                     transport_.modulation_point(next_sample_ + frame_offset)};
#if defined(SLATE_BLOCK_HANDOFF_TESTING)
    test_last_release_handle_ = handle;
    test_last_release_frame_offset_ = frame_offset;
#endif
    const CoreResult result = [&] {
#if defined(SLATE_TIMING)
        ProfileProbe release_probe(SLATE_TIMING_NOTE_RELEASE);
#endif
        return kernel.apply_to_handle(timbre_id, handle, timed, frames);
    }();
    forget_retired(result);
    physical.valid = false;
    generated_->settle(timbre_id, false, next_sample_ + frame_offset);
}

void slate::BlockHandoff::apply_transition(SynthesisKernel& kernel,
                                          uint8_t timbre_id,
                                          const DirectInputTransition& transition,
                                          uint16_t frame_offset, uint16_t frames) {
    if (timbre_id >= direct_midi_timbre_count || frames == 0 || frame_offset >= frames) return;
    if (!plays_input(timbre_id)) return;
    if (!transition.selection_changed && !transition.retrigger &&
        !transition.receive_channel_changed) return;
    auto& physical = physical_notes_[timbre_id];
    const DirectInputSelection& selected = transition.selection;
    if (!transition.selection_changed && !transition.retrigger && !physical.valid) return;

    if (!transition.retrigger && selected.valid && physical.valid &&
        physical.source_port == selected.port &&
        physical.source_raw_key == selected.raw_key) return;

#if defined(SLATE_TIMING)
    timing_block_flags(profile_note_transition |
        (transition.retrigger ? static_cast<uint32_t>(profile_retrigger) : 0));
#endif

    if (!selected.valid) {
        release_physical(kernel, timbre_id, frame_offset, frames);
        return;
    }
    ResolvedPitch pitch{};
    if (!pitch_.resolve(timbre_id, selected.raw_key, pitch)) return;
    admit_note(kernel, timbre_id, pitch, selected.velocity, frame_offset, frames, &selected);
}

void slate::BlockHandoff::admit_note(SynthesisKernel& kernel, uint8_t timbre_id, ResolvedPitch pitch,
                                    uint8_t velocity, uint16_t frame_offset, uint16_t frames,
                                    const DirectInputSelection* source) {
#if defined(SLATE_TIMING)
    ProfileProbe probe(SLATE_TIMING_NOTE_ACTION);
#endif

    EngineNoteAction note_on{};
    note_on.engine_generation = kernel.bound_generation(timbre_id);
    note_on.kind = EngineActionKind::note_on;
    note_on.step_kind = StepKind::none;
    note_on.pitch = pitch;
    note_on.velocity = velocity;
    const auto& prior = physical_notes_[timbre_id];
    if (source == nullptr) note_on.flags = force_retrigger;
    else if (prior.valid && !prior.generated) note_on.flags = gate_continuous;
    if (note_on.velocity.accents()) note_on.flags |= accent;
    const TimedEngineNoteAction timed{note_on, frame_offset, static_cast<uint32_t>(next_sample_),
                                     transport_.modulation_point(next_sample_ + frame_offset)};
#if defined(SLATE_BLOCK_HANDOFF_TESTING)
    ++test_note_admission_count_;
    test_last_admission_pitch_ = timed.action.pitch;
    test_last_admission_velocity_ = velocity;
    test_last_admission_flags_ = timed.action.flags;
    test_last_admission_frame_offset_ = frame_offset;
    test_rendered_frames_before_last_admission_ = test_rendered_frames_;
#endif
    const CoreResult result = [&] {
#if defined(SLATE_TIMING)
        ProfileProbe admission_probe(SLATE_TIMING_NOTE_ADMISSION);
#endif
        return kernel.admit_note(timbre_id, timed, frames);
    }();
    forget_retired(result);
    if (result.status != CoreStatus::applied) {
        input_owner_.record_admission_rejection(timbre_id);
        return;
    }
    auto& physical = physical_notes_[timbre_id];
    physical = {result.handle, source == nullptr ? uint8_t{} : source->port,
                source == nullptr ? uint8_t{} : source->raw_key, true, source == nullptr};
    if (source == nullptr) generated_->play(timbre_id, pitch.key, velocity, next_sample_ + frame_offset);
    else generated_->settle(timbre_id, false, next_sample_ + frame_offset);
}

bool slate::BlockHandoff::resolve_linear_pitch(uint8_t timbre, int32_t semitone_offset, ResolvedPitch& pitch) const {
    if (timbre >= direct_midi_timbre_count) return false;
    uint8_t root = 0;
    if (!sequencer_.note_session_root(timbre, root))
        root = sequencer_.playback_root(timbre, input_owner_.selected_note(timbre));
    return pitch_.resolve(timbre, static_cast<int32_t>(root) + semitone_offset, pitch);
}

void slate::BlockHandoff::apply_linear_step(SynthesisKernel& kernel, uint8_t timbre, LinearStep step,
                                             uint16_t offset, uint16_t frames) {
    (void)sequencer_.take_release(timbre);
    if (step.kind == LinearStepKind::rest) {
        release_physical(kernel, timbre, offset, frames);
    } else if (step.kind == LinearStepKind::note) {
        ResolvedPitch pitch{};
        if (resolve_linear_pitch(timbre, step.offset, pitch)) {
#if defined(SLATE_TIMING)
            timing_block_flags(profile_note_transition | profile_retrigger);
#endif
            admit_note(kernel, timbre, pitch, step.velocity, offset, frames, nullptr);
        } else {
            release_physical(kernel, timbre, offset, frames);
        }
    }
    const auto& physical = physical_notes_[timbre];
    if (physical.valid && physical.generated) sequencer_.schedule_release(timbre, physical.handle);
}

slate::BlockHandoff::StepOutcome slate::BlockHandoff::apply_step_action(
    SynthesisKernel& kernel, uint8_t timbre, const EngineNoteAction& action, uint16_t frame_offset,
    uint16_t frames, bool launched) {
    if (timbre >= timbre_count || frame_offset >= frames) return StepOutcome::ignored;
    auto& physical = physical_notes_[timbre];
    (void)sequencer_.take_release(timbre);
    if (launched) release_physical(kernel, timbre, frame_offset, frames);
    const auto kind = action.step_kind;
    if (kind == StepKind::note) {
        const bool connected = (action.flags & gate_continuous) != 0;
        if (!connected) release_physical(kernel, timbre, frame_offset, frames);
#if defined(SLATE_TIMING)
        timing_block_flags(profile_note_transition |
            (connected ? 0u : static_cast<uint32_t>(profile_retrigger)));
        ProfileProbe probe(SLATE_TIMING_NOTE_ACTION);
#endif
        const TimedEngineNoteAction timed{action, frame_offset, static_cast<uint32_t>(next_sample_),
                                         transport_.modulation_point(next_sample_ + frame_offset)};
#if defined(SLATE_BLOCK_HANDOFF_TESTING)
        ++test_note_admission_count_;
        test_last_admission_pitch_ = action.pitch;
        test_last_admission_velocity_ = action.velocity.raw();
        test_last_admission_flags_ = action.flags;
        test_last_admission_frame_offset_ = frame_offset;
        test_rendered_frames_before_last_admission_ = test_rendered_frames_;
#endif
        const CoreResult result = kernel.admit_note(timbre, timed, frames);
        forget_retired(result);
        if (result.status != CoreStatus::applied) {
            input_owner_.record_admission_rejection(timbre);
            return StepOutcome::rejected;
        }
        physical = {result.handle, 0, 0, true, true};
        generated_->play(timbre, action.pitch.key, action.velocity.raw(), next_sample_ + frame_offset);
    } else if (kind == StepKind::rest ||
               (kind == StepKind::tie && (action.flags & gate_continuous) != 0)) {
        if (!physical.valid || !physical.generated) {
            if (kind == StepKind::rest) physical.valid = false;
            return StepOutcome::ignored;
        }
        const TimedEngineNoteAction timed{action, frame_offset, static_cast<uint32_t>(next_sample_),
                                         transport_.modulation_point(next_sample_ + frame_offset)};
#if defined(SLATE_TIMING)
        ProfileProbe probe(SLATE_TIMING_NOTE_ACTION);
#endif
        const CoreResult result = kernel.apply_to_handle(timbre, physical.handle, timed, frames);
        forget_retired(result);
        if (result.status != CoreStatus::applied) {
            physical.valid = false;
            return StepOutcome::rejected;
        }
        if (kind == StepKind::rest) physical.valid = false;
    }
    return StepOutcome::applied;
}

void slate::BlockHandoff::apply_acid_event(SynthesisKernel& kernel, uint8_t timbre,
                                            const AcidInterpretedEvent& event, uint16_t frame_offset,
                                            uint16_t frames, bool launched) {
    const auto outcome = apply_step_action(kernel, timbre, event.action, frame_offset, frames, launched);
    if (outcome == StepOutcome::rejected) {
        sequencer_.release_acid_articulation(timbre);
        return;
    }
    if (outcome != StepOutcome::applied || !event.release_at_deadline) return;
    const auto& physical = physical_notes_[timbre];
    if (physical.valid && physical.generated)
        sequencer_.schedule_acid_release(timbre, physical.handle, event.gate_deadline);
}

void slate::BlockHandoff::release_pattern_owner(SynthesisKernel& kernel, uint8_t timbre,
                                                uint16_t frame_offset, uint16_t frames) {
    release_captured(kernel, timbre, sequencer_.take_release(timbre), frame_offset, frames);
    release_physical(kernel, timbre, frame_offset, frames);
    sequencer_.release_acid_articulation(timbre);
}

void slate::BlockHandoff::apply_sequencer_due(SynthesisKernel& kernel, uint8_t timbre,
                                              SequencerDue due, uint16_t frames) {
    const auto offset = static_cast<uint16_t>(due.sample - next_sample_);
    const auto release_due = [&] {
        release_captured(kernel, timbre, sequencer_.take_release(timbre), offset, frames);
        if (sequencer_.acid_mode(timbre)) sequencer_.release_acid_articulation(timbre);
    };
    if (due.kind == SequencerDueKind::release) {
        release_due();
        return;
    }
    if (due.kind == SequencerDueKind::launch) {
        sequencer_.apply_launch(timbre, transport_, due.sample);
        release_pattern_owner(kernel, timbre, offset, frames);
        // A re-anchored step or source landing on the launch sample is dispatched here;
        // render_due_before resumes after it.
        SequencerDue follow{};
        if (sequencer_.due(timbre, transport_, transport_.window(due.sample, due.sample + 1), follow) &&
            follow.sample == due.sample && follow.kind != SequencerDueKind::launch &&
            follow.kind != SequencerDueKind::release) {
            follow.release_due = false;
            apply_sequencer_due(kernel, timbre, follow, frames);
        }
        return;
    }
    if (due.kind == SequencerDueKind::clock_step) {
        bool pattern_launch = false;
        const auto step = sequencer_.take_step(timbre, transport_, &pattern_launch);
        if (pattern_launch) release_pattern_owner(kernel, timbre, offset, frames);
        else if (due.release_due && step.kind == LinearStepKind::tie)
            release_due();
        apply_linear_step(kernel, timbre, step, offset, frames);
        return;
    }
    if (due.kind == SequencerDueKind::acid_clock_step) {
        if (due.release_due) release_due();
        AcidInterpretedEvent event{};
        bool launched = false;
        const auto physical = input_owner_.selected_physical_note(timbre);
        const auto root = sequencer_.acid_playback_root(timbre, physical);
        if (sequencer_.take_acid_event(timbre, transport_, transport_.position(due.sample),
                                       pitch_, root, kernel.bound_generation(timbre),
                                       event, launched))
            apply_acid_event(kernel, timbre, event, offset, frames, launched);
        return;
    }
    LinearStep step{};
    EuclideanPulse pulse{};
    bool pattern_launch = false;
    const auto action = sequencer_.take_euclidean_step(timbre, transport_, step, pulse, &pattern_launch);
    if (pattern_launch) release_pattern_owner(kernel, timbre, offset, frames);
    if (action == EuclideanAction::acid) {
        if (due.release_due && !pattern_launch) release_due();
        AcidInterpretedEvent event{};
        bool launched = false;
        const auto physical = input_owner_.selected_physical_note(timbre);
        const auto root = sequencer_.acid_playback_root(timbre, physical);
        if (sequencer_.take_euclidean_acid_event(timbre, pulse, pitch_, root,
                                                 kernel.bound_generation(timbre), event, launched))
            apply_acid_event(kernel, timbre, event, offset, frames, launched);
    } else if (action != EuclideanAction::none) {
        if (!pattern_launch && due.release_due && step.kind == LinearStepKind::tie)
            release_due();
        apply_linear_step(kernel, timbre, step, offset, frames);
    } else if (!pattern_launch && due.release_due) {
        release_due();
    }
}

void slate::BlockHandoff::reconcile_recovery(MidiService& midi,
                                             const MidiInputBoundary& boundary,
                                             SynthesisKernel& kernel, uint16_t frames,
                                             bool controls_prepared,
                                             uint16_t frame_offset) {
    if (!midi.recovery_pending()) return;
    for (uint8_t port = 0; port < SLATE_MIDI_PORT_COUNT; ++port) {
        uint32_t generation = 0;
        const auto source = static_cast<slate_midi_port>(port);
        if (!pending_midi_recovery(midi, boundary, source, generation)) continue;
        if (pending_.matches_generation(port, generation))
            continue;
        if (selected_clock_port(port)) transport_.retire_clock(next_sample_ + frame_offset);
#if defined(SLATE_TIMING)
        timing_block_flags(profile_recovery);
#endif
        const DirectInputEventResult recovery = input_owner_.recover_port(port);
        bool defer_generation = false;
        for (uint8_t timbre = 0; timbre < direct_midi_timbre_count; ++timbre) {
            const DirectInputTransition& transition = recovery.timbres[timbre];
            sequencer_.retire_root(timbre, port, transition.selection);
            sequencer_.retire_note_root(timbre, port);
            sequencer_.retire_acid_root(timbre, port, input_owner_.selected_physical_note(timbre));
            if (!plays_input(timbre)) continue;
            if (!controls_prepared && transition.selection_changed && transition.selection.valid) {
                auto& physical = physical_notes_[timbre];
                if (physical.valid &&
                    (physical.source_port != transition.selection.port ||
                     physical.source_raw_key != transition.selection.raw_key)) {
                    release_physical(kernel, timbre, 0, frames);
#if defined(SLATE_BLOCK_HANDOFF_TESTING)
                    observe_test_phase(BlockHandoffTestPhase::recovery_release);
#endif
                }
                pending_.defer_transition(timbre, transition);
                defer_generation = true;
            } else {
                apply_transition(kernel, timbre, transition, frame_offset, frames);
                if (transition.selection_changed)
                    pending_.discard_transition(timbre);
            }
        }
        if (!controls_prepared && defer_generation) {
            pending_.defer_generation(port, generation);
        } else {
            (void)acknowledge_midi_recovery(midi, boundary, source, generation);
        }
    }
}

void slate::BlockHandoff::finish_deferred_recovery(MidiService& midi,
                                                    const MidiInputBoundary& boundary,
                                                    SynthesisKernel& kernel, uint16_t frames) {
    if (!midi.recovery_pending() && pending_.empty()) return;
    reconcile_recovery(midi, boundary, kernel, frames, true);
    for (uint8_t timbre = 0; timbre < direct_midi_timbre_count; ++timbre) {
        DirectInputTransition transition;
        if (!pending_.take_transition(timbre, transition)) continue;
        if (transition.selection.valid) {
#if defined(SLATE_BLOCK_HANDOFF_TESTING)
            observe_test_phase(BlockHandoffTestPhase::fallback_admission);
#endif
        }
        apply_transition(kernel, timbre, transition, 0, frames);
    }
    for (uint8_t port = 0; port < SLATE_MIDI_PORT_COUNT; ++port) {
        uint32_t generation = 0;
        if (!pending_.take_generation(port, generation)) continue;
        (void)acknowledge_midi_recovery(midi, boundary,
                                        static_cast<slate_midi_port>(port), generation);
    }
}

void slate::BlockHandoff::apply_pending_input_releases(SynthesisKernel& kernel,
                                                        uint16_t frames) {
    for (uint8_t timbre = 0; timbre < direct_midi_timbre_count; ++timbre) {
        DirectInputTransition transition{};
        if (!pending_.take_transition(timbre, transition)) continue;
        if (transition.selection.valid) {
            pending_.defer_transition(timbre, transition);
            continue;
        }
        apply_transition(kernel, timbre, transition, 0, frames);
    }
}

void slate::BlockHandoff::collect_events(MidiService& midi,
                                         const MidiInputBoundary& boundary,
                                         const MidiBlockWindow& window, MidiEditDispatcher* edits) {
    events_.clear();
    if (edits != nullptr && edits->has_performance_edits()) edits->retire_performance_edits(boundary);
    const bool has_edits = edits != nullptr && edits->has_performance_edits();
    uint8_t next_edit = has_edits ? edits->next_performance_edit(window) : midi_performance_edit_capacity;
    if (next_edit == midi_performance_edit_capacity && !midi.has_queued_events()) return;
    for (;;) {
        const auto* edit = next_edit == midi_performance_edit_capacity ? nullptr : &edits->performance_edit(next_edit);
        const bool musical_full = events_.musical_count() == maximum_block_due_event_records;
        if (musical_full && edit == nullptr) break;
        slate_midi_event event;
        if (take_midi_block_event(midi, boundary, window, edit == nullptr ? nullptr : &edit->source,
                                  musical_full ? nullptr : &event)) {
            if (musical_full) break;
            events_.insert_musical(event, window.offset(event.capture_us));
        } else {
            if (edit == nullptr) break;
            events_.insert_edit(*edit, window.offset(edit->source.capture_us));
            edits->remove_performance_edit(next_edit);
            next_edit = edits->next_performance_edit(window);
        }
    }
}

bool slate::BlockHandoff::may_admit_notes(const MidiService& midi) const {
    if (midi.has_queued_events()) return true;
    if (!transport_.running()) return false;
    SequencerDue due;
    const auto window = transport_.window(next_sample_, next_sample_ + SLATE_AUDIO_BLOCK_FRAMES);
    for (uint8_t timbre = 0; timbre < direct_midi_timbre_count; ++timbre)
        if (sequencer_.due(timbre, transport_, window, due)) return true;
    return false;
}

void slate::BlockHandoff::render(MidiService& midi, SynthesisKernel& kernel,
                                 ControlPublication& controls, slate_audio_frame* output,
                                 uint16_t frames, uint32_t block_start_us, MidiEditDispatcher* edits,
                                 bool* buffer_silent) {
    if (output == nullptr || frames != SLATE_AUDIO_BLOCK_FRAMES) return;
    prepare_output_mode();
    MidiInputBoundary input_boundary{};
    observe_capture_time(block_start_us);
    generated_->begin_block(next_sample_, block_start_us);
    (void)begin_midi_input_boundary(midi, input_boundary);
#if defined(SLATE_TIMING)
    const uint32_t block_prepare_start = slate_platform_cycles_now();
#endif
#if defined(SLATE_BLOCK_HANDOFF_TESTING)
    test_rendered_frames_ = 0;
#endif

    bool sequence_fence_active = false;
    const uint8_t fading = prepare_render(midi, input_boundary, kernel, controls, frames, edits, sequence_fence_active);
#if defined(SLATE_TIMING)
    timing_phase_record(SLATE_TIMING_BLOCK_PREPARE, block_prepare_start,
                        slate_platform_cycles_now());
    const uint32_t event_collection_start = slate_platform_cycles_now();
#endif
    collect_events(midi, input_boundary, {block_start_us, audio_block_duration_us(frames)}, edits);
#if defined(SLATE_TIMING)
    timing_phase_record(SLATE_TIMING_EVENT_COLLECTION, event_collection_start,
                        slate_platform_cycles_now());
    timing_block_events(events_.musical_count());
    uint8_t timed_event_index = 0;
    const uint32_t event_render_start = slate_platform_cycles_now();
#endif
#if defined(SLATE_BLOCK_HANDOFF_TESTING)
    observe_test_phase(BlockHandoffTestPhase::events_collected);
#endif
    reconcile_recovery(midi, input_boundary, kernel, frames, true);
    for (uint8_t timbre = 0; timbre < direct_midi_timbre_count; ++timbre) {
        const auto* layout = generated_parameter_layout_for_engine(kernel.bound_engine(timbre));
        input_owner_.set_engine_mask(timbre, layout == nullptr ? 0 : layout->engine_mask);
    }
    const ModulationClockWindow clock_window{&transport_, next_sample_, [](const void* transport, uint64_t sample) {
        return static_cast<const SharedTransport*>(transport)->modulation_point(sample);
    }};
    RenderSpan span{kernel, &clock_window, block_start_us, frames, fading};
    bool checked_clock_loss = false;
    for (uint8_t index = 0; index < events_.size(); ++index) {
        const slate_midi_event& event = events_.event(index);
        const uint16_t event_frame_offset = events_.frame_offset(index);
        const bool note_on = event.kind == SLATE_MIDI_NOTE_ON &&
                            (event.payload >> SLATE_MIDI_DATA_BITS) != 0;
        if (!note_on || (span.pending_note_on_mask != 0 && event_frame_offset != span.pending_frame_offset))
            flush_note_ons(span);
        if (event_frame_offset != span.sequence_frame) {
            if (!checked_clock_loss) {
                check_clock_loss(span);
                checked_clock_loss = true;
            }
            render_due_before(span, event_frame_offset);
        }
        if (const auto* edit = events_.edit(index)) {
            if (!sequence_fence_active) apply_event_edit(span, midi, event, *edit, event_frame_offset);
            continue;
        }
        if (sequence_fence_active) continue;
#if defined(SLATE_TIMING)
        const uint8_t event_timbres = apply_input_event(span, event, event_frame_offset, note_on);
        const int32_t deferred_age = static_cast<int32_t>(block_start_us - event.capture_us);
        timing_block_event(timed_event_index++, event_frame_offset, event_timbres,
                           deferred_age > 0 ? static_cast<uint32_t>(deferred_age) : 0u);
#else
        (void)apply_input_event(span, event, event_frame_offset, note_on);
#endif
    }
    flush_note_ons(span);
    if (!checked_clock_loss) check_clock_loss(span);
    render_due_before(span, frames);
#if defined(SLATE_BLOCK_HANDOFF_TESTING)
    observe_test_phase(BlockHandoffTestPhase::events_applied);
#endif
    render_until(span, frames);
    const bool mixed = span.mixed;
#if defined(SLATE_GAIN_ANALYSIS)
    if (mixed) {
        test::measure_gain(test::GainStage::timbre_a, samples_[0], frames);
        test::measure_gain(test::GainStage::timbre_b, samples_[1], frames);
    }
#endif
#if defined(SLATE_TIMING)
    timing_phase_record(SLATE_TIMING_EVENT_RENDER, event_render_start,
                        slate_platform_cycles_now());
    const uint32_t output_conversion_start = slate_platform_cycles_now();
#endif
#if defined(SLATE_TIMING)
    if (tone_.remaining_blocks != 0) {
        const float left_gain = (tone_.buses & timbre_bit(0)) != 0 ? tone_.peak : output_normalized_silence;
        const float right_gain = (tone_.buses & timbre_bit(1)) != 0 ? tone_.peak : output_normalized_silence;
        for (uint16_t frame = 0; frame < frames; ++frame) {
            const float sample = output_tone_sine(tone_.phase);
            tone_.phase += tone_.phase_increment;
            samples_[0][frame] = sample * left_gain;
            samples_[1][frame] = sample * right_gain;
        }
        convert_output_samples<true>(output, true, buffer_silent);
        --tone_.remaining_blocks;
    } else
#endif
        convert_output(output, mixed, buffer_silent);
    close_generated_block(frames);
    next_sample_ += frames;
    if (transport_.running()) transport_.observe_loop(next_sample_);
#if defined(SLATE_TIMING)
    timing_phase_record(SLATE_TIMING_OUTPUT_CONVERSION, output_conversion_start,
                        slate_platform_cycles_now());
#endif
}

uint8_t slate::BlockHandoff::prepare_render(MidiService& midi, MidiInputBoundary& input_boundary,
                                            SynthesisKernel& kernel, ControlPublication& controls, uint16_t frames,
                                            MidiEditDispatcher* edits, bool& sequence_fence_active) {
    bool resume_transport = false;
    if (project_adoption_.consume_release_resume(resume_transport) && resume_transport)
        apply_transport_command(TransportCommand::resume, next_sample_);
    sequence_fence_active = project_adoption_.active();
    uint8_t fading = advance_engine_bindings(kernel, controls, edits);
    if (sequence_fence_active && project_adoption_.begin_audio_fence(transport_.running())) {
        apply_transport_command(TransportCommand::stop, next_sample_);
        for (uint8_t timbre = 0; timbre < timbre_count; ++timbre) clear_timbre_input(timbre);
    }
    if (sequence_fence_active) fading |= all_timbres_mask;
    reconcile_recovery(midi, input_boundary, kernel, frames, false);
    reconcile_performance(kernel, 0, frames);
    const auto pitch_bends = input_owner_.adopt_expression();
    kernel.reconcile_lifecycle();
    apply_pending_input_releases(kernel, frames);
    project_adoption_.mark_fenced();
#if defined(SLATE_BLOCK_HANDOFF_TESTING)
    observe_test_phase(BlockHandoffTestPhase::lifecycle_reconciled);
#endif
#if defined(SLATE_BLOCK_HANDOFF_TESTING)
    observe_test_phase(BlockHandoffTestPhase::before_controls_adopted);
#endif
    for (uint8_t timbre = 0; timbre < timbre_count; ++timbre)
        (void)kernel.set_timbre_muted(timbre, timbre_muted_[timbre]);
    kernel.prepare_block(controls, frames, pitch_bends, static_cast<uint32_t>(next_sample_),
                         transport_.modulation_point(next_sample_), input_owner_.adopted_controllers(),
                         controls.bank_only_pending() && may_admit_notes(midi));
    master_gain_.begin_block();
#if defined(SLATE_BLOCK_HANDOFF_TESTING)
    observe_test_phase(BlockHandoffTestPhase::controls_adopted);
#endif
    refresh_physical_handles(kernel);
#if defined(SLATE_BLOCK_HANDOFF_TESTING)
    observe_test_phase(BlockHandoffTestPhase::block_prepared);
#endif
    finish_deferred_recovery(midi, input_boundary, kernel, frames);
    return fading;
}

void slate::BlockHandoff::render_until(RenderSpan& span, uint16_t frame_offset) {
    if (frame_offset <= span.rendered_frames) return;
    const EngineBlockContext block{span.frames, span.rendered_frames, static_cast<uint32_t>(next_sample_),
                                   transport_.modulation_point(next_sample_ + span.rendered_frames),
                                   span.clock_window};
    const auto span_frames = static_cast<uint16_t>(frame_offset - span.rendered_frames);
    if (span.kernel.has_render_work()) {
        if (!span.mixed) {
            for (uint16_t frame = 0; frame < span.rendered_frames; ++frame) {
                samples_[0][frame] = 0;
                samples_[1][frame] = 0;
            }
        }
        span.mixed |= span.kernel.render_block(samples_[0] + span.rendered_frames, samples_[1] + span.rendered_frames,
                                     span_frames, block);
    } else {
        span.kernel.advance_idle_modulation(block, span_frames);
        if (span.mixed) {
            for (uint16_t frame = span.rendered_frames; frame < frame_offset; ++frame) {
                samples_[0][frame] = 0;
                samples_[1][frame] = 0;
            }
        }
    }
#if defined(SLATE_TIMING)
    timing_block_segment();
#endif
    span.rendered_frames = frame_offset;
#if defined(SLATE_BLOCK_HANDOFF_TESTING)
    test_rendered_frames_ = span.rendered_frames;
    test_render_block_ = block;
    test_render_block_.clock_window = nullptr;
    observe_test_phase(BlockHandoffTestPhase::render_span);
#endif
}

void slate::BlockHandoff::render_due_before(RenderSpan& span, uint16_t limit) {
    const uint64_t end = next_sample_ + limit;
    uint64_t first = next_sample_ + span.sequence_frame;
    while (transport_.running() && first < end) {
        SequencerDue due[direct_midi_timbre_count]{};
        uint64_t earliest = end;
        const auto window = transport_.window(first, end);
        for (uint8_t timbre = 0; timbre < direct_midi_timbre_count; ++timbre) {
            if ((span.fading & timbre_bit(timbre)) != 0 ||
                !sequencer_.due(timbre, transport_, window, due[timbre])) due[timbre].sample = end;
            if (due[timbre].sample < earliest) earliest = due[timbre].sample;
        }
        if (earliest == end) break;
        render_until(span, static_cast<uint16_t>(earliest - next_sample_));
        for (uint8_t timbre = 0; timbre < direct_midi_timbre_count; ++timbre)
            if (due[timbre].sample == earliest) apply_sequencer_due(span.kernel, timbre, due[timbre], span.frames);
        first = earliest + 1;
    }
    span.sequence_frame = limit;
}

void slate::BlockHandoff::sync_performance(RenderSpan& span, uint16_t frame_offset) {
    if (performance_cleanup_mask() != 0) render_until(span, frame_offset);
    reconcile_performance(span.kernel, frame_offset, span.frames);
}

void slate::BlockHandoff::check_clock_loss(RenderSpan& span) {
    transport_.check_clock_loss(span.block_start_us, next_sample_);
    sync_performance(span, 0);
}

void slate::BlockHandoff::flush_note_ons(RenderSpan& span) {
    if (span.pending_note_on_mask == 0) return;
    render_until(span, span.pending_frame_offset);
    for (uint8_t timbre = 0; timbre < direct_midi_timbre_count; ++timbre)
        if ((span.pending_note_on_mask & timbre_bit(timbre)) != 0)
            apply_transition(span.kernel, timbre, span.pending_note_ons[timbre],
                             span.pending_frame_offset, span.frames);
    span.pending_note_on_mask = 0;
}

void slate::BlockHandoff::apply_event_edit(RenderSpan& span, MidiService& midi, const slate_midi_event& event,
                                          const MidiPerformanceEdit& edit, uint16_t event_frame_offset) {
    if (!midi.allows(event) ||
        !midi_capture_generation_current(midi, static_cast<slate_midi_port>(event.port), event.generation))
        return;
    const auto completed = apply_performance_edit(edit, span.kernel, next_sample_ + event_frame_offset);
    sync_performance(span, event_frame_offset);
#if defined(SLATE_TIMING)
    if (completed != 0) {
        auto& metrics = performance_edits_[event.port];
        metrics.completed = slate_saturating_add(metrics.completed, completed);
        const int32_t age_us = static_cast<int32_t>(slate_platform_time_us() - event.capture_us);
        if (age_us > 0 && static_cast<uint32_t>(age_us) > metrics.max_accept_us)
            metrics.max_accept_us = static_cast<uint32_t>(age_us);
    }
#else
    static_cast<void>(completed);
#endif
}

uint8_t slate::BlockHandoff::apply_input_event(RenderSpan& span, const slate_midi_event& event,
                                              uint16_t event_frame_offset, bool note_on) {
    uint8_t event_timbres = 0;
    const auto capture = sequencer_.capture_owner();
    const auto accepted = [&] {
        if (event.channel != SLATE_MIDI_NO_CHANNEL) {
            const auto blocked = sequencer_.draft_length() == linear_phrase_capacity ?
                capture : SequencerRuntime::no_capture_owner;
            return input_owner_.accept(event, extend_capture_time(event.capture_us), blocked, span.fading);
        }
        accept_transport_event(event, span.block_start_us, event_frame_offset);
        sync_performance(span, event_frame_offset);
        return DirectInputEventResult{};
    }();
    const bool all_sound_off = event.kind == SLATE_MIDI_CONTROL &&
        (event.payload & SLATE_MIDI_DATA_MASK) == SLATE_MIDI_CC_ALL_SOUND_OFF;
    for (uint8_t timbre = 0; timbre < direct_midi_timbre_count; ++timbre) {
        if ((span.fading & timbre_bit(timbre)) != 0) continue;
        const auto& transition = accepted.timbres[timbre];
        if (all_sound_off && event.channel == input_owner_.receive_channel(timbre) &&
            capture_matches_binding(timbre, event.capture_us)) {
            sequencer_.retire_root(timbre, event.port, transition.selection);
            sequencer_.retire_note_root(timbre, event.port);
            sequencer_.retire_acid_root(timbre, event.port, input_owner_.selected_physical_note(timbre));
            auto& physical = physical_notes_[timbre];
            if (!physical.generated && physical.handle.slot_incarnation != 0 &&
                physical.source_port == event.port) {
                render_until(span, event_frame_offset);
                span.kernel.silence_captured_member(timbre, physical.handle);
                physical = {};
            }
        }
        if (transition.retrigger || transition.selection_changed) event_timbres |= timbre_bit(timbre);
        if (sequencer_.acid_mode(timbre) && capture != timbre) {
            if (note_on && transition.retrigger)
                sequencer_.observe_acid_root(timbre, input_owner_.selected_physical_note(timbre));
            continue;
        }
        if (sequencer_.enabled(timbre) && capture != timbre) {
            if (note_on && transition.retrigger) {
                LinearStep step{};
                bool pattern_launch = false;
                const auto result = sequencer_.note_on(
                    timbre, transition.selection, transport_, next_sample_ + event_frame_offset, step,
                    &pattern_launch);
                if (result == LinearNoteResult::step) {
                    render_until(span, event_frame_offset);
                    if (pattern_launch)
                        release_pattern_owner(span.kernel, timbre, event_frame_offset, span.frames);
                    apply_linear_step(span.kernel, timbre, step, event_frame_offset, span.frames);
                } else if (result == LinearNoteResult::rejected) {
                    sequencer_.observe_root(timbre, transition.selection);
                }
            }
            continue;
        }
        if (note_on) {
            if (!transition.retrigger) continue;
            if (capture != timbre) {
                span.pending_note_ons[timbre] = transition;
                span.pending_frame_offset = event_frame_offset;
                span.pending_note_on_mask |= timbre_bit(timbre);
                continue;
            }
            if (!sequencer_.append_note(transition.selection)) continue;
        }
        if (transition.selection_changed || transition.retrigger) {
            render_until(span, event_frame_offset);
            apply_transition(span.kernel, timbre, transition, event_frame_offset, span.frames);
        }
    }
    return event_timbres;
}

void slate::BlockHandoff::prepare_output_mode() {
    output_mode_ramp_ = {output_mode_ramp_.target,
                         output_split_ ? split_output_blend : mix_output_blend};
}

#if defined(SLATE_TIMING)
bool slate::BlockHandoff::set_output_tone(uint32_t buses, uint32_t frequency_hz, float peak) {
    if (buses == 0 && frequency_hz == 0 && peak == output_normalized_silence) {
        tone_.remaining_blocks = 0;
        return true;
    }
    constexpr uint32_t all_buses = (UINT32_C(1) << timbre_count) - 1;
    if (buses == 0 || (buses & ~all_buses) != 0 || frequency_hz < tone_minimum_hz ||
        frequency_hz > tone_maximum_hz || !(peak >= output_normalized_silence && peak <= output_normalized_maximum))
        return false;
    const float native_rate_hz = static_cast<float>(SLATE_CORE_CLOCK_HZ) / SLATE_AUDIO_FRAME_CYCLES;
    const auto increment = static_cast<uint32_t>(frequency_hz * (phase_units_per_turn / native_rate_hz));
    tone_ = {tone_timeout_blocks, 0, increment, buses, peak, {}};
    return true;
}
#endif

void slate::BlockHandoff::convert_output(slate_audio_frame* output, bool mixed, bool* buffer_silent) {
    convert_output_samples<false>(output, mixed, buffer_silent);
}

template<bool TrackPeak>
void slate::BlockHandoff::convert_output_samples(slate_audio_frame* output, bool mixed, bool* buffer_silent) {
    const auto observe = [this](float sample, uint8_t channel) {
#if defined(SLATE_GAIN_ANALYSIS)
        if (channel == 0) test::measure_gain(test::GainStage::pre_safety, &sample, 1);
#endif
#if defined(SLATE_TIMING)
        if constexpr (TrackPeak) {
            const float amplitude = std::fabs(sample);
            if (amplitude > tone_.output_peaks[channel]) tone_.output_peaks[channel] = amplitude;
        }
#else
        (void)this;
        (void)sample;
        (void)channel;
#endif
    };
    const auto stereo = [&](float left, float right) -> slate_audio_frame {
        observe(left, 0);
        observe(right, 1);
        return {output_safety_.convert(left), output_safety_.convert(right)};
    };
    const auto mono = [&](float sample) -> slate_audio_frame {
        observe(sample, 0);
        observe(sample, 1);
        const uint32_t code = output_safety_.convert_mono(sample);
        return {code, code};
    };
    const bool routing_ramping = output_mode_ramp_.previous != output_mode_ramp_.target;
    if (!mixed) {
        if (buffer_silent == nullptr || !*buffer_silent) slate_audio_fill_silence(output);
    } else if (!routing_ramping && !output_split_) {
        if (master_gain_.ramping()) {
            for (uint16_t frame = 0; frame < SLATE_AUDIO_BLOCK_FRAMES; ++frame) {
                const float sample = (samples_[0][frame] + samples_[1][frame]) * master_gain_.value(frame);
                output[frame] = mono(sample);
            }
        } else {
            const float gain = master_gain_.steady_value();
            for (uint16_t frame = 0; frame < SLATE_AUDIO_BLOCK_FRAMES; ++frame) {
                const float sample = (samples_[0][frame] + samples_[1][frame]) * gain;
                output[frame] = mono(sample);
            }
        }
    } else if (!routing_ramping) {
        if (master_gain_.ramping()) {
            for (uint16_t frame = 0; frame < SLATE_AUDIO_BLOCK_FRAMES; ++frame) {
                const float gain = master_gain_.value(frame);
                output[frame] = stereo(samples_[0][frame] * gain, samples_[1][frame] * gain);
            }
        } else {
            const float gain = master_gain_.steady_value();
            for (uint16_t frame = 0; frame < SLATE_AUDIO_BLOCK_FRAMES; ++frame)
                output[frame] = stereo(samples_[0][frame] * gain, samples_[1][frame] * gain);
        }
    } else {
        for (uint16_t frame = 0; frame < SLATE_AUDIO_BLOCK_FRAMES; ++frame) {
            const float split = output_mode_ramp_.value(frame, SLATE_AUDIO_BLOCK_FRAMES);
            const float mix = unity_output_gain - split;
            const float gain = master_gain_.ramping() ? master_gain_.value(frame) : master_gain_.steady_value();
            const float left = mix == mix_output_blend
                ? samples_[0][frame] * gain
                : (samples_[0][frame] + samples_[1][frame] * mix) * gain;
            const float right = mix == mix_output_blend
                ? samples_[1][frame] * gain
                : (samples_[1][frame] + samples_[0][frame] * mix) * gain;
            output[frame] = stereo(left, right);
        }
    }
#if defined(SLATE_TIMING)
    const auto counters = output_safety_.counters();
    timing_output_conversion_valid(counters.non_finite_samples == 0u &&
                                   counters.conversion_saturations == 0u);
#endif
    if (buffer_silent != nullptr) *buffer_silent = !mixed;
}

void slate::BlockHandoff::service_recovery_without_render(MidiService& midi,
                                                           SynthesisKernel& kernel,
                                                           uint32_t now_us) {
    observe_capture_time(now_us);
    MidiInputBoundary input_boundary{};
    (void)begin_midi_input_boundary(midi, input_boundary);
    reconcile_recovery(midi, input_boundary, kernel,
                       static_cast<uint16_t>(SLATE_AUDIO_BLOCK_FRAMES), false);
    transport_.check_clock_loss(now_us, next_sample_);
    reconcile_performance(kernel, 0, static_cast<uint16_t>(SLATE_AUDIO_BLOCK_FRAMES));
    for (uint8_t port = 0; port < SLATE_MIDI_PORT_COUNT; ++port) {
        uint32_t generation = 0;
        if (!pending_.take_generation(port, generation)) continue;
        (void)acknowledge_midi_recovery(midi, input_boundary,
                                        static_cast<slate_midi_port>(port), generation);
    }
}

void slate::BlockHandoff::close_generated_block(uint16_t frames) {
    const uint64_t end_sample = next_sample_ + frames;
    generated_->clock(transport_, next_sample_, end_sample);
    for (uint8_t timbre = 0; timbre < direct_midi_timbre_count; ++timbre) {
        const auto& physical = physical_notes_[timbre];
        generated_->settle(timbre, physical.valid && physical.generated, end_sample);
    }
    generated_->observe_running(transport_.running(), end_sample);
}
