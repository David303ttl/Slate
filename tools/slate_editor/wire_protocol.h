/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_EDITOR_WIRE_PROTOCOL_H
#define SLATE_EDITOR_WIRE_PROTOCOL_H

#include "instrument_limits.h"
#include "preset_bindings.h"
#include "public_sysex_format.h"
#include "sha256.h"
#include "wavetable_format.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace slate_editor {

namespace wire = slate::public_sysex;

constexpr uint8_t kSysexStart = 0xF0u;
constexpr uint8_t kSysexEnd = 0xF7u;
constexpr uint8_t kProgramNameBytes = static_cast<uint8_t>(slate::preset::program_name_bytes);
constexpr uint8_t kPatternNameBytes = static_cast<uint8_t>(slate::preset::pattern_name_bytes);
constexpr uint8_t kAssetNameBytes = static_cast<uint8_t>(slate::wavetable_format::header_name_bytes);
constexpr uint8_t kAcidWorkingSlotCount = static_cast<uint8_t>(slate::preset::acid_working_slot_count);
constexpr size_t kLiveBankSelectionCount =
    (wire::live_status_timbre_morph_bank_offset - wire::live_status_timbre_wavetable_selections_offset) /
    wire::asset_selection_bytes;

using ScalarCodec = slate::preset::ScalarCodec;

struct DecodedReply {
    wire::Command command{};
    wire::Target target{};
    uint16_t transaction{};
    uint16_t sequence{};
    wire::Status status{wire::Status::rejected};
    std::vector<uint8_t> payload;
};

struct IdentifyReply {
    uint64_t command_bitmap{};
    uint16_t max_body_bytes{};
    uint32_t program_max_bytes{};
    uint32_t pattern_max_bytes{};
    uint32_t pattern_kind_mask{};
    uint32_t feature_flags{};
    std::array<uint8_t, slate::sha256_digest_bytes> catalog_sha256{};
    uint32_t session_generation{};

    bool has_cable1() const { return (feature_flags & wire::identify_features_cable1_mask) != 0; }
};

struct BankSelection {
    uint8_t number{};
    uint8_t kind{};
    uint8_t frame_count{};
    uint8_t effective_frame{};
};

struct LiveTimbreStatus {
    uint8_t active_engine{};
    uint32_t sound_incarnation{};
    uint32_t sound_revision{};
    uint8_t state_flags{};
    uint8_t seq_mode{};
    uint8_t seq_trigger{};
    uint8_t working_length{};
    uint8_t active_length{};
    uint8_t active_playhead{};
    uint8_t pending_class{};
    uint32_t phrase_identity{};
    uint32_t source_steps{};
    uint32_t consumed_events{};
    std::array<BankSelection, kLiveBankSelectionCount> banks{};
    uint8_t program_bank{}, program_slot{};
    uint8_t morph_bank{}, morph_slot{}, morph_state{};
    std::string sound_name;

    bool program_dirty() const { return (state_flags & wire::live_status_state_program_dirty_mask) != 0; }
    bool project_dirty() const { return (state_flags & wire::live_status_state_project_dirty_mask) != 0; }
    bool audition_active() const { return (state_flags & wire::live_status_state_audition_mask) != 0; }
    bool editor_audition() const { return (state_flags & wire::live_status_state_editor_audition_mask) != 0; }
    bool morph_active() const { return morph_state == wire::morph_state_active; }
    bool morph_mismatch() const { return morph_state == wire::morph_state_engine_mismatch; }
    bool morph_missing() const { return morph_state == wire::morph_state_missing; }
};

struct LiveStatus {
    uint32_t session_generation{};
    uint8_t active_project{};
    uint32_t media_epoch{};
    uint8_t media_status{};
    uint8_t transport_state{};
    uint8_t clock_source{};
    uint32_t stored_bpm{};
    uint8_t device_flags{};
    uint8_t capture_owner{wire::capture_owner_none};
    uint8_t capture_flags{};
    uint8_t capture_length{};
    uint32_t pending_confirm_token{};
    uint8_t pending_confirm_reason{};
    uint8_t pending_confirm_target{};
    bool asset_pending{};
    uint32_t config_revision{};
    std::array<LiveTimbreStatus, slate::voice_allocation_timbre_count> timbre{};

    bool media_mounted() const { return media_status == wire::media_status_mounted; }
    bool usb_audio_enabled() const { return (device_flags & wire::live_status_device_usb_audio_enabled_mask) != 0; }
    bool config_dirty() const { return (device_flags & wire::live_status_device_config_dirty_mask) != 0; }
};

struct ConfirmInfo {
    uint32_t confirm_token{};
    wire::ConfirmReason reason{};
    wire::Target target{};
    uint8_t kind{};
    uint8_t bank{};
    uint8_t slot_or_project{};
    uint32_t observed_revision{};
    uint32_t media_epoch{};
};

struct ScalarWireValue {
    ScalarCodec codec{ScalarCodec::float32};
    std::vector<uint8_t> bytes;

    float as_float() const;
    int32_t as_int32() const;
    bool as_bool() const;
    std::string as_token() const;

    static ScalarWireValue from_float(float v);
    static ScalarWireValue from_int32(int32_t v);
    static ScalarWireValue from_bool(bool v);
    static ScalarWireValue from_token(const std::string& token);
};

struct AssetBank {
    uint8_t number{};
    uint8_t kind{};
    uint8_t frame_count{};
    std::string name;
};

struct AssetPage {
    uint32_t media_epoch{};
    uint8_t start_index{};
    uint8_t scanned_count{};
    std::vector<AssetBank> entries;
};

struct CatalogProjectEntry {
    uint8_t project{};
    uint8_t flags{};

