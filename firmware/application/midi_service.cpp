/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "saturating_counter.h"
#include "midi_service.h"
#include "preset_bindings.h"
#include "audio_block_timing.h"
#include "interrupts.h"
namespace slate {
namespace {
constexpr int32_t input_freshness_timeout_us = 100000;
constexpr uint8_t usb_cin_mask = 15;
constexpr uint32_t usb_cin_count = usb_cin_mask + 1;
constexpr uint8_t usb_payload_bytes[usb_cin_count] = {0,0,2,3,3,1,2,3,3,3,3,3,2,2,3,1};

bool capture_expired(uint32_t now_us, uint32_t capture_us) {
    // A capture IRQ can run after the caller samples now_us.
    return static_cast<int32_t>(now_us - capture_us) >= input_freshness_timeout_us;
}

uint8_t data_length(uint8_t status) {
    if (status < SLATE_MIDI_SYSEX_START) {
        const uint8_t family = status & SLATE_MIDI_FAMILY_MASK;
        return family == SLATE_MIDI_PROGRAM || family == SLATE_MIDI_PRESSURE ? 1 : midi_message_data_bytes;
    }
    if (status == SLATE_MIDI_SONG_POSITION) return midi_message_data_bytes;
    if (status == SLATE_MIDI_TIME_CODE || status == SLATE_MIDI_SONG_SELECT) return 1;
    return 0;
}

bool realtime(uint8_t status) {
    return status == SLATE_MIDI_CLOCK || status == SLATE_MIDI_START || status == SLATE_MIDI_CONTINUE ||
        status == SLATE_MIDI_STOP || status == SLATE_MIDI_ACTIVE_SENSING || status == SLATE_MIDI_SYSTEM_RESET;
}

bool scoped_safety(const slate_midi_event& event) {
    if (event.kind == SLATE_MIDI_SYSTEM_RESET) return true;
    if (event.kind != SLATE_MIDI_CONTROL) return false;
    const auto cc = event.payload & SLATE_MIDI_DATA_MASK;
    return cc == SLATE_MIDI_CC_ALL_SOUND_OFF || cc == SLATE_MIDI_CC_ALL_NOTES_OFF ||
           cc == SLATE_MIDI_CC_RESET_ALL_CONTROLLERS;
}

preset::MidiGroup midi_message_group(const slate_midi_event& event) {
    using Group = preset::MidiGroup;
    switch (event.kind) {
    case SLATE_MIDI_NOTE_ON:
    case SLATE_MIDI_NOTE_OFF: return Group::notes;
    case SLATE_MIDI_POLY_PRESSURE:
    case SLATE_MIDI_PRESSURE: return Group::pressure;
    case SLATE_MIDI_PITCH: return Group::bend;
    case SLATE_MIDI_PROGRAM: return Group::program;
    case SLATE_MIDI_CLOCK: return Group::clock;
    case SLATE_MIDI_START:
    case SLATE_MIDI_CONTINUE:
    case SLATE_MIDI_STOP:
    case SLATE_MIDI_SONG_POSITION: return Group::transport;
    case SLATE_MIDI_CONTROL:
        switch (event.payload & SLATE_MIDI_DATA_MASK) {
        case SLATE_MIDI_CC_BANK_SELECT_MSB:
        case SLATE_MIDI_CC_BANK_SELECT_LSB: return Group::program;
        case SLATE_MIDI_CC_SUSTAIN: return Group::sustain;
        case SLATE_MIDI_CC_DATA_ENTRY_MSB:
        case SLATE_MIDI_CC_DATA_ENTRY_LSB:
        case SLATE_MIDI_CC_DATA_INCREMENT:
        case SLATE_MIDI_CC_DATA_DECREMENT:
        case SLATE_MIDI_CC_NRPN_LSB:
        case SLATE_MIDI_CC_NRPN_MSB:
        case SLATE_MIDI_CC_RPN_LSB:
        case SLATE_MIDI_CC_RPN_MSB: return Group::parameter_cc;
        default: return Group::cc;
        }
    default: return Group::system;
    }
}
}

bool MidiService::allows(const slate_midi_event& event) const {
    if (scoped_safety(event)) return true;
    return allows_group(static_cast<slate_midi_port>(event.port), midi_group_bit(midi_message_group(event)), event.capture_us);
}

bool MidiService::allows_group(slate_midi_port port, uint16_t bit, uint32_t first_us) const {
    const auto& filter = filters_[port];
    return (filter.groups & bit) != 0 && ((filter.fenced & bit) == 0 ||
        static_cast<int32_t>(first_us - filter.since_us[__builtin_ctz(bit)]) > 0);
}

uint16_t MidiService::set_rx_groups(slate_midi_port port, uint16_t groups, uint32_t now_us) {
    auto& filter = filters_[port];
    const uint16_t disabled = filter.groups & ~groups;
    const uint16_t enabled = groups & ~filter.groups;
    filter.groups = groups;
    fence_groups(port, enabled, now_us);
    if (disabled != 0) {
        const auto retire = [&](auto& queue) {
            for (auto remaining = queue.size(); remaining != 0; --remaining) {
                slate_midi_event event;
                (void)queue.try_pop(event);
                if (allows(event)) (void)queue.try_push(event);
            }
        };
        retire(queues_[port]);
        retire(protected_events_[port]);
    }
    return disabled;
}

void MidiService::fence_groups(slate_midi_port port, uint16_t groups, uint32_t now_us) {
    auto& filter = filters_[port];
    filter.fenced |= groups;
    for (; groups; groups &= groups - 1) filter.since_us[__builtin_ctz(groups)] = now_us;
}

struct MidiServiceAccess {
    using Parser = MidiService::Parser;

