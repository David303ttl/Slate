/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_EDITOR_CONNECTION_OWNER_H
#define SLATE_EDITOR_CONNECTION_OWNER_H

#include "catalog_model.h"
#include "midi_transport.h"
#include "spsc_ring.h"
#include "wire_protocol.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace slate_editor {

enum class ConnectionState : uint8_t {
    disconnected = 0,
    connecting = 1,
    connected = 2,
    fingerprint_mismatch = 3,
};

struct AutomationEvent {
    uint32_t vst_param_id{};
    double normalized{};
};

struct ParamKey {
    wire::Target target{};
    uint16_t address{};

    bool operator==(const ParamKey& o) const { return target == o.target && address == o.address; }
    bool operator<(const ParamKey& o) const {
        return target != o.target ? target < o.target : address < o.address;
    }
};

struct CatalogBanks {
    uint8_t listed{};
    std::vector<uint8_t> populated;
};

struct DeviceSnapshot {
    uint64_t version{0};
    uint64_t library_generation{};
    void invalidate_library();
    void update_live(const LiveStatus& status);
    ConnectionState state{ConnectionState::disconnected};
    std::string endpoint_label;
    std::string last_error;
    std::string last_status_message;
    IdentifyReply identity{};
    LiveStatus live{};
    bool has_live{false};
    bool has_pending_confirm{false};
    ConfirmInfo pending_confirm{};
    uint32_t asset_epoch{};
    std::vector<AssetBank> asset_banks;
    std::map<ParamKey, ScalarWireValue> values;
    std::array<std::vector<uint8_t>, slate::voice_allocation_timbre_count> synced_program_slpo{};
    std::array<std::string, slate::voice_allocation_timbre_count> morph_b_names{};
    std::vector<CatalogProjectEntry> catalog_projects;
    std::vector<CatalogProgramEntry> catalog_programs;
    std::map<uint8_t, std::vector<CatalogPatternEntry>> catalog_patterns;
    std::map<uint8_t, CatalogBanks> catalog_banks;
    std::array<PatternStatusReply, slate::voice_allocation_timbre_count> pattern_status{};
    std::array<bool, slate::voice_allocation_timbre_count> pattern_status_loaded{false, false};
};

const BankSelection* governing_bank(const DeviceSnapshot& snapshot, const CatalogParam& param, wire::Target target);
bool bank_enables(const DeviceSnapshot& snapshot, const CatalogParam& param, wire::Target target);
CatalogParam frame_bounded_param(const DeviceSnapshot& snapshot, const CatalogParam& param, wire::Target target);

enum class UiCommandKind : uint8_t {
    sync_all = 0,
    parameter_write_guarded,
    sequencer_action,
    catalog_refresh,
    library_program,
    library_project,
    library_pattern,
    device_action,
    confirm_decision,
    usb_audio_set,
    restore_daw_programs,
    pattern_status_read,
};

struct UiCommand {
    UiCommandKind kind{UiCommandKind::sync_all};
    uint64_t library_generation{};
    wire::Target target{wire::Target::device};
    uint16_t address{};
    uint32_t guard_a{};
    uint32_t guard_b{};
    ScalarWireValue scalar{};
    wire::SequencerAction seq_action{};
    uint8_t timbre{};
    uint8_t index{};
    uint8_t bank{};
    uint8_t slot{};
    uint8_t pattern_kind{};
    uint32_t expected_rev{};
    wire::ProgramAction program_action{};
    wire::ProjectAction project_action{};
    wire::LibraryPatternAction pattern_action{};
    wire::DeviceAction device_action{};
    wire::ConfirmDecision confirm_decision{wire::ConfirmDecision::cancel};
    uint32_t confirm_token{};
    bool flag{};
    std::string text;
    std::array<std::vector<uint8_t>, slate::voice_allocation_timbre_count> slpo_programs{};
};

struct ClientChannel {
    uint64_t client_id{};
    SpscRing<AutomationEvent, 256> automation_queue;
};

