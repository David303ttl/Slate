/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "synthesis_runtime.h"
#include "parameter_controls.h"
#include <cstring>
#include <climits>

namespace {
bool assigned_cc_slot(uint32_t parameter, uint8_t& slot) {
    if (parameter < SLATE_PARAMETER_MIDI_SOURCE_CC_A ||
        parameter >= SLATE_PARAMETER_MIDI_SOURCE_CC_A + slate::modulation_assigned_cc_count) return false;
    slot = static_cast<uint8_t>(parameter - SLATE_PARAMETER_MIDI_SOURCE_CC_A);
    return true;
}

bool receive_port(uint32_t parameter, slate_midi_port& port) {
    if (parameter == SLATE_PARAMETER_MIDI_DIN_RX) port = SLATE_MIDI_DIN;
    else if (parameter == SLATE_PARAMETER_MIDI_USB_RX) port = SLATE_MIDI_USB;
    else return false;
    return true;
}

#if defined(SLATE_TIMING)
constexpr float workload_source_gain_equal = 0.25f;
constexpr float workload_source_gain_alternate_saw = 0.125f;
constexpr float workload_source_gain_alternate_pulse = 0.25f;
constexpr float workload_source_gain_alternate_sub = 0.125f;
constexpr float workload_source_gain_alternate_noise = 0.25f;
constexpr float workload_pulse_width_center = 0.5f;
constexpr float workload_pulse_width_low = 0.0f;
constexpr float workload_pulse_width_high = 1.0f;
constexpr float workload_utility_base_hz = 200.0f;
constexpr float workload_utility_width_hz = 2000.0f;
constexpr float workload_alternate_utility_base_hz = 300.0f;
constexpr float workload_alternate_utility_width_hz = 4000.0f;
constexpr float workload_lowpass_cutoff_low = 0.0f;
constexpr float workload_lowpass_cutoff_middle = 0.5f;
constexpr float workload_lowpass_cutoff_high = 1.0f;
constexpr float workload_lowpass_resonance_middle = 0.5f;
constexpr float workload_lowpass_resonance_high = 1.0f;
constexpr float workload_filter_track_neutral = 0.0f;
constexpr float workload_filter_amount = 0.12f;
constexpr float workload_lfo_rate_hz = 2.0f;
constexpr float workload_lfo_depth = 0.2f;
constexpr float workload_timbre_level_db = -12.0f;

enum class WorkloadFailure : uint32_t {
    none,
    invalid_selector,
    pending_controls,
    invalid_defaults,
    invalid_value,
    receive_channel
};

bool workload_selector(slate::DiagnosticOperation operation) {
    return operation == slate::DiagnosticOperation::workload_neutral ||
        operation == slate::DiagnosticOperation::workload_steady ||
        operation == slate::DiagnosticOperation::workload_full_open ||
        operation == slate::DiagnosticOperation::workload_full_low ||
        operation == slate::DiagnosticOperation::workload_alternate;
}

bool workload_values_match(const slate::ControlSnapshot& active,
                           const slate_parameter_value* expected, uint16_t count) {
    const auto* const layout = active.modulation.layout;
    if (layout == nullptr || layout->parameters == nullptr || layout->count != count ||
        expected == nullptr) return false;
    for (uint16_t index = 0; index < count; ++index) {
        if (layout->parameters[index]->type == SLATE_PARAMETER_CONTINUOUS) {
            if (active.values[index].continuous != expected[index].continuous) return false;
        } else if (active.values[index].discrete != expected[index].discrete) return false;
    }
    return true;
}

bool prepare_workload_value(slate::DiagnosticOperation selector, uint32_t parameter,
                            slate_parameter_value& value) {
    if (!workload_selector(selector) ||
        !slate_parameter_default(parameter, SLATE_CONTEXT_SUB_NEUTRAL, &value)) return false;
    if (selector == slate::DiagnosticOperation::workload_neutral) return true;

    float saw = workload_source_gain_equal;
    float pulse = workload_source_gain_equal;
    float sub = workload_source_gain_equal;
    float noise = workload_source_gain_equal;
    float pulse_width = workload_pulse_width_center;
    float utility_base_hz = workload_utility_base_hz;
    float utility_width_hz = workload_utility_width_hz;
    float cutoff = workload_lowpass_cutoff_middle;
    float resonance = workload_lowpass_resonance_middle;
    int32_t sub_shape = SLATE_PARAMETER_ENGINE_SUB_OSC_SUB_SHAPE_SUB_1OCT;
    int32_t lfo_target = SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_NONE;

    if (selector == slate::DiagnosticOperation::workload_full_open) {
        pulse_width = workload_pulse_width_high;
        cutoff = workload_lowpass_cutoff_high;
        resonance = workload_lowpass_resonance_high;
        lfo_target = SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_SUB_PW;
    } else if (selector == slate::DiagnosticOperation::workload_full_low) {
        pulse_width = workload_pulse_width_low;
        cutoff = workload_lowpass_cutoff_low;
        resonance = workload_lowpass_resonance_high;
        sub_shape = SLATE_PARAMETER_ENGINE_SUB_OSC_SUB_SHAPE_SUB_2OCT;
    } else if (selector == slate::DiagnosticOperation::workload_alternate) {
        saw = workload_source_gain_alternate_saw;
        pulse = workload_source_gain_alternate_pulse;
        sub = workload_source_gain_alternate_sub;
        noise = workload_source_gain_alternate_noise;
        utility_base_hz = workload_alternate_utility_base_hz;
        utility_width_hz = workload_alternate_utility_width_hz;
        cutoff = workload_lowpass_cutoff_middle;
        resonance = workload_lowpass_resonance_high;
        sub_shape = SLATE_PARAMETER_ENGINE_SUB_OSC_SUB_SHAPE_SUB_2OCT_NARROW;
        lfo_target = SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_LP_CUTOFF;
    }

    float physical = 0;
    bool convert_physical = false;
    switch (parameter) {
    case SLATE_PARAMETER_ENGINE_SUB_OSC_SAW_LEVEL: value.continuous = saw; break;
    case SLATE_PARAMETER_ENGINE_SUB_OSC_PULSE_LEVEL: value.continuous = pulse; break;
    case SLATE_PARAMETER_ENGINE_SUB_OSC_SUB_LEVEL: value.continuous = sub; break;
    case SLATE_PARAMETER_ENGINE_SUB_OSC_NOISE_LEVEL: value.continuous = noise; break;
    case SLATE_PARAMETER_ENGINE_SUB_OSC_PULSE_WIDTH: value.continuous = pulse_width; break;
    case SLATE_PARAMETER_ENGINE_SUB_OSC_SUB_SHAPE: value.discrete = sub_shape; break;
    case SLATE_PARAMETER_FILTER_UTILITY_BASE: physical = utility_base_hz; convert_physical = true; break;
    case SLATE_PARAMETER_FILTER_UTILITY_WIDTH: physical = utility_width_hz; convert_physical = true; break;
    case SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF: value.continuous = cutoff; break;
    case SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_RESONANCE: value.continuous = resonance; break;
    case SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_TRACK: value.continuous = workload_filter_track_neutral; break;
    case SLATE_PARAMETER_ENV_FILTER_AMOUNT: value.continuous = workload_filter_amount; break;
    case SLATE_PARAMETER_MOD_ROUTE_01_SOURCE:
        if (lfo_target != SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_NONE)
            value.discrete = SLATE_PARAMETER_MOD_ROUTE_01_SOURCE_L1;
        break;
    case SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION: value.discrete = lfo_target; break;
    case SLATE_PARAMETER_MOD_LFO_1_RATE: physical = workload_lfo_rate_hz; convert_physical = true; break;
    case SLATE_PARAMETER_MOD_ROUTE_01_DEPTH:
        value.continuous = lfo_target == SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_NONE ? 0 : workload_lfo_depth;
        break;
    case SLATE_PARAMETER_OUTPUT_TIMBRE_LEVEL: value.continuous = workload_timbre_level_db; break;
    default: break;
    }
    return (!convert_physical || slate_parameter_from_physical(parameter, physical, &value.continuous)) &&
        slate_parameter_validate(parameter, value);
}
#endif
}