    static void clear_message(Parser& parser) {
        parser.first_capture_us = 0;
        parser.sysex_last_us = 0;
        parser.sysex_bytes = 0;
        parser.status = 0;
        parser.size = 0;
        parser.data[0] = 0;
        parser.data[1] = 0;
        parser.sysex = false;
        parser.explicit_status = false;
    }

    static void notify_source_reset(const MidiControlConsumer* controls,
                                    slate_midi_port port, uint32_t generation) {
        if (controls != nullptr && controls->reset_source != nullptr)
            controls->reset_source(controls->context, port, generation);
    }

    static uint32_t protected_size(const MidiService& service) {
        uint32_t size = 0;
        for (uint32_t port = 0; port < SLATE_MIDI_PORT_COUNT; ++port)
            size += service.protected_events_[port].size();
        return size;
    }

    static bool has_queued_events(const MidiService& service) {
        for (uint32_t port = 0; port < SLATE_MIDI_PORT_COUNT; ++port)
            if (!service.queues_[port].empty() || !service.protected_events_[port].empty()) return true;
        return false;
    }

    static void reconcile(MidiService& service, slate_midi_port port, uint32_t generation);

    static bool synchronize(MidiService& service, slate_midi_port port,
                            const slate_midi_capture_epoch& epoch) {
        if (epoch.generation != service.parsers_[port].generation || epoch.disabled)
            reconcile(service, port, epoch.generation);
        return epoch.disabled == 0;
    }

    static bool synchronize(MidiService& service, slate_midi_port port) {
        slate_midi_capture_epoch epoch{};
        return slate_midi_capture_epoch_snapshot(port, &epoch) &&
               synchronize(service, port, epoch);
    }

    static void request_recovery(MidiService& service, slate_midi_port port) {
        slate_midi_capture_reset(port);
        (void)synchronize(service, port);
    }

    static bool begin_input_boundary(MidiService& service, MidiInputBoundary& boundary) {
        boundary = {};
        slate_midi_capture_epoch epochs[SLATE_MIDI_PORT_COUNT]{};
        if (!slate_midi_capture_epoch_snapshots(epochs)) return false;
        for (uint32_t port = 0; port < SLATE_MIDI_PORT_COUNT; ++port) {
            const slate_midi_capture_epoch& epoch = epochs[port];
            boundary.generations[port] = epoch.generation;
            (void)synchronize(service, static_cast<slate_midi_port>(port), epoch);
            const uint8_t recovery_bit = static_cast<uint8_t>(UINT32_C(1) << port);
            if (epoch.disabled == 0 &&
                (service.recovery_pending_ & recovery_bit) == 0 &&
                service.parsers_[port].generation == epoch.generation)
                boundary.valid_port_mask |= recovery_bit;
        }
        return true;
    }

    static uint8_t priority_for(uint8_t status, uint8_t kind, uint8_t controller, bool protected_event) {
        if (kind == SLATE_MIDI_SYSTEM_RESET || (protected_event && kind == SLATE_MIDI_CONTROL))
            return SLATE_MIDI_EVENT_PRIORITY_PROTECTED;
        if (status >= SLATE_MIDI_CLOCK || kind == SLATE_MIDI_SONG_POSITION)
            return SLATE_MIDI_EVENT_PRIORITY_REALTIME;
        if ((kind == SLATE_MIDI_CONTROL && controller != SLATE_MIDI_CC_SUSTAIN) || kind == SLATE_MIDI_PROGRAM)
            return SLATE_MIDI_EVENT_PRIORITY_CONTROL;
        return SLATE_MIDI_EVENT_PRIORITY_MUSICAL;
    }

