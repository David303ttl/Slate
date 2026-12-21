/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_PUBLIC_MIDI_H
#define SLATE_PUBLIC_MIDI_H

#include "byte_order.h"
#include "fnv_digest.h"
#include "midi_transmit.h"
#include "output_gain.h"
#include "preset_codec.h"
#include "public_sysex_format.h"
#include "utility_filter.h"
#include "storage_status.h"

namespace slate::public_sysex {
constexpr uint8_t scalar_header_bytes = scalar_record_value_offset;
constexpr uint8_t scalar_reply_bytes = SLATE_PARAMETER_MIDI_PUBLIC_SCALAR_MAX_BYTES + scalar_header_bytes;
constexpr uint8_t write_reply_bytes = parameter_write_reply_value_offset + SLATE_PARAMETER_MIDI_PUBLIC_SCALAR_MAX_BYTES;
constexpr uint16_t max_wire_bytes(uint16_t left, uint16_t right) { return left > right ? left : right; }
constexpr uint16_t asset_list_max_reply_bytes =
    asset_list_reply_entries_offset + asset_list_max_count * asset_entry_bytes;
constexpr uint16_t catalog_list_max_reply_bytes =
    catalog_header_bytes + catalog_list_pattern_max_entries * catalog_pattern_entry_bytes;
constexpr uint16_t terminal_reply_bytes = max_wire_bytes(
    confirm_bytes,
    max_wire_bytes(write_reply_bytes,
                   max_wire_bytes(sequencer_action_reply_bytes, session_renew_reply_bytes)));
constexpr uint16_t inline_reply_bytes = max_wire_bytes(
    max_wire_bytes(pattern_status_reply_bytes, max_wire_bytes(identify_reply_bytes, panel_reply_bytes)),
    max_wire_bytes(live_status_reply_bytes,
                   max_wire_bytes(terminal_reply_bytes,
                                  max_wire_bytes(catalog_list_max_reply_bytes, asset_list_max_reply_bytes))));
static_assert(parameter_write_reply_value_offset == parameter_write_reply_flags_offset + 1 + scalar_header_bytes);
static_assert(terminal_reply_bytes <= max_body_bytes && terminal_reply_bytes <= inline_reply_bytes &&
              terminal_reply_bytes <= UINT8_MAX);
static_assert(inline_reply_bytes < max_body_bytes);
static_assert(chunk_bytes <= UINT8_MAX);
static_assert((program_transfer_max_bytes + chunk_bytes - 1u) / chunk_bytes <= UINT8_MAX);
static_assert((pattern_transfer_max_bytes + chunk_bytes - 1u) / chunk_bytes <= UINT8_MAX);
/* xorshift32 mixing of the issue time and previous value into a nonzero token; tokens and session generations
 * defeat replay and stale frames, not deliberate access. */
uint32_t next_token(uint32_t now, uint32_t previous);

struct Message {
    uint16_t transaction, sequence;
    Command command;
    Target target;

    bool operator==(Message other) const {
        return transaction == other.transaction && sequence == other.sequence &&
               command == other.command && target == other.target;
    }
};
constexpr uint8_t session_slot_count = 1 + (SLATE_MIDI_USB_CABLE_EDITOR + 1);
struct Source {
    uint32_t generation;
    slate_midi_port port;
    uint8_t cable;

    uint8_t slot() const { return port == SLATE_MIDI_DIN ? 0 : static_cast<uint8_t>(1 + cable); }
    bool operator==(Source other) const {
        return generation == other.generation && port == other.port && cable == other.cable;
    }
    bool operator!=(Source other) const { return !(*this == other); }
};
struct Request {
    Message message;
    Source source;
    uint8_t body[max_body_bytes];
    uint16_t size;
    bool resumed;
};
struct Reply {
    Status status{Status::ok};
    bool uses_object_chunk{};
    uint16_t size{};
    uint8_t body[inline_reply_bytes]{};