bool slate::SynthesisRuntime::initialize(EuclideanStaging* staging, GeneratedMidi* generated) {
    kernel_.initialize();
    controls.initialize();
    BlockHandoff::initialize(staging, generated);
    held_engine = EngineId::unbound;
    held_timbre = timbre_count;
#if defined(SLATE_TIMING)
    workload_ = {};
    workload_.selector = UINT32_MAX;
#endif
    const auto& engine = *ProductionEngineSet::find(default_engine);
    slate_parameter_value values[SLATE_ENGINE_PARAMETER_MAX_COUNT];
    if (!generated_defaults(engine, values)) return false;
    for (uint8_t timbre = 0; timbre < timbre_count; ++timbre) {
        if (kernel_.request_binding(timbre, engine.id) != CoreStatus::applied ||
            controls.stage(timbre, engine, values, engine.parameter_layout->count) !=
                ControlStageStatus::staged) return false;
    }
    kernel_.prepare_block(controls, SLATE_AUDIO_BLOCK_FRAMES);
    for (uint8_t timbre = 0; timbre < timbre_count; ++timbre)
        if (controls.active(timbre)->generation == 0) return false;
    return true;
}

bool slate::SynthesisRuntime::midi_setting(uint8_t timbre, uint32_t parameter, slate_parameter_value& value) const {
    if (parameter == SLATE_PARAMETER_MIDI_RECEIVE_CHANNEL && timbre < timbre_count) {
        value.discrete = BlockHandoff::receive_channel(timbre) + 1;
        return true;
    }
    if (parameter == SLATE_PARAMETER_MIDI_OUT_CHANNEL && timbre < timbre_count) {
        value.discrete = BlockHandoff::out_channel(timbre);
        return true;
    }
    uint8_t slot = 0;
    if (assigned_cc_slot(parameter, slot)) {
        const auto choice = slate_parameter_modulation_cc_choice(BlockHandoff::assigned_cc(slot));
        if (choice >= SLATE_MODULATION_ELIGIBLE_CC_COUNT) return false;
        value.discrete = choice;
        return true;
    }
    slate_midi_port port{};
    if (!receive_port(parameter, port)) return false;
    value.discrete = slate_midi_capture_rx_enabled(port);
    return true;
}