    static void publish(MidiService& service, slate_midi_port port, uint8_t status, const uint8_t* data, uint32_t now,
                        const MidiControlConsumer* controls = nullptr, uint32_t completed_us = 0) {
#if defined(SLATE_TIMING)
        if (!slate_midi_capture_rx_enabled(port)) return;
#endif
        if (service.sequence_exhausted_ || !synchronize(service, port) ||
            (service.recovery_pending_ & (UINT32_C(1) << port)) != 0) return;
        const bool channel_message = status < SLATE_MIDI_SYSEX_START;
        uint8_t kind = channel_message ? status & SLATE_MIDI_FAMILY_MASK : status;
        if (kind == SLATE_MIDI_NOTE_ON && data[1] == 0) kind = SLATE_MIDI_NOTE_OFF;
        const bool protected_event = kind == SLATE_MIDI_NOTE_OFF || kind == SLATE_MIDI_STOP || kind == SLATE_MIDI_SYSTEM_RESET ||
            (kind == SLATE_MIDI_CONTROL && (data[0] == SLATE_MIDI_CC_ALL_SOUND_OFF ||
                                            data[0] == SLATE_MIDI_CC_ALL_NOTES_OFF ||
                                            (data[0] == SLATE_MIDI_CC_SUSTAIN &&
                                             data[1] < SLATE_MIDI_CC64_PRESSED_VALUE)));
        const slate_midi_event event{service.parsers_[port].generation, now, service.next_sequence_,
            static_cast<uint16_t>(data[0] | (static_cast<uint16_t>(data[1]) << SLATE_MIDI_DATA_BITS)),
            static_cast<uint8_t>(port),
            static_cast<uint8_t>(channel_message ? status & SLATE_MIDI_CHANNEL_MASK : SLATE_MIDI_NO_CHANNEL),
            kind, priority_for(status, kind, data[0], protected_event), 0};
        if (controls != nullptr && controls->observe_short != nullptr) {
            const auto group = midi_group_bit(midi_message_group(event));
            controls->observe_short(controls->context, event, status, data_length(status) + 1, group,
                                    service.allows_group(port, group, now), completed_us);
        }
        if (!service.allows(event)) return;

        bool consumed = false;
        const bool dispatchable_control = event.priority == SLATE_MIDI_EVENT_PRIORITY_CONTROL;
        if (controls != nullptr && (dispatchable_control || kind == SLATE_MIDI_SYSTEM_RESET)) {
            slate_midi_event control_event = event;
            if (dispatchable_control) control_event.capture_us = completed_us;
            consumed = controls->accept(controls->context, control_event);
        }
        const bool routed = dispatchable_control && consumed;
        if (!routed && !enqueue(service, port, event, protected_event)) return;
        if (controls != nullptr && controls->observe_action != nullptr)
            controls->observe_action(controls->context, event);
        service.accepted_[port] = slate_saturating_increment(service.accepted_[port]);
        if (service.next_sequence_ == UINT64_MAX) {
            service.sequence_exhausted_ = true;
            for (uint32_t source = 0; source < SLATE_MIDI_PORT_COUNT; ++source)
                reconcile(service, static_cast<slate_midi_port>(source), service.parsers_[source].generation);
        } else ++service.next_sequence_;
    }

    static bool enqueue(MidiService& service, slate_midi_port port, const slate_midi_event& event, bool protected_event) {
        auto& queue = service.queues_[port];
        if (protected_event && protected_size(service) >= SLATE_MIDI_PROTECTED_EVENTS) {
            service.queue_loss_[port] = slate_saturating_increment(service.queue_loss_[port]);
            service.protected_loss_[port] = slate_saturating_increment(service.protected_loss_[port]);
            request_recovery(service, port);
            return false;
        }
        if (!protected_event && queue.full()) {
            service.queue_loss_[port] = slate_saturating_increment(service.queue_loss_[port]);
            if (event.kind == SLATE_MIDI_NOTE_ON ||
                (event.kind == SLATE_MIDI_CONTROL && (event.payload & SLATE_MIDI_DATA_MASK) == SLATE_MIDI_CC_SUSTAIN)) {
                request_recovery(service, port);
            }
            return false;
        }
        if (protected_event) {
            (void)service.protected_events_[port].try_push(event);
            const uint32_t occupied = protected_size(service);
            if (occupied > service.protected_high_water_) service.protected_high_water_ = occupied;
        } else {
            (void)queue.try_push(event);
            const uint32_t occupied = queue.size();
            if (occupied > service.queue_high_water_[port]) service.queue_high_water_[port] = occupied;
        }
        return true;
    }

