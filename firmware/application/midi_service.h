/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_MIDI_SERVICE_H
#define SLATE_MIDI_SERVICE_H
#include "midi_capture.h"
#include "bounded_queue.h"
#include "midi_wire.h"
#define SLATE_MIDI_EVENT_SIZE_BYTES UINT32_C(24)
#define SLATE_MIDI_EVENTS_PER_PORT UINT32_C(64)
#define SLATE_MIDI_PROTECTED_EVENTS UINT32_C(16)
#define SLATE_MIDI_NO_CHANNEL UINT8_MAX
enum slate_midi_status {
    SLATE_MIDI_STATUS_BIT = 0x80,
    SLATE_MIDI_CHANNEL_MASK = 0x0F,
    SLATE_MIDI_CHANNEL_COUNT = SLATE_MIDI_CHANNEL_MASK + 1,
    SLATE_MIDI_CHANNEL_1_INDEX = 0,
    SLATE_MIDI_CHANNEL_2_INDEX = 1,
    SLATE_MIDI_CC64_PRESSED_VALUE = 64,
    SLATE_MIDI_FAMILY_MASK = 0xF0,
    SLATE_MIDI_NOTE_OFF = 0x80,
    SLATE_MIDI_NOTE_ON = 0x90,
    SLATE_MIDI_POLY_PRESSURE = 0xA0,
    SLATE_MIDI_CONTROL = 0xB0,
    SLATE_MIDI_PROGRAM = 0xC0,
    SLATE_MIDI_PRESSURE = 0xD0,
    SLATE_MIDI_PITCH = 0xE0,
    SLATE_MIDI_SYSEX_START = 0xF0,
    SLATE_MIDI_TIME_CODE = 0xF1,
    SLATE_MIDI_SONG_POSITION = 0xF2,
    SLATE_MIDI_SONG_SELECT = 0xF3,
    SLATE_MIDI_TUNE_REQUEST = 0xF6,
    SLATE_MIDI_SYSEX_END = 0xF7,
    SLATE_MIDI_CLOCK = 0xF8,
    SLATE_MIDI_START = 0xFA,
    SLATE_MIDI_CONTINUE = 0xFB,
    SLATE_MIDI_STOP = 0xFC,
    SLATE_MIDI_ACTIVE_SENSING = 0xFE,
    SLATE_MIDI_SYSTEM_RESET = 0xFF
};
enum slate_midi_usb_cin {
    SLATE_MIDI_USB_SYSTEM_TWO = 2,
    SLATE_MIDI_USB_SYSTEM_THREE = 3,
    SLATE_MIDI_USB_SYSEX_CONTINUE = 4,
    SLATE_MIDI_USB_SYSEX_END_ONE = 5,
    SLATE_MIDI_USB_SYSEX_END_TWO = 6,
    SLATE_MIDI_USB_SYSEX_END_THREE = 7,
    SLATE_MIDI_USB_CHANNEL_FIRST = 8,
    SLATE_MIDI_USB_SINGLE_BYTE = 15
};
enum slate_midi_usb_cable {
    SLATE_MIDI_USB_CABLE_MUSICAL = 0,
    SLATE_MIDI_USB_CABLE_EDITOR = 1,
    SLATE_MIDI_USB_CABLE_SHIFT = 4
};
enum slate_midi_event_priority {
    SLATE_MIDI_EVENT_PRIORITY_PROTECTED = 0,
    SLATE_MIDI_EVENT_PRIORITY_REALTIME = 1,
    SLATE_MIDI_EVENT_PRIORITY_MUSICAL = 2,
    SLATE_MIDI_EVENT_PRIORITY_CONTROL = 3
};
struct slate_midi_event {
    uint32_t generation;
    uint32_t capture_us;
    uint64_t acceptance_sequence;
    uint16_t payload;
    uint8_t port;
    uint8_t channel;
    uint8_t kind;
    uint8_t priority;
    uint16_t reserved;
};
#ifdef __cplusplus
#include <climits>
static_assert(sizeof(slate_midi_event) == SLATE_MIDI_EVENT_SIZE_BYTES, "normalized MIDI ABI size");
namespace slate {
namespace preset { enum class MidiGroup : uint16_t; }
constexpr uint16_t midi_group_bit(preset::MidiGroup group) { return static_cast<uint16_t>(group); }
constexpr uint32_t midi_message_data_bytes = 2;
constexpr uint32_t midi_sysex_wire_limit_bytes = 256;
static_assert(SLATE_MIDI_USB_CAPACITY * SLATE_MIDI_USB_PAYLOAD_BYTES >= midi_sysex_wire_limit_bytes,
              "USB ingress must hold one complete SysEx frame");
struct MidiSysexConsumer {
    void* context;
    void (*accept)(void* context, slate_midi_port port, uint8_t cable, uint32_t generation,
                   const uint8_t* bytes, uint32_t count);
    uint16_t (*group)(const uint8_t* bytes, uint32_t count){};
};
struct MidiControlConsumer {
    void* context;
    bool (*accept)(void* context, const slate_midi_event& event);
    void (*reset_source)(void* context, slate_midi_port port, uint32_t generation);
    void (*observe_action)(void* context, const slate_midi_event& event){};
    void (*observe_short)(void* context, const slate_midi_event& event, uint8_t status, uint8_t size,
                          uint16_t group, bool allowed, uint32_t completed_us){};
};
struct MidiServiceAccess;
class MidiService {
public:
    MidiService() = default;
    bool recovery_pending() const { return recovery_pending_ != 0; }
    bool has_queued_events() const;
    uint16_t rx_groups(slate_midi_port port) const { return filters_[port].groups; }
    uint16_t set_rx_groups(slate_midi_port port, uint16_t groups, uint32_t now_us);
    void fence_groups(slate_midi_port port, uint16_t groups, uint32_t now_us);
    bool allows(const slate_midi_event& event) const;
    bool allows_group(slate_midi_port port, uint16_t bit, uint32_t first_us) const;

private:
    static constexpr unsigned midi_group_count = sizeof(uint16_t) * CHAR_BIT;
    struct Filter {
        uint32_t since_us[midi_group_count];
        uint16_t groups;
        uint16_t fenced;
    };
    struct EditorSysex {
        uint32_t first_capture_us;
        uint32_t last_us;
        uint32_t bytes;
        bool active;
    };
    struct Parser {
        uint32_t generation;
        uint32_t first_capture_us;
        uint32_t sysex_last_us;
        uint32_t sysex_bytes;
        uint8_t status;
        uint8_t size;
        uint8_t data[midi_message_data_bytes];
        bool sysex;
        bool explicit_status;
    };