bool slate::SynthesisRuntime::set_midi_setting(uint8_t timbre, uint32_t parameter, slate_parameter_value value) {
    if (!slate_parameter_validate(parameter, value)) return false;
    if (parameter == SLATE_PARAMETER_MIDI_RECEIVE_CHANNEL)
        return BlockHandoff::set_receive_channel(timbre, static_cast<uint8_t>(value.discrete - 1));
    if (parameter == SLATE_PARAMETER_MIDI_OUT_CHANNEL)
        return BlockHandoff::set_out_channel(timbre, static_cast<uint8_t>(value.discrete));
    uint8_t slot = 0;
    if (assigned_cc_slot(parameter, slot)) {
        if (value.discrete < 0 || value.discrete >= static_cast<int32_t>(SLATE_MODULATION_ELIGIBLE_CC_COUNT))
            return false;
        return BlockHandoff::set_assigned_cc(slot, slate_modulation_eligible_ccs[value.discrete]);
    }
    slate_midi_port port{};
    return receive_port(parameter, port) && slate_midi_capture_set_rx_enabled(port, value.discrete) != 0;
}

const slate::ControlSnapshot* slate::SynthesisRuntime::parameter_candidate(uint8_t timbre) const {
    const auto* pending = controls.pending(timbre);
    return pending != nullptr && !pending->binding_successor ? pending : controls.active(timbre);
}

bool slate::SynthesisRuntime::sound_edit_pending(uint8_t timbre) const {
    const auto* pending = controls.pending(timbre);
    return pending != nullptr && !pending->binding_successor;
}