    bool has_project() const { return (flags & wire::catalog_project_project_mask) != 0; }
};

struct CatalogProgramEntry {
    uint8_t slot{};
    uint8_t flags_engine{};
    std::string name;
    uint8_t category{};

    bool occupied() const { return (flags_engine & wire::catalog_slot_occupied_mask) != 0; }
    uint8_t engine() const { return flags_engine & wire::catalog_program_engine_mask; }
};

struct CatalogPatternEntry {
    uint8_t slot{};
    uint8_t flags{};
    std::string name;

    bool occupied() const { return (flags & wire::catalog_slot_occupied_mask) != 0; }
};

struct PatternResident {
    uint8_t slot{};
    uint32_t incarnation{};
    uint32_t revision{};
};

struct PatternWorkingIdentity {
    uint32_t incarnation{};
    uint32_t revision{};
};

struct PatternStatusReply {
    uint8_t kind{};
    uint8_t timbre{};
    uint8_t slot{};
    PatternResident playing{};
    PatternResident editor{};
    PatternResident staged{};
    PatternResident queued{};
    uint8_t pending{};
    uint8_t job{};
    std::array<PatternWorkingIdentity, kAcidWorkingSlotCount> working{};
};

std::vector<uint8_t> encode_request(wire::Command command, wire::Target target, uint16_t transaction,
                                    uint16_t sequence, const std::vector<uint8_t>& body);
bool decode_reply(const uint8_t* frame, size_t size, DecodedReply& out);

std::vector<uint8_t> build_session_body(uint32_t session_generation);
std::vector<uint8_t> build_parameter_read_body(const std::vector<uint16_t>& addresses);
std::vector<uint8_t> build_parameter_write_body(uint32_t session_generation, uint16_t address,
                                                uint32_t guard_a, uint32_t guard_b,
                                                const ScalarWireValue& value);
std::vector<uint8_t> build_import_begin_sound_body(uint32_t session_generation, uint32_t incarnation,
                                                   uint32_t revision, uint32_t object_length);
std::vector<uint8_t> build_import_chunk_body(uint32_t session_generation, const uint8_t* data, size_t length);
std::vector<uint8_t> build_sequencer_action_body(uint32_t session_generation, wire::SequencerAction action,
                                                 uint8_t timbre, uint8_t index, uint32_t expected_phrase_identity);
std::vector<uint8_t> build_asset_list_body(uint8_t start_index, uint8_t max_count, uint32_t expected_media_epoch);
std::vector<uint8_t> build_catalog_list_body(uint8_t kind, uint8_t bank, uint8_t start_slot, uint8_t max_entries,
                                             uint8_t expected_project, uint32_t expected_media_epoch);
std::vector<uint8_t> build_catalog_banks_body(uint8_t kind, uint8_t expected_project, uint32_t expected_media_epoch);
std::vector<uint8_t> build_library_program_body(uint32_t session_generation, wire::ProgramAction action,
                                                uint8_t expected_project, uint32_t expected_media_epoch,
                                                uint8_t bank, uint8_t slot, uint32_t incarnation, uint32_t revision,
                                                const std::string* name = nullptr);
std::vector<uint8_t> build_library_project_body(uint32_t session_generation, wire::ProjectAction action,
                                                uint8_t expected_project, uint32_t expected_media_epoch,
                                                uint8_t target_project);
std::vector<uint8_t> build_library_pattern_body(uint32_t session_generation, uint8_t pattern_kind,
                                                wire::LibraryPatternAction action, uint8_t expected_project,
                                                uint32_t expected_media_epoch, uint8_t timbre,
                                                uint8_t resident_slot, uint32_t incarnation, uint32_t revision,
                                                uint8_t catalog_bank = 0, uint8_t catalog_slot = 0,
                                                const std::string* name = nullptr);
std::vector<uint8_t> build_pattern_status_body(uint8_t pattern_kind, uint8_t timbre, uint8_t resident_slot);
std::vector<uint8_t> build_device_action_body(uint32_t session_generation, wire::DeviceAction action);
std::vector<uint8_t> build_confirm_decision_body(uint32_t session_generation, uint32_t confirm_token,
                                                 wire::ConfirmDecision decision);

bool parse_identify_reply(const std::vector<uint8_t>& payload, IdentifyReply& out);
bool parse_live_status_reply(const std::vector<uint8_t>& payload, LiveStatus& out);
bool parse_confirm_reply(const std::vector<uint8_t>& payload, ConfirmInfo& out);
bool parse_parameter_read_reply(const std::vector<uint8_t>& payload, std::vector<ScalarWireValue>& out);
bool parse_parameter_write_reply(const std::vector<uint8_t>& payload, uint8_t& flags, ScalarWireValue& out);
bool parse_asset_list_reply(const std::vector<uint8_t>& payload, AssetPage& out);
bool catalog_reply_matches(const std::vector<uint8_t>& payload, const LiveStatus& live, uint8_t kind, uint8_t bank);
bool parse_catalog_project_reply(const std::vector<uint8_t>& payload, std::vector<CatalogProjectEntry>& out);
bool parse_catalog_program_reply(const std::vector<uint8_t>& payload, std::vector<CatalogProgramEntry>& out);
bool parse_catalog_pattern_reply(const std::vector<uint8_t>& payload, std::vector<CatalogPatternEntry>& out);
bool parse_catalog_banks_reply(const std::vector<uint8_t>& payload, std::vector<uint8_t>& banks);
bool parse_pattern_status_reply(const std::vector<uint8_t>& payload, PatternStatusReply& out);
bool parse_u32_reply(const std::vector<uint8_t>& payload, uint32_t& out);

} // namespace slate_editor
#endif
