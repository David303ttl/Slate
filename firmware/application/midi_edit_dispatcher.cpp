/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "midi_edit_dispatcher.h"
#include "audio_block_timing.h"
#include "preset_bindings.h"
#include "saturating_counter.h"

namespace slate {
namespace {

constexpr uint8_t midi_edit_route_capacity = voice_allocation_timbre_count;

bool timbre_route_applies(uint32_t parameter, const slate_parameter_descriptor& descriptor,
                          const MidiEditRoute& route) {
    if (parameter == SLATE_PARAMETER_MORPH_AMOUNT) return route.engine_mask != 0;
    return descriptor.midi_scope == SLATE_PARAMETER_MIDI_SCOPE_TIMBRE &&
        route.engine_mask != 0 &&
        descriptor.nrpn_engine_mask != 0 &&
        (descriptor.nrpn_engine_mask & route.engine_mask) != 0;
}

uint16_t controller(const slate_midi_event& event) {
    return static_cast<uint16_t>(event.payload & SLATE_MIDI_DATA_MASK);
}

uint8_t controller_value(const slate_midi_event& event) {
    return static_cast<uint8_t>(event.payload >> SLATE_MIDI_DATA_BITS);
}

MidiEditTarget make_edit_target(const slate_midi_event& event, const MidiEditRoute& route, uint32_t parameter,
                                slate_parameter_value value, uint16_t wire, uint8_t wire_bits,
                                MidiEditKind kind) {
    MidiEditTarget target{};
    target.source = event;
    target.value = value;
    target.parameter = parameter;
    target.binding_generation = route.binding_generation;
    target.route_generation = route.route_generation;
    target.wire = wire;
    target.wire_bits = wire_bits;
    target.timbre = route.timbre;
    target.engine_mask = route.engine_mask;
    target.kind = kind;
    return target;
}

}

void MidiEditDispatcher::clear_channel(slate_midi_port port, uint8_t channel) {
    if (port >= SLATE_MIDI_PORT_COUNT || channel >= SLATE_MIDI_CHANNEL_COUNT) return;
    nrpn_[port][channel] = {};
    pairs_[port][channel] = {};
}

void MidiEditDispatcher::clear_source_edits(slate_midi_port port, uint32_t generation,
                                            bool retain_generation, uint16_t groups) {
    const uint32_t queued = pending_.size();
    for (uint32_t index = 0; index < queued; ++index) {
        MidiEditTarget target{};
        static_cast<void>(pending_.try_pop(target));
        const auto group = target.kind == MidiEditKind::nrpn ? preset::MidiGroup::parameter_cc : preset::MidiGroup::cc;
        const bool same_source = target.source.port == port && (groups & midi_group_bit(group)) != 0;
        const bool keep = !same_source ||
            (retain_generation && target.source.generation == generation);
        if (keep) static_cast<void>(pending_.try_push(target));
    }
    if ((groups & midi_group_bit(preset::MidiGroup::parameter_cc)) == 0) return;
    for (uint8_t index = static_cast<uint8_t>(performance_metrics_.pending); index != 0;) {
        const auto& source = performance_[--index].source;
        if (source.port == port && (!retain_generation || source.generation != generation))
            remove_performance_edit(index);
    }
}

void MidiEditDispatcher::retire_groups(slate_midi_port port, uint16_t disabled) {
    if ((disabled & midi_group_bit(preset::MidiGroup::parameter_cc)) != 0)
        for (auto& selector : nrpn_[port]) selector = {};
    if ((disabled & midi_group_bit(preset::MidiGroup::cc)) != 0)
        for (auto& latch : pairs_[port]) latch = {};
    if ((disabled & (midi_group_bit(preset::MidiGroup::cc) | midi_group_bit(preset::MidiGroup::parameter_cc))) != 0)
        clear_source_edits(port, 0, false, disabled);
}

void MidiEditDispatcher::synchronize_source(slate_midi_port port, uint32_t generation) {
    if (port >= SLATE_MIDI_PORT_COUNT) return;
    const bool changed = !source_generation_valid_[port] || source_generations_[port] != generation;
    if (!changed) return;
    source_generations_[port] = generation;
    source_generation_valid_[port] = true;
    for (uint8_t channel = 0; channel < SLATE_MIDI_CHANNEL_COUNT; ++channel)
        clear_channel(port, channel);
    clear_source_edits(port, generation, true, preset::midi_group_all);
}

void MidiEditDispatcher::reset_source(slate_midi_port port, uint32_t generation) {
    if (port >= SLATE_MIDI_PORT_COUNT) return;
    source_generations_[port] = generation;
    source_generation_valid_[port] = true;
    for (uint8_t channel = 0; channel < SLATE_MIDI_CHANNEL_COUNT; ++channel)
        clear_channel(port, channel);
    clear_source_edits(port, generation, false, preset::midi_group_all);
}

void MidiEditDispatcher::synchronize_channel(uint8_t channel, uint32_t generation) {
    if (channel >= SLATE_MIDI_CHANNEL_COUNT) return;
    if (channel_generation_valid_[channel] && channel_generations_[channel] == generation) return;
    channel_generations_[channel] = generation;
    channel_generation_valid_[channel] = true;
    fence_channel(channel);
}

void MidiEditDispatcher::fence_channel(uint8_t channel) {
    for (uint8_t port = 0; port < SLATE_MIDI_PORT_COUNT; ++port)
        clear_channel(static_cast<slate_midi_port>(port), channel);
}

bool MidiEditDispatcher::select_address(NrpnState& state, uint16_t address) {
    state.selection_valid = false;
    state.data_msb_valid = false;
    state.address = address;
    state.parameter = SLATE_PARAMETER_COUNT;
    state.index = 0;
    if (address >= SLATE_PARAMETER_NRPN_NULL_ADDRESS) return false;

    uint32_t parameter = SLATE_PARAMETER_COUNT;
    uint16_t index = 0;
    if (!slate_parameter_nrpn_binding(address, &parameter, &index) ||
        parameter >= SLATE_PARAMETER_COUNT) return false;
    const auto& descriptor = slate_parameters[parameter];
    if (!descriptor.midi_nrpn || descriptor.nrpn_span == 0 ||
        descriptor.midi_scope == SLATE_PARAMETER_MIDI_SCOPE_SYSTEM) return false;

    state.parameter = parameter;
    state.index = index;
    state.selection_valid = true;
    return true;
}

bool MidiEditDispatcher::enqueue_targets(const MidiEditTarget* targets, uint8_t count) {
    if (targets == nullptr || count == 0) return false;
    if (count > midi_edit_target_capacity - pending_.size()) {
        dropped_ = slate_saturating_increment(dropped_);
        return true;
    }
    for (uint8_t index = 0; index < count; ++index) {
        static_cast<void>(pending_.try_push(targets[index]));
    }
    if (pending_.size() > high_water_) high_water_ = pending_.size();
    return true;
}

bool MidiEditDispatcher::enqueue_cc(const slate_midi_event& event,
                                    const MidiEditRoute* routes, uint8_t route_count,
                                    uint8_t cc, uint8_t wire, PairLatch latch) {
    if (!slate_parameter_cc_defined(cc)) return false;
    if (routes == nullptr || route_count == 0 || route_count > midi_edit_route_capacity) return true;
    MidiEditTarget targets[midi_edit_route_capacity]{};
    uint8_t target_count = 0;
    for (uint8_t route_index = 0; route_index < route_count; ++route_index) {
        const auto& route = routes[route_index];
        if (route.timbre >= voice_allocation_timbre_count ||
            route.receive_channel != event.channel || route.engine_mask == 0) continue;
        uint32_t parameter = slate_parameter_cc_binding(route.engine_mask, cc);
        const bool pair = parameter == SLATE_PARAMETER_COUNT && latch.controller != 0;
        if (pair) parameter = slate_parameter_cc_pair_binding(route.engine_mask, latch.controller, cc);
        if (parameter == SLATE_PARAMETER_COUNT) continue;
        slate_parameter_value value{};
        if (pair) value.discrete = (latch.high << SLATE_PARAMETER_MIDI_COARSE_VALUE_BITS) | wire;
        if (pair ? !slate_parameter_validate(parameter, value) :
                   !slate_parameter_cc_route_value(parameter, cc, wire, &value)) continue;
        auto target = make_edit_target(event, route, parameter, value, wire,
                                       SLATE_PARAMETER_MIDI_COARSE_VALUE_BITS,
                                       pair ? MidiEditKind::cc_pair : MidiEditKind::cc);
        target.controller = cc;
        target.high_controller = pair ? latch.controller : 0;
        targets[target_count++] = target;
    }
    if (target_count == 0) return true;
    return enqueue_targets(targets, target_count);
}

bool MidiEditDispatcher::enqueue_nrpn(const slate_midi_event& event,
                                      const MidiEditRoute* routes, uint8_t route_count,
                                      uint16_t wire, uint8_t wire_bits, void* owner_context,
                                      MidiAcidSlotIdentityCapture capture_acid_slot) {
    if (routes == nullptr || route_count == 0 || route_count > midi_edit_route_capacity) return false;
    const auto& state = nrpn_[event.port][event.channel];
    if (!state.selection_valid || state.parameter >= SLATE_PARAMETER_COUNT) return true;
    const uint32_t parameter = state.parameter;
    const auto& descriptor = slate_parameters[parameter];
    slate_parameter_value value{};
    if (!slate_parameter_nrpn_value(parameter, wire, wire_bits, &value)) return true;
    if (descriptor.midi_scope != SLATE_PARAMETER_MIDI_SCOPE_TIMBRE &&
        parameter != SLATE_PARAMETER_MORPH_AMOUNT) {
        enqueue_performance(event, routes, route_count, state, value,
                            owner_context, capture_acid_slot);
        return true;
    }

    MidiEditTarget targets[midi_edit_route_capacity]{};
    uint8_t target_count = 0;
    for (uint8_t route_index = 0; route_index < route_count; ++route_index) {
        const auto& route = routes[route_index];
        if (route.timbre >= voice_allocation_timbre_count ||
            route.receive_channel != event.channel || !timbre_route_applies(parameter, descriptor, route)) continue;
        auto target = make_edit_target(event, route, parameter, value, wire, wire_bits, MidiEditKind::nrpn);
        target.address = state.address;
        target.index = state.index;
        targets[target_count++] = target;
    }
    if (target_count == 0) return true;
    return enqueue_targets(targets, target_count);
}

void MidiEditDispatcher::enqueue_performance(const slate_midi_event& event, const MidiEditRoute* routes,
                                             uint8_t route_count, const NrpnState& state,
                                             slate_parameter_value value, void* owner_context,
                                             MidiAcidSlotIdentityCapture capture_acid_slot) {
    MidiPerformanceEdit edit{};
    edit.source = event;
    edit.parameter = state.parameter;
    edit.index = state.index;
    edit.value = value;
    const auto& descriptor = slate_parameters[state.parameter];
    const auto domain = descriptor.nrpn_index_domain;
    const bool acid_indexed = domain == SLATE_PARAMETER_NRPN_INDEX_DOMAIN_ACID_SLOT ||
        domain == SLATE_PARAMETER_NRPN_INDEX_DOMAIN_ACID_PITCH_CELL ||
        domain == SLATE_PARAMETER_NRPN_INDEX_DOMAIN_ACID_TIME_CELL;
    const auto stride = descriptor.nrpn_index_slot_stride;
    const auto slot = acid_indexed && stride != 0 ? state.index / stride : acid_working_pattern_slot_count;
    for (uint8_t index = 0; index < route_count; ++index) {
        const auto& route = routes[index];
        if (route.timbre >= voice_allocation_timbre_count || route.receive_channel != event.channel) continue;
        auto& target = edit.targets[route.timbre];
        target.binding_generation = route.binding_generation;
        target.route_generation = route.route_generation;
        target.phrase_identity = route.phrase_identity;
        if (acid_indexed &&
            (slot >= acid_working_pattern_slot_count || capture_acid_slot == nullptr ||
             !capture_acid_slot(owner_context, route.timbre, static_cast<uint8_t>(slot),
                                target.acid_slot))) continue;
        edit.target_mask |= static_cast<uint8_t>(UINT8_C(1) << route.timbre);
    }
    if (edit.target_mask == 0) return;
    auto& metrics = performance_metrics_;
    if (metrics.pending == midi_performance_edit_capacity) {
        metrics.dropped = slate_saturating_increment(metrics.dropped);
        return;
    }
    performance_[metrics.pending++] = edit;
    if (metrics.pending > metrics.high_water) metrics.high_water = metrics.pending;
}

void MidiEditDispatcher::remove_performance_edit(uint8_t index) {
    --performance_metrics_.pending;
    if (index != performance_metrics_.pending) performance_[index] = performance_[performance_metrics_.pending];
}

void MidiEditDispatcher::retire_performance_edits(const MidiInputBoundary& boundary) {
    for (uint8_t index = static_cast<uint8_t>(performance_metrics_.pending); index != 0;)
        if (!boundary.accepts(performance_[--index].source)) remove_performance_edit(index);
}

uint8_t MidiEditDispatcher::next_performance_edit(const MidiBlockWindow& window) const {
    uint8_t best = midi_performance_edit_capacity;
    for (uint8_t index = 0; index < performance_metrics_.pending; ++index) {
        const auto& source = performance_[index].source;
        if (window.admits(source.capture_us) &&
            (best == midi_performance_edit_capacity || window.precedes(source, performance_[best].source)))
            best = index;
    }
    return best;
}

bool MidiEditDispatcher::accept(const slate_midi_event& event, const MidiEditRoute* routes,
                                uint8_t route_count, uint32_t channel_generation,
                                void* owner_context, MidiAcidSlotIdentityCapture capture_acid_slot) {
    if (event.port >= SLATE_MIDI_PORT_COUNT) return false;
    synchronize_source(static_cast<slate_midi_port>(event.port), event.generation);

    if (event.kind == SLATE_MIDI_SYSTEM_RESET) {
        reset_source(static_cast<slate_midi_port>(event.port), event.generation);
        return false;
    }

    if (event.kind != SLATE_MIDI_CONTROL || event.channel >= SLATE_MIDI_CHANNEL_COUNT) return false;
    synchronize_channel(event.channel, channel_generation);
    auto& state = nrpn_[event.port][event.channel];

    const uint8_t cc = static_cast<uint8_t>(controller(event));
    const uint8_t wire = controller_value(event);
    const auto latch = pairs_[event.port][event.channel];
    pairs_[event.port][event.channel] = {};
    if (cc == SLATE_MIDI_CC_RPN_MSB || cc == SLATE_MIDI_CC_RPN_LSB ||
        cc == SLATE_MIDI_CC_RESET_ALL_CONTROLLERS) {
        clear_channel(static_cast<slate_midi_port>(event.port), event.channel);
        return true;
    }
    if (cc == SLATE_MIDI_CC_BANK_SELECT_MSB || cc == SLATE_MIDI_CC_BANK_SELECT_LSB ||
        cc >= SLATE_MIDI_CC_ALL_SOUND_OFF) return false;

    if (cc == SLATE_MIDI_CC_DATA_INCREMENT || cc == SLATE_MIDI_CC_DATA_DECREMENT) return true;

    if (cc == SLATE_MIDI_CC_NRPN_MSB || cc == SLATE_MIDI_CC_NRPN_LSB) {
        state.selection_valid = false;
        state.data_msb_valid = false;
        const bool is_msb = cc == SLATE_MIDI_CC_NRPN_MSB;
        const bool other_half_valid = is_msb ? state.pending_lsb_valid : state.pending_msb_valid;
        if (!other_half_valid) {
            if (is_msb) {
                state.pending_msb = wire;
                state.pending_msb_valid = true;
            } else {
                state.pending_lsb = wire;
                state.pending_lsb_valid = true;
            }
            return true;
        }
        const uint8_t address_msb = is_msb ? wire : state.pending_msb;
        const uint8_t address_lsb = is_msb ? state.pending_lsb : wire;
        state.pending_msb_valid = false;
        state.pending_lsb_valid = false;
        const uint16_t address = static_cast<uint16_t>(
            (static_cast<uint16_t>(address_msb) << SLATE_MIDI_DATA_BITS) | address_lsb);
        static_cast<void>(select_address(state, address));
        return true;
    }

    if (cc == SLATE_MIDI_CC_DATA_ENTRY_MSB || cc == SLATE_MIDI_CC_DATA_ENTRY_LSB) {
        if (state.pending_msb_valid || state.pending_lsb_valid) {
            state.pending_msb_valid = false;
            state.pending_lsb_valid = false;
            state.data_msb_valid = false;
            return true;
        }
        if (!state.selection_valid || state.parameter >= SLATE_PARAMETER_COUNT) return true;
        const auto& descriptor = slate_parameters[state.parameter];
        if (cc == SLATE_MIDI_CC_DATA_ENTRY_MSB) {
            state.data_msb = wire;
            state.data_msb_valid = descriptor.nrpn_value_bits == SLATE_PARAMETER_MIDI_FINE_VALUE_BITS;
            if (descriptor.nrpn_requires_fine) return true;
            return enqueue_nrpn(event, routes, route_count, wire,
                                SLATE_PARAMETER_MIDI_COARSE_VALUE_BITS, owner_context, capture_acid_slot);
        }
        if (descriptor.nrpn_value_bits != SLATE_PARAMETER_MIDI_FINE_VALUE_BITS ||
            !state.data_msb_valid) return true;
        const uint16_t fine_wire = static_cast<uint16_t>(
            (static_cast<uint16_t>(state.data_msb) << SLATE_MIDI_DATA_BITS) | wire);
        return enqueue_nrpn(event, routes, route_count, fine_wire,
                            SLATE_PARAMETER_MIDI_FINE_VALUE_BITS, owner_context, capture_acid_slot);
    }

    if (event.priority != SLATE_MIDI_EVENT_PRIORITY_CONTROL) return false;
    for (const auto& pair : slate_parameter_cc_pairs)
        if (pair.high_cc == cc) pairs_[event.port][event.channel] = {cc, wire};
    return enqueue_cc(event, routes, route_count, cc, wire, latch);
}

bool MidiEditDispatcher::target_current(const MidiEditTarget& target,
                                        const MidiEditRoute* routes,
                                        uint8_t route_count) const {
    if (routes == nullptr || target.timbre >= voice_allocation_timbre_count) return false;
    const slate_parameter_descriptor* descriptor = nullptr;
    if (target.kind == MidiEditKind::nrpn) {
        uint32_t parameter = SLATE_PARAMETER_COUNT;
        uint16_t index = 0;
        if (!slate_parameter_nrpn_binding(target.address, &parameter, &index) ||
            parameter != target.parameter || index != target.index || parameter >= SLATE_PARAMETER_COUNT)
            return false;
        descriptor = &slate_parameters[parameter];
        if (!descriptor->midi_nrpn || descriptor->nrpn_span == 0 ||
            (descriptor->midi_scope != SLATE_PARAMETER_MIDI_SCOPE_TIMBRE &&
             target.parameter != SLATE_PARAMETER_MORPH_AMOUNT))
            return false;
    }

    for (uint8_t route_index = 0; route_index < route_count; ++route_index) {
        const auto& route = routes[route_index];
        if (route.timbre != target.timbre || route.receive_channel != target.source.channel ||
            route.binding_generation != target.binding_generation ||
            route.route_generation != target.route_generation || route.engine_mask != target.engine_mask)
            continue;
        if (target.kind == MidiEditKind::cc)
            return slate_parameter_cc_binding(route.engine_mask, target.controller) == target.parameter;
        if (target.kind == MidiEditKind::cc_pair)
            return slate_parameter_cc_pair_binding(route.engine_mask, target.high_controller, target.controller) ==
                target.parameter;
        return descriptor != nullptr && timbre_route_applies(target.parameter, *descriptor, route);
    }
    return false;
}

bool MidiEditDispatcher::take_next(MidiEditTarget& target, const MidiEditRoute* routes,
                                   uint8_t route_count) {
    MidiEditTarget candidate{};
    while (pending_.try_pop(candidate)) {
        if (target_current(candidate, routes, route_count)) {
            target = candidate;
            return true;
        }
    }
    return false;
}

MidiEditMetrics MidiEditDispatcher::metrics() const {
    return {pending_.size(), high_water_, dropped_};
}

}