bool slate::SynthesisRuntime::engine_choice_available(uint32_t choice) const {
    return ProductionEngineSet::find(selected_engine(choice)) != nullptr;
}

bool slate::SynthesisRuntime::engine_selection(uint8_t timbre, slate_parameter_value& value) const {
    const auto choice = engine_choice(kernel_.bound_engine(timbre));
    if (choice < 0) return false;
    value.discrete = choice;
    return true;
}

slate::ControlStageStatus slate::SynthesisRuntime::engine_change(uint8_t timbre, slate_parameter_value choice,
                                                               bool confirmed) const {
    if (timbre >= timbre_count) return ControlStageStatus::invalid_timbre;
    const auto id = selected_engine(static_cast<uint32_t>(choice.discrete));
    const auto* current = ProductionEngineSet::find(kernel_.bound_engine(timbre));
    if (!engine_choice_available(static_cast<uint32_t>(choice.discrete)) || current == nullptr)
        return ControlStageStatus::engine_unavailable;
    if (kernel_.binding_transition_pending(timbre)) return ControlStageStatus::binding_successor_pending;
    if (current->id == id) return ControlStageStatus::unchanged;
    if (!engine_claim_allows(timbre, id)) return ControlStageStatus::incompatible_pending;
    if (controls.pending(timbre) != nullptr) return ControlStageStatus::incompatible_pending;
#if defined(SLATE_TIMING)
    if (workload_.staging_pending) return ControlStageStatus::incompatible_pending;
#endif
    if (!confirmed && (BlockHandoff::sequencer().capture_owner() == timbre ||
        !generated_defaults(*current, nullptr, controls.active(timbre)->values)))
        return ControlStageStatus::confirmation_required;
    return ControlStageStatus::prepare_pending;
}

slate::ControlStageStatus slate::SynthesisRuntime::stage_engine(uint8_t timbre, slate_parameter_value choice,
                                                              const slate_parameter_value* values,
                                                              const WavetableSet* banks) {
    const auto id = selected_engine(static_cast<uint32_t>(choice.discrete));
    if (!kernel_.replacement_resumable(timbre, controls)) {
        const auto admitted = engine_change(timbre, choice, true);
        if (admitted != ControlStageStatus::prepare_pending) return admitted;
        if (kernel_.request_binding(timbre, id) != CoreStatus::applied) return ControlStageStatus::preparation_failed;
    }
    const auto count = ProductionEngineSet::find(id)->parameter_layout->count;
    return kernel_.stage_binding_successor(controls, timbre, values, count, banks, true);
}

bool slate::SynthesisRuntime::is_utility_parameter(uint32_t parameter) {
    return parameter == SLATE_PARAMETER_FILTER_UTILITY_BASE || parameter == SLATE_PARAMETER_FILTER_UTILITY_WIDTH;
}

bool slate::SynthesisRuntime::utility_request(uint8_t timbre, uint32_t parameter, float value,
                                            UtilityFilterRequest& request) const {
    if (!is_utility_parameter(parameter)) return false;
    const auto* snapshot = parameter_candidate(timbre);
    if (snapshot == nullptr || snapshot->generation == 0) return false;
    const auto view = snapshot->view();
    const auto* base = control_parameter(view, SLATE_PARAMETER_FILTER_UTILITY_BASE);
    const auto* width = control_parameter(view, SLATE_PARAMETER_FILTER_UTILITY_WIDTH);
    if (base == nullptr || width == nullptr) return false;
    request = {base->continuous, width->continuous};
    (parameter == SLATE_PARAMETER_FILTER_UTILITY_BASE ? request.base : request.width) = value;
    return true;
}

