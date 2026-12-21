/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "bytes_equal.h"
#include "elapsed_time.h"
#include "public_midi.h"
#include "sysex_wire.h"
#include <algorithm>
#include <climits>
#include <cstring>

namespace slate::public_sysex {
uint32_t next_token(uint32_t now, uint32_t previous) {
    constexpr uint32_t golden_ratio = 0x9E3779B9u;
    constexpr unsigned shift_a = 13, shift_b = 17, shift_c = 5;
    uint32_t token = now ^ (previous + golden_ratio);
    token ^= token << shift_a;
    token ^= token >> shift_b;
    token ^= token << shift_c;
    return token == 0 ? golden_ratio : token;
}

namespace {
using sysex_wire::group_bytes;
using sysex_wire::packed_size;
using sysex_wire::trailer_bytes;
constexpr uint8_t reply_size_bits = SLATE_MIDI_DATA_BITS + 1u;
constexpr uint8_t reply_status_shift = reply_size_bits + 1u;
constexpr uint16_t reply_size_mask = (uint16_t{1} << reply_size_bits) - 1u;
constexpr uint16_t reply_object_chunk_mask = uint16_t{1} << reply_size_bits;
constexpr uint8_t reply_status_bits = sizeof(uint16_t) * CHAR_BIT - reply_status_shift;
constexpr uint16_t reply_status_mask = (uint16_t{1} << reply_status_bits) - 1u;
enum Offset : uint8_t {
    model_at = 1 + sizeof(manufacturer), device_at, version_at, command_at, target_at,
    transaction_at, sequence_at = transaction_at + 2, size_at = sequence_at + 2, body_at = size_at + 2
};
constexpr uint8_t packing_groups_per_slice = 4;
static_assert(body_at + packed_size(max_body_bytes) + trailer_bytes <= midi_sysex_wire_limit_bytes);
static_assert(max_body_bytes <= reply_size_mask);
static_assert(static_cast<uint16_t>(Status::cancelled) <= reply_status_mask);

uint16_t header_crc(const uint8_t* wire) { return sysex_wire::crc(wire + model_at, body_at - model_at); }
}

uint16_t group(Command command) {
    return command_group(command);
}

bool frame_command(const uint8_t* wire, uint32_t size, Command& command) {
    if (size < body_at + trailer_bytes || wire[0] != SLATE_MIDI_SYSEX_START ||
        !bytes_equal(wire + 1, manufacturer, sizeof(manufacturer)) ||
        wire[model_at] != model || wire[device_at] != device || wire[version_at] != version)
        return false;
    const auto candidate = static_cast<Command>(wire[command_at]);
    if (group(candidate) == 0 && candidate != Command::confirm_decision) return false;
    command = candidate;
    return true;
}

uint16_t frame_group(const uint8_t* wire, uint32_t size) {
    Command command{};
    return frame_command(wire, size, command) ? group(command) : 0;
}

bool source_allowed(MidiService& midi, const MidiTransmit& midi_tx, Source source, uint16_t permission_group) {
    return permission_group != 0 && midi_tx.allows(source.port, permission_group) &&
           (midi.rx_groups(source.port) & permission_group) != 0 &&
           MidiTransmit::connected(source.port) &&
           slate_midi_capture_rx_enabled(source.port) &&
           midi_capture_generation_current(midi, source.port, source.generation);
}

bool Frame::receive(Request& request, const uint8_t* wire, uint32_t size) {
    Command command{};
    if (!frame_command(wire, size, command) || size > midi_sysex_wire_limit_bytes ||
        wire[size - 1] != SLATE_MIDI_SYSEX_END) return false;
    for (uint8_t i = command_at; i < body_at; ++i) if (wire[i] & SLATE_MIDI_STATUS_BIT) return false;
    const auto body = sysex_wire::load_word14(wire + size_at);
    const auto transaction = sysex_wire::load_word14(wire + transaction_at);
    if (transaction == 0 || body > max_body_bytes ||
        static_cast<uint32_t>(body_at + packed_size(body) + trailer_bytes) != size) return false;
    extent_ = size - trailer_bytes;
    for (uint8_t i = 0; i < sysex_wire::crc_parts; ++i) if (wire[extent_ + i] & SLATE_MIDI_STATUS_BIT) return false;
    std::memcpy(bytes_, wire, size);
    request.size = body;
    request.resumed = false;
    request.message = {transaction, sysex_wire::load_word14(wire + sequence_at),
                       static_cast<Command>(wire[command_at]),
                       static_cast<Target>(wire[target_at])};
    cursor_ = body_at;
    decoded_ = 0;
    crc_ = header_crc(wire);
    state_ = State::decoding;
    return true;
}

bool Frame::decode_slice(Request& request) {
    for (uint8_t group = 0; group < packing_groups_per_slice && decoded_ < request.size; ++group) {
        const uint32_t count = std::min<uint32_t>(group_bytes, request.size - decoded_);
        crc_ = sysex_wire::crc(bytes_ + cursor_, count + 1, crc_);
        if (!sysex_wire::unpack_group(bytes_ + cursor_, count, request.body + decoded_)) { cancel(); return false; }
        cursor_ = static_cast<uint16_t>(cursor_ + count + 1);
        decoded_ = static_cast<uint16_t>(decoded_ + count);
    }
    if (decoded_ < request.size) return false;
    const bool valid = sysex_wire::crc_matches(bytes_ + extent_, crc_);
    cancel();
    return valid;
}

void Frame::begin_reply(Message message, const Reply& reply) {
    bytes_[0] = SLATE_MIDI_SYSEX_START;
    std::memcpy(bytes_ + 1, manufacturer, sizeof(manufacturer));
    bytes_[model_at] = model;
    bytes_[device_at] = device;
    bytes_[version_at] = version;
    bytes_[command_at] = static_cast<uint8_t>(message.command) | reply_bit;
    bytes_[target_at] = static_cast<uint8_t>(message.target);
    sysex_wire::store_word14(bytes_ + transaction_at, message.transaction);
    sysex_wire::store_word14(bytes_ + sequence_at, message.sequence);
    sysex_wire::store_word14(bytes_ + size_at, static_cast<uint16_t>(1 + reply.size));
    extent_ = reply.size | (reply.uses_object_chunk ? reply_object_chunk_mask : 0) |
        (static_cast<uint16_t>(reply.status) << reply_status_shift);
    crc_ = header_crc(bytes_);
    cursor_ = body_at;
    decoded_ = 0;
    state_ = State::encoding;
}

void Frame::encode_slice(const uint8_t* inline_reply_body, const uint8_t* object_chunk) {
    const auto reply_size = extent_ & reply_size_mask;
    const auto reply_status = static_cast<uint8_t>((extent_ >> reply_status_shift) & reply_status_mask);
    const uint16_t body = 1 + reply_size;
    const auto* bytes = (extent_ & reply_object_chunk_mask) ? object_chunk : inline_reply_body;
    for (uint8_t group = 0; group < packing_groups_per_slice && decoded_ < body; ++group) {
        const uint32_t count = std::min<uint32_t>(group_bytes, body - decoded_);
        uint8_t raw[group_bytes];
        for (uint32_t i = 0; i < count; ++i) raw[i] = decoded_ + i == 0 ? reply_status : bytes[decoded_ + i - 1];
        const auto written = sysex_wire::pack_group(raw, count, bytes_ + cursor_);
        crc_ = sysex_wire::crc(bytes_ + cursor_, written, crc_);
        cursor_ = static_cast<uint16_t>(cursor_ + written);
        decoded_ = static_cast<uint16_t>(decoded_ + count);
    }
    if (decoded_ < body) return;
    sysex_wire::store_crc(bytes_ + cursor_, crc_);
    cursor_ = static_cast<uint16_t>(cursor_ + sysex_wire::crc_parts);
    bytes_[cursor_++] = SLATE_MIDI_SYSEX_END;
    state_ = State::ready;
}
}

