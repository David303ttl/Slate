/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_SYNTHESIS_RUNTIME_H
#define SLATE_SYNTHESIS_RUNTIME_H
#include "block_handoff.h"
#if defined(SLATE_TIMING)
#include "diagnostic_format.h"
#include "status.h"
#include "utility_filter.h"
#endif
namespace slate {
struct KernelStateProbe;

struct SynthesisRuntime : private BlockHandoff {
    friend struct KernelStateProbe;

    using BlockHandoff::acid_pending_class;
    using BlockHandoff::acid_resident;
    using BlockHandoff::acid_slot_identity;
    using BlockHandoff::acid_slot_revision;
    using BlockHandoff::active_library_source;
    using BlockHandoff::assigned_cc;
    using BlockHandoff::begin_acid_pitch_draft;
    using BlockHandoff::begin_acid_time_draft;
    using BlockHandoff::begin_project_candidate_adoption;
    using BlockHandoff::cancel_acid_queue;
    using BlockHandoff::cancel_project_candidate_adoption;
    using BlockHandoff::capture_action;
    using BlockHandoff::capture_matches_binding;
    using BlockHandoff::capture_project_timbre;
    using BlockHandoff::clear_acid_working_slot;
    using BlockHandoff::command_transport;
    using BlockHandoff::commit_acid_pitch_draft;
    using BlockHandoff::commit_acid_time_draft;
    using BlockHandoff::commit_linear_step;
    using BlockHandoff::copy_acid_working_pattern;
    using BlockHandoff::delete_linear_step;
    using BlockHandoff::discard_acid_pitch_draft;
    using BlockHandoff::discard_acid_time_draft;
    using BlockHandoff::edit_acid_pattern_field;
    using BlockHandoff::edit_linear_step_field;
    using BlockHandoff::edit_linear_structure;
    using BlockHandoff::gate_open;
    using BlockHandoff::input_metrics;
    using BlockHandoff::insert_linear_step;
    using BlockHandoff::load_pattern;
    using BlockHandoff::master_gain_decibels;
    using BlockHandoff::output_safety_counters;
    using BlockHandoff::output_split;
    using BlockHandoff::pattern_mode_matches;
    using BlockHandoff::project_candidate_fenced;
    using BlockHandoff::queue_acid_slot;
    using BlockHandoff::queue_replacement;
    using BlockHandoff::queued_library_source;
    using BlockHandoff::read_performance_setting;
    using BlockHandoff::rearm_linear_note;
    using BlockHandoff::receive_channel;
    using BlockHandoff::receive_channel_generation;
    using BlockHandoff::receive_route_generation;
    using BlockHandoff::replacement_status;
    using BlockHandoff::requeue_acid_slot;
    using BlockHandoff::resize_linear_phrase;
    using BlockHandoff::resolve_linear_pitch;
    using BlockHandoff::retire_midi_groups;
    using BlockHandoff::return_to_working;
    using BlockHandoff::rollback_project_payload;
    using BlockHandoff::root_override;
    using BlockHandoff::select_acid_editor_slot;
    using BlockHandoff::sequencer;
    using BlockHandoff::set_acid_pitch_draft;
    using BlockHandoff::set_acid_time_draft;
    using BlockHandoff::edit_euclidean_step;
    using BlockHandoff::set_linear_setting;
    using BlockHandoff::set_master_gain_decibels;
    using BlockHandoff::set_output_split;
    using BlockHandoff::set_transport_setting;
    using BlockHandoff::stage_project_payload;
    using BlockHandoff::startup_midi_action;
    using BlockHandoff::timbre_muted;
    using BlockHandoff::transport;
    using BlockHandoff::validate_project_candidate;
#if defined(SLATE_TIMING)
    using BlockHandoff::output_tone_peak;
    using BlockHandoff::performance_edit_metrics;
    using BlockHandoff::set_output_tone;
#endif

    const ControlSnapshot* active_controls(uint8_t timbre) const { return controls.active(timbre); }
    const ControlSnapshot* pending_controls(uint8_t timbre) const { return controls.pending(timbre); }

    // An audition original keeps its engine claim until the audition ends.
    EngineId held_engine;
    uint8_t held_timbre;
    bool engine_claim_allows(uint8_t timbre, EngineId engine) const {
        return timbre == held_timbre || compatible_engine_pair(engine, held_engine);
    }
    bool initialize(EuclideanStaging* staging = nullptr, GeneratedMidi* generated = nullptr);
    EngineId bound_engine(uint8_t timbre) const { return kernel_.bound_engine(timbre); }
    uint32_t sound_incarnation(uint8_t timbre) const { return kernel_.bound_generation(timbre); }
    void set_morph_span(uint8_t timbre, const MorphSpan* span) { controls.set_morph_span(timbre, span); }
    uint64_t sound_revision(uint8_t timbre) const {
        const auto* active = controls.active(timbre);
        return active != nullptr ? active->generation : 0;
    }
    uint64_t pending_sound_revision(uint8_t timbre) const {
        const auto* pending = controls.pending(timbre);
        return pending != nullptr ? pending->generation : 0;
    }
    bool sound_current(uint8_t timbre, uint32_t incarnation, uint32_t revision) const {
        return incarnation == sound_incarnation(timbre) &&
               revision == static_cast<uint32_t>(sound_revision(timbre));
    }
    bool binding_transition_pending(uint8_t timbre) const { return kernel_.binding_transition_pending(timbre); }
    bool binding_transition_active(uint8_t timbre) const { return kernel_.binding_transition_active(timbre); }
    bool sound_busy(uint8_t timbre) const {
        return controls.pending(timbre) != nullptr || kernel_.binding_transition_pending(timbre);
    }
    bool replacement_resumable(uint8_t timbre) const { return kernel_.replacement_resumable(timbre, controls); }
    bool edit_unpublished(uint8_t timbre) const {
        return controls.pending(timbre) != nullptr ||
               (kernel_.binding_transition_pending(timbre) && !kernel_.replacement_resumable(timbre, controls));
    }
    bool banks_settled() const { return kernel_.banks_settled(controls); }
    bool bank_transition_active(uint8_t timbre, uint8_t slot) const {
        return kernel_.bank_transition_active(timbre, slot);
    }
    uint8_t member_count(uint8_t timbre) const { return kernel_.member_count(timbre); }
    uint8_t solo_layer(uint8_t timbre) const { return kernel_.solo_layer(timbre); }
    MusicalRevision musical_revision() const { return BlockHandoff::musical_revision(kernel_, controls); }