    static void abort_sysex(MidiService& service, slate_midi_port port) {
        clear_message(service.parsers_[port]);
    }

    static void consume_sysex_byte(MidiService& service, slate_midi_port port, uint8_t byte, uint32_t now,
                                   MidiSysexConsumer* consumer,
                                   const MidiControlConsumer* controls) {
        Parser& parser = service.parsers_[port];
        if (byte == SLATE_MIDI_SYSEX_END) {
            parser.sysex = false;
            parser.status = 0;
            if (consumer != nullptr) {
                service.sysex_frames_[port][parser.sysex_bytes++] = byte;
                const auto group = consumer->group == nullptr ? 0 :
                    consumer->group(service.sysex_frames_[port], parser.sysex_bytes);
                if (consumer->accept != nullptr &&
                    (group == 0 || service.allows_group(port, group, parser.first_capture_us)))
                    consumer->accept(consumer->context, port, SLATE_MIDI_USB_CABLE_MUSICAL, parser.generation,
                                     service.sysex_frames_[port], parser.sysex_bytes);
            }
            clear_message(parser);
            return;
        }
        if ((byte & SLATE_MIDI_STATUS_BIT) == 0) {
            parser.sysex_last_us = now;
            if (parser.sysex_bytes >= midi_sysex_wire_limit_bytes - 1) {
                abort_sysex(service, port);
                service.malformed_[port] = slate_saturating_increment(service.malformed_[port]);
                notify_source_reset(controls, port, parser.generation);
                return;
            }
            if (consumer != nullptr) service.sysex_frames_[port][parser.sysex_bytes] = byte;
            ++parser.sysex_bytes;
            return;
        }

        service.malformed_[port] = slate_saturating_increment(service.malformed_[port]);
        notify_source_reset(controls, port, parser.generation);
    }

    static void begin_status(MidiService& service, slate_midi_port port, uint8_t status, uint32_t now,
                             MidiSysexConsumer* consumer,
                             const MidiControlConsumer* controls) {
        Parser& parser = service.parsers_[port];
        if (parser.explicit_status || parser.size != 0) {
            service.malformed_[port] = slate_saturating_increment(service.malformed_[port]);
            notify_source_reset(controls, port, parser.generation);
        }
        clear_message(parser);
        if (status == SLATE_MIDI_SYSEX_START) {
            parser.sysex = true;
            parser.sysex_bytes = 1;
            parser.sysex_last_us = now;
            parser.first_capture_us = now;
            if (consumer != nullptr) service.sysex_frames_[port][0] = status;
            return;
        }
        if (status == SLATE_MIDI_TUNE_REQUEST) {
            const uint8_t empty[midi_message_data_bytes] = {};
            publish(service, port, status, empty, now, controls, now);
            return;
        }

        const uint8_t length = data_length(status);
        if (length == 0) {
            service.malformed_[port] = slate_saturating_increment(service.malformed_[port]);
            notify_source_reset(controls, port, parser.generation);
            return;
        }
        parser.status = status;
        parser.first_capture_us = now;
        parser.explicit_status = true;
    }

    static void consume_data_byte(MidiService& service, slate_midi_port port, uint8_t byte, uint32_t now,
                                  const MidiControlConsumer* controls) {
        Parser& parser = service.parsers_[port];
        if (parser.status == 0) {
            service.malformed_[port] = slate_saturating_increment(service.malformed_[port]);
            notify_source_reset(controls, port, parser.generation);
            return;
        }
        if (parser.size == 0 && !parser.explicit_status) parser.first_capture_us = now;
        const uint8_t length = data_length(parser.status);
        if (parser.size >= length) {
            clear_message(parser);
            service.malformed_[port] = slate_saturating_increment(service.malformed_[port]);
            notify_source_reset(controls, port, parser.generation);
            return;
        }
        parser.data[parser.size++] = byte;
        if (parser.size != length) return;

        const uint8_t completed_status = parser.status;
        publish(service, port, completed_status, parser.data, parser.first_capture_us, controls, now);
        if ((service.recovery_pending_ & (UINT32_C(1) << port)) != 0) return;
        clear_message(parser);
        if (completed_status < SLATE_MIDI_SYSEX_START) parser.status = completed_status;
    }