namespace slate {
using namespace public_sysex;
PublicMidi::Mutation PublicMidi::Mutation::of(const Request& request) {
    return {request.message, static_cast<uint8_t>(request.size), digest_bytes(fnv_offset, request.body, request.size)};
}

PublicMidi::Session& PublicMidi::session(Source source, uint32_t now) {
    auto& session = sessions_[source.slot()];
    if (session.generation != source.generation || session.session_generation == 0) {
        session = {};
        session.generation = source.generation;
        renew(session, now);
    }
    return session;
}

bool PublicMidi::session_current(Source source, uint32_t session_generation) const {
    const auto& s = sessions_[source.slot()];
    return s.generation == source.generation && s.session_generation == session_generation;
}

bool PublicMidi::replay_terminal_reply(const Session& source_session, const Request& request,
                                       public_sysex::Reply& reply, uint32_t now) const {
    if (source_session.mutation.message.transaction != request.message.transaction) return false;
    if (source_session.mutation.matches(request) &&
        !elapsed(now, source_session.completed, public_sysex::receipt_timeout_us)) {
        reply.status = source_session.status;
        reply.size = source_session.size;
        std::memcpy(reply.body, source_session.data, reply.size);
    } else {
        reply.status = Status::sequence;
    }
    return true;
}

void PublicMidi::renew(Session& session, uint32_t now) {
    const auto generation = session.generation;
    const auto previous = session.session_generation;
    session = {};
    session.generation = generation;
    do {
        issued_generation_ = public_sysex::next_token(now, issued_generation_);
    } while (issued_generation_ == previous);
    session.session_generation = issued_generation_;
}

void PublicMidi::discard_stale_sessions(slate_midi_port port, uint32_t generation) {
    const uint8_t first = port == SLATE_MIDI_DIN ? 0 : 1;
    const uint8_t end = port == SLATE_MIDI_DIN ? 1 : public_sysex::session_slot_count;
    for (uint8_t slot = first; slot < end; ++slot)
        if (sessions_[slot].generation != generation) sessions_[slot] = {};
}

void PublicMidi::renew_port_generations(const slate_midi_capture_epoch (&before)[SLATE_MIDI_PORT_COUNT],
                                        const MidiInputBoundary& boundary) {
    for (uint8_t slot = 0; slot < public_sysex::session_slot_count; ++slot) {
        const uint8_t port = slot == 0 ? SLATE_MIDI_DIN : SLATE_MIDI_USB;
        if (sessions_[slot].generation == before[port].generation)
            sessions_[slot].generation = boundary.generations[port];
    }
    const auto port = static_cast<uint8_t>(request_.source.port);
    if (port < SLATE_MIDI_PORT_COUNT && request_.source.generation == before[port].generation)
        request_.source.generation = boundary.generations[port];
}

void PublicMidi::remember(Source source, const Mutation& mutation, const public_sysex::Reply& reply, uint32_t now,
                          uint16_t permission_group) {
    auto& session = sessions_[source.slot()];
    if (session.generation != source.generation) return;
    session.mutation = mutation;
    session.permission_group = permission_group ? permission_group : public_sysex::group(mutation.message.command);
    session.completed = now;
    session.status = reply.status;
    session.size = static_cast<uint8_t>(reply.size);
    std::memcpy(session.data, reply.body, reply.size);
}

void PublicMidi::commit(Session& target_session, const Request& request, const public_sysex::Reply& reply,
                        uint32_t now, uint16_t permission_group) {
    target_session.high_water_ = request.message.transaction;
    remember(request.source, Mutation::of(request), reply, now, permission_group);
}

void PublicMidi::commit(Session& target_session, Source source, const Mutation& mutation,
                        const public_sysex::Reply& reply, uint32_t now, uint16_t permission_group) {
    target_session.high_water_ = mutation.message.transaction;
    remember(source, mutation, reply, now, permission_group);
}

bool PublicMidi::receive_frame(Source source, const uint8_t* wire, uint32_t count) {
    if (queued_ || frame_.state() != public_sysex::Frame::State::idle || !frame_.receive(request_, wire, count))
        return false;
    request_.source = source;
    return true;
}

bool PublicMidi::queue_reply(Source source, uint16_t permission, Message message, const public_sysex::Reply& reply) {
    if (reply.uses_object_chunk ? reply.size > public_sysex::chunk_bytes : reply.size > sizeof(reply.body))
        return false;
    reply_source_ = source;
    reply_group_ = permission;
    if (!reply.uses_object_chunk && reply.size != 0)
        std::memcpy(request_.body, reply.body, reply.size);
    frame_.begin_reply(message, reply);
    return true;
}

void PublicMidi::cancel_pending_request() {
    queued_ = false;
    if (frame_.state() == public_sysex::Frame::State::decoding) frame_.cancel();
}
}
