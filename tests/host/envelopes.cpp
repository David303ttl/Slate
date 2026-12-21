/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "host_test.h"
#include "envelope.h"
#include <cassert>
#include <cmath>
#include <cstring>
#include <initializer_list>

namespace {
using namespace slate;
constexpr uint16_t block = SLATE_AUDIO_BLOCK_FRAMES;
constexpr EnvelopeControls settings{{5, 1.0f/5}, {11, 1.0f/11}, {7, 1.0f/7}, 0.5f};

SLATE_TEST(shape_and_boundaries) {
    EnvelopeState amp{}, filter{};
    AmplifierGain gain{};
    gain.reset(1);
    float samples[block];
    for (float& sample : samples) sample = 0.1f;
    apply_envelope_action(amp, settings, EnvelopeActionKind::trigger);
    apply_envelope_action(filter, settings, EnvelopeActionKind::trigger);
    for (uint16_t frame = 0; frame < block; ++frame) {
        assert(filter.value >= 0 && filter.value <= 1);
        apply_amplifier_block(amp, settings, samples + frame, 1, gain);
        assert(samples[frame] == 0.1f * filter.value);
        advance_filter_envelope(filter, settings, 1);
        const double phase = (frame - 5.0) / 11.0;
        const double expected = 0.1 * (frame < 5 ? frame / 5.0 :
            (frame < 16 ? 0.5 + 0.5 * (1 - phase) * (1 - phase) : 0.5));
        assert(std::fabs(samples[frame] - expected) < 1e-6);
    }
    assert(amp.stage == EnvelopeStage::sustain_hold && amp.value == settings.sustain);
}

SLATE_TEST(amplifier_saturates_high_transients) {
    EnvelopeState amp{1, 1, 1, {}, 0, EnvelopeStage::sustain_hold};
    AmplifierGain gain{};
    gain.reset(1);
    const auto reference = [](double sample) {
        const double magnitude = std::fabs(sample);
        if (!(magnitude > amplifier_saturation_knee) || !std::isfinite(magnitude)) return sample;
        const double excess = std::fmin(magnitude - amplifier_saturation_knee,
                                        static_cast<double>(amplifier_saturation_input_range));
        const double out = amplifier_saturation_knee + excess -
            excess * excess / (2.0 * amplifier_saturation_input_range);
        return sample < 0 ? -out : out;
    };
    float samples[]{0.125f, 0.30f, 0.60f, 0.75f, 0.90f, 1.20f, 1.50f,
                    -0.125f, -0.30f, -0.60f, -0.75f, -0.90f, -1.20f, -1.50f};
    const float input_copy[]{0.125f, 0.30f, 0.60f, 0.75f, 0.90f, 1.20f, 1.50f,
                             -0.125f, -0.30f, -0.60f, -0.75f, -0.90f, -1.20f, -1.50f};
    apply_amplifier_block(amp, settings, samples, 14, gain);
    for (uint8_t index = 0; index < 14; ++index) {
        const double expected = reference(input_copy[index]);
        assert(std::fabs(samples[index] - expected) < 1e-6);
        if (std::fabs(input_copy[index]) <= amplifier_saturation_knee)
            assert(samples[index] == input_copy[index]);
        if (std::fabs(input_copy[index]) >= amplifier_saturation_knee + amplifier_saturation_input_range)
            assert(std::fabs(samples[index]) == amplifier_saturation_ceiling);
    }

    float invalid[]{NAN, INFINITY, -INFINITY};
    apply_amplifier_block(amp, settings, invalid, 3, gain);
    assert(std::isnan(invalid[0]) && std::isinf(invalid[1]) && invalid[1] > 0 &&
           std::isinf(invalid[2]) && invalid[2] < 0);
}

/* The Direct lane takes the same envelope and gain as the main lane and bypasses the saturation. */
SLATE_TEST(direct_lane_follows_envelope_and_gain_without_saturation) {
    constexpr float unsaturated = 0.1f;
    EnvelopeState whole{}, split{}, reference{};
    AmplifierGain gain{}, split_gain{}, reference_gain{};
    gain.reset(0.5f);
    gain.retarget(1);
    split_gain = reference_gain = gain;
    for (auto* state : {&whole, &split, &reference}) apply_envelope_action(*state, settings, EnvelopeActionKind::trigger);
    float main_and_direct[block], direct[block], split_main[block], split_direct[block], main_only[block];
    for (uint16_t frame = 0; frame < block; ++frame)
        main_and_direct[frame] = direct[frame] = split_main[frame] = split_direct[frame] = main_only[frame] = unsaturated;
    apply_amplifier_block(whole, settings, main_and_direct, block, gain, {}, direct);
    apply_amplifier_block(reference, settings, main_only, block, reference_gain);
    apply_amplifier_block(split, settings, split_main, 11, split_gain, {}, split_direct);
    apply_amplifier_block(split, settings, split_main + 11, block - 11, split_gain, {}, split_direct + 11);
    // Identical inputs below the knee give identical lanes, so the sum is twice the main-only result.
    for (uint16_t frame = 0; frame < block; ++frame) assert(main_and_direct[frame] == 2 * main_only[frame]);
    assert(std::memcmp(main_and_direct, split_main, sizeof(main_and_direct)) == 0);
    assert(whole.stage == split.stage && whole.value == split.value && gain.remaining == split_gain.remaining);

    // A settled sustain applies one product to both lanes; only the main lane saturates.
    EnvelopeState hold{1, 1, 1, {}, 0, EnvelopeStage::sustain_hold};
    AmplifierGain unity{};
    unity.reset(1);
    float main_lane[]{1.5f, 0.0f}, direct_lane[]{0.0f, -1.5f};
    apply_amplifier_block(hold, settings, main_lane, 2, unity, {}, direct_lane);
    assert(main_lane[0] == amplifier_saturation_ceiling && main_lane[1] == -1.5f);

    // A saturated Direct lane passes its own instance of the same curve.
    float both[]{1.5f, 0.2f}, saturated[]{1.5f, -1.5f};
    apply_amplifier_block(hold, settings, both, 2, unity, {}, saturated, DirectLaneLaw::saturated);
    assert(both[0] == 2 * amplifier_saturation_ceiling && both[1] == 0.2f - amplifier_saturation_ceiling);
}

SLATE_TEST(release_and_split) {
    for (const uint16_t release_at : {1, 5, 9, 16, 31}) {
        EnvelopeState whole{}, split{};
        AmplifierGain unity{};
        unity.reset(1);
        float a[block], b[block];
        for (uint16_t frame = 0; frame < block; ++frame) a[frame] = b[frame] = 0.2f;
        apply_envelope_action(whole, settings, EnvelopeActionKind::trigger);
        apply_envelope_action(split, settings, EnvelopeActionKind::trigger);
        apply_amplifier_block(whole, settings, a, release_at, unity);
        for (uint16_t frame = 0; frame < release_at; ++frame)
            apply_amplifier_block(split, settings, b + frame, 1, unity);
        const auto before = whole;
        apply_envelope_action(whole, settings, EnvelopeActionKind::legato);
        assert(whole.value == before.value && whole.stage == before.stage && whole.elapsed == before.elapsed);
        apply_envelope_action(whole, settings, EnvelopeActionKind::release);
        apply_envelope_action(split, settings, EnvelopeActionKind::release);
        assert(whole.value == before.value && whole.start == before.value && whole.stage == EnvelopeStage::release);
        apply_amplifier_block(whole, settings, a + release_at, block - release_at, unity);
        for (uint16_t frame = release_at; frame < block; ++frame)
            apply_amplifier_block(split, settings, b + frame, 1, unity);
        assert(std::memcmp(a, b, sizeof(a)) == 0);
        assert(a[release_at] == before.value * 0.2f);
        if (release_at + settings.release.samples < block)
            assert(a[release_at + settings.release.samples] == 0 && whole.stage == EnvelopeStage::inactive);
        apply_envelope_action(whole, settings, EnvelopeActionKind::trigger);
        assert(whole.stage == EnvelopeStage::attack && whole.value == 0);
    }
}

SLATE_TEST(decay_captures_at_attack_end_across_splits) {
    struct Capture {
        uint16_t span_start;
        uint16_t captured;
        uint8_t calls;
    };
    const auto resolve = [](const void* context, uint16_t elapsed, EnvelopeTiming& timing, float& sustain) {
        auto& capture = *const_cast<Capture*>(static_cast<const Capture*>(context));
        capture.captured = static_cast<uint16_t>(capture.span_start + elapsed);
        ++capture.calls;
        timing = {6, 1.0f / 6};
        sustain = 0.25f;
    };
    Capture whole_capture{}, split_capture{}, filter_capture{};
    EnvelopeState whole{}, split{}, filter{};
    AmplifierGain unity{};
    unity.reset(1);
    float whole_audio[block], split_audio[block];
    for (uint16_t frame = 0; frame < block; ++frame)
        whole_audio[frame] = split_audio[frame] = 0.125f;
    for (auto* envelope : {&whole, &split, &filter})
        apply_envelope_action(*envelope, settings, EnvelopeActionKind::trigger);

    constexpr uint16_t split_at = 4;
    apply_amplifier_block(whole, settings, whole_audio, block, unity, {&whole_capture, resolve});
    apply_amplifier_block(split, settings, split_audio, split_at, unity, {&split_capture, resolve});
    assert(split_capture.calls == 0);
    split_capture.span_start = split_at;
    apply_amplifier_block(split, settings, split_audio + split_at, block - split_at, unity,
                          {&split_capture, resolve});
    advance_filter_envelope(filter, settings, block, {&filter_capture, resolve});
    for (const auto* capture : {&whole_capture, &split_capture, &filter_capture})
        assert(capture->calls == 1 && capture->captured == settings.attack.samples);
    assert(std::memcmp(whole_audio, split_audio, sizeof(whole_audio)) == 0);
    assert(filter.stage == EnvelopeStage::sustain_hold && filter.value == 0.25f && whole.value == filter.value);
}

SLATE_TEST(sustain_edit_and_interrupted_slew) {
    EnvelopeControls controls{{}, {}, {7, 1.0f / 7}, 0.25f};
    EnvelopeState state{};
    AmplifierGain unity{};
    unity.reset(1);
    apply_envelope_action(state, controls, EnvelopeActionKind::trigger);
    controls.sustain = 0.75f;
    refresh_envelope_sustain(state, controls);
    float mono[8];
    for (float& sample : mono) sample = 1;
    apply_amplifier_block(state, controls, mono, 8, unity);
    assert(mono[0] == 0.25f && state.value == 0.375f && state.stage == EnvelopeStage::sustain_slew);
    apply_envelope_action(state, controls, EnvelopeActionKind::release);
    assert(state.start == 0.375f && state.stage == EnvelopeStage::release);
}

SLATE_TEST(gain_ramp_crosses_envelope_boundaries) {
    constexpr uint16_t retarget_frame = 9;
    constexpr float start = 0.23f, first_target = 0.91f, target = 0.37f;
    constexpr float attained = start + (first_target - start) * (float(retarget_frame) / block);
    EnvelopeState state{}, reference{};
    AmplifierGain gain{};
    gain.reset(start);
    gain.retarget(first_target);
    gain.retarget(first_target);
    apply_envelope_action(state, settings, EnvelopeActionKind::trigger);
    apply_envelope_action(reference, settings, EnvelopeActionKind::trigger);
    float mono[block];
    for (auto& sample : mono) sample = -0.2f;
    apply_amplifier_block(state, settings, mono, retarget_frame, gain);
    assert(gain.remaining == block - retarget_frame);
    gain.retarget(target);
    assert(gain.ramp.previous == attained);
    apply_amplifier_block(state, settings, mono + retarget_frame, block - retarget_frame, gain);
    for (uint16_t frame = 0; frame < block; ++frame) {
        const float expected_gain = frame < retarget_frame ?
            start + (first_target - start) * (float(frame + 1) / block) :
            attained + (target - attained) * (float(frame - retarget_frame + 1) / block);
        assert(mono[frame] == (-0.2f * reference.value) * expected_gain);
        advance_filter_envelope(reference, settings, 1);
    }
    assert(state.value == reference.value && state.stage == reference.stage);
    assert(gain.remaining == retarget_frame);

    apply_envelope_action(state, settings, EnvelopeActionKind::release);
    apply_amplifier_block(state, settings, mono, block, gain);
    assert(state.stage == EnvelopeStage::inactive && gain.remaining == 0);
    for (uint16_t frame = settings.release.samples; frame < block; ++frame) assert(mono[frame] == 0);
}

SLATE_TEST(zero_time_and_generated_values) {
    EnvelopeState state{};
    constexpr EnvelopeControls immediate{{}, {}, {}, 0.25f};
    apply_envelope_action(state, immediate, EnvelopeActionKind::trigger);
    assert(state.stage == EnvelopeStage::sustain_hold && state.value == immediate.sustain);
    apply_envelope_action(state, immediate, EnvelopeActionKind::release);
    assert(state.stage == EnvelopeStage::inactive && state.value == 0);

    const auto& layout = slate_engine_parameter_layouts[SLATE_ENGINE_PARAMETER_ENGINE_SUB];
    slate_parameter_value values[SLATE_ENGINE_PARAMETER_SUB_COUNT];
    for (uint16_t i = 0; i < layout.count; ++i)
        assert(slate_parameter_default(static_cast<uint32_t>(layout.parameters[i] - slate_parameters),
                                       SLATE_CONTEXT_SUB_NEUTRAL, &values[i]));
    const auto& amp = slate_engine_envelope_bindings[SLATE_ENGINE_PARAMETER_ENGINE_SUB][SLATE_ENVELOPE_ROLE_AMP];
    values[amp.attack_index].continuous = 0;
    values[amp.decay_index].continuous = 0.125f;
    values[amp.release_index].continuous = 16;
    values[amp.sustain_index].continuous = 0.75f;
    PreparedEnvelopeControls prepared{};
    constexpr float test_rate = 1024;
    assert(prepare_envelope_controls(&layout, values, layout.count, 1, &prepared, test_rate));
    const auto& role = prepared.roles[SLATE_ENVELOPE_ROLE_AMP];
    assert(role.attack.samples == 0 && role.decay.samples == 128 && role.release.samples == 16384);
    assert(role.sustain == 0.75f);
    values[amp.release_index].continuous = NAN;
    assert(!prepare_envelope_controls(&layout, values, layout.count, 2, &prepared, test_rate));
    assert(role.release.samples == 16384);
}
}