    static void parse_byte(MidiService& service, slate_midi_port port, uint8_t byte, uint32_t now,
                           MidiSysexConsumer* consumer, const MidiControlConsumer* controls) {
        if (byte >= SLATE_MIDI_CLOCK) {
            if (realtime(byte)) {
                const uint8_t empty[midi_message_data_bytes] = {};
                publish(service, port, byte, empty, now, controls, now);
            } else service.malformed_[port] = slate_saturating_increment(service.malformed_[port]);
            return;
        }

        if (service.parsers_[port].sysex) {
            consume_sysex_byte(service, port, byte, now, consumer, controls);
            if (byte < SLATE_MIDI_STATUS_BIT || byte == SLATE_MIDI_SYSEX_END) return;
        }
        if ((byte & SLATE_MIDI_STATUS_BIT) != 0)
            begin_status(service, port, byte, now, consumer, controls);
        else consume_data_byte(service, port, byte, now, controls);
    }

    static bool valid_usb_packet(bool sysex_active, const slate_midi_capture& packet, uint8_t cin, uint8_t count) {
        const uint8_t* bytes = packet.bytes;
        bool valid = true;
        if (cin >= SLATE_MIDI_USB_CHANNEL_FIRST && cin < SLATE_MIDI_USB_SINGLE_BYTE) {
            valid = bytes[1] < SLATE_MIDI_SYSEX_START && (bytes[1] >> SLATE_MIDI_USB_CABLE_SHIFT) == cin;
        } else if (cin == SLATE_MIDI_USB_SYSTEM_TWO || cin == SLATE_MIDI_USB_SYSTEM_THREE) {
            valid = bytes[1] >= SLATE_MIDI_SYSEX_START && bytes[1] < SLATE_MIDI_CLOCK && data_length(bytes[1]) + 1 == count;
        } else if (cin == SLATE_MIDI_USB_SINGLE_BYTE) {
            valid = realtime(bytes[1]);
        } else if (cin >= SLATE_MIDI_USB_SYSEX_CONTINUE && cin <= SLATE_MIDI_USB_SYSEX_END_THREE) {
            if (sysex_active && bytes[1] == SLATE_MIDI_SYSEX_START) valid = false;
            valid = valid && (sysex_active || bytes[1] == SLATE_MIDI_SYSEX_START ||
                (cin == SLATE_MIDI_USB_SYSEX_END_ONE && bytes[1] == SLATE_MIDI_TUNE_REQUEST));
            if (bytes[1] >= SLATE_MIDI_STATUS_BIT && bytes[1] != SLATE_MIDI_SYSEX_START &&
                bytes[1] != SLATE_MIDI_SYSEX_END && !(cin == SLATE_MIDI_USB_SYSEX_END_ONE && bytes[1] == SLATE_MIDI_TUNE_REQUEST))
                valid = false;
            if (cin != SLATE_MIDI_USB_SYSEX_END_ONE && bytes[1] == SLATE_MIDI_SYSEX_END) valid = false;
            if (cin != SLATE_MIDI_USB_SYSEX_CONTINUE && bytes[1] != SLATE_MIDI_TUNE_REQUEST)
                valid = valid && bytes[count] == SLATE_MIDI_SYSEX_END;
        } else valid = false;

        constexpr uint32_t first_data_offset = 2;
        for (uint32_t index = first_data_offset; index <= count; ++index) {
            const bool allowed_end = cin >= SLATE_MIDI_USB_SYSEX_END_ONE && cin <= SLATE_MIDI_USB_SYSEX_END_THREE &&
                index == count && bytes[index] == SLATE_MIDI_SYSEX_END;
            if (bytes[index] >= SLATE_MIDI_STATUS_BIT && !allowed_end) valid = false;
        }
        return valid;
    }

    static void abort_editor_sysex(MidiService& service) { service.editor_ = {}; }

