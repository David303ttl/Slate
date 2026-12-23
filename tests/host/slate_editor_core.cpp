/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "host_test.h"
#include "wavetable_format.h"
#include <algorithm>
#include <vector>
#include "catalog_model.h"
#include "connection_owner.h"
#include "editor_catalog.h"
#include "engine_metadata.h"
#include "midi_transport.h"
#include "preset_bindings.h"
#include "slate_editor_fixture.h"
#include "spsc_ring.h"
#include "sysex_wire.h"
#include "wire_protocol.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <thread>

namespace {
using namespace slate_editor;
namespace wire = slate::public_sysex;

void append_le16(std::vector<uint8_t>& out, uint16_t v) {
    out.push_back(static_cast<uint8_t>(v & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
}

void append_le32(std::vector<uint8_t>& out, uint32_t v) {
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<uint8_t>((v >> (8 * i)) & 0xFFu));
}

void append_le64(std::vector<uint8_t>& out, uint64_t v) {
    append_le32(out, static_cast<uint32_t>(v));
    append_le32(out, static_cast<uint32_t>(v >> 32));
}

std::vector<uint8_t> build_reply_frame(wire::Command cmd, wire::Target target, uint16_t tx, uint16_t seq,
                                       wire::Status status, const std::vector<uint8_t>& payload) {
    std::vector<uint8_t> body;
    body.reserve(1u + payload.size());
    body.push_back(static_cast<uint8_t>(status));
    body.insert(body.end(), payload.begin(), payload.end());
    auto req = encode_request(static_cast<wire::Command>(static_cast<uint8_t>(cmd) | wire::reply_bit),
                              target, tx, seq, body);
    return req;
}

bool decode_request_frame(const std::vector<uint8_t>& frame, wire::Command& cmd, wire::Target& target,
                          uint16_t& tx, uint16_t& seq, std::vector<uint8_t>& body) {
    if (frame.size() < 17u || frame.front() != 0xF0u || frame.back() != 0xF7u) return false;
    const size_t base = 2u;
    cmd = static_cast<wire::Command>(frame[base + 3u]);
    target = static_cast<wire::Target>(frame[base + 4u]);
    tx = static_cast<uint16_t>(frame[base + 5u] | (frame[base + 6u] << 7));
    seq = static_cast<uint16_t>(frame[base + 7u] | (frame[base + 8u] << 7));
    const uint16_t len = static_cast<uint16_t>(frame[base + 9u] | (frame[base + 10u] << 7));
    body.clear();
    size_t cur = 13u;
    while (body.size() < len) {
        const uint8_t mask = frame[cur++];
        const size_t cnt = std::min<size_t>(7u, len - body.size());
        for (size_t b = 0; b < cnt; ++b)
            body.push_back(static_cast<uint8_t>(frame[cur++] | (((mask >> b) & 1u) << 7)));
    }
    return true;
}

std::vector<uint8_t> encode_scalar(const ScalarWireValue& value) {
    std::vector<uint8_t> out{static_cast<uint8_t>(value.codec), static_cast<uint8_t>(value.bytes.size())};
    out.insert(out.end(), value.bytes.begin(), value.bytes.end());
    return out;
}

struct MockDeviceState {
    struct Bank {
        uint8_t number, kind, frames;
    };
    struct Write {
        wire::Target target;
        uint16_t address;
        std::vector<uint8_t> scalar;
    };
    std::mutex mutex;
    std::vector<Bank> banks;
    std::map<std::pair<wire::Target, uint16_t>, std::vector<uint8_t>> scalars;
    std::vector<Write> writes;
    uint16_t cutoff_address{};
    uint16_t selector_address{};
    uint16_t bank_address{};  // A write here answers BUSY once, as a load does.
    bool bank_loading{};
    uint8_t resident{};
    uint32_t asset_pages{};
    bool wrong_asset_epoch{};
    uint8_t project{};
    uint32_t epoch{1u};
    unsigned library_actions{};
    bool wrong_page{};
    bool duplicate_page{};
    std::array<uint8_t, 32> catalog_sha{};
    uint32_t session_gen{0x11223344u};
    uint32_t sound_incarnation[2]{1u, 1u};
    uint32_t sound_revision[2]{1u, 1u};
    uint32_t config_revision{1u};
    uint8_t active_engine[2]{static_cast<uint8_t>(slate::EngineId::subtractive),
                             static_cast<uint8_t>(slate::EngineId::wavetable)};
    uint32_t confirm_token{0u};
    bool disconnected{false};
    int unguarded_writes{0};
    int guarded_writes{0};
    int confirm_decisions{0};
    float last_cutoff_a{0.5f};
    unsigned parameter_reads{};
    bool auditioning{};
    std::vector<wire::ProgramAction> program_actions;
    uint16_t high_water{};
    unsigned export_begins{};
    std::atomic<bool> port_open{};
    std::atomic<unsigned> searches{};
    uint16_t export_tx{};
};

class MockTransport final : public MidiTransport {
public:
    explicit MockTransport(MockDeviceState& st) : state_(st) {}

    std::vector<MidiEndpoint> enumerate_candidates() override {
        ++state_.searches;
        std::lock_guard<std::mutex> lock(state_.mutex);
        if (state_.disconnected) return {};
        return {{"MIDIIN2 (Slate)", "MIDIOUT2 (Slate)", true}};
    }

    bool open(const MidiEndpoint&) override {
        std::lock_guard<std::mutex> lock(state_.mutex);
        if (state_.disconnected) return false;
        open_ = true;
        state_.port_open = true;
        return true;
    }

    void close() override {
        std::lock_guard<std::mutex> lock(rx_mutex_);
        open_ = false;
        state_.port_open = false;
        rx_.clear();
    }

    bool is_open() const override { return open_; }

    bool send_sysex(const std::vector<uint8_t>& frame) override {
        wire::Command cmd{};
        wire::Target target{};
        uint16_t tx = 0, seq = 0;
        std::vector<uint8_t> body;
        if (!decode_request_frame(frame, cmd, target, tx, seq, body)) return false;

        std::lock_guard<std::mutex> lock(state_.mutex);
        if (state_.disconnected) return false;

        std::vector<uint8_t> payload;
        wire::Status status = wire::Status::ok;

        if (cmd == wire::Command::identify) {
            append_le64(payload, wire::command_capability_bitmap);
            append_le16(payload, wire::max_body_bytes);
            append_le32(payload, wire::program_transfer_max_bytes);
            append_le32(payload, wire::pattern_transfer_max_bytes);
            append_le32(payload, 0x07u);
            append_le32(payload, wire::identify_features_sub_mask | wire::identify_features_acid_mask |
                                 wire::identify_features_wavetable_mask | wire::identify_features_fm_mask |
                                 wire::identify_features_cable1_mask);
            payload.insert(payload.end(), state_.catalog_sha.begin(), state_.catalog_sha.end());
            append_le32(payload, state_.session_gen);
        } else if (cmd == wire::Command::session_renew) {
            state_.session_gen += 1u;
            state_.high_water = 0u;
            append_le32(payload, state_.session_gen);
        } else if (cmd == wire::Command::live_status) {
            payload.assign(wire::live_status_reply_bytes, 0u);
            auto put32 = [&](size_t off, uint32_t v) {
                for (int i = 0; i < 4; ++i) payload[off + i] = static_cast<uint8_t>(v >> (8 * i));
            };
            put32(wire::live_status_header_session_generation_offset, state_.session_gen);
            payload[wire::live_status_header_media_status_offset] = wire::media_status_mounted;
            payload[wire::live_status_header_active_project_offset] = state_.project;
            put32(wire::live_status_header_media_epoch_offset, state_.epoch);
            put32(wire::live_status_header_stored_bpm_offset, 120u);
            put32(wire::live_status_header_pending_confirm_token_offset, state_.confirm_token);
            put32(wire::live_status_header_config_revision_offset, state_.config_revision);
            for (size_t t = 0; t < 2u; ++t) {
                const size_t base = wire::live_status_reply_timbre_offset + t * wire::live_status_timbre_bytes;
                payload[base + wire::live_status_timbre_active_engine_offset] = state_.active_engine[t];
                payload[base + wire::live_status_timbre_state_flags_offset] =
                    state_.auditioning && t == 0u ? wire::live_status_state_audition_mask |
                                                    wire::live_status_state_editor_audition_mask : 0;
                put32(base + wire::live_status_timbre_sound_incarnation_offset, state_.sound_incarnation[t]);
                put32(base + wire::live_status_timbre_sound_revision_offset, state_.sound_revision[t]);
                std::memcpy(payload.data() + base + wire::live_status_timbre_sound_name_offset, "MockSound", 9u);
                for (const auto& bank : state_.banks) {
                    if (bank.number != state_.resident) continue;
                    auto* selection = payload.data() + base + wire::live_status_timbre_wavetable_selections_offset;
                    selection[wire::asset_selection_bank_number_offset] = bank.number;
                    selection[wire::asset_selection_kind_offset] = bank.kind;
                    selection[wire::asset_selection_frame_count_offset] = bank.frames;
                }
            }
        } else if (cmd == wire::Command::library_action && tx <= state_.high_water) {
            status = wire::Status::sequence;
        } else if (cmd == wire::Command::library_action) {
            ++state_.library_actions;
            const auto action = static_cast<wire::ProgramAction>(body[wire::library_header_action_offset]);
            state_.program_actions.push_back(action);
            if (action == wire::ProgramAction::audition_cancel) state_.auditioning = false;
            else if (state_.auditioning) status = wire::Status::busy;
        } else if (cmd == wire::Command::catalog_list) {
            const bool bitmap = body.size() == wire::catalog_banks_request_bytes;
            const auto count = bitmap ? 0u : body[wire::catalog_list_request_max_entries_offset];
            payload.assign(bitmap ? wire::catalog_banks_reply_bytes :
                wire::catalog_header_bytes + count * wire::catalog_program_entry_bytes, 0u);
            payload[wire::catalog_header_kind_offset] = wire::library_program_kind;
            payload[wire::catalog_header_active_project_offset] = state_.project;
            payload[wire::catalog_header_media_epoch_offset] = static_cast<uint8_t>(state_.epoch);
            payload[wire::catalog_header_total_slots_offset] = slate::preset::slot_max;
            if (!bitmap) {
                const auto start = body[wire::catalog_list_request_start_slot_offset];
                payload[wire::catalog_header_bank_offset] = state_.wrong_page && start > 1 ?
                    0u : body[wire::catalog_list_request_bank_offset];
                payload[wire::catalog_header_returned_count_offset] = static_cast<uint8_t>(count);
                for (unsigned i = 0; i < count; ++i)
                    payload[wire::catalog_header_bytes + i * wire::catalog_program_entry_bytes] =
                        static_cast<uint8_t>((state_.duplicate_page ? 1 : start) + i);
            }
        } else if (cmd == wire::Command::asset_list) {
            const unsigned first = body[0], scanned = std::min<unsigned>(body[1], slate::wavetable_format::max_banks - first);
            ++state_.asset_pages;
            payload.assign(wire::asset_list_reply_bytes, 0u);
            payload[wire::asset_list_reply_media_epoch_offset] =
                static_cast<uint8_t>(state_.epoch + (state_.wrong_asset_epoch && first > 0));
            payload[wire::asset_list_reply_start_index_offset] = body[0];
            payload[wire::asset_list_reply_scanned_count_offset] = static_cast<uint8_t>(scanned);
            if (body[2] != 0 && body[2] != state_.epoch) status = wire::Status::rejected;
            for (const auto& bank : state_.banks) {
                if (bank.number < first || bank.number >= first + scanned) continue;
                ++payload[wire::asset_list_reply_returned_count_offset];
                const auto at = payload.size();
                payload.resize(at + wire::asset_entry_bytes);
                payload[at + wire::asset_entry_bank_number_offset] = bank.number;
                payload[at + wire::asset_entry_kind_offset] = bank.kind;
                payload[at + wire::asset_entry_frame_count_offset] = bank.frames;
                payload[at + wire::asset_entry_name_offset] = 'B';
            }
        } else if (cmd == wire::Command::parameter_read) {
            ++state_.parameter_reads;
            payload.push_back(0u);
            for (size_t at = 0; at + 1u < body.size(); at += wire::parameter_address_bytes) {
                const auto addr = static_cast<uint16_t>(body[at] | (body[at + 1u] << 8));
                const auto stored = state_.scalars.find({target, addr});
                const auto entry = stored != state_.scalars.end() ? stored->second
                    : encode_scalar(ScalarWireValue::from_float(state_.last_cutoff_a));
                if (1u + payload.size() + entry.size() > wire::max_body_bytes) break;
                payload.insert(payload.end(), entry.begin(), entry.end());
                ++payload[0];
            }
        } else if (cmd == wire::Command::parameter_write) {
            const uint32_t ga = static_cast<uint32_t>(body[6]) | (static_cast<uint32_t>(body[7]) << 8) |
                                (static_cast<uint32_t>(body[8]) << 16) | (static_cast<uint32_t>(body[9]) << 24);
            const uint16_t addr = static_cast<uint16_t>(body[4] | (body[5] << 8));
            const bool bank_write = state_.bank_address != 0u && addr == state_.bank_address;
            if (bank_write && !state_.bank_loading) {
                state_.bank_loading = true;
                status = wire::Status::busy;
            } else if (ga == 0u) {
                if (bank_write) {
                    state_.bank_loading = false;
                    state_.resident = body[16];
                }
                ++state_.unguarded_writes;
                state_.writes.push_back({target, addr, {body.begin() + 14u, body.end()}});
                state_.scalars[{target, addr}] = state_.writes.back().scalar;
                if (addr == state_.cutoff_address && body.size() >= 20u)
                    std::memcpy(&state_.last_cutoff_a, body.data() + 16u, 4u);
                payload.push_back(0u);
                payload.insert(payload.end(), body.begin() + 14u, body.end());
            } else {
                ++state_.guarded_writes;
                if (addr == state_.selector_address) {
                    // Simulate engine-switch confirmation handshake.
                    status = wire::Status::confirm;
                    state_.confirm_token = 0xCAFEBABEu;
                    append_le32(payload, state_.confirm_token);
                    payload.push_back(static_cast<uint8_t>(wire::ConfirmReason::discard_sound));
                    payload.push_back(static_cast<uint8_t>(target));
                    payload.push_back(0u);  // kind
                    payload.push_back(0u);  // bank
                    payload.push_back(0u);  // slot_or_project
                    append_le32(payload, state_.sound_incarnation[0]);
                    append_le32(payload, 1u);
                } else {
                    payload.push_back(0u);
                    payload.insert(payload.end(), body.begin() + 14u, body.end());
                }
            }
        } else if (cmd == wire::Command::confirm_decision) {
            ++state_.confirm_decisions;
            state_.confirm_token = 0u;
            state_.active_engine[0] = static_cast<uint8_t>(slate::EngineId::fm);
            state_.sound_incarnation[0] += 1u;
            status = wire::Status::staged;
        } else if (cmd == wire::Command::export_begin) {
            if (state_.auditioning || state_.export_tx != tx) {
                state_.export_tx = tx;
                status = wire::Status::busy;
            } else {
                ++state_.export_begins;
                append_le32(payload, 16u);
            }
        } else if (cmd == wire::Command::export_chunk) {
            payload.assign(16u, 0x5Au);
        } else {
            status = wire::Status::ok;
        }

        auto reply = build_reply_frame(cmd, target, tx, seq, status, payload);
        std::lock_guard<std::mutex> rx_lock(rx_mutex_);
        rx_.push_back(std::move(reply));
        return true;
    }

    bool receive_sysex(std::vector<uint8_t>& frame, uint32_t timeout_ms) override {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        while (std::chrono::steady_clock::now() < deadline) {
            {
                std::lock_guard<std::mutex> rx_lock(rx_mutex_);
                if (!rx_.empty()) {
                    frame = std::move(rx_.front());
                    rx_.pop_front();
                    return true;
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return false;
    }

private:
    MockDeviceState& state_;
    std::atomic<bool> open_{false};
    std::mutex rx_mutex_;
    std::deque<std::vector<uint8_t>> rx_;
};

SLATE_TEST(spsc_and_wire) {
    SpscRing<AutomationEvent, 8> ring;
    SLATE_REQUIRE(ring.empty());
    for (uint32_t i = 0; i < 7u; ++i) SLATE_REQUIRE(ring.push({100u + i, 0.1 * i}));
    SLATE_REQUIRE(!ring.push({999u, 1.0})); // full at N-1
    for (uint32_t i = 0; i < 7u; ++i) {
        AutomationEvent ev{};
        SLATE_REQUIRE(ring.pop(ev) && ev.vst_param_id == 100u + i);
    }
    SLATE_REQUIRE(ring.empty());

    const auto payload = build_parameter_write_body(0x01020304u, 25u, 7u, 0u, ScalarWireValue::from_float(0.75f));
    const auto req = encode_request(wire::Command::parameter_write, wire::Target::a, 42u, 0u, payload);
    SLATE_REQUIRE(req.front() == 0xF0u && req.back() == 0xF7u);

    const auto rep_frame = build_reply_frame(wire::Command::parameter_write, wire::Target::a, 42u, 0u,
                                             wire::Status::ok, {1u, 1u, 4u, 0u, 0u, 0x40u, 0x3Fu});
    DecodedReply dec{};
    SLATE_REQUIRE(decode_reply(rep_frame.data(), rep_frame.size(), dec));
    SLATE_REQUIRE(dec.command == wire::Command::parameter_write && dec.target == wire::Target::a &&
           dec.transaction == 42u && dec.status == wire::Status::ok);
    uint8_t flags = 0;
    ScalarWireValue sv{};
    SLATE_REQUIRE(parse_parameter_write_reply(dec.payload, flags, sv) && flags == 1u && sv.as_float() == 0.75f);

    // Corrupt CRC must be rejected.
    auto bad = rep_frame;
    bad[bad.size() - 2u] ^= 0x01u;
    SLATE_REQUIRE(!decode_reply(bad.data(), bad.size(), dec));
}

SLATE_TEST(catalog_and_automation_lanes) {
    namespace generated = slate::editor_catalog;
    const CatalogModel cat = fixture::catalog();
    SLATE_REQUIRE(cat.valid() && cat.sha256() == fixture::catalog_sha256());
    SLATE_REQUIRE(cat.unit_defs().size() == generated::automation_unit_count);
    SLATE_REQUIRE(cat.automation_lanes().size() == generated::automation_lane_count);
    SLATE_REQUIRE(cat.pattern_kinds().size() == std::size(slate::preset::pattern_kinds));

    // Lane IDs are contiguous indices; every unit hangs off the root or another unit; every named field resolves.
    std::vector<int32_t> unit_ids;
    for (const auto& unit : cat.unit_defs()) unit_ids.push_back(unit.unit_id);
    for (const auto& unit : cat.unit_defs())
        SLATE_REQUIRE(unit.parent_id == generated::automation_root_unit ||
              std::find(unit_ids.begin(), unit_ids.end(), unit.parent_id) != unit_ids.end());
    for (size_t index = 0; index < cat.automation_lanes().size(); ++index) {
        const auto& lane = cat.automation_lanes()[index];
        SLATE_REQUIRE(lane.vst_param_id == index && cat.find_lane(lane.vst_param_id) == &lane);
        SLATE_REQUIRE(std::find(unit_ids.begin(), unit_ids.end(), lane.unit_id) != unit_ids.end());
        for (uint8_t e = 0u; e < SLATE_ENGINE_PARAMETER_ENGINE_COUNT; ++e) {
            if (!lane.engine_param_names[e].empty()) {
                SLATE_REQUIRE(lane.engine_addresses[e] != AutomationLane::kUnusedAddress);
                SLATE_REQUIRE(cat.find_by_address(lane.engine_addresses[e]) != nullptr);
            } else {
                SLATE_REQUIRE(lane.engine_addresses[e] == AutomationLane::kUnusedAddress);
            }
        }
    }

    // Every NRPN scalar except the engine selector has exactly one lane per target that owns it.
    const auto lanes_of = [&cat](const std::string& name, wire::Target target) {
        size_t count = 0;
        for (const auto& lane : cat.automation_lanes()) {
            if (lane.target != target) continue;
            const bool named = std::find(lane.engine_param_names.begin(), lane.engine_param_names.end(), name) !=
                               lane.engine_param_names.end();
            count += named ? 1u : 0u;
        }
        return count;
    };
    for (const auto& param : cat.all_params()) {
        if (param.is_device_scalar || param.is_indexed() ||
            param.parameter_index == SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE) continue;
        if (param.scope == ParamScope::global) SLATE_REQUIRE(lanes_of(param.name, wire::Target::shared) == 1u);
        else SLATE_REQUIRE(lanes_of(param.name, wire::Target::a) == 1u && lanes_of(param.name, wire::Target::b) == 1u);
    }
    SLATE_REQUIRE(lanes_of("output.master_gain", wire::Target::device) == 1u);
    SLATE_REQUIRE(lanes_of("transport.launch", wire::Target::device) == 1u);
    SLATE_REQUIRE(lanes_of("engine.selector.engine", wire::Target::a) == 0u);

    // A common field has one title; an engine slot titles each engine with its schema label.
    const auto lane_named = [&cat](const std::string& name, wire::Target target) {
        for (const auto& lane : cat.automation_lanes())
            if (lane.target == target && std::find(lane.engine_param_names.begin(), lane.engine_param_names.end(),
                                                   name) != lane.engine_param_names.end()) return &lane;
        return static_cast<const AutomationLane*>(nullptr);
    };
    const auto* common = cat.find_by_name("filter.synthesis.lowpass.cutoff");
    const auto* common_lane = lane_named(common->name, wire::Target::a);
    SLATE_REQUIRE(common_lane && !common_lane->dynamic_engine_slot &&
          common_lane->default_title.size() > common->label.size() &&
          common_lane->default_title.compare(common_lane->default_title.size() - common->label.size(),
                                             common->label.size(), common->label) == 0);
    const auto kick = static_cast<uint8_t>(slate::EngineId::kick);
    const auto acid = static_cast<uint8_t>(slate::EngineId::acid);
    const auto* body = cat.find_by_name("engine.kick.body.level");
    const auto* slot = lane_named(body->name, wire::Target::a);
    SLATE_REQUIRE(slot && slot->dynamic_engine_slot && slot->address_for_engine(kick) == body->address);
    SLATE_REQUIRE(slot->title_for_engine(kick).find(body->label) != std::string::npos);
    SLATE_REQUIRE(!slot->active_for_engine(acid) || slot->engine_param_names[acid] != body->name);

    // Parameter metadata: step counts, short units, formatting and parsing.
    const auto* tempo_p = cat.find_by_name("transport.internal_tempo");
    SLATE_REQUIRE(tempo_p && cat.step_count(*tempo_p) == 280 && cat.short_unit_label(*tempo_p) == "BPM");
    double parsed_tempo = 0.0;
    SLATE_REQUIRE(cat.parse_display_value(*tempo_p, "120 BPM", parsed_tempo));
    SLATE_REQUIRE(cat.format_normalized(*tempo_p, parsed_tempo) == "120 BPM");
    const auto* mute_p = cat.find_by_name("output.timbre_mute");
    SLATE_REQUIRE(mute_p && cat.step_count(*mute_p) == 1);
    double parsed_mute = 0.0;
    SLATE_REQUIRE(cat.parse_display_value(*mute_p, "On", parsed_mute) && parsed_mute == 1.0);
    SLATE_REQUIRE(cat.format_normalized(*mute_p, 1.0) == "On");

    const auto* cutoff = cat.find_by_name("filter.synthesis.lowpass.cutoff");
    SLATE_REQUIRE(cutoff && cat.short_unit_label(*cutoff) == "Hz");
    SLATE_REQUIRE(cat.format_value(*cutoff, ScalarWireValue::from_float(0.5f)) == "615 Hz");
    SLATE_REQUIRE(cat.format_normalized(*cutoff, 0.5) == "615 Hz");
    double parsed = 0.0;
    SLATE_REQUIRE(cat.parse_display_value(*cutoff, "615 Hz", parsed) && std::abs(parsed - 0.5) < 0.001);
    SLATE_REQUIRE(cat.parse_display_value(*cutoff, "18.9 kHz", parsed) && parsed == 1.0);
    SLATE_REQUIRE(cat.parse_display_value(*cutoff, "20", parsed) && parsed == 0.0);
    SLATE_REQUIRE(!cat.parse_display_value(*cutoff, "615 dB", parsed));
    SLATE_REQUIRE(!cat.parse_display_value(*cutoff, "NaN", parsed));

    const auto* pulse_width = cat.find_by_name("engine.sub.osc.pulse_width");
    SLATE_REQUIRE(pulse_width && cat.short_unit_label(*pulse_width) == "%");
    SLATE_REQUIRE(cat.format_value(*pulse_width, ScalarWireValue::from_float(0.0f)) == "5%");
    SLATE_REQUIRE(cat.parse_display_value(*pulse_width, "95%", parsed) && parsed == 1.0);
    SLATE_REQUIRE(cat.parse_display_value(*pulse_width, "50%", parsed) && std::abs(parsed - 0.5) < 0.001);
    const auto* key_tracking = cat.find_by_name("filter.synthesis.lowpass.track");
    SLATE_REQUIRE(key_tracking && cat.format_value(*key_tracking, ScalarWireValue::from_float(0.125f)) == "+13%");

    const auto* attack = cat.find_by_name("env.amp.attack.duration");
    SLATE_REQUIRE(attack && cat.short_unit_label(*attack).empty());
    SLATE_REQUIRE(cat.format_value(*attack, ScalarWireValue::from_float(0.066f)) == "66 ms");
    SLATE_REQUIRE(cat.parse_display_value(*attack, "66 ms", parsed));
    SLATE_REQUIRE(cat.format_normalized(*attack, parsed) == "66 ms");
    SLATE_REQUIRE(cat.parse_display_value(*attack, "1.25 s", parsed));
    SLATE_REQUIRE(cat.format_normalized(*attack, parsed) == "1.25 s");

    const auto* gain = cat.find_by_name("output.timbre_level");
    SLATE_REQUIRE(gain && cat.format_value(*gain, ScalarWireValue::from_float(3.0f)) == "3.0 dB");
    SLATE_REQUIRE(cat.parse_display_value(*gain, "+3.0 dB", parsed));
    SLATE_REQUIRE(cat.denormalize(*gain, parsed).as_float() == 3.0f);

    const auto* waveform = cat.find_by_name("engine.fm.op4.waveform");
    SLATE_REQUIRE(waveform && cat.format_value(*waveform, ScalarWireValue::from_token("half_sine")) == "HSIN");
    SLATE_REQUIRE(cat.parse_display_value(*waveform, "HSIN", parsed));
    SLATE_REQUIRE(cat.denormalize(*waveform, parsed).as_token() == "half_sine");
    SLATE_REQUIRE(cat.format_normalized(*waveform, 1.0) == "NOISE");

    // Device engine ids equal the selector choices.
    constexpr struct {
        slate::EngineId id;
        uint8_t choice;
    } engines[] = {
        {slate::EngineId::subtractive, SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE_SUB},
        {slate::EngineId::acid, SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE_ACID},
        {slate::EngineId::wavetable, SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE_WAVETABLE},
        {slate::EngineId::fm, SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE_FM},
        {slate::EngineId::kick, SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE_KICK},
    };
    for (const auto& [id, choice] : engines) {
        const CatalogProgramEntry entry{1u, static_cast<uint8_t>(wire::catalog_slot_occupied_mask |
                                                                 static_cast<uint8_t>(id)), {}};
        SLATE_REQUIRE(entry.engine() == choice);
    }

    // Wrong expected digest is rejected.
    auto wrong = fixture::catalog_sha256();
    wrong[0] ^= 0xFFu;
    CatalogModel bad;
    SLATE_REQUIRE(!bad.load_json(fixture::catalog_json(), &wrong));
}

SLATE_TEST(frame_fields_follow_bank) {
    const CatalogModel cat = fixture::catalog();
    const auto* frame = cat.find_by_name("engine.wt.osc1.frame");
    const auto* bank = cat.find_by_name("engine.wt.osc1.bank");
    const auto* position = cat.find_by_name("engine.wt.osc1.position");
    SLATE_REQUIRE(frame && bank && position && frame->bank_parameter == "engine.wt.osc1.bank" && !bank->follows_bank());
    constexpr uint8_t morph = slate::wavetable_format::morph_kind, single = slate::wavetable_format::single_kind;
    SLATE_REQUIRE(frame->bank_kind == single && position->bank_kind == morph && bank->bank_kinds == 3u);
    const auto* operator_frame = cat.find_by_name("engine.fm.op3.frame");
    SLATE_REQUIRE(operator_frame->bank_parameter == "engine.fm.op3.bank" &&
          cat.find_by_name("engine.fm.op3.bank")->bank_kinds == 2u);

    // The generated range holds and both fields are inactive until a bank is resident.
    DeviceSnapshot snapshot;
    SLATE_REQUIRE(frame_bounded_param(snapshot, *frame, wire::Target::b).max_val == 32.0);
    SLATE_REQUIRE(!bank_enables(snapshot, *frame, wire::Target::b) && !bank_enables(snapshot, *position, wire::Target::b));
    SLATE_REQUIRE(bank_enables(snapshot, *bank, wire::Target::b));

    auto& banks = snapshot.live.timbre[1].banks;
    banks[0] = {255u, single, 8u, 8u};
    banks[2] = {0u, single, 3u, 1u};
    SLATE_REQUIRE(bank_enables(snapshot, *frame, wire::Target::b) && !bank_enables(snapshot, *position, wire::Target::b));
    SLATE_REQUIRE(!bank_enables(snapshot, *frame, wire::Target::a));
    SLATE_REQUIRE(frame_bounded_param(snapshot, *operator_frame, wire::Target::b).max_val == 3.0);
    const auto short_bank = frame_bounded_param(snapshot, *frame, wire::Target::b);
    SLATE_REQUIRE(short_bank.max_val == 8.0 && cat.step_count(short_bank) == 7);
    SLATE_REQUIRE(cat.normalize(short_bank, ScalarWireValue::from_int32(8)) == 1.0);
    SLATE_REQUIRE(cat.normalize(short_bank, ScalarWireValue::from_int32(30)) == 1.0);
    SLATE_REQUIRE(cat.denormalize(short_bank, 1.0).as_int32() == 8 && cat.denormalize(short_bank, 0.0).as_int32() == 1);
    SLATE_REQUIRE(cat.format_normalized(short_bank, 1.0) == "8");
    double parsed = 0.0;
    SLATE_REQUIRE(cat.parse_display_value(short_bank, "8", parsed) && parsed == 1.0);

    banks[0] = {0u, morph, 16u, 0u};
    SLATE_REQUIRE(!bank_enables(snapshot, *frame, wire::Target::b) && bank_enables(snapshot, *position, wire::Target::b));
    SLATE_REQUIRE(frame_bounded_param(snapshot, *position, wire::Target::b).max_val == position->max_val);
}

SLATE_TEST(only_slate_ports_are_opened) {
    const auto pairs = [](const std::vector<std::string>& inputs, const std::vector<std::string>& outputs) {
        std::vector<std::string> names;
        for (const auto& endpoint : slate_endpoints(inputs, outputs))
            names.push_back(endpoint.in_name + "|" + endpoint.out_name + (endpoint.is_cable1 ? "|1" : "|0"));
        return names;
    };
    using Names = std::vector<std::string>;
    const Names others{"Sonic Potions USB MIDI", "HDSP9632 Midi", "MIDIIN2 (Other)", "MIDIOUT2 (Other)"};
    SLATE_REQUIRE(pairs(others, others).empty());
    SLATE_REQUIRE((pairs({"Sonic Potions USB MIDI", "Slate", "MIDIIN2 (Slate)"},
                         {"Sonic Potions USB MIDI", "Slate", "MIDIOUT2 (Slate)"}) ==
                   Names{"MIDIIN2 (Slate)|MIDIOUT2 (Slate)|1"}));
    SLATE_REQUIRE((pairs({"MIDIIN2 (Slate)", "MIDIIN2 (2- Slate)"}, {"MIDIOUT2 (2- Slate)", "MIDIOUT2 (Slate)"}) ==
                   Names{"MIDIIN2 (Slate)|MIDIOUT2 (Slate)|1", "MIDIIN2 (2- Slate)|MIDIOUT2 (2- Slate)|1"}));
    SLATE_REQUIRE((pairs({"Slate", "Slate Control"}, {"Slate", "Slate Control"}) ==
                   Names{"Slate Control|Slate Control|1"}));
    SLATE_REQUIRE((pairs({"Slate"}, {"Slate"}) == Names{"Slate|Slate|0"}));
    SLATE_REQUIRE(pairs({"MIDIIN2 (Slate)"}, {"Slate"}).empty());
}

SLATE_TEST(port_is_held_only_while_a_client_is_registered) {
    const CatalogModel cat = fixture::catalog();
    MockDeviceState dev;
    dev.catalog_sha = fixture::catalog_sha256();
    ConnectionOwner owner(std::make_unique<MockTransport>(dev), cat);
    const auto connects = [&] {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (std::chrono::steady_clock::now() < deadline) {
            if (owner.snapshot().state == ConnectionState::connected) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return false;
    };
    // Longer than the interval between two searches.
    constexpr auto idle = std::chrono::milliseconds(700);

    std::this_thread::sleep_for(idle);
    SLATE_REQUIRE(dev.searches == 0u && !dev.port_open);

    auto first = owner.register_client();
    auto second = owner.register_client();
    SLATE_REQUIRE(connects());
    owner.unregister_client(first);
    SLATE_REQUIRE(dev.port_open && owner.snapshot().state == ConnectionState::connected);
    owner.unregister_client(second);
    SLATE_REQUIRE(!dev.port_open && owner.snapshot().state == ConnectionState::disconnected);
    const unsigned searches = dev.searches;
    std::this_thread::sleep_for(idle);
    SLATE_REQUIRE(dev.searches == searches && !dev.port_open);

    auto again = owner.register_client();
    SLATE_REQUIRE(connects());
    owner.unregister_client(again);
    SLATE_REQUIRE(!dev.port_open);
}

SLATE_TEST(automation_writes_bank_before_frame) {
    const CatalogModel cat = fixture::catalog();
    const auto wavetable = static_cast<uint8_t>(slate::EngineId::wavetable);
    const auto lane_of = [&](const char* name) {
        for (const auto& lane : cat.automation_lanes())
            if (lane.target == wire::Target::b && lane.engine_param_names[wavetable] == name) return &lane;
        return static_cast<const AutomationLane*>(nullptr);
    };
    const auto* frame_lane = lane_of("engine.wt.osc1.frame");
    const auto* bank_lane = lane_of("engine.wt.osc1.bank");
    const auto* frame = cat.find_by_name("engine.wt.osc1.frame");
    const auto* bank = cat.find_by_name("engine.wt.osc1.bank");
    SLATE_REQUIRE(frame_lane && bank_lane && frame && bank);

    MockDeviceState dev;
    dev.catalog_sha = fixture::catalog_sha256();
    constexpr uint8_t single = slate::wavetable_format::single_kind;
    dev.banks = {{1u, single, 8u}, {255u, single, 16u}};
    dev.resident = 1u;
    dev.bank_address = bank->address;
    dev.scalars[{wire::Target::b, bank->address}] = encode_scalar(ScalarWireValue::from_int32(1));
    ConnectionOwner owner(std::make_unique<MockTransport>(dev), cat);
    auto client = owner.register_client();
    const auto wait_for = [](auto pred, int ms = 3000) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
        while (std::chrono::steady_clock::now() < deadline) {
            if (pred()) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return false;
    };
    SLATE_REQUIRE(wait_for([&] {
        const auto s = owner.snapshot();
        return s.state == ConnectionState::connected && s.asset_banks.size() == 2u;
    }));
    {
        std::lock_guard<std::mutex> lock(dev.mutex);
        dev.writes.clear();
    }

    SLATE_REQUIRE(client->automation_queue.push({frame_lane->vst_param_id, 1.0}));
    SLATE_REQUIRE(client->automation_queue.push({bank_lane->vst_param_id, cat.normalize(*bank, ScalarWireValue::from_int32(255))}));
    owner.wake_worker();
    SLATE_REQUIRE(wait_for([&] {
        std::lock_guard<std::mutex> lock(dev.mutex);
        return dev.writes.size() >= 2u;
    }));
    {
        std::lock_guard<std::mutex> lock(dev.mutex);
        SLATE_REQUIRE(dev.writes.size() == 2u && dev.asset_pages >= 32u);
        SLATE_REQUIRE(dev.writes[0].address == bank->address && dev.writes[1].address == frame->address);
        SLATE_REQUIRE(dev.writes[0].scalar == encode_scalar(ScalarWireValue::from_int32(255)));
        SLATE_REQUIRE(dev.writes[1].scalar == encode_scalar(ScalarWireValue::from_int32(16)));
    }
    SLATE_REQUIRE(owner.frame_bounded_param(*frame, wire::Target::b).max_val == 16.0);

    {
        std::lock_guard<std::mutex> lock(dev.mutex);
        dev.wrong_asset_epoch = true;
        ++dev.epoch;
    }
    SLATE_REQUIRE(wait_for([&] { return owner.snapshot().live.media_epoch == 2u; }));
    SLATE_REQUIRE(owner.snapshot().asset_banks.empty());
    {
        std::lock_guard<std::mutex> lock(dev.mutex);
        dev.wrong_asset_epoch = false;
        dev.banks.push_back(dev.banks.back());
        ++dev.epoch;
    }
    SLATE_REQUIRE(wait_for([&] { return owner.snapshot().live.media_epoch == 3u; }));
    SLATE_REQUIRE(owner.snapshot().asset_banks.empty());
    {
        std::lock_guard<std::mutex> lock(dev.mutex);
        dev.banks.pop_back();
    }
    UiCommand resync{};
    resync.kind = UiCommandKind::sync_all;
    owner.enqueue_ui(resync);
    SLATE_REQUIRE(wait_for([&] { return owner.snapshot().asset_banks.size() == 2u; }));

    owner.unregister_client(client);
}

// VST parameter ID of the lane carrying a field common to every engine on one target.
uint32_t common_lane_id(const CatalogModel& cat, const char* name, wire::Target target) {
    for (const auto& lane : cat.automation_lanes())
        if (lane.target == target && !lane.dynamic_engine_slot && lane.engine_param_names[0] == name)
            return lane.vst_param_id;
    return static_cast<uint32_t>(cat.automation_lanes().size());
}

SLATE_TEST(connection_owner_lifecycle) {
    const CatalogModel cat = fixture::catalog();
    const uint32_t cutoff_a = common_lane_id(cat, "filter.synthesis.lowpass.cutoff", wire::Target::a);
    SLATE_REQUIRE(cat.find_lane(cutoff_a) != nullptr);

    const auto* cutoff = cat.find_by_name("filter.synthesis.lowpass.cutoff");
    const auto* selector = cat.find_by_name("engine.selector.engine");
    SLATE_REQUIRE(cutoff && selector);
    MockDeviceState dev;
    dev.catalog_sha = fixture::catalog_sha256();
    dev.cutoff_address = cutoff->address;
    dev.selector_address = selector->address;
    ConnectionOwner owner(std::make_unique<MockTransport>(dev), cat);
    auto c1 = owner.register_client();
    auto c2 = owner.register_client();
    auto viewer = owner.watch();

    auto wait_for = [](auto pred, int ms = 3000) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
        while (std::chrono::steady_clock::now() < deadline) {
            if (pred()) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return false;
    };

    // Connect + session_renew + read-on-connect SLPO capture.
    SLATE_REQUIRE(wait_for([&] {
        const auto s = owner.snapshot();
        return s.state == ConnectionState::connected && s.has_live && !s.synced_program_slpo[0].empty();
    }));
    SLATE_REQUIRE(owner.snapshot().live.session_generation == 0x11223345u);
    SLATE_REQUIRE(owner.snapshot().live.timbre[0].active_engine == SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE_SUB);
    SLATE_REQUIRE(owner.snapshot().live.timbre[1].active_engine == SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE_WAVETABLE);

    UiCommand refresh{};
    refresh.kind = UiCommandKind::catalog_refresh;
    refresh.pattern_kind = wire::library_program_kind;
    refresh.bank = 17;
    for (const bool change_project : {true, false}) {
        owner.enqueue_ui(refresh);
        SLATE_REQUIRE(wait_for([&] { return owner.snapshot().catalog_programs.size() == slate::preset::slot_max; }));
        UiCommand stale{};
        stale.kind = UiCommandKind::library_program;
        stale.library_generation = owner.snapshot().library_generation;
        stale.program_action = wire::ProgramAction::load;
        stale.bank = refresh.bank;
        stale.slot = 1;
        {
            std::lock_guard<std::mutex> lock(dev.mutex);
            if (change_project) ++dev.project;
            else ++dev.epoch;
        }
        SLATE_REQUIRE(wait_for([&] { return owner.snapshot().catalog_banks.empty(); }));
        SLATE_REQUIRE(owner.snapshot().catalog_programs.empty());
        owner.enqueue_ui(stale);
        SLATE_REQUIRE(wait_for([&] { return owner.snapshot().last_status_message.find("Library changed") == 0; }));
    }
    {
        std::lock_guard<std::mutex> lock(dev.mutex);
        dev.wrong_page = true;
    }
    owner.enqueue_ui(refresh);
    SLATE_REQUIRE(wait_for([&] { return owner.snapshot().last_status_message.find("Incomplete catalog") == 0; }));
    SLATE_REQUIRE(owner.snapshot().catalog_programs.empty());
    {
        std::lock_guard<std::mutex> lock(dev.mutex);
        SLATE_REQUIRE(dev.library_actions == 0);
        dev.wrong_page = false;
        dev.duplicate_page = true;
    }
    const auto generation = owner.snapshot().library_generation;
    owner.enqueue_ui(refresh);
    SLATE_REQUIRE(wait_for([&] { return owner.snapshot().library_generation != generation; }));
    SLATE_REQUIRE(owner.snapshot().catalog_programs.empty());
    {
        std::lock_guard<std::mutex> lock(dev.mutex);
        dev.duplicate_page = false;
    }
    owner.enqueue_ui(refresh);
    SLATE_REQUIRE(wait_for([&] { return owner.snapshot().catalog_programs.size() == slate::preset::slot_max; }));
    UiCommand rename{};
    rename.kind = UiCommandKind::library_program;
    rename.library_generation = owner.snapshot().library_generation;
    rename.program_action = wire::ProgramAction::rename;
    rename.bank = refresh.bank;
    rename.slot = 1;
    rename.text = "Updated";
    owner.enqueue_ui(rename);
    SLATE_REQUIRE(wait_for([&] { return owner.snapshot().catalog_programs.empty(); }));
    {
        std::lock_guard<std::mutex> lock(dev.mutex);
        SLATE_REQUIRE(dev.library_actions == 1);
    }

    // Multi-instance lock-free automation coalescing (both instances push onto 1 shared session).
    SLATE_REQUIRE(c1->automation_queue.push({cutoff_a, 0.25}));
    SLATE_REQUIRE(c2->automation_queue.push({cutoff_a, 0.80}));
    owner.wake_worker();
    SLATE_REQUIRE(wait_for([&] {
        std::lock_guard<std::mutex> lock(dev.mutex);
        return dev.unguarded_writes >= 1 && dev.last_cutoff_a > 0.79f;
    }));

    unsigned exports = 0;
    uint32_t incarnation = 0;
    {
        std::lock_guard<std::mutex> lock(dev.mutex);
        dev.auditioning = true;
        incarnation = ++dev.sound_incarnation[0];
        exports = dev.export_begins;
    }
    SLATE_REQUIRE(wait_for([&] { return owner.snapshot().live.timbre[0].sound_incarnation == incarnation; }, 500));
    owner.enqueue_ui(refresh);
    SLATE_REQUIRE(wait_for([&] { return owner.snapshot().catalog_programs.size() == slate::preset::slot_max; }, 500));
    {
        std::lock_guard<std::mutex> lock(dev.mutex);
        SLATE_REQUIRE(dev.export_begins == exports);
        dev.program_actions.clear();
    }
    UiCommand load{};
    load.kind = UiCommandKind::library_program;
    load.library_generation = owner.snapshot().library_generation;
    load.program_action = wire::ProgramAction::load;
    load.slot = 1;
    owner.enqueue_ui(load);
    SLATE_REQUIRE(wait_for([&] {
        std::lock_guard<std::mutex> lock(dev.mutex);
        return dev.program_actions.size() == 2u;
    }, 500));
    {
        std::lock_guard<std::mutex> lock(dev.mutex);
        SLATE_REQUIRE((dev.program_actions == std::vector<wire::ProgramAction>{
            wire::ProgramAction::audition_cancel, wire::ProgramAction::load}));
        dev.program_actions.clear();
        dev.high_water = 0x3FFFu;
    }
    load.library_generation = owner.snapshot().library_generation;
    owner.enqueue_ui(load);
    SLATE_REQUIRE(wait_for([&] {
        std::lock_guard<std::mutex> lock(dev.mutex);
        return dev.program_actions.size() == 1u;
    }, 500));
    SLATE_REQUIRE(owner.snapshot().library_generation == load.library_generation);
    SLATE_REQUIRE(!owner.snapshot().catalog_programs.empty());
    SLATE_REQUIRE(wait_for([&] {
        std::lock_guard<std::mutex> lock(dev.mutex);
        return dev.export_begins > exports;
    }, 500));

    // Guarded engine switch -> Status::confirm modal -> confirm_decision -> engine switches to FM.
    UiCommand sw{};
    sw.kind = UiCommandKind::parameter_write_guarded;
    sw.target = wire::Target::a;
    sw.address = selector->address;
    sw.guard_a = owner.snapshot().live.timbre[0].sound_incarnation;
    sw.scalar = ScalarWireValue::from_token("fm");
    owner.enqueue_ui(sw);
    SLATE_REQUIRE(wait_for([&] { return owner.snapshot().has_pending_confirm; }));
    const auto ci = owner.snapshot().pending_confirm;
    SLATE_REQUIRE(ci.confirm_token == 0xCAFEBABEu && ci.reason == wire::ConfirmReason::discard_sound);

    UiCommand cf{};
    cf.kind = UiCommandKind::confirm_decision;
    cf.target = ci.target;
    cf.confirm_token = ci.confirm_token;
    cf.confirm_decision = wire::ConfirmDecision::confirm;
    owner.enqueue_ui(cf);
    SLATE_REQUIRE(wait_for([&] {
        const auto s = owner.snapshot();
        return !s.has_pending_confirm && s.live.timbre[0].active_engine == SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE_FM;
    }));

    // Config revision bump re-reads both global/device scalars and per-timbre device scalars.
    const auto* master_gain = cat.find_by_name("output.master_gain");
    const auto* rx_channel = cat.find_by_name("midi.receive_channel");
    SLATE_REQUIRE(master_gain && rx_channel);
    {
        std::lock_guard<std::mutex> lock(dev.mutex);
        dev.scalars[{wire::Target::device, master_gain->address}] = encode_scalar(ScalarWireValue::from_float(-6.0f));
        dev.scalars[{wire::Target::a, rx_channel->address}] = encode_scalar(ScalarWireValue::from_int32(3));
        dev.scalars[{wire::Target::b, rx_channel->address}] = encode_scalar(ScalarWireValue::from_int32(7));
        ++dev.config_revision;
    }
    SLATE_REQUIRE(wait_for([&] {
        const auto s = owner.snapshot();
        const auto mg = s.values.find({wire::Target::device, master_gain->address});
        const auto ch_a = s.values.find({wire::Target::a, rx_channel->address});
        const auto ch_b = s.values.find({wire::Target::b, rx_channel->address});
        return s.live.config_revision == 2u && mg != s.values.end() && mg->second.as_float() == -6.0f &&
               ch_a != s.values.end() && ch_a->second.as_int32() == 3 &&
               ch_b != s.values.end() && ch_b->second.as_int32() == 7;
    }));

    const auto* morph_amount = cat.find_by_name("morph.amount");
    SLATE_REQUIRE(morph_amount);
    {
        std::lock_guard<std::mutex> lock(dev.mutex);
        dev.scalars[{wire::Target::b, morph_amount->address}] = encode_scalar(ScalarWireValue::from_float(0.25f));
    }
    SLATE_REQUIRE(wait_for([&] {
        const auto s = owner.snapshot();
        const auto found = s.values.find({wire::Target::b, morph_amount->address});
        return found != s.values.end() && found->second.as_float() == 0.25f;
    }));

    viewer.reset();
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    unsigned reads = 0;
    {
        std::lock_guard<std::mutex> lock(dev.mutex);
        reads = dev.parameter_reads;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    {
        std::lock_guard<std::mutex> lock(dev.mutex);
        SLATE_REQUIRE(dev.parameter_reads == reads);
    }

    // Disconnect and reconnect recovery.
    {
        std::lock_guard<std::mutex> lock(dev.mutex);
        dev.disconnected = true;
    }
    SLATE_REQUIRE(wait_for([&] { return owner.snapshot().state == ConnectionState::disconnected; }, 4000));
    {
        std::lock_guard<std::mutex> lock(dev.mutex);
        dev.disconnected = false;
    }
    SLATE_REQUIRE(wait_for([&] { return owner.snapshot().state == ConnectionState::connected; }, 4000));

    // Catalog SHA-256 mismatch gates UI and blocks mutations.
    {
        std::lock_guard<std::mutex> lock(dev.mutex);
        dev.disconnected = true;
    }
    SLATE_REQUIRE(wait_for([&] { return owner.snapshot().state == ConnectionState::disconnected; }, 4000));
    {
        std::lock_guard<std::mutex> lock(dev.mutex);
        dev.catalog_sha[0] ^= 0xAAu;
        dev.disconnected = false;
    }
    SLATE_REQUIRE(wait_for([&] { return owner.snapshot().state == ConnectionState::fingerprint_mismatch; }, 4000));

    owner.unregister_client(c1);
    owner.unregister_client(c2);
}

} // namespace
