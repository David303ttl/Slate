/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "application_runtime/support.h"
#include "diagnostic_wire.h"
#include <algorithm>

namespace {
#if defined(SLATE_TIMING)
static const slate_parameter_value* workload_value(const slate::ControlSnapshot& snapshot,
                                                    uint32_t parameter) {
    const auto* const layout = snapshot.modulation.layout;
    assert(layout != nullptr && parameter < SLATE_PARAMETER_COUNT);
    for (uint16_t index = 0; index < layout->count; ++index)
        if (layout->parameters[index] == &slate_parameters[parameter]) return &snapshot.values[index];
    assert(false && "workload parameter is not in the SUB layout");
    return nullptr;
}

static void assert_native(const slate::ControlSnapshot& snapshot, uint32_t parameter, float expected) {
    const auto* value = slate::control_parameter(snapshot.view(), parameter);
    assert(value != nullptr && value->continuous == expected);
}

static void assert_physical(const slate::ControlSnapshot& snapshot, uint32_t parameter,
                            float physical) {
    float expected = 0;
    assert(slate_parameter_from_physical(parameter, physical, &expected));
    assert(workload_value(snapshot, parameter)->continuous == expected);
}

static void assert_discrete(const slate::ControlSnapshot& snapshot, uint32_t parameter,
                            int32_t expected) {
    assert(workload_value(snapshot, parameter)->discrete == expected);
}

static bool stage_and_publish_fixture(slate::SynthesisRuntime& runtime,
                                      slate::DiagnosticOperation selector) {
    assert(runtime.pending_controls(0) == nullptr && runtime.pending_controls(1) == nullptr);
    assert(runtime.begin_workload_fixture(selector));
    // A fixture remains unpublished until all generated values are prepared.
    for (uint16_t index = 0; index < SLATE_ENGINE_PARAMETER_SUB_COUNT; ++index) {
        runtime.service_workload_fixture();
        assert(runtime.pending_controls(0) == nullptr && runtime.pending_controls(1) == nullptr);
        slate::WorkloadRuntimeStatus preparing{};
        runtime.workload_status(preparing);
        assert(preparing.staged_timbre_mask == 0 && preparing.exact_active_values_match_mask == 0);
    }
    const slate::UtilityFilterRequest requested_utility{
        runtime.workload_.expected_values[SLATE_ENGINE_PARAMETER_SUB_FILTER_UTILITY_BASE].continuous,
        runtime.workload_.expected_values[SLATE_ENGINE_PARAMETER_SUB_FILTER_UTILITY_WIDTH].continuous};
    const bool needs_utility_slice = !runtime.workload_.utility.matches(requested_utility);
    // Each slice stages at most one changed field; the audio block publishes it.
    const uint32_t slice_limit = 2u * slate::timbre_count * (SLATE_ENGINE_PARAMETER_SUB_COUNT + 1u) + 1u;
    uint32_t slices = 0;
    while (runtime.workload_.staging_pending) {
        assert(++slices <= slice_limit);
        runtime.service_workload_fixture();
        KernelStateProbe::kernel(runtime).prepare_block(slate::KernelStateProbe::controls(runtime), SLATE_AUDIO_BLOCK_FRAMES);
    }
    slate::WorkloadRuntimeStatus status{};
    runtime.workload_status(status);
    assert(status.requested_selector == static_cast<uint32_t>(selector));
    assert(status.staged_timbre_mask == 3);
    assert(status.exact_active_values_match_mask == 3);
    assert(status.receive_channel_match_mask == 3);
    assert(status.failure_code == 0);
    return needs_utility_slice;
}

SLATE_TEST(production_workload_fixtures_prepare_and_publish) {
    slate::SynthesisRuntime runtime{};
    assert(runtime.initialize());
    assert(stage_and_publish_fixture(runtime, slate::DiagnosticOperation::workload_steady));
    const auto* active = runtime.active_controls(0);
    assert(active != nullptr);
    assert_native(*active, SLATE_PARAMETER_ENGINE_SUB_OSC_SAW_LEVEL, 0.25f);
    assert_native(*active, SLATE_PARAMETER_ENGINE_SUB_OSC_PULSE_LEVEL, 0.25f);
    assert_native(*active, SLATE_PARAMETER_ENGINE_SUB_OSC_SUB_LEVEL, 0.25f);
    assert_native(*active, SLATE_PARAMETER_ENGINE_SUB_OSC_NOISE_LEVEL, 0.25f);
    assert_native(*active, SLATE_PARAMETER_ENGINE_SUB_OSC_PULSE_WIDTH, 0.5f);
    assert_discrete(*active, SLATE_PARAMETER_ENGINE_SUB_OSC_SUB_SHAPE,
                    SLATE_PARAMETER_ENGINE_SUB_OSC_SUB_SHAPE_SUB_1OCT);
    assert_physical(*active, SLATE_PARAMETER_FILTER_UTILITY_BASE, 200.0f);
    assert_physical(*active, SLATE_PARAMETER_FILTER_UTILITY_WIDTH, 2000.0f);
    assert_native(*active, SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF, 0.5f);
    assert_native(*active, SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_RESONANCE, 0.5f);

    assert(!stage_and_publish_fixture(runtime, slate::DiagnosticOperation::workload_full_open));
    active = runtime.active_controls(0);
    assert_native(*active, SLATE_PARAMETER_ENGINE_SUB_OSC_PULSE_WIDTH, 1.0f);
    assert_native(*active, SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF, 1.0f);
    assert_native(*active, SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_RESONANCE, 1.0f);
    for (uint8_t timbre = 0; timbre < slate::timbre_count; ++timbre) {
        const auto& sound = *runtime.active_controls(timbre);
        assert_discrete(sound, SLATE_PARAMETER_MOD_ROUTE_01_SOURCE, SLATE_PARAMETER_MOD_ROUTE_01_SOURCE_L1);
        assert_discrete(sound, SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION,
                        SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_SUB_PW);
        assert_native(sound, SLATE_PARAMETER_MOD_ROUTE_01_DEPTH, 0.2f);
    }

    assert(!stage_and_publish_fixture(runtime, slate::DiagnosticOperation::workload_full_low));
    active = runtime.active_controls(0);
    assert_native(*active, SLATE_PARAMETER_ENGINE_SUB_OSC_PULSE_WIDTH, 0.0f);
    assert_native(*active, SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF, 0.0f);
    assert_discrete(*active, SLATE_PARAMETER_ENGINE_SUB_OSC_SUB_SHAPE,
                    SLATE_PARAMETER_ENGINE_SUB_OSC_SUB_SHAPE_SUB_2OCT);

    stage_and_publish_fixture(runtime, slate::DiagnosticOperation::workload_alternate);
    active = runtime.active_controls(0);
    assert_native(*active, SLATE_PARAMETER_ENGINE_SUB_OSC_SAW_LEVEL, 0.125f);
    assert_native(*active, SLATE_PARAMETER_ENGINE_SUB_OSC_PULSE_LEVEL, 0.25f);
    assert_native(*active, SLATE_PARAMETER_ENGINE_SUB_OSC_SUB_LEVEL, 0.125f);
    assert_native(*active, SLATE_PARAMETER_ENGINE_SUB_OSC_NOISE_LEVEL, 0.25f);
    assert_discrete(*active, SLATE_PARAMETER_ENGINE_SUB_OSC_SUB_SHAPE,
                    SLATE_PARAMETER_ENGINE_SUB_OSC_SUB_SHAPE_SUB_2OCT_NARROW);
    for (uint8_t timbre = 0; timbre < slate::timbre_count; ++timbre) {
        const auto& sound = *runtime.active_controls(timbre);
        assert_discrete(sound, SLATE_PARAMETER_MOD_ROUTE_01_SOURCE, SLATE_PARAMETER_MOD_ROUTE_01_SOURCE_L1);
        assert_discrete(sound, SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION,
                        SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_LP_CUTOFF);
        assert_native(sound, SLATE_PARAMETER_MOD_ROUTE_01_DEPTH, 0.2f);
    }

    stage_and_publish_fixture(runtime, slate::DiagnosticOperation::workload_neutral);
    assert(runtime.receive_channel(0) ==
           SLATE_PARAMETER_MIDI_RECEIVE_CHANNEL_DEFAULT_A - 1u);
    assert(runtime.receive_channel(1) ==
           SLATE_PARAMETER_MIDI_RECEIVE_CHANNEL_DEFAULT_B - 1u);
}

SLATE_TEST(diagnostic_parameter_publication) {
    using namespace slate;
    SynthesisRuntime runtime{};
    assert(runtime.initialize());
    const auto field = [](const DiagnosticParameterReply& reply, DiagnosticParameterField id) {
        return reply.words[static_cast<uint32_t>(id)];
    };
    const auto result = [&](const DiagnosticParameterReply& reply) {
        return static_cast<DiagnosticParameterResult>(field(reply, DiagnosticParameterField::result));
    };
    constexpr auto parameter = SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_RESONANCE;
    float resonance = 0.9f;
    uint32_t bits;
    std::memcpy(&bits, &resonance, sizeof(bits));
    const auto before = runtime.diagnostic_parameter({0, parameter, 0}, false);
    const auto neighbor = runtime.diagnostic_parameter({1, parameter, 0}, false);
    assert(result(before) == DiagnosticParameterResult::success);
    assert(result(runtime.diagnostic_parameter({0, parameter, bits}, true)) == DiagnosticParameterResult::success);
    assert(runtime.pending_controls(0) != nullptr && runtime.pending_controls(1) == nullptr);
    const auto pending = runtime.diagnostic_parameter({0, parameter, 0}, false);
    assert(field(pending, DiagnosticParameterField::value_bits) == field(before, DiagnosticParameterField::value_bits));
    assert(result(runtime.diagnostic_parameter({0, parameter, bits}, true)) == DiagnosticParameterResult::busy);
    KernelStateProbe::kernel(runtime).prepare_block(slate::KernelStateProbe::controls(runtime), SLATE_AUDIO_BLOCK_FRAMES);
    const auto after = runtime.diagnostic_parameter({0, parameter, 0}, false);
    assert(result(after) == DiagnosticParameterResult::success);
    assert(field(after, DiagnosticParameterField::value_bits) == bits);
    assert(field(after, DiagnosticParameterField::generation_low) > field(before, DiagnosticParameterField::generation_low));
    const auto neighbor_after = runtime.diagnostic_parameter({1, parameter, 0}, false);
    assert(std::memcmp(&neighbor, &neighbor_after, sizeof(neighbor)) == 0);
    for (const auto& invalid : {DiagnosticParameterRequest{2, parameter, bits},
            {0, SLATE_PARAMETER_COUNT, bits}, {0, SLATE_PARAMETER_OUTPUT_MASTER_GAIN, bits},
            {0, parameter, UINT32_C(0x7fc00000)}, {0, parameter, UINT32_C(0x7f800000)},
            {0, parameter, UINT32_C(0x40000000)}}) {
        assert(result(runtime.diagnostic_parameter(invalid, true)) == DiagnosticParameterResult::invalid);
        assert(runtime.pending_controls(0) == nullptr);
    }
    assert(result(runtime.diagnostic_parameter({0, parameter, bits}, false)) == DiagnosticParameterResult::invalid);
    assert(runtime.begin_workload_fixture(DiagnosticOperation::workload_alternate));
    assert(result(runtime.diagnostic_parameter({0, parameter, bits}, true)) == DiagnosticParameterResult::busy);
}

SLATE_TEST(diagnostic_routing_edits_use_the_tools_owner) {
    using namespace slate;
    reset_fixture();
    SynthesisRuntime synthesis{};
    TestApplication application{synthesis};
    assert(application.initialize());
    const auto write = [&](uint8_t timbre, uint32_t parameter, uint32_t value) {
        return synthesis.diagnostic_parameter({timbre, parameter, value}, true)
            .words[static_cast<uint32_t>(DiagnosticParameterField::result)] ==
            static_cast<uint32_t>(DiagnosticParameterResult::success);
    };
    constexpr auto channel = SLATE_PARAMETER_MIDI_RECEIVE_CHANNEL;
    constexpr auto usb_rx = SLATE_PARAMETER_MIDI_USB_RX;
    assert(write(0, channel, 3));
    assert(synthesis.receive_channel(0) == 2 && synthesis.receive_channel(1) == 1);
    assert(!write(0, channel, 0));
    assert(!write(0, SLATE_PARAMETER_MIDI_DIN_TX, 1));
    assert(write(1, usb_rx, 0));
    assert(!slate_midi_capture_rx_enabled(SLATE_MIDI_USB) && slate_midi_capture_rx_enabled(SLATE_MIDI_DIN));
    const auto readback = synthesis.diagnostic_parameter({0, usb_rx, 0}, false);
    assert(readback.words[static_cast<uint32_t>(DiagnosticParameterField::value_bits)] == 0);
    assert(write(0, usb_rx, 1));
    assert(slate_midi_capture_rx_enabled(SLATE_MIDI_USB));
}

SLATE_TEST(diagnostic_performance_controls_use_the_live_owners) {
    using namespace slate;
    SynthesisRuntime runtime{};
    assert(runtime.initialize());
    const auto write = [&](uint32_t parameter, uint32_t value) {
        return runtime.diagnostic_parameter({0, parameter, value}, true)
            .words[static_cast<uint32_t>(DiagnosticParameterField::result)] ==
            static_cast<uint32_t>(DiagnosticParameterResult::success);
    };
    const auto read = [&](uint32_t parameter) {
        const auto reply = runtime.diagnostic_parameter({0, parameter, 0}, false);
        assert(reply.words[static_cast<uint32_t>(DiagnosticParameterField::result)] ==
               static_cast<uint32_t>(DiagnosticParameterResult::success));
        return reply.words[static_cast<uint32_t>(DiagnosticParameterField::value_bits)];
    };
    constexpr auto capture = SLATE_PARAMETER_LINEAR_CAPTURE_ACTION;
    constexpr auto length = SLATE_PARAMETER_LINEAR_LENGTH;
    constexpr auto command = SLATE_PARAMETER_TRANSPORT_COMMAND;
    assert(!write(capture, SLATE_PARAMETER_LINEAR_CAPTURE_ACTION_ARM));
    assert(write(SLATE_PARAMETER_LINEAR_MODE, SLATE_PARAMETER_LINEAR_MODE_LINEAR));
    assert(write(capture, SLATE_PARAMETER_LINEAR_CAPTURE_ACTION_ARM));
    assert(write(capture, SLATE_PARAMETER_LINEAR_CAPTURE_ACTION_REST));
    assert(write(capture, SLATE_PARAMETER_LINEAR_CAPTURE_ACTION_TIE));
    assert(write(capture, SLATE_PARAMETER_LINEAR_CAPTURE_ACTION_FINISH));
    assert(read(length) == 2 && !write(length, 1));
    assert(!write(command, UINT32_MAX));
    assert(write(command, SLATE_PARAMETER_TRANSPORT_COMMAND_START));
    assert(!write(capture, SLATE_PARAMETER_LINEAR_CAPTURE_ACTION_ARM));
    assert(read(SLATE_PARAMETER_TRANSPORT_STATUS) == SLATE_PARAMETER_TRANSPORT_STATUS_PLAYING);
    assert(write(SLATE_PARAMETER_TRANSPORT_CLOCK_SOURCE, SLATE_PARAMETER_TRANSPORT_CLOCK_SOURCE_USB));
    assert(read(SLATE_PARAMETER_TRANSPORT_STATUS) == SLATE_PARAMETER_TRANSPORT_STATUS_WAITING);
    assert(write(command, SLATE_PARAMETER_TRANSPORT_COMMAND_STOP));
    assert(read(SLATE_PARAMETER_TRANSPORT_STATUS) == SLATE_PARAMETER_TRANSPORT_STATUS_STOPPED);
}

// Parameter replies decoded from a USB MIDI output capture, oldest first.
std::vector<DiagnosticParameterReply> diagnostic_parameter_replies(const std::vector<uint8_t>& wire) {
    std::vector<DiagnosticParameterReply> replies;
    for (auto start = wire.begin(); start != wire.end();) {
        const auto end = std::find(start, wire.end(), SLATE_MIDI_SYSEX_END) + 1;
        const auto payload = decode_reply_frame({start, end});
        if (payload.size() == sizeof(DiagnosticParameterReply)) {
            DiagnosticParameterReply reply{};
            std::memcpy(reply.words, payload.data(), sizeof(reply.words));
            replies.push_back(reply);
        }
        start = end;
    }
    return replies;
}

DiagnosticParameterResult parameter_result(const DiagnosticParameterReply& reply) {
    return static_cast<DiagnosticParameterResult>(reply.words[static_cast<uint32_t>(DiagnosticParameterField::result)]);
}

SLATE_TEST(diagnostic_utility_preparation_is_separate_and_generation_checked) {
    using namespace slate;
    SynthesisRuntime synthesis{};
    TestApplication application{synthesis};
    assert(application.initialize());
    constexpr float maximum_base = 1.0f;
    uint32_t bits;
    std::memcpy(&bits, &maximum_base, sizeof(bits));
    uint16_t transaction = 0;
    const auto request_write = [&] {
        const auto frame = test::diagnostic_parameter_request(++transaction, DiagnosticOperation::parameter_write, 0,
                                                              SLATE_PARAMETER_FILTER_UTILITY_BASE, bits);
        feed_public_wire(application, SLATE_MIDI_USB, frame);
    };
    const auto transmit_replies = [&] {
        constexpr unsigned reply_slices = 64;
        for (unsigned slice = 0; slice < reply_slices; ++slice) {
            ++fake.current_time_us;
            ApplicationRuntimeTestAccess::diagnostics(application);
            ApplicationRuntimeTestAccess::service_tx(application);
        }
        const auto replies = diagnostic_parameter_replies(response(SLATE_MIDI_USB));
        fake.usb_output.clear();
        return replies;
    };

    // After the stack-scan slice the utility is prepared in its own slice, then published with the reply.
    request_write();
    fake.current_time_us += SLATE_MICROSECONDS_PER_MILLISECOND;
    ApplicationRuntimeTestAccess::diagnostics(application);
    assert(synthesis.pending_controls(0) == nullptr && fake.usb_output.empty());
    ApplicationRuntimeTestAccess::diagnostics(application);
    assert(synthesis.pending_controls(0) == nullptr && fake.usb_output.empty());
    ApplicationRuntimeTestAccess::diagnostics(application);
    assert(synthesis.pending_controls(0) != nullptr);
    auto replies = transmit_replies();
    assert(replies.size() == 1 && parameter_result(replies[0]) == DiagnosticParameterResult::success);
    slate::KernelStateProbe::kernel(synthesis).prepare_block(slate::KernelStateProbe::controls(synthesis), SLATE_AUDIO_BLOCK_FRAMES);

    // A publication between preparation and its own publication makes the write busy.
    request_write();
    fake.current_time_us += SLATE_MICROSECONDS_PER_MILLISECOND;
    ApplicationRuntimeTestAccess::diagnostics(application);
    ApplicationRuntimeTestAccess::diagnostics(application);
    assert(synthesis.pending_controls(0) == nullptr && fake.usb_output.empty());
    assert(synthesis.set_parameter(0, SLATE_PARAMETER_ENGINE_SUB_OSC_SAW_LEVEL, {0.25f}) == ControlStageStatus::staged);
    slate::KernelStateProbe::kernel(synthesis).prepare_block(slate::KernelStateProbe::controls(synthesis), SLATE_AUDIO_BLOCK_FRAMES);
    replies = transmit_replies();
    assert(replies.size() == 1 && parameter_result(replies[0]) == DiagnosticParameterResult::busy);
    assert(synthesis.pending_controls(0) == nullptr);
}

SLATE_TEST(diagnostic_prepared_utility_matches_direct_publication) {
    using namespace slate;
    SynthesisRuntime direct{}, diagnostic{};
    assert(direct.initialize() && diagnostic.initialize());
    constexpr auto parameter = SLATE_PARAMETER_FILTER_UTILITY_BASE;
    constexpr float maximum_base = 1.0f;
    uint32_t bits;
    std::memcpy(&bits, &maximum_base, sizeof(bits));
    UtilityFilterPrepared prepared;
    uint64_t generation = 0;
    assert(diagnostic.prepare_diagnostic_utility({0, parameter, bits}, prepared, generation));
    assert(direct.set_parameter(0, parameter, {maximum_base}) == ControlStageStatus::staged);
    const auto reply = diagnostic.diagnostic_parameter({0, parameter, bits}, true, &prepared, generation);
    assert(reply.words[static_cast<uint32_t>(DiagnosticParameterField::result)] ==
        static_cast<uint32_t>(DiagnosticParameterResult::success));
    const auto* expected = direct.pending_controls(0);
    const auto* actual = diagnostic.pending_controls(0);
    assert(expected != nullptr && actual != nullptr);
    assert(std::memcmp(expected->values, actual->values, sizeof(expected->values)) == 0);
    assert(std::memcmp(&expected->prepared.utility.highpass(), &actual->prepared.utility.highpass(),
        sizeof(FilterCoefficients)) == 0);
    assert(std::memcmp(&expected->prepared.utility.lowpass(), &actual->prepared.utility.lowpass(),
        sizeof(FilterCoefficients)) == 0);
}
#endif
}  // namespace