    static void consume_editor_byte(MidiService& service, uint8_t byte, uint32_t now, MidiSysexConsumer* consumer) {
        auto& editor = service.editor_;
        if (byte == SLATE_MIDI_SYSEX_START) {
            editor = {now, now, 1, true};
            if (consumer != nullptr) service.editor_frame_[0] = byte;
            return;
        }
        if (!editor.active) return;
        if (byte == SLATE_MIDI_SYSEX_END) {
            if (consumer != nullptr) {
                service.editor_frame_[editor.bytes++] = byte;
                const auto group = consumer->group == nullptr ? 0 : consumer->group(service.editor_frame_, editor.bytes);
                if (consumer->accept != nullptr &&
                    (group == 0 || service.allows_group(SLATE_MIDI_USB, group, editor.first_capture_us)))
                    consumer->accept(consumer->context, SLATE_MIDI_USB, SLATE_MIDI_USB_CABLE_EDITOR,
                                     service.parsers_[SLATE_MIDI_USB].generation, service.editor_frame_, editor.bytes);
            }
            abort_editor_sysex(service);
            return;
        }
        editor.last_us = now;
        if (editor.bytes >= midi_sysex_wire_limit_bytes - 1) {
            abort_editor_sysex(service);
            service.malformed_[SLATE_MIDI_USB] = slate_saturating_increment(service.malformed_[SLATE_MIDI_USB]);
            return;
        }
        if (consumer != nullptr) service.editor_frame_[editor.bytes] = byte;
        ++editor.bytes;
    }

    /* Cable 1 accepts SysEx packets only. Other packets are ignored without touching cable 0 state. */
    static void parse_editor_usb(MidiService& service, const slate_midi_capture& packet, MidiSysexConsumer* consumer) {
        const uint8_t cin = packet.bytes[0] & usb_cin_mask;
        if (cin < SLATE_MIDI_USB_SYSEX_CONTINUE || cin > SLATE_MIDI_USB_SYSEX_END_THREE ||
            (cin == SLATE_MIDI_USB_SYSEX_END_ONE && packet.bytes[1] == SLATE_MIDI_TUNE_REQUEST)) return;
        const uint8_t count = usb_payload_bytes[cin];
        if (!valid_usb_packet(service.editor_.active, packet, cin, count)) {
            abort_editor_sysex(service);
            service.malformed_[SLATE_MIDI_USB] = slate_saturating_increment(service.malformed_[SLATE_MIDI_USB]);
            return;
        }
        for (uint32_t index = 1; index <= count; ++index)
            consume_editor_byte(service, packet.bytes[index], packet.capture_us, consumer);
    }

    static void parse_usb(MidiService& service, const slate_midi_capture& packet, MidiSysexConsumer* consumer,
                          const MidiControlConsumer* controls) {
        const uint8_t cable = packet.bytes[0] >> SLATE_MIDI_USB_CABLE_SHIFT;
        if (cable == SLATE_MIDI_USB_CABLE_EDITOR) return parse_editor_usb(service, packet, consumer);
        const uint8_t cin = packet.bytes[0] & usb_cin_mask;
        const uint8_t count = usb_payload_bytes[cin];
        if (cable != SLATE_MIDI_USB_CABLE_MUSICAL || !valid_usb_packet(service.parsers_[SLATE_MIDI_USB].sysex, packet, cin, count)) {
            service.malformed_[SLATE_MIDI_USB] = slate_saturating_increment(service.malformed_[SLATE_MIDI_USB]);
            Parser& parser = service.parsers_[SLATE_MIDI_USB];
            const uint32_t generation = packet.generation;
            parser = {};
            parser.generation = generation;
            notify_source_reset(controls, SLATE_MIDI_USB, generation);
            return;
        }
        for (uint32_t index = 1; index <= count; ++index)
            parse_byte(service, SLATE_MIDI_USB, packet.bytes[index], packet.capture_us, consumer, controls);
    }

    static void initialize(MidiService& service) {
        service.next_sequence_ = 1;
        service.protected_high_water_ = 0;
        service.recovery_pending_ = 0;
        service.next_port_ = 0;
        service.sequence_exhausted_ = false;
        service.editor_ = {};
        for (uint32_t port = 0; port < SLATE_MIDI_PORT_COUNT; ++port)
            service.protected_events_[port] = {};
        for (uint32_t port = 0; port < SLATE_MIDI_PORT_COUNT; ++port) {
            service.filters_[port] = {};
            service.filters_[port].groups = port == SLATE_MIDI_DIN ? SLATE_PARAMETER_MIDI_DIN_RX_GROUPS_DEFAULT_STARTUP :
                                                                    SLATE_PARAMETER_MIDI_USB_RX_GROUPS_DEFAULT_STARTUP;
            service.parsers_[port] = {};
            service.queues_[port] = {};
            service.malformed_[port] = 0;
            service.queue_loss_[port] = 0;
            service.protected_loss_[port] = 0;
            service.queue_high_water_[port] = 0;
            service.accepted_[port] = 0;
            slate_midi_capture_diagnostics diagnostics{};
            slate_midi_capture_status(static_cast<slate_midi_port>(port), &diagnostics);
            service.parsers_[port].generation = diagnostics.generation;
        }
    }

