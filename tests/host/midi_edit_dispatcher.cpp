/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "host_test.h"
#include <cassert>
#include <cstdint>
#include <initializer_list>
#include <cstdio>

#include "midi_edit_dispatcher.h"

namespace {

slate::MidiEditRoute route(uint8_t timbre, uint8_t engine, uint8_t channel,
                           uint32_t binding_generation = 1,
                           uint32_t route_generation = 1) {
    return {timbre, engine, channel, binding_generation, route_generation};
}

slate_midi_event control(uint8_t port, uint8_t channel, uint8_t cc, uint8_t value,
                         uint64_t sequence, uint32_t generation = 1) {
    return {generation, static_cast<uint32_t>(sequence), sequence,
            static_cast<uint16_t>(cc | (static_cast<uint16_t>(value) << SLATE_MIDI_DATA_BITS)),
            port, channel, SLATE_MIDI_CONTROL, SLATE_MIDI_EVENT_PRIORITY_CONTROL, 0};
}

void select(slate::MidiEditDispatcher& dispatcher, const slate::MidiEditRoute* routes,
            uint8_t route_count, slate_midi_port port, uint8_t channel,
            uint16_t address, uint64_t& sequence, uint32_t channel_generation = 1) {
    const auto msb = static_cast<uint8_t>(address >> SLATE_MIDI_DATA_BITS);
    const auto lsb = static_cast<uint8_t>(address & SLATE_MIDI_DATA_MASK);
    assert(dispatcher.accept(control(port, channel, SLATE_MIDI_CC_NRPN_MSB, msb, sequence++),
                             routes, route_count, channel_generation));
    assert(dispatcher.accept(control(port, channel, SLATE_MIDI_CC_NRPN_LSB, lsb, sequence++),
                             routes, route_count, channel_generation));
}

SLATE_TEST(direct_cc_dispatch_and_engine_applicability) {
    slate::MidiEditDispatcher dispatcher{};
    slate::MidiEditRoute routes[] = {
        route(0, SLATE_PARAMETER_ENGINE_SUB, 0),
        route(1, SLATE_PARAMETER_ENGINE_ACID, 0)
    };
    const auto glide_cc = slate_parameters[SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_PORTAMENTO_TIME].cc[0];
    auto event = control(SLATE_MIDI_DIN, 0, glide_cc, 64, 1);
    assert(dispatcher.accept(event, routes, 2, 1));
    auto metrics = dispatcher.metrics();
    assert(metrics.pending == 1 && metrics.high_water == 1 && metrics.dropped == 0);

    slate::MidiEditTarget target{};
    assert(dispatcher.take_next(target, routes, 2));
    assert(target.kind == slate::MidiEditKind::cc && target.timbre == 0 &&
           target.parameter == SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_PORTAMENTO_TIME &&
           target.controller == glide_cc && target.source.capture_us == event.capture_us);
    assert(!dispatcher.take_next(target, routes, 2));

    routes[1] = route(1, SLATE_PARAMETER_ENGINE_SUB, 0);
    event.acceptance_sequence = 2;
    assert(dispatcher.accept(event, routes, 2, 1));
    assert(dispatcher.metrics().pending == 2);
    assert(dispatcher.take_next(target, routes, 2) && target.timbre == 0);
    assert(dispatcher.take_next(target, routes, 2) && target.timbre == 1);

    routes[0] = route(0, SLATE_PARAMETER_ENGINE_ACID, 0);
    routes[1] = route(1, SLATE_PARAMETER_ENGINE_ACID, 0);
    event = control(SLATE_MIDI_DIN, 0, glide_cc, 64, 3);
    assert(dispatcher.accept(event, routes, 2, 1));
    assert(dispatcher.metrics().pending == 0);
    event = control(SLATE_MIDI_DIN, 0, SLATE_MIDI_CC_MOD_WHEEL, 64, 4);
    assert(!dispatcher.accept(event, routes, 2, 1));
}

SLATE_TEST(engine_cc_value_domains) {
    for (uint32_t field = 0; field < SLATE_PARAMETER_COUNT; ++field) {
        const auto& p = slate_parameters[field];
        if (!p.midi_nrpn || p.midi_scope != SLATE_PARAMETER_MIDI_SCOPE_TIMBRE) continue;
        for (size_t i = 0; i < p.cc_count; ++i) {
            const auto cc = p.cc[i];
            for (const auto engine : {SLATE_PARAMETER_ENGINE_SUB, SLATE_PARAMETER_ENGINE_ACID}) {
                if (p.nrpn_engine_mask & engine)
                    assert(slate_parameter_cc_binding(engine, cc) == field);
            }
            float previous = p.minimum;
            for (unsigned wire = 0; wire <= SLATE_MIDI_DATA_MASK; ++wire) {
                slate_parameter_value value{};
                const bool valid = slate_parameter_cc_route_value(field, cc, wire, &value);
                if (p.type == SLATE_PARAMETER_ENUM && !(p.cc_switch_values && cc == p.cc_switch_controller)) {
                    size_t choice = 0;
                    while (choice < p.choice_count && p.choices[choice].nrpn_code != wire) ++choice;
                    assert(valid == (choice < p.choice_count));
                    if (valid) assert(value.discrete == static_cast<int32_t>(choice));
                    continue;
                }
                assert(valid && slate_parameter_validate(field, value));
                if (p.type == SLATE_PARAMETER_ENUM) continue;
                const float native = p.type == SLATE_PARAMETER_CONTINUOUS
                    ? value.continuous : static_cast<float>(value.discrete);
                assert(native >= previous);
                if (wire == 0) assert(native == p.minimum);
                if (wire == SLATE_MIDI_DATA_MASK) assert(native == p.maximum);
                if (wire == 64 && p.minimum < 0 && p.maximum > 0) assert(native == 0);
                previous = native;
            }
        }
    }
    for (unsigned cc = SLATE_MIDI_CC_ALL_SOUND_OFF; cc <= SLATE_MIDI_DATA_MASK; ++cc) {
        assert(!slate_parameter_cc_defined(cc));
        assert(slate_parameter_cc_binding(SLATE_PARAMETER_ENGINE_SUB, cc) == SLATE_PARAMETER_COUNT);
        assert(slate_parameter_cc_binding(SLATE_PARAMETER_ENGINE_ACID, cc) == SLATE_PARAMETER_COUNT);
    }
}

SLATE_TEST(shared_channel_engine_controls) {
    const slate::MidiEditRoute routes[] = {
        route(0, SLATE_PARAMETER_ENGINE_SUB, 0), route(1, SLATE_PARAMETER_ENGINE_ACID, 0)
    };
    const auto cutoff_cc = slate_parameters[SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF].cc[0];
    const auto cutoff_max = slate_parameters[SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF].maximum;
    const auto lfo_rate_cc = slate_parameters[SLATE_PARAMETER_MOD_LFO_1_RATE].cc[0];
    const auto lfo_rate_max = slate_parameters[SLATE_PARAMETER_MOD_LFO_1_RATE].maximum;
    const auto& porta_desc = slate_parameters[SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_PORTAMENTO_MODE];
    uint8_t porta_cc = 0;
    for (size_t i = 0; i < porta_desc.cc_count; ++i)
        if (!porta_desc.cc_switch_values || porta_desc.cc[i] != porta_desc.cc_switch_controller)
            porta_cc = porta_desc.cc[i];
    assert(porta_cc != 0);
    const auto porta_auto = static_cast<uint8_t>(
        porta_desc.choices[SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_PORTAMENTO_MODE_AUTO].nrpn_code);
    for (auto port : {SLATE_MIDI_DIN, SLATE_MIDI_USB}) {
        slate::MidiEditDispatcher dispatcher{};
        slate::MidiEditTarget target{};
        assert(dispatcher.accept(control(port, 0, cutoff_cc, 127, 1), routes, 2, 1));
        assert(dispatcher.take_next(target, routes, 2) && target.timbre == 0 &&
               target.parameter == SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF && target.value.continuous == cutoff_max);
        assert(dispatcher.take_next(target, routes, 2) && target.timbre == 1 &&
               target.parameter == SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF && target.value.continuous == cutoff_max);
        assert(dispatcher.accept(control(port, 0, lfo_rate_cc, 127, 2), routes, 2, 1));
        for (uint8_t timbre = 0; timbre < 2; ++timbre)
            assert(dispatcher.take_next(target, routes, 2) && target.timbre == timbre &&
                   target.parameter == SLATE_PARAMETER_MOD_LFO_1_RATE && target.value.continuous == lfo_rate_max);
        assert(!dispatcher.take_next(target, routes, 2));
        assert(dispatcher.accept(control(port, 0, porta_cc, porta_auto, 3), routes, 2, 1));
        assert(dispatcher.take_next(target, routes, 2) && target.timbre == 0 &&
               target.value.discrete == SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_PORTAMENTO_MODE_AUTO);
        assert(!dispatcher.take_next(target, routes, 2));
    }
}

SLATE_TEST(selectors_are_scoped_by_port_and_channel) {
    slate::MidiEditDispatcher dispatcher{};
    const slate::MidiEditRoute routes[] = {route(0, SLATE_PARAMETER_ENGINE_SUB, 0)};
    const auto address_a = static_cast<uint16_t>(
        slate_parameters[SLATE_PARAMETER_ENGINE_SUB_OSC_SAW_LEVEL].nrpn_address);
    const auto address_b = static_cast<uint16_t>(
        slate_parameters[SLATE_PARAMETER_MOD_ROUTE_08_DEPTH].nrpn_address);
    uint64_t sequence = 1;
    select(dispatcher, routes, 1, SLATE_MIDI_DIN, 0, address_a, sequence);
    select(dispatcher, routes, 1, SLATE_MIDI_USB, 0, address_b, sequence);
    assert(dispatcher.accept(control(SLATE_MIDI_DIN, 0, SLATE_MIDI_CC_DATA_ENTRY_MSB,
                                    32, sequence++), routes, 1, 1));
    assert(dispatcher.accept(control(SLATE_MIDI_USB, 0, SLATE_MIDI_CC_DATA_ENTRY_MSB,
                                    65, sequence++), routes, 1, 1));

    slate::MidiEditTarget target{};
    assert(dispatcher.take_next(target, routes, 1));
    assert(target.source.port == SLATE_MIDI_DIN &&
           target.parameter == SLATE_PARAMETER_ENGINE_SUB_OSC_SAW_LEVEL);
    slate_parameter_value expected{};
    assert(slate_parameter_nrpn_value(target.parameter, 32,
                                      SLATE_PARAMETER_MIDI_COARSE_VALUE_BITS, &expected));
    assert(target.value.continuous == expected.continuous);
    assert(dispatcher.take_next(target, routes, 1));
    assert(target.source.port == SLATE_MIDI_USB &&
           target.parameter == SLATE_PARAMETER_MOD_ROUTE_08_DEPTH);
    assert(!dispatcher.take_next(target, routes, 1));
}

SLATE_TEST(selector_order_repeats_and_null_are_resolved) {
    slate::MidiEditDispatcher dispatcher{};
    const slate::MidiEditRoute routes[] = {route(0, SLATE_PARAMETER_ENGINE_SUB, 0)};
    const auto saw_address = static_cast<uint16_t>(
        slate_parameters[SLATE_PARAMETER_ENGINE_SUB_OSC_SAW_LEVEL].nrpn_address);
    const auto step_address = static_cast<uint16_t>(
        slate_parameters[SLATE_PARAMETER_MOD_SEQUENCE_STEP_16].nrpn_address);
    uint64_t sequence = 1;
    assert(dispatcher.accept(control(SLATE_MIDI_DIN, 0, SLATE_MIDI_CC_NRPN_LSB,
        static_cast<uint8_t>(step_address & SLATE_MIDI_DATA_MASK), sequence++), routes, 1, 1));
    assert(dispatcher.accept(control(SLATE_MIDI_DIN, 0, SLATE_MIDI_CC_NRPN_LSB,
        static_cast<uint8_t>(saw_address & SLATE_MIDI_DATA_MASK), sequence++), routes, 1, 1));
    assert(dispatcher.accept(control(SLATE_MIDI_DIN, 0, SLATE_MIDI_CC_NRPN_MSB,
        static_cast<uint8_t>(saw_address >> SLATE_MIDI_DATA_BITS), sequence++), routes, 1, 1));
    assert(dispatcher.accept(control(SLATE_MIDI_DIN, 0, SLATE_MIDI_CC_DATA_ENTRY_MSB,
                                    32, sequence++), routes, 1, 1));
    slate::MidiEditTarget target{};
    assert(dispatcher.take_next(target, routes, 1) &&
           target.parameter == SLATE_PARAMETER_ENGINE_SUB_OSC_SAW_LEVEL);

    select(dispatcher, routes, 1, SLATE_MIDI_DIN, 0,
           SLATE_PARAMETER_NRPN_NULL_ADDRESS, sequence);
    assert(dispatcher.accept(control(SLATE_MIDI_DIN, 0, SLATE_MIDI_CC_DATA_ENTRY_MSB,
                                    64, sequence++), routes, 1, 1));
    select(dispatcher, routes, 1, SLATE_MIDI_DIN, 0,
           static_cast<uint16_t>(SLATE_PARAMETER_NRPN_NULL_ADDRESS - 1u), sequence);
    assert(dispatcher.accept(control(SLATE_MIDI_DIN, 0, SLATE_MIDI_CC_DATA_ENTRY_MSB,
                                    64, sequence++), routes, 1, 1));
    assert(!dispatcher.take_next(target, routes, 1));
}

SLATE_TEST(selector_cancellation_and_source_reset) {
    slate::MidiEditDispatcher dispatcher{};
    const slate::MidiEditRoute routes[] = {route(0, SLATE_PARAMETER_ENGINE_SUB, 0)};
    const auto address = static_cast<uint16_t>(
        slate_parameters[SLATE_PARAMETER_ENGINE_SUB_OSC_SAW_LEVEL].nrpn_address);
    uint64_t sequence = 1;
    select(dispatcher, routes, 1, SLATE_MIDI_DIN, 0, address, sequence);
    assert(dispatcher.accept(control(SLATE_MIDI_DIN, 0, SLATE_MIDI_CC_DATA_ENTRY_MSB,
                                    31, sequence++), routes, 1, 1));
    assert(dispatcher.accept(control(SLATE_MIDI_DIN, 0, SLATE_MIDI_CC_RPN_MSB,
                                    0, sequence++), routes, 1, 1));
    assert(dispatcher.accept(control(SLATE_MIDI_DIN, 0, SLATE_MIDI_CC_DATA_ENTRY_MSB,
                                    93, sequence++), routes, 1, 1));
    assert(dispatcher.metrics().pending == 1);
    dispatcher.reset_source(SLATE_MIDI_DIN, 1);
    assert(dispatcher.metrics().pending == 0);

    select(dispatcher, routes, 1, SLATE_MIDI_DIN, 0, address, sequence);
    dispatcher.synchronize_source(SLATE_MIDI_DIN, 2);
    assert(dispatcher.metrics().pending == 0);
    assert(dispatcher.accept(control(SLATE_MIDI_DIN, 0, SLATE_MIDI_CC_DATA_ENTRY_MSB,
                                    92, sequence++, 2), routes, 1, 1));
    assert(dispatcher.metrics().pending == 0);

    uint32_t parameter = SLATE_PARAMETER_COUNT;
    uint16_t index = 0;
    assert(!slate_parameter_nrpn_binding(SLATE_PARAMETER_NRPN_NULL_ADDRESS - 1u,
                                         &parameter, &index));
    select(dispatcher, routes, 1, SLATE_MIDI_DIN, 0,
           static_cast<uint16_t>(SLATE_PARAMETER_NRPN_NULL_ADDRESS - 1u), sequence);
    assert(dispatcher.accept(control(SLATE_MIDI_DIN, 0, SLATE_MIDI_CC_DATA_ENTRY_MSB,
                                    47, sequence++, 2), routes, 1, 1));
    assert(dispatcher.metrics().pending == 0);

    select(dispatcher, routes, 1, SLATE_MIDI_DIN, 0, address, sequence);
    slate_midi_event system_reset{2, 0, sequence++, 0, SLATE_MIDI_DIN,
        SLATE_MIDI_NO_CHANNEL, SLATE_MIDI_SYSTEM_RESET,
        SLATE_MIDI_EVENT_PRIORITY_PROTECTED, 0};
    assert(!dispatcher.accept(system_reset, routes, 1, 1));
    assert(dispatcher.metrics().pending == 0);
}

SLATE_TEST(system_reset_clears_only_its_source_and_requires_reselection) {
    slate::MidiEditDispatcher dispatcher{};
    const slate::MidiEditRoute routes[] = {route(0, SLATE_PARAMETER_ENGINE_SUB, 0)};
    const auto address = static_cast<uint16_t>(
        slate_parameters[SLATE_PARAMETER_ENGINE_SUB_OSC_SAW_LEVEL].nrpn_address);
    uint64_t sequence = 1;
    select(dispatcher, routes, 1, SLATE_MIDI_DIN, 0, address, sequence);
    select(dispatcher, routes, 1, SLATE_MIDI_USB, 0, address, sequence);
    assert(dispatcher.accept(control(SLATE_MIDI_DIN, 0, SLATE_MIDI_CC_DATA_ENTRY_MSB,
                                    24, sequence++), routes, 1, 1));
    assert(dispatcher.accept(control(SLATE_MIDI_USB, 0, SLATE_MIDI_CC_DATA_ENTRY_MSB,
                                    72, sequence++), routes, 1, 1));
    assert(dispatcher.metrics().pending == 2);

    const slate_midi_event system_reset{1, 0, sequence++, 0, SLATE_MIDI_DIN,
        SLATE_MIDI_NO_CHANNEL, SLATE_MIDI_SYSTEM_RESET,
        SLATE_MIDI_EVENT_PRIORITY_PROTECTED, 0};
    assert(!dispatcher.accept(system_reset, routes, 1, 1));
    assert(dispatcher.metrics().pending == 1);
    slate::MidiEditTarget target{};
    assert(dispatcher.take_next(target, routes, 1) && target.source.port == SLATE_MIDI_USB);
    assert(!dispatcher.take_next(target, routes, 1));

    assert(dispatcher.accept(control(SLATE_MIDI_DIN, 0, SLATE_MIDI_CC_DATA_ENTRY_MSB,
                                    96, sequence++), routes, 1, 1));
    assert(dispatcher.metrics().pending == 0);
    select(dispatcher, routes, 1, SLATE_MIDI_DIN, 0, address, sequence);
    assert(dispatcher.accept(control(SLATE_MIDI_DIN, 0, SLATE_MIDI_CC_DATA_ENTRY_MSB,
                                    96, sequence++), routes, 1, 1));
    assert(dispatcher.take_next(target, routes, 1) && target.source.port == SLATE_MIDI_DIN);
}

SLATE_TEST(ordered_cc_pairs_select_banks) {
    const uint8_t high = slate_parameter_cc_pairs[0].high_cc;
    const uint8_t low = slate_parameter_cc_pairs[0].low_cc;
    const slate::MidiEditRoute routes[] = {route(0, SLATE_PARAMETER_ENGINE_WAVETABLE, 0)};
    slate::MidiEditTarget target{};
    uint64_t sequence = 1;
    uint32_t channel_generation = 1;
    slate::MidiEditDispatcher dispatcher{};
    const auto send = [&](uint8_t cc, uint8_t value, uint32_t generation = 1) {
        assert(dispatcher.accept(control(SLATE_MIDI_DIN, 0, cc, value, sequence++, generation), routes, 1,
                                 channel_generation));
    };
    const auto selects = [&](int32_t number) {
        return dispatcher.take_next(target, routes, 1) && target.kind == slate::MidiEditKind::cc_pair &&
            target.parameter == SLATE_PARAMETER_ENGINE_WT_OSC1_BANK && target.value.discrete == number &&
            !dispatcher.take_next(target, routes, 1);
    };
    for (const int32_t number : {0, 127, 128, 255}) {
        send(high, static_cast<uint8_t>(number >> SLATE_MIDI_DATA_BITS));
        send(low, static_cast<uint8_t>(number & SLATE_MIDI_DATA_MASK));
        assert(selects(number));
    }
    // One high half arms one selection.
    send(low, 1);
    assert(dispatcher.metrics().pending == 0);
    send(high, 2);
    send(low, 1);
    assert(dispatcher.metrics().pending == 0);
    send(high, 0);
    dispatcher.interrupt_pair(SLATE_MIDI_DIN, 0);
    send(low, 1);
    assert(dispatcher.metrics().pending == 0);
    // A new channel or source generation discards the latch.
    send(high, 0);
    ++channel_generation;
    send(low, 1);
    assert(dispatcher.metrics().pending == 0);
    send(high, 0);
    dispatcher.synchronize_source(SLATE_MIDI_DIN, 2);
    send(low, 1, 2);
    assert(dispatcher.metrics().pending == 0);
    // The pair belongs to the CC group. Closing the NRPN group leaves the latch and the queued edit alone.
    const auto cc = slate::midi_group_bit(slate::preset::MidiGroup::cc),
               nrpn = slate::midi_group_bit(slate::preset::MidiGroup::parameter_cc);
    send(high, 1, 2);
    dispatcher.retire_groups(SLATE_MIDI_DIN, nrpn);
    send(low, 1, 2);
    dispatcher.retire_groups(SLATE_MIDI_DIN, nrpn);
    assert(selects(129));
    send(high, 1, 2);
    dispatcher.retire_groups(SLATE_MIDI_DIN, cc);
    send(low, 1, 2);
    assert(dispatcher.metrics().pending == 0);
    send(high, 1, 2);
    send(low, 1, 2);
    dispatcher.retire_groups(SLATE_MIDI_DIN, cc);
    assert(dispatcher.metrics().pending == 0);
}

SLATE_TEST(stale_targets_and_atomic_overload) {
    slate::MidiEditDispatcher dispatcher{};
    slate::MidiEditRoute routes[] = {route(0, SLATE_PARAMETER_ENGINE_SUB, 0),
                                     route(1, SLATE_PARAMETER_ENGINE_SUB, 0)};
    auto changed = route(0, SLATE_PARAMETER_ENGINE_SUB, 0, 1, 2);
    slate::MidiEditTarget target{};
    const auto attack = control(SLATE_MIDI_DIN, 0,
                                slate_parameters[SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_PORTAMENTO_TIME].cc[0], 64, 1);
    assert(dispatcher.accept(attack, routes, 1, 1));
    assert(!dispatcher.take_next(target, &changed, 1));
    assert(dispatcher.metrics().pending == 0);

    const auto address = static_cast<uint16_t>(
        slate_parameters[SLATE_PARAMETER_ENGINE_SUB_OSC_SAW_LEVEL].nrpn_address);
    uint64_t sequence = 2;
    routes[0] = route(0, SLATE_PARAMETER_ENGINE_SUB, 0);
    select(dispatcher, routes, 1, SLATE_MIDI_DIN, 0, address, sequence);
    for (uint32_t index = 0; index < slate::midi_edit_target_capacity - 1u; ++index)
        assert(dispatcher.accept(control(SLATE_MIDI_DIN, 0, SLATE_MIDI_CC_DATA_ENTRY_MSB,
            static_cast<uint8_t>(index), sequence++), routes, 1, 1));
    routes[1] = route(1, SLATE_PARAMETER_ENGINE_SUB, 0);
    assert(dispatcher.accept(control(SLATE_MIDI_DIN, 0, SLATE_MIDI_CC_DATA_ENTRY_MSB,
                                    40, sequence++), routes, 2, 1));
    assert(dispatcher.metrics().pending == slate::midi_edit_target_capacity - 1u &&
           dispatcher.metrics().dropped == 1);
}

}