slate::ControlStageStatus slate::SynthesisRuntime::set_parameter(uint8_t timbre, uint32_t parameter,
                                                               slate_parameter_value value,
                                                               const UtilityFilterPrepared* utility,
                                                               const PreparedGain* level,
                                                               const WavetableSet* banks, uint8_t stale_lanes) {
    if (timbre >= timbre_count) return ControlStageStatus::invalid_timbre;
    if (parameter >= SLATE_PARAMETER_COUNT || !slate_parameter_validate(parameter, value))
        return ControlStageStatus::invalid_value;
    if (slate_parameters[parameter].operation == SLATE_PARAMETER_OPERATION_ENGINE_SELECTION)
        return engine_change(timbre, value, false);
    if (kernel_.binding_transition_pending(timbre)) return ControlStageStatus::binding_successor_pending;
    if (level != nullptr && parameter != SLATE_PARAMETER_OUTPUT_TIMBRE_LEVEL)
        return ControlStageStatus::invalid_value;
    const ControlSnapshot* snapshot = parameter_candidate(timbre);
    if (snapshot == nullptr || snapshot->generation == 0) return ControlStageStatus::invalid_layout;
    const auto* engine = ProductionEngineSet::find(snapshot->modulation.engine_id);
    if (engine == nullptr) return ControlStageStatus::invalid_layout;
    if (utility != nullptr) {
        if (!utility->ready() || !is_utility_parameter(parameter)) return ControlStageStatus::invalid_value;
        const auto request = utility->request();
        value.continuous = parameter == SLATE_PARAMETER_FILTER_UTILITY_BASE ? request.base : request.width;
    }
    uint8_t bank_transition_mask = 0;
    const auto slot = bank_selection_slot(*engine->banks, parameter);
    // Reselecting a bank after a key change must resolve even an unchanged number.
    if (slot != no_engine_bank && (stale_lanes & bank_slot_mask(slot)) != 0 &&
        engine->banks->parameters[slot] == parameter &&
        bank_referenced(*engine->banks, slot, snapshot->values))
        return ControlStageStatus::bank_unresolved;
    if (slot != no_engine_bank && kernel_.bank_transition_active(timbre, static_cast<uint8_t>(slot)))
        bank_transition_mask = bank_slot_mask(static_cast<uint8_t>(slot));
    return controls.stage_parameter(timbre, *engine, parameter, value, utility, level, bank_transition_mask, banks);
}

#if defined(SLATE_TIMING)
bool slate::SynthesisRuntime::prepare_diagnostic_utility(const DiagnosticParameterRequest& request,
    UtilityFilterPrepared& utility, uint64_t& generation) const {
    if (request.timbre >= timbre_count || !is_utility_parameter(request.parameter) ||
        workload_.staging_pending) return false;
    const auto timbre = static_cast<uint8_t>(request.timbre);
    if (controls.pending(timbre) != nullptr) return false;
    float value;
    std::memcpy(&value, &request.value_bits, sizeof(value));
    UtilityFilterRequest window{};
    if (!utility_request(timbre, request.parameter, value, window) || !utility.constrain(window)) return false;
    generation = controls.active(timbre)->generation;
    return true;
}