    Parser parsers_[SLATE_MIDI_PORT_COUNT];
    Filter filters_[SLATE_MIDI_PORT_COUNT];
    uint8_t sysex_frames_[SLATE_MIDI_PORT_COUNT][midi_sysex_wire_limit_bytes];
    uint8_t editor_frame_[midi_sysex_wire_limit_bytes];
    EditorSysex editor_;
    BoundedQueue<slate_midi_event, SLATE_MIDI_EVENTS_PER_PORT> queues_[SLATE_MIDI_PORT_COUNT];
    BoundedQueue<slate_midi_event, SLATE_MIDI_PROTECTED_EVENTS> protected_events_[SLATE_MIDI_PORT_COUNT];
    uint64_t next_sequence_;
    uint32_t malformed_[SLATE_MIDI_PORT_COUNT];
    uint32_t queue_loss_[SLATE_MIDI_PORT_COUNT];
    uint32_t protected_loss_[SLATE_MIDI_PORT_COUNT];
    uint32_t queue_high_water_[SLATE_MIDI_PORT_COUNT];
    uint32_t protected_high_water_;
    uint32_t accepted_[SLATE_MIDI_PORT_COUNT];
    uint8_t recovery_pending_;
    uint8_t next_port_;
    bool sequence_exhausted_;

    friend struct MidiServiceAccess;
};
struct MidiPortMetrics {
    uint32_t accepted;
    uint32_t queue_loss;
    uint32_t protected_loss;
    uint32_t malformed;
    uint32_t queue_high_water;
};
struct MidiServiceMetrics {
    MidiPortMetrics ports[SLATE_MIDI_PORT_COUNT];
    uint32_t protected_high_water;
};
struct MidiInputBoundary {
    uint32_t generations[SLATE_MIDI_PORT_COUNT];
    uint8_t valid_port_mask;

    bool accepts(const slate_midi_event& event) const {
        return event.port < SLATE_MIDI_PORT_COUNT &&
               (valid_port_mask & (UINT32_C(1) << event.port)) != 0 &&
               generations[event.port] == event.generation;
    }
};
struct MidiBlockWindow;
void initialize_midi(MidiService& service);
void discard_midi_input(MidiService& service);
void service_midi(MidiService& service, uint32_t now_us, MidiSysexConsumer* sysex = nullptr,
                  const MidiControlConsumer* controls = nullptr);
bool begin_midi_input_boundary(MidiService& service, MidiInputBoundary& boundary);
bool pop_midi_event(MidiService& service, const MidiInputBoundary& boundary,
                    slate_midi_event& event);
bool take_midi_block_event(MidiService& service, const MidiInputBoundary& boundary,
                           const MidiBlockWindow& window, const slate_midi_event* edit,
                           slate_midi_event* output);
bool pending_midi_recovery(MidiService& service, const MidiInputBoundary& boundary,
                           slate_midi_port port, uint32_t& generation);
bool acknowledge_midi_recovery(MidiService& service, const MidiInputBoundary& boundary,
                               slate_midi_port port, uint32_t generation);
bool midi_capture_generation_current(MidiService& service, slate_midi_port port, uint32_t generation);
MidiServiceMetrics midi_service_metrics(const MidiService& service);
}
#else
_Static_assert(sizeof(struct slate_midi_event) == SLATE_MIDI_EVENT_SIZE_BYTES, "normalized MIDI ABI size");
#endif
#endif