    static void service_one(MidiService& service, uint32_t now_us, MidiSysexConsumer* consumer,
                            const MidiControlConsumer* controls) {
        const auto port = static_cast<slate_midi_port>(service.next_port_);
        service.next_port_ = static_cast<uint8_t>((service.next_port_ + 1) % SLATE_MIDI_PORT_COUNT);
        if (!synchronize(service, port)) return;
        auto& filter = service.filters_[port];
        for (auto bits = filter.fenced; bits; bits &= bits - 1) {
            const auto index = __builtin_ctz(bits);
            if (capture_expired(now_us, filter.since_us[index]))
                filter.fenced &= ~(UINT16_C(1) << index);
        }
        Parser& parser = service.parsers_[port];
        if (parser.sysex && capture_expired(now_us, parser.sysex_last_us)) {
            abort_sysex(service, port);
            service.malformed_[port] = slate_saturating_increment(service.malformed_[port]);
            notify_source_reset(controls, port, parser.generation);
        }
        if (port == SLATE_MIDI_USB && service.editor_.active && capture_expired(now_us, service.editor_.last_us)) {
            abort_editor_sysex(service);
            service.malformed_[port] = slate_saturating_increment(service.malformed_[port]);
        }
        const bool expired_partial = port == SLATE_MIDI_DIN &&
            (parser.explicit_status || parser.size != 0) &&
            capture_expired(now_us, parser.first_capture_us);
        const auto* queued = service.queues_[port].front();
        const auto* protected_event = service.protected_events_[port].front();
        const bool expired_queued = queued != nullptr && capture_expired(now_us, queued->capture_us);
        const bool expired_protected = protected_event != nullptr &&
            capture_expired(now_us, protected_event->capture_us);
        if (expired_partial || expired_queued || expired_protected) {
            if (expired_partial)
                service.malformed_[port] = slate_saturating_increment(service.malformed_[port]);
            if (expired_queued || expired_protected)
                service.queue_loss_[port] = slate_saturating_increment(service.queue_loss_[port]);
            if (expired_protected)
                service.protected_loss_[port] = slate_saturating_increment(service.protected_loss_[port]);
            request_recovery(service, port);
            return;
        }
        if ((service.recovery_pending_ & (UINT32_C(1) << port)) != 0 &&
            slate_midi_capture_front_current(port, parser.generation)) return;
        slate_midi_capture item{};
        if (!slate_midi_capture_pop(port, &item) || item.generation != parser.generation) return;
        if (capture_expired(now_us, item.capture_us)) {
            service.malformed_[port] = slate_saturating_increment(service.malformed_[port]);
            request_recovery(service, port);
            return;
        }
        if (port == SLATE_MIDI_DIN) parse_byte(service, port, item.bytes[0], item.capture_us, consumer, controls);
        else parse_usb(service, item, consumer, controls);
    }

    static bool take_event(MidiService& service, const MidiInputBoundary& boundary,
                           const MidiBlockWindow* window, const slate_midi_event* edit,
                           slate_midi_event* output) {
        const slate_midi_event* selected = edit;
        bool selected_protected = false;
        const auto consider = [&](auto& queue, bool protected_event) {
            const auto* candidate = queue.front();
            while (candidate != nullptr && !boundary.accepts(*candidate)) {
                slate_midi_event retired;
                (void)queue.try_pop(retired);
                candidate = queue.front();
            }
            if (candidate == nullptr || (window != nullptr && !window->admits(candidate->capture_us))) return;
            if (selected != nullptr && !(window != nullptr ? window->precedes(*candidate, *selected) :
                                         candidate->acceptance_sequence < selected->acceptance_sequence)) return;
            selected = candidate;
            selected_protected = protected_event;
        };
        for (uint8_t port = 0; port < SLATE_MIDI_PORT_COUNT; ++port) {
            consider(service.queues_[port], false);
            consider(service.protected_events_[port], true);
        }
        if (selected == edit) return false;
        if (output == nullptr) return true;
        return selected_protected ? service.protected_events_[selected->port].try_pop(*output) :
                                    service.queues_[selected->port].try_pop(*output);
    }