slate::DiagnosticParameterReply slate::SynthesisRuntime::diagnostic_parameter(
    const DiagnosticParameterRequest& request, bool write, const UtilityFilterPrepared* utility,
    uint64_t generation, uint32_t now_us) {
    DiagnosticParameterReply reply{};
    const auto set = [&](DiagnosticParameterField field, uint32_t value) {
        reply.words[static_cast<uint32_t>(field)] = value;
    };
    set(DiagnosticParameterField::tag, diagnostic_format::parameter_tag);
    set(DiagnosticParameterField::timbre, request.timbre);
    set(DiagnosticParameterField::parameter, request.parameter);
    set(DiagnosticParameterField::result, static_cast<uint32_t>(DiagnosticParameterResult::invalid));
    if (request.timbre >= timbre_count || request.parameter >= SLATE_PARAMETER_COUNT) return reply;
    const auto timbre = static_cast<uint8_t>(request.timbre);
    const auto parameter = request.parameter;
    slate_parameter_value setting{};
    if (parameter == SLATE_PARAMETER_OUTPUT_MASTER_GAIN) {
        uint32_t bits = 0;
        setting.continuous = BlockHandoff::master_gain_decibels();
        std::memcpy(&bits, &setting.continuous, sizeof(bits));
        set(DiagnosticParameterField::value_bits, bits);
        if (!write && request.value_bits == 0)
            set(DiagnosticParameterField::result, static_cast<uint32_t>(DiagnosticParameterResult::success));
        return reply;
    }
    const auto& transport = BlockHandoff::transport();
    const auto& linear = BlockHandoff::sequencer();
    const bool midi = midi_setting(timbre, parameter, setting);
    const bool clock = transport.read_setting(parameter, setting);
    const bool phrase = linear.read_setting(timbre, parameter, setting);
    const bool command = parameter == SLATE_PARAMETER_TRANSPORT_COMMAND;
    const bool capture = parameter == SLATE_PARAMETER_LINEAR_CAPTURE_ACTION;
    const bool read_only = parameter == SLATE_PARAMETER_TRANSPORT_STATUS || parameter == SLATE_PARAMETER_LINEAR_LENGTH;
    if (midi || clock || phrase || command || capture || read_only) {
        if (parameter == SLATE_PARAMETER_TRANSPORT_STATUS) setting.discrete = static_cast<int32_t>(transport.state());
        if (parameter == SLATE_PARAMETER_LINEAR_LENGTH) setting.discrete = linear.length(timbre);
        uint32_t bits = 0;
        std::memcpy(&bits, &setting.discrete, sizeof(bits));
        set(DiagnosticParameterField::value_bits, bits);
        bool accepted = !command && !capture && request.value_bits == 0;
        if (write) {
            std::memcpy(&setting.discrete, &request.value_bits, sizeof(setting.discrete));
            accepted = !read_only && slate_parameter_validate(parameter, setting);
            if (accepted) {
                if (midi) accepted = set_midi_setting(timbre, parameter, setting);
                else if (clock) accepted = BlockHandoff::set_transport_setting(parameter, setting, now_us);
                else if (phrase) accepted = BlockHandoff::set_linear_setting(timbre, parameter, setting);
                else if (capture) accepted = BlockHandoff::capture_action(timbre, static_cast<CaptureAction>(setting.discrete));
                else BlockHandoff::command_transport(static_cast<TransportCommand>(setting.discrete));
            }
        }
        if (accepted)
            set(DiagnosticParameterField::result, static_cast<uint32_t>(DiagnosticParameterResult::success));
        return reply;
    }
    const auto* active = controls.active(timbre);
    if (active == nullptr || active->generation == 0) return reply;
    const auto* value = parameter == SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE && engine_selection(timbre, setting)
        ? &setting : control_parameter(active->view(), parameter);
    if (value == nullptr) return reply;
    uint32_t bits = 0;
    static_assert(sizeof(bits) == sizeof(*value), "diagnostic parameter scalar width");
    std::memcpy(&bits, value, sizeof(bits));
    set(DiagnosticParameterField::value_bits, bits);
    set(DiagnosticParameterField::generation_low, static_cast<uint32_t>(active->generation));
    constexpr uint32_t generation_word_bits = diagnostic_format::word_bytes * CHAR_BIT;
    set(DiagnosticParameterField::generation_high, static_cast<uint32_t>(active->generation >> generation_word_bits));
    if (!write) {
        if (request.value_bits == 0) set(DiagnosticParameterField::result, static_cast<uint32_t>(DiagnosticParameterResult::success));
        return reply;
    }
    if (workload_.staging_pending || controls.pending(timbre) != nullptr ||
        (utility != nullptr && active->generation != generation)) {
        set(DiagnosticParameterField::result, static_cast<uint32_t>(DiagnosticParameterResult::busy));
        return reply;
    }
    slate_parameter_value candidate{};
    if (slate_parameters[request.parameter].type == SLATE_PARAMETER_CONTINUOUS)
        std::memcpy(&candidate.continuous, &request.value_bits, sizeof(candidate.continuous));
    else {
        candidate.discrete = 0;
        std::memcpy(&candidate.discrete, &request.value_bits, sizeof(candidate.discrete));
    }
    const auto status = set_parameter(timbre, request.parameter, candidate, utility);
    if (status == ControlStageStatus::staged || status == ControlStageStatus::unchanged)
        set(DiagnosticParameterField::result, static_cast<uint32_t>(DiagnosticParameterResult::success));
    return reply;
}