inline constexpr uint32_t kReplyTimeoutMs = 500u;
inline constexpr uint32_t kTransferReplyTimeoutMs = 1000u;
inline constexpr uint32_t kSettleTimeoutMs = 6000u;

class ConnectionOwner {
public:
    ConnectionOwner(std::unique_ptr<MidiTransport> transport, const CatalogModel& catalog);
    ~ConnectionOwner();

    static ConnectionOwner& shared(const CatalogModel& catalog);

    /* The worker runs, and may hold the MIDI port, only while a client is registered. */
    std::shared_ptr<ClientChannel> register_client();
    void unregister_client(const std::shared_ptr<ClientChannel>& channel);

    void enqueue_ui(UiCommand command);
    void enqueue_ui_automation(uint32_t vst_param_id, double normalized);
    DeviceSnapshot snapshot() const;
    CatalogParam frame_bounded_param(const CatalogParam& param, wire::Target target) const;
    uint64_t snapshot_version() const { return snapshot_version_.load(std::memory_order_acquire); }
    std::shared_ptr<void> watch();

    void wake_worker();

private:
    void start();
    void stop();
    void worker_loop();
    void disconnect_locked(ConnectionState next_state, const std::string& reason);
    bool probe_and_connect();
    bool transact(wire::Command cmd, wire::Target target, uint16_t tx, uint16_t seq,
                  const std::vector<uint8_t>& body, DecodedReply& reply, uint32_t timeout_ms = kReplyTimeoutMs);
    bool poll_until_settled(wire::Command cmd, wire::Target target, uint16_t tx,
                            const std::vector<uint8_t>& body, DecodedReply& reply, uint32_t timeout_ms = kSettleTimeoutMs,
                            uint16_t seq = 0u);
    uint16_t next_read_tx();
    uint16_t next_mutation_tx();
    bool renew_session();
    bool mutate(wire::Command cmd, wire::Target target, std::vector<uint8_t> body, DecodedReply& reply,
                uint32_t timeout_ms, uint16_t* used_tx = nullptr);

    bool apply_live(bool resync);
    bool fetch_all_assets();
    void build_refresh_list();
    bool refresh_step();
    void refresh_all();
    void count_failure();
    bool store_value(const ParamKey& key, ScalarWireValue value);
    bool adopt_write(const DecodedReply& rep, const ParamKey& key);
    void sync_morph_b_names(const LiveStatus& live, const LiveStatus& prev, bool force);
    void resolve_morph_b_name(uint8_t timbre, const LiveStatus& live);
    void export_program_slpo(uint8_t timbre);
    void capture_programs();
    bool import_program_slpo(uint8_t timbre, const std::vector<uint8_t>& blob);
    void drain_automation();
    void execute_ui_command(const UiCommand& cmd);
    bool take_confirm(const DecodedReply& rep);
    bool end_auditions(uint8_t timbre_mask);
    void settle_action(bool settled, const DecodedReply& rep, const char* subject, bool writes_library = false);
    void publish_snapshot();

    std::unique_ptr<MidiTransport> transport_;
    const CatalogModel& catalog_;

    std::mutex lifecycle_mutex_;
    mutable std::mutex clients_mutex_;
    std::vector<std::shared_ptr<ClientChannel>> clients_;
    uint64_t next_client_id_{1};

    std::mutex ui_mutex_;
    std::condition_variable ui_cv_;
    std::deque<UiCommand> ui_queue_;
    std::map<uint32_t, double> ui_automation_;

    mutable std::mutex snapshot_mutex_;
    DeviceSnapshot published_;
    DeviceSnapshot working_;
    std::atomic<uint64_t> snapshot_version_{0};

    std::atomic<bool> running_{false};
    std::atomic<bool> woken_{false};
    std::atomic<int> viewers_{0};
    std::thread worker_;

    std::vector<ParamKey> refresh_;
    size_t refresh_cursor_{0};
    std::array<bool, slate::voice_allocation_timbre_count> capture_pending_{};
    uint32_t session_generation_{0};
    uint16_t read_tx_{1};
    uint16_t mutation_tx_{1};
    int consecutive_failures_{0};
};

} // namespace slate_editor
#endif