    static bool pending_recovery(MidiService& service, const MidiInputBoundary& boundary,
                                 slate_midi_port port, uint32_t& generation) {
        if (port != SLATE_MIDI_DIN && port != SLATE_MIDI_USB) return false;
        const uint32_t index = static_cast<uint32_t>(port);
        if (service.parsers_[index].generation != boundary.generations[index] ||
            (service.recovery_pending_ & (UINT32_C(1) << index)) == 0)
            return false;
        generation = boundary.generations[index];
        return true;
    }

    static bool acknowledge_recovery(MidiService& service, const MidiInputBoundary& boundary,
                                     slate_midi_port port, uint32_t generation) {
        if (port != SLATE_MIDI_DIN && port != SLATE_MIDI_USB) return false;
        const uint32_t index = static_cast<uint32_t>(port);
        const uint8_t recovery_bit = static_cast<uint8_t>(UINT32_C(1) << index);
        if (generation != boundary.generations[index] ||
            service.parsers_[index].generation != generation ||
            (service.recovery_pending_ & recovery_bit) == 0)
            return false;
        service.recovery_pending_ &= static_cast<uint8_t>(~recovery_bit);
        return true;
    }

    static bool capture_generation_current(MidiService& service, slate_midi_port port, uint32_t generation) {
        if (port != SLATE_MIDI_DIN && port != SLATE_MIDI_USB) return false;
        if (!synchronize(service, port)) return false;
        return service.parsers_[port].generation == generation &&
            (service.recovery_pending_ & (UINT32_C(1) << port)) == 0;
    }

    static MidiServiceMetrics metrics(const MidiService& service) {
        MidiServiceMetrics result{};
        for (uint32_t port = 0; port < SLATE_MIDI_PORT_COUNT; ++port) {
            result.ports[port] = {service.accepted_[port], service.queue_loss_[port], service.protected_loss_[port],
                                  service.malformed_[port], service.queue_high_water_[port]};
        }
        result.protected_high_water = service.protected_high_water_;
        return result;
    }
};

void MidiServiceAccess::reconcile(MidiService& service, slate_midi_port port, uint32_t generation) {
    Parser& parser = service.parsers_[port];
    parser = {};
    parser.generation = generation;
    if (port == SLATE_MIDI_USB) service.editor_ = {};
    service.queues_[port].clear();

    service.protected_events_[port].clear();
    service.recovery_pending_ |= static_cast<uint8_t>(UINT32_C(1) << port);
}

void initialize_midi(MidiService& service) { MidiServiceAccess::initialize(service); }
void discard_midi_input(MidiService& service) {
    const uint32_t interrupt_mask = slate_platform_interrupt_save();
    for (uint8_t port = 0; port < SLATE_MIDI_PORT_COUNT; ++port)
        slate_midi_capture_reset(static_cast<slate_midi_port>(port));
    slate_platform_interrupt_restore(interrupt_mask);
    MidiInputBoundary boundary{};
    (void)MidiServiceAccess::begin_input_boundary(service, boundary);
}
void service_midi(MidiService& service, uint32_t now_us, MidiSysexConsumer* consumer,
                  const MidiControlConsumer* controls) {
    MidiServiceAccess::service_one(service, now_us, consumer, controls);
}
bool begin_midi_input_boundary(MidiService& service, MidiInputBoundary& boundary) {
    return MidiServiceAccess::begin_input_boundary(service, boundary);
}
bool pop_midi_event(MidiService& service, const MidiInputBoundary& boundary,
                    slate_midi_event& event) {
    return MidiServiceAccess::take_event(service, boundary, nullptr, nullptr, &event);
}
bool take_midi_block_event(MidiService& service, const MidiInputBoundary& boundary,
                           const MidiBlockWindow& window, const slate_midi_event* edit,
                           slate_midi_event* output) {
    return MidiServiceAccess::take_event(service, boundary, &window, edit, output);
}

bool pending_midi_recovery(MidiService& service, const MidiInputBoundary& boundary,
                           slate_midi_port port, uint32_t& generation) {
    return MidiServiceAccess::pending_recovery(service, boundary, port, generation);
}
bool acknowledge_midi_recovery(MidiService& service, const MidiInputBoundary& boundary,
                               slate_midi_port port, uint32_t generation) {
    return MidiServiceAccess::acknowledge_recovery(service, boundary, port, generation);
}
bool midi_capture_generation_current(MidiService& service, slate_midi_port port, uint32_t generation) {
    return MidiServiceAccess::capture_generation_current(service, port, generation);
}
bool MidiService::has_queued_events() const {
    return MidiServiceAccess::has_queued_events(*this);
}
MidiServiceMetrics midi_service_metrics(const MidiService& service) { return MidiServiceAccess::metrics(service); }
}