bool slate::SynthesisRuntime::begin_workload_fixture(DiagnosticOperation selector) {
    workload_.selector = static_cast<uint32_t>(selector);
    workload_.failure_code = static_cast<uint32_t>(WorkloadFailure::none);
    workload_.staged_timbre_mask = 0;
    workload_.target_timbre_mask = 0;
    workload_.next_timbre = 0;
    workload_.next_value = 0;
    workload_.next_stage = 0;
    workload_.staging_pending = false;

    const auto& engine = *ProductionEngineSet::find(EngineId::subtractive);
    if (!workload_selector(selector)) {
        workload_.failure_code = static_cast<uint32_t>(WorkloadFailure::invalid_selector);
        return false;
    }
    for (uint8_t timbre = 0; timbre < timbre_count; ++timbre) {
        const ControlSnapshot* const active = controls.active(timbre);
        if (active == nullptr || controls.pending(timbre) != nullptr) {
            workload_.failure_code = static_cast<uint32_t>(WorkloadFailure::pending_controls);
            return false;
        }
        workload_.generation_before[timbre] = active->generation;
        workload_.previous_channels[timbre] = BlockHandoff::receive_channel(timbre);
        if (active->modulation.engine_id == engine.id)
            workload_.target_timbre_mask |= static_cast<uint8_t>(1u << timbre);
    }
    if (workload_.target_timbre_mask == 0) {
        workload_.failure_code = static_cast<uint32_t>(WorkloadFailure::invalid_selector);
        return false;
    }
    workload_.value_count = engine.parameter_layout->count;
    const uint8_t default_a = static_cast<uint8_t>(SLATE_PARAMETER_MIDI_RECEIVE_CHANNEL_DEFAULT_A - 1u);
    const uint8_t default_b = static_cast<uint8_t>(SLATE_PARAMETER_MIDI_RECEIVE_CHANNEL_DEFAULT_B - 1u);
    const bool neutral = selector == DiagnosticOperation::workload_neutral;
    workload_.expected_channels[0] = default_a;
    workload_.expected_channels[1] = neutral ? default_b : default_a;

    uint8_t changed_channels = 0;
    for (uint8_t timbre = 0; timbre < timbre_count; ++timbre) {
        if ((workload_.target_timbre_mask & (1u << timbre)) == 0)
            workload_.expected_channels[timbre] = workload_.previous_channels[timbre];
        if (!BlockHandoff::set_receive_channel(timbre, workload_.expected_channels[timbre])) {
            for (uint8_t restore = 0; restore < timbre_count; ++restore)
                if (restore < changed_channels)
                    static_cast<void>(BlockHandoff::set_receive_channel(restore, workload_.previous_channels[restore]));
            workload_.failure_code = static_cast<uint32_t>(WorkloadFailure::receive_channel);
            return false;
        }
        ++changed_channels;
    }

    workload_.staging_pending = true;
    return workload_.failure_code == static_cast<uint32_t>(WorkloadFailure::none);
}