    void cycle_solo_layer(uint8_t timbre) { kernel_.cycle_solo_layer(timbre); }
    void discard_partial_binding(uint8_t timbre) { kernel_.discard_partial_binding(timbre, controls); }
    void discard_replacements() { kernel_.discard_replacements(controls); }
    void cancel_replacement() { BlockHandoff::cancel_replacement(kernel_, controls); }
    CoreStatus stage_replacement(uint8_t timbre, EngineId id, const slate_parameter_value* values,
                                 uint16_t count, const WavetableSet* banks = nullptr,
                                 bool defer_prepare = false) {
        return kernel_.stage_replacement(timbre, id, values, count, controls, banks, defer_prepare);
    }
    ControlStageStatus stage_morph(uint8_t timbre, EngineId id, const slate_parameter_value* values,
                                   uint16_t count, const SectionMask& sections,
                                   const UtilityFilterPrepared* utility = nullptr,
                                   uint8_t bank_transition_mask = 0, const WavetableSet* banks = nullptr,
                                   bool defer_prepare = true) {
        const auto* engine = ProductionEngineSet::find(id);
        if (engine == nullptr) return ControlStageStatus::engine_unavailable;
        return controls.stage_morph(timbre, *engine, values, count, sections, utility,
                                    bank_transition_mask, banks, defer_prepare);
    }
    CoreStatus prepare_binding_transition(uint8_t timbre) {
        return kernel_.prepare_binding_transition(timbre, controls);
    }
    void render_audio(MidiService& midi, slate_audio_frame* output, uint16_t frames, uint32_t block_start_us = 0,
                      MidiEditDispatcher* edits = nullptr, bool* buffer_silent = nullptr) {
        BlockHandoff::render(midi, kernel_, controls, output, frames, block_start_us, edits, buffer_silent);
    }
    void panic(MidiService& midi) { BlockHandoff::panic(midi, kernel_); }
    void service_recovery_without_render(MidiService& midi, uint32_t now_us) {
        BlockHandoff::service_recovery_without_render(midi, kernel_, now_us);
    }
    bool midi_setting(uint8_t timbre, uint32_t parameter, slate_parameter_value& value) const;
    bool set_midi_setting(uint8_t timbre, uint32_t parameter, slate_parameter_value value);
    static bool is_utility_parameter(uint32_t parameter);
    bool utility_request(uint8_t timbre, uint32_t parameter, float value, UtilityFilterRequest& request) const;
    bool engine_choice_available(uint32_t choice) const;
    bool engine_selection(uint8_t timbre, slate_parameter_value& value) const;
    ControlStageStatus engine_change(uint8_t timbre, slate_parameter_value choice, bool confirmed) const;
    ControlStageStatus stage_engine(uint8_t timbre, slate_parameter_value choice, const slate_parameter_value* values,
                                    const WavetableSet* banks);
    ControlStageStatus set_parameter(uint8_t timbre, uint32_t parameter, slate_parameter_value value,
                                    const UtilityFilterPrepared* utility = nullptr,
                                    const PreparedGain* level = nullptr, const WavetableSet* banks = nullptr,
                                    uint8_t stale_lanes = 0);
#if defined(SLATE_TIMING)
    bool prepare_diagnostic_utility(const DiagnosticParameterRequest& request,
                                   UtilityFilterPrepared& utility, uint64_t& generation) const;
    DiagnosticParameterReply diagnostic_parameter(const DiagnosticParameterRequest& request, bool write,
        const UtilityFilterPrepared* utility = nullptr, uint64_t generation = 0, uint32_t now_us = 0);
    bool begin_workload_fixture(DiagnosticOperation selector);
    void service_workload_fixture();
    void workload_status(WorkloadRuntimeStatus& output) const;

    struct WorkloadFixture {
        slate_parameter_value expected_values[SLATE_ENGINE_PARAMETER_SUB_COUNT];
        uint64_t generation_before[timbre_count];
        uint32_t selector;
        uint32_t failure_code;
        uint16_t value_count;
        uint16_t next_value;
        uint16_t next_stage;
        uint8_t staged_timbre_mask;
        uint8_t target_timbre_mask;
        uint8_t expected_channels[timbre_count];
        uint8_t previous_channels[timbre_count];
        uint8_t next_timbre;
        UtilityFilterPrepared utility;
        bool staging_pending;
    } workload_;
#endif
    /* An edit of this timbre awaits its first block; staging another one onto it costs a second full snapshot. */
    bool sound_edit_pending(uint8_t timbre) const;

private:
    ControlPublication controls;
    SynthesisKernel kernel_;
    const ControlSnapshot* parameter_candidate(uint8_t timbre) const;
};
}
#endif
