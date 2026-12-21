/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "wire_protocol.h"
#include "sysex_wire.h"

#include <algorithm>
#include <climits>
#include <cstring>

namespace slate_editor {
namespace {

constexpr uint8_t kDataBits = slate::sysex_wire::data_bits;
constexpr uint8_t kStatusBit = 1u << kDataBits;
constexpr size_t kHeaderBytes = 1u + sizeof(wire::manufacturer) + 11u;
constexpr size_t kTrailerBytes = slate::sysex_wire::trailer_bytes;

void append_le16(std::vector<uint8_t>& out, uint16_t v) {
    out.push_back(static_cast<uint8_t>(v & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
}

void append_le32(std::vector<uint8_t>& out, uint32_t v) {
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<uint8_t>((v >> (8 * i)) & 0xFFu));
}

uint16_t read_le16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

uint32_t read_le32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

uint64_t read_le64(const uint8_t* p) {
    return static_cast<uint64_t>(read_le32(p)) | (static_cast<uint64_t>(read_le32(p + 4)) << 32);
}

std::string read_fixed_ascii(const uint8_t* p, size_t width) {
    size_t len = 0;
    while (len < width && p[len] != 0) ++len;
    return std::string(reinterpret_cast<const char*>(p), len);
}

void append_fixed_ascii(std::vector<uint8_t>& out, const std::string& text, size_t width) {
    const size_t n = std::min(text.size(), width);
    for (size_t i = 0; i < width; ++i)
        out.push_back(i < n ? static_cast<uint8_t>(text[i]) : 0u);
}

void append_word14(std::vector<uint8_t>& out, uint16_t v) {
    uint8_t bytes[2];
    slate::sysex_wire::store_word14(bytes, v);
    out.insert(out.end(), bytes, bytes + sizeof(bytes));
}

} // namespace

float ScalarWireValue::as_float() const {
    if (bytes.size() != 4u) return 0.0f;
    float v = 0.0f;
    std::memcpy(&v, bytes.data(), 4u);
    return v;
}

int32_t ScalarWireValue::as_int32() const {
    if (bytes.size() != 4u) return 0;
    uint32_t u = read_le32(bytes.data());
    int32_t v = 0;
    std::memcpy(&v, &u, 4u);
    return v;
}

bool ScalarWireValue::as_bool() const {
    return as_int32() != 0;
}

std::string ScalarWireValue::as_token() const {
    return std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
}

ScalarWireValue ScalarWireValue::from_float(float v) {
    ScalarWireValue out{ScalarCodec::float32, std::vector<uint8_t>(4u, 0u)};
    std::memcpy(out.bytes.data(), &v, 4u);
    return out;
}

ScalarWireValue ScalarWireValue::from_int32(int32_t v) {
    ScalarWireValue out{ScalarCodec::int32, {}};
    uint32_t u = 0;
    std::memcpy(&u, &v, 4u);
    append_le32(out.bytes, u);
    return out;
}

ScalarWireValue ScalarWireValue::from_bool(bool v) {
    ScalarWireValue out{ScalarCodec::int32, {}};
    append_le32(out.bytes, v ? 1u : 0u);
    return out;
}

ScalarWireValue ScalarWireValue::from_token(const std::string& token) {
    ScalarWireValue out{ScalarCodec::enum_token, {}};
    out.bytes.assign(token.begin(), token.end());
    return out;
}

std::vector<uint8_t> encode_request(wire::Command command, wire::Target target, uint16_t transaction,
                                    uint16_t sequence, const std::vector<uint8_t>& body) {
    std::vector<uint8_t> frame;
    frame.reserve(kHeaderBytes + slate::sysex_wire::packed_size(static_cast<uint32_t>(body.size())) + kTrailerBytes);
    frame.push_back(kSysexStart);
    for (uint8_t b : wire::manufacturer) frame.push_back(b);
    frame.push_back(static_cast<uint8_t>(wire::model));
    frame.push_back(static_cast<uint8_t>(wire::device));
    frame.push_back(static_cast<uint8_t>(wire::version));
    frame.push_back(static_cast<uint8_t>(command));
    frame.push_back(static_cast<uint8_t>(target));
    append_word14(frame, transaction);
    append_word14(frame, sequence);
    append_word14(frame, static_cast<uint16_t>(body.size()));
    for (size_t offset = 0; offset < body.size(); offset += kDataBits) {
        const auto count = static_cast<uint32_t>(std::min<size_t>(kDataBits, body.size() - offset));
        uint8_t packed[slate::sysex_wire::group_bytes + 1];
        const auto written = slate::sysex_wire::pack_group(body.data() + offset, count, packed);
        frame.insert(frame.end(), packed, packed + written);
    }
    const size_t crc_start = 1u + sizeof(wire::manufacturer);
    uint8_t crc[slate::sysex_wire::crc_parts];
    slate::sysex_wire::store_crc(crc, slate::sysex_wire::crc(frame.data() + crc_start,
        static_cast<uint32_t>(frame.size() - crc_start)));
    frame.insert(frame.end(), crc, crc + sizeof(crc));
    frame.push_back(kSysexEnd);
    return frame;
}

bool decode_reply(const uint8_t* frame, size_t size, DecodedReply& out) {
    if (frame == nullptr || size < kHeaderBytes + kTrailerBytes) return false;
    if (frame[0] != kSysexStart || frame[size - 1u] != kSysexEnd) return false;
    for (size_t i = 0; i < sizeof(wire::manufacturer); ++i)
        if (frame[1u + i] != wire::manufacturer[i]) return false;
    const size_t base = 1u + sizeof(wire::manufacturer);
    if (frame[base + 0u] != wire::model || frame[base + 1u] != wire::device ||
        frame[base + 2u] != wire::version)
        return false;
    for (size_t i = base; i + 1u < size; ++i)
        if (frame[i] & kStatusBit) return false;
    const uint8_t raw_cmd = frame[base + 3u];
    if ((raw_cmd & wire::reply_bit) == 0) return false;
    const size_t crc_offset = size - kTrailerBytes;
    if (!slate::sysex_wire::crc_matches(frame + crc_offset,
            slate::sysex_wire::crc(frame + base, static_cast<uint32_t>(crc_offset - base))))
        return false;
    const uint16_t body_len = slate::sysex_wire::load_word14(frame + base + 9u);
    if (body_len == 0u || body_len > wire::max_body_bytes) return false;
    const size_t packed = slate::sysex_wire::packed_size(body_len);
    if (kHeaderBytes + packed + kTrailerBytes != size) return false;
    std::vector<uint8_t> decoded(body_len);
    size_t cursor = kHeaderBytes;
    for (size_t offset = 0; offset < body_len; offset += kDataBits) {
        const auto count = static_cast<uint32_t>(std::min<size_t>(kDataBits, body_len - offset));
        if (!slate::sysex_wire::unpack_group(frame + cursor, count, decoded.data() + offset)) return false;
        cursor += count + 1u;
    }
    if (cursor != crc_offset) return false;
    out.command = static_cast<wire::Command>(raw_cmd & ~wire::reply_bit);
    out.target = static_cast<wire::Target>(frame[base + 4u]);
    out.transaction = slate::sysex_wire::load_word14(frame + base + 5u);
    out.sequence = slate::sysex_wire::load_word14(frame + base + 7u);
    out.status = static_cast<wire::Status>(decoded[0]);
    out.payload.assign(decoded.begin() + 1, decoded.end());
    return true;
}

std::vector<uint8_t> build_session_body(uint32_t session_generation) {
    std::vector<uint8_t> out;
    append_le32(out, session_generation);
    return out;
}

std::vector<uint8_t> build_parameter_read_body(const std::vector<uint16_t>& addresses) {
    std::vector<uint8_t> out;
    out.reserve(addresses.size() * wire::parameter_address_bytes);
    for (const uint16_t address : addresses) append_le16(out, address);
    return out;
}

std::vector<uint8_t> build_parameter_write_body(uint32_t session_generation, uint16_t address,
                                                uint32_t guard_a, uint32_t guard_b,
                                                const ScalarWireValue& value) {
    std::vector<uint8_t> out;
    out.reserve(wire::parameter_write_request_bytes + value.bytes.size());
    append_le32(out, session_generation);
    append_le16(out, address);
    append_le32(out, guard_a);
    append_le32(out, guard_b);
    out.push_back(static_cast<uint8_t>(value.codec));
    out.push_back(static_cast<uint8_t>(value.bytes.size()));
    out.insert(out.end(), value.bytes.begin(), value.bytes.end());
    return out;
}

std::vector<uint8_t> build_import_begin_sound_body(uint32_t session_generation, uint32_t incarnation,
                                                   uint32_t revision, uint32_t object_length) {
    std::vector<uint8_t> out;
    append_le32(out, session_generation);
    append_le32(out, incarnation);
    append_le32(out, revision);
    append_le32(out, object_length);
    return out;
}

std::vector<uint8_t> build_import_chunk_body(uint32_t session_generation, const uint8_t* data, size_t length) {
    std::vector<uint8_t> out;
    out.reserve(4u + length);
    append_le32(out, session_generation);
    out.insert(out.end(), data, data + length);
    return out;
}

std::vector<uint8_t> build_sequencer_action_body(uint32_t session_generation, wire::SequencerAction action,
                                                 uint8_t timbre, uint8_t index, uint32_t expected_phrase_identity) {
    std::vector<uint8_t> out;
    append_le32(out, session_generation);
    out.push_back(static_cast<uint8_t>(action));
    out.push_back(timbre);
    out.push_back(index);
    append_le32(out, expected_phrase_identity);
    return out;
}

std::vector<uint8_t> build_asset_list_body(uint8_t start_index, uint8_t max_count, uint32_t expected_media_epoch) {
    std::vector<uint8_t> out{start_index, max_count};
    append_le32(out, expected_media_epoch);
    return out;
}

std::vector<uint8_t> build_catalog_list_body(uint8_t kind, uint8_t bank, uint8_t start_slot, uint8_t max_entries,
                                             uint8_t expected_project, uint32_t expected_media_epoch) {
    std::vector<uint8_t> out{kind, bank, start_slot, max_entries, expected_project};
    append_le32(out, expected_media_epoch);
    return out;
}

std::vector<uint8_t> build_catalog_banks_body(uint8_t kind, uint8_t expected_project, uint32_t expected_media_epoch) {
    std::vector<uint8_t> out{kind, expected_project};
    append_le32(out, expected_media_epoch);
    return out;
}

std::vector<uint8_t> build_library_program_body(uint32_t session_generation, wire::ProgramAction action,
                                                uint8_t expected_project, uint32_t expected_media_epoch,
                                                uint8_t bank, uint8_t slot, uint32_t incarnation, uint32_t revision,
                                                const std::string* name) {
    std::vector<uint8_t> out;
    append_le32(out, session_generation);
    out.push_back(wire::library_program_kind);
    out.push_back(static_cast<uint8_t>(action));
    out.push_back(expected_project);
    append_le32(out, expected_media_epoch);
    out.push_back(bank);
    out.push_back(slot);
    append_le32(out, incarnation);
    append_le32(out, revision);
    if (name != nullptr) append_fixed_ascii(out, *name, kProgramNameBytes);
    return out;
}

std::vector<uint8_t> build_library_project_body(uint32_t session_generation, wire::ProjectAction action,
                                                uint8_t expected_project, uint32_t expected_media_epoch,
                                                uint8_t target_project) {
    std::vector<uint8_t> out;
    append_le32(out, session_generation);
    out.push_back(wire::library_project_kind);
    out.push_back(static_cast<uint8_t>(action));
    out.push_back(expected_project);
    append_le32(out, expected_media_epoch);
    out.push_back(target_project);
    return out;
}

std::vector<uint8_t> build_library_pattern_body(uint32_t session_generation, uint8_t pattern_kind,
                                                wire::LibraryPatternAction action, uint8_t expected_project,
                                                uint32_t expected_media_epoch, uint8_t timbre,
                                                uint8_t resident_slot, uint32_t incarnation, uint32_t revision,
                                                uint8_t catalog_bank, uint8_t catalog_slot,
                                                const std::string* name) {
    std::vector<uint8_t> out;
    append_le32(out, session_generation);
    out.push_back(pattern_kind);
    out.push_back(static_cast<uint8_t>(action));
    out.push_back(expected_project);
    append_le32(out, expected_media_epoch);
    out.push_back(pattern_kind);
    out.push_back(timbre);
    out.push_back(resident_slot);
    append_le32(out, incarnation);
    append_le32(out, revision);
    const uint16_t required = wire::library_request_bytes(action);
    if (required == wire::library_pattern_slot_bytes || required == wire::library_pattern_named_bytes) {
        out.push_back(catalog_bank);
        out.push_back(catalog_slot);
    }
    if (required == wire::library_pattern_named_bytes)
        append_fixed_ascii(out, name ? *name : std::string{}, kPatternNameBytes);
    return out;
}

std::vector<uint8_t> build_pattern_status_body(uint8_t pattern_kind, uint8_t timbre, uint8_t resident_slot) {
    return {pattern_kind, timbre, resident_slot};
}

std::vector<uint8_t> build_device_action_body(uint32_t session_generation, wire::DeviceAction action) {
    std::vector<uint8_t> out;
    append_le32(out, session_generation);
    out.push_back(static_cast<uint8_t>(action));
    return out;
}

std::vector<uint8_t> build_confirm_decision_body(uint32_t session_generation, uint32_t confirm_token,
                                                 wire::ConfirmDecision decision) {
    std::vector<uint8_t> out;
    append_le32(out, session_generation);
    append_le32(out, confirm_token);
    out.push_back(static_cast<uint8_t>(decision));
    return out;
}

bool parse_identify_reply(const std::vector<uint8_t>& p, IdentifyReply& out) {
    if (p.size() != wire::identify_reply_bytes) return false;
    out.command_bitmap = read_le64(p.data() + wire::identify_reply_command_bitmap_offset);
    out.max_body_bytes = read_le16(p.data() + wire::identify_reply_max_body_bytes_offset);
    out.program_max_bytes = read_le32(p.data() + wire::identify_reply_program_max_bytes_offset);
    out.pattern_max_bytes = read_le32(p.data() + wire::identify_reply_pattern_max_bytes_offset);
    out.pattern_kind_mask = read_le32(p.data() + wire::identify_reply_pattern_kind_mask_offset);
    out.feature_flags = read_le32(p.data() + wire::identify_reply_feature_flags_offset);
    std::memcpy(out.catalog_sha256.data(), p.data() + wire::identify_reply_catalog_sha256_offset,
                slate::sha256_digest_bytes);
    out.session_generation = read_le32(p.data() + wire::identify_reply_session_generation_offset);
    return true;
}

bool parse_live_status_reply(const std::vector<uint8_t>& p, LiveStatus& out) {
    if (p.size() != wire::live_status_reply_bytes) return false;
    const uint8_t* h = p.data() + wire::live_status_reply_header_offset;
    out.session_generation = read_le32(h + wire::live_status_header_session_generation_offset);
    out.active_project = h[wire::live_status_header_active_project_offset];
    out.media_epoch = read_le32(h + wire::live_status_header_media_epoch_offset);
    out.media_status = h[wire::live_status_header_media_status_offset];
    out.transport_state = h[wire::live_status_header_transport_state_offset];
    out.clock_source = h[wire::live_status_header_clock_source_offset];
    out.stored_bpm = read_le32(h + wire::live_status_header_stored_bpm_offset);
    out.device_flags = h[wire::live_status_header_device_flags_offset];
    out.capture_owner = h[wire::live_status_header_capture_owner_offset];
    out.capture_flags = h[wire::live_status_header_capture_flags_offset];
    out.capture_length = h[wire::live_status_header_capture_length_offset];
    out.pending_confirm_token = read_le32(h + wire::live_status_header_pending_confirm_token_offset);
    out.pending_confirm_reason = h[wire::live_status_header_pending_confirm_reason_offset];
    out.pending_confirm_target = h[wire::live_status_header_pending_confirm_target_offset];
    out.asset_pending = h[wire::live_status_header_asset_pending_offset] != 0u;
    out.config_revision = read_le32(h + wire::live_status_header_config_revision_offset);
    for (size_t i = 0; i < slate::voice_allocation_timbre_count; ++i) {
        const uint8_t* t = p.data() + wire::live_status_reply_timbre_offset + i * wire::live_status_timbre_bytes;
        auto& dst = out.timbre[i];
        dst.active_engine = t[wire::live_status_timbre_active_engine_offset];
        dst.sound_incarnation = read_le32(t + wire::live_status_timbre_sound_incarnation_offset);
        dst.sound_revision = read_le32(t + wire::live_status_timbre_sound_revision_offset);
        dst.state_flags = t[wire::live_status_timbre_state_flags_offset];
        dst.seq_mode = t[wire::live_status_timbre_seq_mode_offset];
        dst.seq_trigger = t[wire::live_status_timbre_seq_trigger_offset];
        dst.working_length = t[wire::live_status_timbre_working_length_offset];
        dst.active_length = t[wire::live_status_timbre_active_length_offset];
        dst.active_playhead = t[wire::live_status_timbre_active_playhead_offset];
        dst.pending_class = t[wire::live_status_timbre_pending_class_offset];
        dst.phrase_identity = read_le32(t + wire::live_status_timbre_phrase_identity_offset);
        dst.source_steps = read_le32(t + wire::live_status_timbre_source_steps_offset);
        dst.consumed_events = read_le32(t + wire::live_status_timbre_consumed_events_offset);
        for (size_t slot = 0; slot < dst.banks.size(); ++slot) {
            const uint8_t* b = t + wire::live_status_timbre_wavetable_selections_offset + slot * wire::asset_selection_bytes;
            dst.banks[slot] = {b[wire::asset_selection_bank_number_offset], b[wire::asset_selection_kind_offset],
                               b[wire::asset_selection_frame_count_offset],
                               b[wire::asset_selection_effective_frame_offset]};
        }
        dst.program_bank = t[wire::live_status_timbre_program_bank_offset];
        dst.program_slot = t[wire::live_status_timbre_program_slot_offset];
        dst.morph_bank = t[wire::live_status_timbre_morph_bank_offset];
        dst.morph_slot = t[wire::live_status_timbre_morph_slot_offset];
        dst.morph_state = t[wire::live_status_timbre_morph_state_offset];
        dst.sound_name = read_fixed_ascii(t + wire::live_status_timbre_sound_name_offset, kProgramNameBytes);
    }
    return true;
}

bool parse_confirm_reply(const std::vector<uint8_t>& p, ConfirmInfo& out) {
    if (p.size() != wire::confirm_bytes) return false;
    out.confirm_token = read_le32(p.data() + wire::confirm_confirm_token_offset);
    out.reason = static_cast<wire::ConfirmReason>(p[wire::confirm_reason_offset]);
    out.target = static_cast<wire::Target>(p[wire::confirm_target_offset]);
    out.kind = p[wire::confirm_kind_offset];
    out.bank = p[wire::confirm_bank_offset];
    out.slot_or_project = p[wire::confirm_slot_or_project_offset];
    out.observed_revision = read_le32(p.data() + wire::confirm_observed_revision_offset);
    out.media_epoch = read_le32(p.data() + wire::confirm_media_epoch_offset);
    return true;
}

static bool parse_scalar_record(const std::vector<uint8_t>& p, size_t& at, ScalarWireValue& out) {
    if (p.size() - at < wire::scalar_record_bytes) return false;
    const size_t length = p[at + wire::scalar_record_length_offset];
    const size_t start = at + wire::scalar_record_value_offset;
    if (p.size() - start < length) return false;
    out.codec = static_cast<ScalarCodec>(p[at + wire::scalar_record_codec_offset]);
    out.bytes.assign(p.begin() + static_cast<std::ptrdiff_t>(start),
                     p.begin() + static_cast<std::ptrdiff_t>(start + length));
    at = start + length;
    return true;
}

bool parse_parameter_read_reply(const std::vector<uint8_t>& p, std::vector<ScalarWireValue>& out) {
    if (p.size() < wire::parameter_read_reply_bytes) return false;
    out.assign(p[wire::parameter_read_reply_count_offset], ScalarWireValue{});
    size_t at = wire::parameter_read_reply_entries_offset;
    for (ScalarWireValue& value : out)
        if (!parse_scalar_record(p, at, value)) return false;
    return at == p.size();
}

bool parse_parameter_write_reply(const std::vector<uint8_t>& p, uint8_t& flags, ScalarWireValue& out) {
    if (p.size() < wire::parameter_write_reply_bytes) return false;
    flags = p[wire::parameter_write_reply_flags_offset];
    size_t at = wire::parameter_write_reply_codec_offset;
    return parse_scalar_record(p, at, out) && at == p.size();
}

bool parse_asset_list_reply(const std::vector<uint8_t>& p, AssetPage& out) {
    if (p.size() < wire::asset_list_reply_bytes) return false;
    const uint8_t count = p[wire::asset_list_reply_returned_count_offset];
    if (p.size() != static_cast<size_t>(wire::asset_list_reply_entries_offset) + count * wire::asset_entry_bytes)
        return false;
    out.media_epoch = read_le32(p.data() + wire::asset_list_reply_media_epoch_offset);
    out.start_index = p[wire::asset_list_reply_start_index_offset];
    out.scanned_count = p[wire::asset_list_reply_scanned_count_offset];
    const unsigned end = static_cast<unsigned>(out.start_index) + out.scanned_count;
    if (!out.scanned_count || out.scanned_count > wire::asset_list_max_count || count > out.scanned_count ||
        end > slate::wavetable_format::max_banks) return false;
    out.entries.clear();
    out.entries.reserve(count);
    for (uint8_t i = 0; i < count; ++i) {
        const uint8_t* e = p.data() + wire::asset_list_reply_entries_offset + i * wire::asset_entry_bytes;
        AssetBank bank{};
        bank.number = e[wire::asset_entry_bank_number_offset];
        bank.kind = e[wire::asset_entry_kind_offset];
        bank.frame_count = e[wire::asset_entry_frame_count_offset];
        if (bank.number < out.start_index || bank.number >= end ||
            (!out.entries.empty() && bank.number <= out.entries.back().number)) return false;
        if (bank.kind == slate::wavetable_format::morph_kind) {
            if (bank.frame_count != slate::wavetable_format::morph_frames) return false;
        } else if (bank.kind != slate::wavetable_format::single_kind ||
                   bank.frame_count < slate::wavetable_format::single_minimum_frame_count ||
                   bank.frame_count > slate::wavetable_format::single_maximum_frame_count) return false;
        bank.name = read_fixed_ascii(e + wire::asset_entry_name_offset, kAssetNameBytes);
        out.entries.push_back(std::move(bank));
    }
    return true;
}

bool catalog_reply_matches(const std::vector<uint8_t>& p, const LiveStatus& live, uint8_t kind, uint8_t bank) {
    return p.size() >= wire::catalog_header_bytes && p[wire::catalog_header_media_error_offset] == 0 &&
           p[wire::catalog_header_kind_offset] == kind && p[wire::catalog_header_bank_offset] == bank &&
           p[wire::catalog_header_active_project_offset] == live.active_project &&
           read_le32(p.data() + wire::catalog_header_media_epoch_offset) == live.media_epoch;
}

bool parse_catalog_project_reply(const std::vector<uint8_t>& p, std::vector<CatalogProjectEntry>& out) {
    if (p.size() < wire::catalog_header_bytes) return false;
    const uint8_t count = p[wire::catalog_header_returned_count_offset];
    if (p.size() != static_cast<size_t>(wire::catalog_header_bytes) + count * wire::catalog_project_entry_bytes)
        return false;
    out.clear();
    out.reserve(count);
    for (uint8_t i = 0; i < count; ++i) {
        const uint8_t* e = p.data() + wire::catalog_header_bytes + i * wire::catalog_project_entry_bytes;
        out.push_back({e[wire::catalog_project_entry_project_offset], e[wire::catalog_project_entry_flags_offset]});
    }
    return true;
}

bool parse_catalog_program_reply(const std::vector<uint8_t>& p, std::vector<CatalogProgramEntry>& out) {
    if (p.size() < wire::catalog_header_bytes) return false;
    const uint8_t count = p[wire::catalog_header_returned_count_offset];
    if (p.size() != static_cast<size_t>(wire::catalog_header_bytes) + count * wire::catalog_program_entry_bytes)
        return false;
    out.clear();
    out.reserve(count);
    for (uint8_t i = 0; i < count; ++i) {
        const uint8_t* e = p.data() + wire::catalog_header_bytes + i * wire::catalog_program_entry_bytes;
        const auto category = e[wire::catalog_program_entry_category_offset];
        if (category >= slate::preset::program_category_count) return false;
        out.push_back({e[wire::catalog_program_entry_slot_offset], e[wire::catalog_program_entry_flags_engine_offset],
                       read_fixed_ascii(e + wire::catalog_program_entry_name_offset, kProgramNameBytes), category});
    }
    return true;
}

bool parse_catalog_pattern_reply(const std::vector<uint8_t>& p, std::vector<CatalogPatternEntry>& out) {
    if (p.size() < wire::catalog_header_bytes) return false;
    const uint8_t count = p[wire::catalog_header_returned_count_offset];
    if (p.size() != static_cast<size_t>(wire::catalog_header_bytes) + count * wire::catalog_pattern_entry_bytes)
        return false;
    out.clear();
    out.reserve(count);
    for (uint8_t i = 0; i < count; ++i) {
        const uint8_t* e = p.data() + wire::catalog_header_bytes + i * wire::catalog_pattern_entry_bytes;
        out.push_back({e[wire::catalog_pattern_entry_slot_offset], e[wire::catalog_pattern_entry_flags_offset],
                       read_fixed_ascii(e + wire::catalog_pattern_entry_name_offset, kPatternNameBytes)});
    }
    return true;
}

bool parse_catalog_banks_reply(const std::vector<uint8_t>& p, std::vector<uint8_t>& banks) {
    if (p.size() != wire::catalog_banks_reply_bytes) return false;
    banks.clear();
    constexpr unsigned bitmap_bytes = wire::catalog_banks_reply_bytes - wire::catalog_banks_reply_bitmap_offset;
    for (unsigned bank = 0; bank < bitmap_bytes * CHAR_BIT; ++bank)
        if (p[wire::catalog_banks_reply_bitmap_offset + bank / CHAR_BIT] >> (bank % CHAR_BIT) & 1u)
            banks.push_back(static_cast<uint8_t>(bank));
    return true;
}

bool parse_pattern_status_reply(const std::vector<uint8_t>& p, PatternStatusReply& out) {
    if (p.size() != wire::pattern_status_reply_bytes) return false;
    out.kind = p[wire::pattern_status_reply_selector_offset + wire::pattern_selector_kind_offset];
    out.timbre = p[wire::pattern_status_reply_selector_offset + wire::pattern_selector_timbre_offset];
    out.slot = p[wire::pattern_status_reply_selector_offset + wire::pattern_selector_slot_offset];
    const auto resident = [&](uint16_t offset) -> PatternResident {
        const uint8_t* r = p.data() + offset;
        return {r[wire::pattern_resident_slot_offset], read_le32(r + wire::pattern_resident_incarnation_offset),
                read_le32(r + wire::pattern_resident_revision_offset)};
    };
    out.playing = resident(wire::pattern_status_reply_playing_offset);
    out.editor = resident(wire::pattern_status_reply_editor_offset);
    out.staged = resident(wire::pattern_status_reply_staged_offset);
    out.queued = resident(wire::pattern_status_reply_queued_offset);
    out.pending = p[wire::pattern_status_reply_pending_offset];
    out.job = p[wire::pattern_status_reply_job_offset];
    for (uint8_t i = 0; i < kAcidWorkingSlotCount; ++i) {
        const uint8_t* w = p.data() + wire::pattern_status_reply_working_offset + i * wire::pattern_working_bytes;
        out.working[i] = {read_le32(w + wire::pattern_working_incarnation_offset),
                          read_le32(w + wire::pattern_working_revision_offset)};
    }
    return true;
}

bool parse_u32_reply(const std::vector<uint8_t>& p, uint32_t& out) {
    if (p.size() != 4u) return false;
    out = read_le32(p.data());
    return true;
}

} // namespace slate_editor