    void put_le(uint16_t offset, uint32_t value, uint8_t bytes) { store_le(body + offset, bytes, value); }
    void append_le(uint32_t value, uint8_t bytes) {
        put_le(size, value, bytes);
        size = static_cast<uint16_t>(size + bytes);
    }
};

uint16_t group(Command command);
constexpr uint16_t presets_group = midi_group_bit(preset::MidiGroup::presets);
constexpr uint16_t editor_group = midi_group_bit(preset::MidiGroup::editor);
constexpr uint16_t groups = midi_group_bit(preset::MidiGroup::identity) | editor_group | presets_group;
uint16_t frame_group(const uint8_t* wire, uint32_t size);
bool frame_command(const uint8_t* wire, uint32_t size, Command& command);
bool source_allowed(MidiService& midi, const MidiTransmit& midi_tx, Source source, uint16_t permission_group);
inline constexpr uint8_t timbre_for(Target target) {
    return static_cast<uint8_t>(target) - static_cast<uint8_t>(Target::a);
}

class Frame {
public:
    enum class State : uint8_t { idle, decoding, encoding, ready };
    State state() const { return state_; }
    void cancel() { state_ = State::idle; }
    bool receive(Request& request, const uint8_t* wire, uint32_t size);
    bool decode_slice(Request& request);
    void begin_reply(Message message, const Reply& reply);
    void encode_slice(const uint8_t* inline_reply_body, const uint8_t* object_chunk);
    const uint8_t* data() const { return bytes_; }
    uint16_t size() const { return cursor_; }

private:
    uint8_t bytes_[midi_sysex_wire_limit_bytes]{};
    uint16_t cursor_{}, decoded_{}, crc_{}, extent_{};
    State state_{};
};
}

namespace slate {
class PublicMidi {
public:
    struct Mutation {
        public_sysex::Message message{};
        uint8_t size{};
        uint32_t digest{};

        bool matches(const public_sysex::Request& request) const { return *this == Mutation::of(request); }
        bool operator==(const Mutation& other) const {
            return message == other.message && size == other.size && digest == other.digest;
        }
        static Mutation of(const public_sysex::Request& request);
    };
    struct Session {
        Mutation mutation{};
        uint16_t permission_group{};
        public_sysex::Status status{};
        uint8_t size{}, data[public_sysex::terminal_reply_bytes]{};
        uint32_t completed{}, generation{}, session_generation{};

    private:
        friend class PublicMidi;
        uint16_t high_water_{};
    };
    struct PatternTarget {
        preset::Kind kind{};
        uint8_t timbre{}, slot{};
        uint32_t incarnation{}, revision{};
    };

    Session& session(public_sysex::Source source, uint32_t now);
    const Session& session_at(public_sysex::Source source) const { return sessions_[source.slot()]; }
    bool session_current(public_sysex::Source source, uint32_t session_generation) const;
    // A transaction id is admitted only above the session's last committed id.
    static bool admits(const Session& target_session, uint16_t id) { return id > target_session.high_water_; }
    void advance_transaction(Session& target_session, uint16_t id) { target_session.high_water_ = id; }
    bool replay_terminal_reply(const Session& source_session, const public_sysex::Request& request,
                               public_sysex::Reply& reply, uint32_t now) const;
    void renew(Session& session, uint32_t now);
    void discard_stale_sessions(slate_midi_port port, uint32_t generation);
    void renew_port_generations(const slate_midi_capture_epoch (&before)[SLATE_MIDI_PORT_COUNT],
                                const MidiInputBoundary& boundary);
    void remember(public_sysex::Source source, const Mutation& mutation, const public_sysex::Reply& reply, uint32_t now,
                  uint16_t permission_group = 0);
    void commit(Session& target_session, const public_sysex::Request& request, const public_sysex::Reply& reply, uint32_t now,
                uint16_t permission_group = 0);
    void commit(Session& target_session, public_sysex::Source source, const Mutation& mutation, const public_sysex::Reply& reply,
                uint32_t now, uint16_t permission_group = 0);

    bool receive_frame(public_sysex::Source source, const uint8_t* wire, uint32_t count);
    bool queue_reply(public_sysex::Source source, uint16_t permission, public_sysex::Message message, const public_sysex::Reply& reply);
    public_sysex::Frame::State frame_state() const { return frame_.state(); }
    void decode_slice() { queued_ = frame_.decode_slice(request_); }
    void encode_slice(const uint8_t* object_chunk) { frame_.encode_slice(request_.body, object_chunk); }
    public_sysex::Source reply_source() const { return reply_source_; }
    uint16_t reply_group() const { return reply_group_; }
    const uint8_t* frame_data() const { return frame_.data(); }
    uint16_t frame_size() const { return frame_.size(); }
    void cancel_frame() { frame_.cancel(); }
    public_sysex::Source pending_request_source() const { return request_.source; }
    public_sysex::Command pending_request_command() const { return request_.message.command; }
    void cancel_pending_request();
    bool has_queued_request() const { return queued_; }
    const public_sysex::Request& queued_request() const { return request_; }
    void consume_queued_request() { queued_ = false; }
    void hold_queued_request() { queued_ = request_.resumed = true; }

private:
    Session sessions_[public_sysex::session_slot_count]{};
    uint32_t issued_generation_{};
    public_sysex::Frame frame_{};
    bool queued_{};
    public_sysex::Source reply_source_{};
    uint16_t reply_group_{};
    public_sysex::Request request_{};
};
}
#endif