void slate::SynthesisRuntime::service_workload_fixture() {
    if (!workload_.staging_pending) return;
    const auto& engine = *ProductionEngineSet::find(EngineId::subtractive);
    if (workload_.next_value < workload_.value_count) {
        const uint16_t index = workload_.next_value;
        const uint32_t parameter = static_cast<uint32_t>(engine.parameter_layout->parameters[index] - slate_parameters);
        if (!prepare_workload_value(static_cast<DiagnosticOperation>(workload_.selector), parameter,
                                    workload_.expected_values[index])) {
            workload_.failure_code = static_cast<uint32_t>(WorkloadFailure::invalid_value);
            workload_.staging_pending = false;
            return;
        }
        ++workload_.next_value;
        return;
    }
    UtilityFilterRequest utility_request{
        workload_.expected_values[SLATE_ENGINE_PARAMETER_SUB_FILTER_UTILITY_BASE].continuous,
        workload_.expected_values[SLATE_ENGINE_PARAMETER_SUB_FILTER_UTILITY_WIDTH].continuous};
    if (!workload_.utility.matches(utility_request)) {
        if (!workload_.utility.constrain(utility_request)) {
            workload_.failure_code = static_cast<uint32_t>(WorkloadFailure::invalid_value);
            workload_.staging_pending = false;
            return;
        }
        workload_.expected_values[SLATE_ENGINE_PARAMETER_SUB_FILTER_UTILITY_BASE].continuous =
            utility_request.base;
        workload_.expected_values[SLATE_ENGINE_PARAMETER_SUB_FILTER_UTILITY_WIDTH].continuous =
            utility_request.width;
        return;
    }
    while (workload_.next_timbre < timbre_count &&
           (workload_.target_timbre_mask & (1u << workload_.next_timbre)) == 0)
        ++workload_.next_timbre;
    if (workload_.next_timbre == timbre_count) {
        workload_.staging_pending = false;
        return;
    }
    const uint8_t timbre = workload_.next_timbre;
    if (sound_edit_pending(timbre)) return;
    const ControlSnapshot* const candidate = parameter_candidate(timbre);
    if (candidate == nullptr) {
        workload_.failure_code = static_cast<uint32_t>(WorkloadFailure::invalid_value);
        workload_.staging_pending = false;
        return;
    }
    const auto view = candidate->view();
    for (; workload_.next_stage < workload_.value_count; ++workload_.next_stage) {
        const uint16_t index = workload_.next_stage;
        const auto* const descriptor = engine.parameter_layout->parameters[index];
        const auto parameter = static_cast<uint32_t>(descriptor - slate_parameters);
        const auto* const current = control_parameter(view, parameter);
        const auto& expected = workload_.expected_values[index];
        if (current != nullptr && (descriptor->type == SLATE_PARAMETER_CONTINUOUS
                ? current->continuous == expected.continuous : current->discrete == expected.discrete))
            continue;
        const ControlStageStatus result = set_parameter(timbre, parameter, expected,
            is_utility_parameter(parameter) ? &workload_.utility : nullptr);
        if (result != ControlStageStatus::staged && result != ControlStageStatus::unchanged) {
            workload_.failure_code = static_cast<uint32_t>(WorkloadFailure::invalid_value);
            workload_.staging_pending = false;
            return;
        }
        ++workload_.next_stage;
        return;
    }
    workload_.next_stage = 0;
    workload_.staged_timbre_mask = static_cast<uint8_t>(workload_.staged_timbre_mask |
        static_cast<uint8_t>(1u << timbre));
    ++workload_.next_timbre;
    if (workload_.next_timbre == timbre_count) workload_.staging_pending = false;
}

void slate::SynthesisRuntime::workload_status(WorkloadRuntimeStatus& output) const {
    output = {};
    output.requested_selector = workload_.selector;
    output.staged_timbre_mask = workload_.staged_timbre_mask;
    output.failure_code = workload_.failure_code;
    for (uint8_t timbre = 0; timbre < timbre_count; ++timbre) {
        const ControlSnapshot* const active = controls.active(timbre);
        if (active != nullptr) {
            output.generation[timbre] = active->generation;
            if (active->modulation.engine_id == EngineId::subtractive &&
                workload_.failure_code == static_cast<uint32_t>(WorkloadFailure::none) &&
                workload_values_match(*active, workload_.expected_values, workload_.value_count) &&
                active->generation >= workload_.generation_before[timbre] &&
                (workload_.staged_timbre_mask & static_cast<uint8_t>(1u << timbre)) != 0)
                output.exact_active_values_match_mask |= static_cast<uint32_t>(1u << timbre);
        }
        if (workload_selector(static_cast<DiagnosticOperation>(workload_.selector)) &&
            BlockHandoff::receive_channel(timbre) == workload_.expected_channels[timbre])
            output.receive_channel_match_mask |= static_cast<uint32_t>(1u << timbre);
    }
}
#endif
