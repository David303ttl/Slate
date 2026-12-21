/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "host_test.h"
#include "transport_test_support.h"
#include "block_handoff.h"
#include "preset_codec.h"
#include <cassert>
#include <cstring>

extern "C" uint32_t slate_platform_interrupt_save(void) { return 0; }
extern "C" void slate_platform_interrupt_restore(uint32_t) {}
extern "C" uint32_t slate_platform_time_us(void) { return 0; }

namespace {
using namespace slate;
using namespace slate::preset;

slate_parameter_value startup_project_value(int32_t project) {
    slate_parameter_value value{};
    value.discrete = project;
    return value;
}

SLATE_TEST(committed_phrase) {
    SequencerRuntime linear{};
    linear.initialize();
    assert(linear.committed_phrase(0) == nullptr);
    LinearPhrase phrase{};
    phrase.length = 1;
    phrase.steps[0] = SequencerRuntime::default_note();
    assert(linear.replace_phrase(0, phrase));
    const LinearStep rest{LinearStepKind::rest, SLATE_PARAMETER_LINEAR_STEP_OFFSET_DEFAULT_A,
                          SLATE_PARAMETER_LINEAR_STEP_VELOCITY_DEFAULT_A};
    assert(linear.edit_step(0, 0, rest, true));
    assert(linear.accepted_phrase(0)->steps[0] == rest);
    Candidate snapshot{};
    assert(initialize_candidate(snapshot, Kind::project));
    snapshot.phrases[0] = *linear.committed_phrase(0);
    Codec codec{};
    constexpr Identity identity{Kind::project, Frame::local, 1};
    assert(codec.begin_write(identity, snapshot) == Result::working);
    assert(codec.prepare(project_local_max_bytes * 2));
    uint8_t bytes[project_local_max_bytes];
    const auto size = codec.write(bytes, sizeof(bytes));
    assert(codec.result() == Result::complete);
    assert(codec.begin_read(identity, size, snapshot) == Result::working);
    assert(codec.read(bytes, size) == Result::complete);
    assert(snapshot.phrases[0].length == 1 && snapshot.phrases[0].steps[0] == phrase.steps[0]);
    assert(linear.take_step(0, idle_transport()) == rest);
    assert(linear.committed_phrase(0)->steps[0] == rest);
}

SLATE_TEST(native_and_config_domains) {
    constexpr float fine_level = -11.3f;
    slate_parameter_value cc_previous{}, cc_value{};
    bool between_cc_positions = false;
    for (uint8_t wire = 0; wire < (1u << SLATE_PARAMETER_MIDI_COARSE_VALUE_BITS); ++wire) {
        assert(slate_parameter_cc_value(SLATE_PARAMETER_OUTPUT_TIMBRE_LEVEL, wire, &cc_value));
        assert(cc_value.continuous != fine_level);
        between_cc_positions |= wire != 0 && cc_previous.continuous < fine_level && fine_level < cc_value.continuous;
        cc_previous = cc_value;
    }
    assert(between_cc_positions);
    Candidate candidate{};
    assert(initialize_candidate(candidate, Kind::config));
    for (auto port : {din_config, usb_config}) {
        for (auto direction : {port.rx, port.tx}) {
            assert(setting(candidate, Kind::config, direction.enable, shared_target)->discrete == 1);
            const auto groups = setting(candidate, Kind::config, direction.groups, shared_target)->discrete;
            assert(direction.all_selected(groups));
            assert(!direction.all_selected(groups & ~uint16_t(MidiGroup::editor)));
        }
        assert(std::strcmp(slate_parameters[port.thru_source].choices[
                   setting(candidate, Kind::config, port.thru_source, shared_target)->discrete].name, "off") == 0);
    }
    *setting(candidate, Kind::config, SLATE_PARAMETER_PRESET_STARTUP_PROJECT, shared_target) =
        startup_project_value(project_count + 1);
    Codec codec{};
    assert(codec.begin_write({Kind::config, Frame::local, 0}, candidate) == Result::working);
    assert(!codec.prepare(config_local_max_bytes * 2) && codec.result() == Result::bad_payload);
    uint8_t byte = 0;
    assert(codec.write(&byte, sizeof(byte)) == 0);
}

SLATE_TEST(project_euclidean_tuple_validation) {
    BlockHandoff handoff{};
    handoff.initialize();
    Candidate candidate{};
    const auto reset = [&] {
        assert(initialize_candidate(candidate, Kind::project));
        assert(handoff.validate_project_candidate(candidate));
    };
    const auto set = [&](uint16_t parameter, int32_t value) {
        auto* field = setting(candidate, Kind::project, parameter, 0);
        assert(field != nullptr);
        field->discrete = value;
    };

    reset();
    set(SLATE_PARAMETER_EUCLIDEAN_STEPS, 3);
    set(SLATE_PARAMETER_EUCLIDEAN_PULSES, 4);
    assert(!handoff.validate_project_candidate(candidate));

    reset();
    set(SLATE_PARAMETER_EUCLIDEAN_STEPS, 3);
    set(SLATE_PARAMETER_EUCLIDEAN_ROTATION, 3);
    assert(!handoff.validate_project_candidate(candidate));

    reset();
    set(SLATE_PARAMETER_EUCLIDEAN_REFERENCE_STEPS, 3);
    set(SLATE_PARAMETER_EUCLIDEAN_REFERENCE_PULSES, 4);
    assert(!handoff.validate_project_candidate(candidate));

    reset();
    set(SLATE_PARAMETER_EUCLIDEAN_SOURCE_DIVISION,
        slate_parameters[SLATE_PARAMETER_EUCLIDEAN_SOURCE_DIVISION].choice_count);
    assert(!handoff.validate_project_candidate(candidate));

    reset();
    set(SLATE_PARAMETER_EUCLIDEAN_DENSITY_LOCK, 2);
    assert(!handoff.validate_project_candidate(candidate));
}

SLATE_TEST(bank_name_record) {
    Candidate candidate{};
    assert(initialize_candidate(candidate, Kind::bank_name));
    candidate.name = {"FM Bass"};
    constexpr Identity identity{Kind::bank_name, Frame::local, bank_name_slot};
    Codec codec{};
    uint8_t bytes[bank_name_local_max_bytes];
    assert(codec.begin_write(identity, candidate) == Result::working);
    assert(codec.prepare(sizeof(bytes) * 2));
    assert(codec.write(bytes, sizeof(bytes)) == sizeof(bytes) && codec.result() == Result::complete);
    candidate.name = {""};
    assert(codec.begin_read(identity, sizeof(bytes), candidate) == Result::working);
    assert(codec.read(bytes, sizeof(bytes)) == Result::complete && std::strcmp(candidate.name.text, "FM Bass") == 0);
    candidate.name = {""};
    assert(codec.begin_write(identity, candidate) == Result::working);
    assert(!codec.prepare(sizeof(bytes) * 2) && codec.result() == Result::bad_payload);
}

SLATE_TEST(pattern_payload_crc_vector) {
    AcidPatternPayload pattern{};
    pattern.length = 16;
    assert(valid_acid_pattern(pattern));
    assert(preset::pattern_payload_crc32(pattern) == 552760302u);
}

// Every choice token decodes to its own index; prefix-sharing near misses of the 128 FM ratios are rejected.
SLATE_TEST(enum_token_round_trip) {
    for (uint32_t parameter = 0; parameter < SLATE_PARAMETER_COUNT; ++parameter) {
        const auto& descriptor = slate_parameters[parameter];
        for (uint32_t choice = 0; choice < descriptor.choice_count; ++choice) {
            slate_parameter_value value{};
            value.discrete = static_cast<int32_t>(choice);
            if (!slate_parameter_validate(parameter, value)) continue;
            uint8_t bytes[value_max_bytes > SLATE_PARAMETER_MIDI_PUBLIC_SCALAR_MAX_BYTES ?
                          value_max_bytes : SLATE_PARAMETER_MIDI_PUBLIC_SCALAR_MAX_BYTES]{};
            const auto size = encode_scalar(parameter, ScalarCodec::enum_token, value, bytes);
            slate_parameter_value decoded{};
            assert(size == std::strlen(descriptor.choices[choice].name) &&
                   decode_scalar(parameter, ScalarCodec::enum_token, bytes, size, decoded) &&
                   decoded.discrete == value.discrete);
        }
    }
    constexpr auto ratio = SLATE_PARAMETER_ENGINE_FM_OP1_RATIO;
    assert(slate_parameters[ratio].choice_count == 128u);
    slate_parameter_value decoded{};
    const auto rejected = [&](const char* token) {
        return !decode_scalar(ratio, ScalarCodec::enum_token, reinterpret_cast<const uint8_t*>(token),
                              static_cast<uint8_t>(std::strlen(token)), decoded);
    };
    const auto& ratios = slate_parameters[ratio];
    assert(!rejected(ratios.choices[ratios.choice_count - 1u].name) &&
           decoded.discrete == static_cast<int32_t>(ratios.choice_count - 1u));
    assert(rejected("ratio_1_") && rejected("ratio_1x8") && rejected("xatio_1_8") && rejected("ratio_16_10"));
}
}
