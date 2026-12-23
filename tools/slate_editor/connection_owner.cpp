/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "connection_owner.h"
#include "midi_wire.h"
#include "wavetable_format.h"
#include "preset_bindings.h"

#include <algorithm>
#include <chrono>
#include <iterator>
#include <type_traits>

namespace slate_editor {
namespace {

constexpr uint32_t kViewPollIntervalMs = 20u;
constexpr uint32_t kIdlePollIntervalMs = 50u;
constexpr uint32_t kProbeIntervalMs = 500u;
constexpr uint32_t kRetryPollSleepMs = 8u;
constexpr uint32_t kMinReceiveTimeoutMs = 1u;
constexpr uint16_t kMaxTxId = static_cast<uint16_t>((1u << (2u * SLATE_MIDI_DATA_BITS)) - 1u);
constexpr size_t kUiQueueCapacity = 128u;

constexpr uint32_t kIdentifyTimeoutMs = 350u;
constexpr uint32_t kLiveStatusTimeoutMs = 400u;
constexpr uint32_t kPatternStatusTimeoutMs = 400u;
constexpr uint32_t kParameterReadTimeoutMs = 50u;
constexpr uint32_t kParameterWriteTimeoutMs = 10000u;
constexpr uint32_t kAssetListTimeoutMs = 10000u;
constexpr uint32_t kExportBeginTimeoutMs = 3000u;
constexpr uint32_t kCatalogListTimeoutMs = 5000u;
constexpr uint32_t kLibraryActionTimeoutMs = 8000u;
constexpr uint32_t kLibraryProjectTimeoutMs = 15000u;
constexpr uint32_t kDeviceActionTimeoutMs = 8000u;
constexpr uint32_t kConfirmDecisionTimeoutMs = 20000u;
constexpr int kMaxPollFailures = 3;
constexpr uint8_t kAllTimbres = (1u << slate::voice_allocation_timbre_count) - 1u;
constexpr uint8_t kCancelAuditionSlot = 1u;

bool accepted(wire::Status status) {
    return status == wire::Status::ok || status == wire::Status::staged;
}

uint16_t advance(uint16_t& tx) {
    const uint16_t current = tx;
    tx = tx >= kMaxTxId ? 1u : static_cast<uint16_t>(tx + 1u);
    return current;
}

bool supersedes(const UiCommand& next, const UiCommand& queued) {
    if (next.kind != queued.kind) return false;
    if (next.kind == UiCommandKind::parameter_write_guarded)
        return next.target == queued.target && next.address == queued.address;
    return next.kind == UiCommandKind::library_program && next.timbre == queued.timbre &&
           next.program_action == wire::ProgramAction::audition && queued.program_action == next.program_action;
}

uint8_t blocking_auditions(const UiCommand& cmd) {
    if (cmd.kind != UiCommandKind::library_program) return kAllTimbres;
    const auto timbre = static_cast<uint8_t>(1u << cmd.timbre);
    switch (cmd.program_action) {
    case wire::ProgramAction::audition: return static_cast<uint8_t>(kAllTimbres & ~timbre);
    case wire::ProgramAction::audition_keep:
    case wire::ProgramAction::audition_cancel: return 0u;
    default: return timbre;
    }
}

} // namespace

ConnectionOwner::ConnectionOwner(std::unique_ptr<MidiTransport> transport, const CatalogModel& catalog)
    : transport_(std::move(transport)), catalog_(catalog) {}

ConnectionOwner::~ConnectionOwner() {
    stop();
}

ConnectionOwner& ConnectionOwner::shared(const CatalogModel& catalog) {
    static std::mutex init_mutex;
    static std::unique_ptr<ConnectionOwner> instance;
    std::lock_guard<std::mutex> lock(init_mutex);
    if (!instance) {
#if defined(_WIN32)
        instance = std::make_unique<ConnectionOwner>(std::make_unique<WinMmTransport>(), catalog);
#elif defined(__linux__)
        instance = std::make_unique<ConnectionOwner>(std::make_unique<AlsaRawMidiTransport>(), catalog);
#else
        instance = std::make_unique<ConnectionOwner>(nullptr, catalog);
#endif
    }
    return *instance;
}

std::shared_ptr<ClientChannel> ConnectionOwner::register_client() {
    std::lock_guard<std::mutex> lifecycle(lifecycle_mutex_);
    auto ch = std::make_shared<ClientChannel>();
    {
        std::lock_guard<std::mutex> lock(clients_mutex_);
        ch->client_id = next_client_id_++;
        clients_.push_back(ch);
    }
    start();
    return ch;
}

void ConnectionOwner::unregister_client(const std::shared_ptr<ClientChannel>& channel) {
    if (!channel) return;
    std::lock_guard<std::mutex> lifecycle(lifecycle_mutex_);
    bool last = false;
    {
        std::lock_guard<std::mutex> lock(clients_mutex_);
        clients_.erase(std::remove(clients_.begin(), clients_.end(), channel), clients_.end());
        last = clients_.empty();
    }
    // The worker takes clients_mutex_, so it is joined after that lock is released.
    if (last) stop();
}

void ConnectionOwner::enqueue_ui(UiCommand command) {
    {
        std::lock_guard<std::mutex> lock(ui_mutex_);
        if (!ui_queue_.empty() && supersedes(command, ui_queue_.back())) ui_queue_.back() = std::move(command);
        else if (ui_queue_.size() < kUiQueueCapacity) ui_queue_.push_back(std::move(command));
    }
    ui_cv_.notify_one();
}

void ConnectionOwner::enqueue_ui_automation(uint32_t vst_param_id, double normalized) {
    {
        std::lock_guard<std::mutex> lock(ui_mutex_);
        ui_automation_[vst_param_id] = normalized;
    }
    ui_cv_.notify_one();
}

const BankSelection* governing_bank(const DeviceSnapshot& snapshot, const CatalogParam& param, wire::Target target) {
    if (!param.follows_bank() || (target != wire::Target::a && target != wire::Target::b)) return nullptr;
    constexpr size_t suffix = sizeof(".bank");
    const auto& name = param.bank_parameter;
    const auto slot = static_cast<size_t>(name.size() < suffix ? 0 : name[name.size() - suffix] - '1');
    const auto& banks = snapshot.live.timbre[target == wire::Target::a ? 0u : 1u].banks;
    return slot < banks.size() ? &banks[slot] : nullptr;
}

bool bank_enables(const DeviceSnapshot& snapshot, const CatalogParam& param, wire::Target target) {
    const auto* bank = governing_bank(snapshot, param, target);
    return bank == nullptr || bank->kind == param.bank_kind;
}

CatalogParam frame_bounded_param(const DeviceSnapshot& snapshot, const CatalogParam& param, wire::Target target) {
    CatalogParam bounded = param;
    const auto* bank = governing_bank(snapshot, param, target);
    if (bank != nullptr && param.bank_kind == slate::wavetable_format::single_kind && bank->kind == param.bank_kind)
        bounded.max_val = bank->frame_count;
    return bounded;
}

CatalogParam ConnectionOwner::frame_bounded_param(const CatalogParam& param, wire::Target target) const {
    std::lock_guard<std::mutex> lock(snapshot_mutex_);
    return slate_editor::frame_bounded_param(published_, param, target);
}

DeviceSnapshot ConnectionOwner::snapshot() const {
    std::lock_guard<std::mutex> lock(snapshot_mutex_);
    return published_;
}

void ConnectionOwner::start() {
    if (running_.exchange(true)) return;
    worker_ = std::thread(&ConnectionOwner::worker_loop, this);
}

void ConnectionOwner::stop() {
    {
        std::lock_guard<std::mutex> lock(ui_mutex_);
        if (!running_.exchange(false)) return;
        ui_queue_.clear();
        ui_automation_.clear();
    }
    ui_cv_.notify_all();
    if (worker_.joinable()) worker_.join();
    disconnect_locked(ConnectionState::disconnected, {});
}

void ConnectionOwner::wake_worker() {
    woken_.store(true, std::memory_order_release);
    ui_cv_.notify_one();
}

std::shared_ptr<void> ConnectionOwner::watch() {
    viewers_.fetch_add(1);
    wake_worker();
    return std::shared_ptr<ConnectionOwner>(this, [](ConnectionOwner* owner) { owner->viewers_.fetch_sub(1); });
}

uint16_t ConnectionOwner::next_read_tx() {
    return advance(read_tx_);
}

uint16_t ConnectionOwner::next_mutation_tx() {
    return advance(mutation_tx_);
}

bool ConnectionOwner::take_confirm(const DecodedReply& rep) {
    ConfirmInfo ci{};
    if (!parse_confirm_reply(rep.payload, ci)) return false;
    working_.has_pending_confirm = true;
    working_.pending_confirm = ci;
    return true;
}

bool ConnectionOwner::end_auditions(uint8_t timbre_mask) {
    if (!apply_live(false)) return false;
    for (uint8_t t = 0u; t < slate::voice_allocation_timbre_count; ++t) {
        if (!(timbre_mask & (1u << t)) || !working_.live.timbre[t].audition_active()) continue;
        DecodedReply rep{};
        const auto body = build_library_program_body(session_generation_, wire::ProgramAction::audition_cancel,
                                                     working_.live.active_project, working_.live.media_epoch,
                                                     0u, kCancelAuditionSlot, 0u, 0u);
        if (!mutate(wire::Command::library_action, target_for_timbre(t), body, rep, kLibraryActionTimeoutMs) ||
            !accepted(rep.status) || !apply_live(false))
            return false;
    }
    return true;
}

void ConnectionOwner::settle_action(bool settled, const DecodedReply& rep, const char* subject, bool writes_library) {
    if (settled && rep.status == wire::Status::confirm) take_confirm(rep);
    else {
        const bool ok = settled && accepted(rep.status);
        if (ok && writes_library) working_.invalidate_library();
        working_.last_status_message = std::string(subject) + (ok ? " action OK" : " action failed");
    }
    publish_snapshot();
}

void ConnectionOwner::publish_snapshot() {
    std::lock_guard<std::mutex> lock(snapshot_mutex_);
    working_.version = published_.version + 1u;
    published_ = working_;
    snapshot_version_.store(published_.version, std::memory_order_release);
}

void DeviceSnapshot::invalidate_library() {
    ++library_generation;
    catalog_projects.clear();
    catalog_programs.clear();
    catalog_patterns.clear();
    catalog_banks.clear();
    pattern_status_loaded = {};
}

void DeviceSnapshot::update_live(const LiveStatus& status) {
    if (live.media_epoch != status.media_epoch || live.media_status != status.media_status)
        asset_banks.clear();
    if (live.active_project != status.active_project || live.media_epoch != status.media_epoch ||
        live.media_status != status.media_status || live.session_generation != status.session_generation)
        invalidate_library();
    live = status;
}

void ConnectionOwner::disconnect_locked(ConnectionState next_state, const std::string& reason) {
    if (transport_) transport_->close();
    session_generation_ = 0;
    mutation_tx_ = 1u;
    consecutive_failures_ = 0;
    working_.state = next_state;
    working_.invalidate_library();
    working_.asset_banks.clear();
    working_.morph_b_names = {};
    working_.has_live = false;
    working_.has_pending_confirm = false;
    working_.last_error = reason;
    refresh_.clear();
    refresh_cursor_ = 0;
    publish_snapshot();
}

bool ConnectionOwner::transact(wire::Command cmd, wire::Target target, uint16_t tx, uint16_t seq,
                               const std::vector<uint8_t>& body, DecodedReply& reply, uint32_t timeout_ms) {
    if (!transport_ || !transport_->is_open()) return false;
    const auto frame = encode_request(cmd, target, tx, seq, body);
    if (!transport_->send_sysex(frame)) return false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (running_.load(std::memory_order_relaxed)) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) return false;
        const auto rem = static_cast<uint32_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
        std::vector<uint8_t> rx;
        if (!transport_->receive_sysex(rx, std::max<uint32_t>(kMinReceiveTimeoutMs, rem))) return false;
        DecodedReply decoded{};
        if (decode_reply(rx.data(), rx.size(), decoded) &&
            decoded.command == cmd && decoded.target == target &&
            decoded.transaction == tx && decoded.sequence == seq) {
            reply = std::move(decoded);
            return true;
        }
    }
    return false;
}

bool ConnectionOwner::poll_until_settled(wire::Command cmd, wire::Target target, uint16_t tx,
                                         const std::vector<uint8_t>& body, DecodedReply& reply, uint32_t timeout_ms,
                                         uint16_t seq) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (running_.load(std::memory_order_relaxed)) {
        if (!transact(cmd, target, tx, seq, body, reply, kReplyTimeoutMs)) return false;
        if (reply.status != wire::Status::busy) return true;
        if (std::chrono::steady_clock::now() >= deadline) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(kRetryPollSleepMs));
    }
    return false;
}

bool ConnectionOwner::renew_session() {
    DecodedReply rep{};
    uint32_t generation = 0;
    if (!transact(wire::Command::session_renew, wire::Target::device, next_read_tx(), 0u,
                  build_session_body(session_generation_), rep) ||
        rep.status != wire::Status::ok || !parse_u32_reply(rep.payload, generation) || generation == 0u)
        return false;
    session_generation_ = generation;
    working_.live.session_generation = generation;
    mutation_tx_ = 1u;
    return true;
}

bool ConnectionOwner::mutate(wire::Command cmd, wire::Target target, std::vector<uint8_t> body, DecodedReply& reply,
                             uint32_t timeout_ms, uint16_t* used_tx) {
    uint16_t tx = next_mutation_tx();
    bool settled = poll_until_settled(cmd, target, tx, body, reply, timeout_ms);
    if (settled && reply.status == wire::Status::sequence && apply_live(false) && renew_session()) {
        const auto session = build_session_body(session_generation_);
        std::copy(session.begin(), session.end(), body.begin());
        tx = next_mutation_tx();
        settled = poll_until_settled(cmd, target, tx, body, reply, timeout_ms);
    }
    if (used_tx != nullptr) *used_tx = tx;
    return settled;
}

bool ConnectionOwner::probe_and_connect() {
    if (!transport_ || !catalog_.valid()) return false;
    const auto candidates = transport_->enumerate_candidates();
    for (const auto& ep : candidates) {
        if (!running_.load(std::memory_order_relaxed)) return false;
        if (!transport_->open(ep)) continue;
        DecodedReply rep{};
        if (!transact(wire::Command::identify, wire::Target::device, next_read_tx(), 0u, {}, rep, kIdentifyTimeoutMs) ||
            rep.status != wire::Status::ok) {
            transport_->close();
            continue;
        }
        IdentifyReply ident{};
        if (!parse_identify_reply(rep.payload, ident)) {
            transport_->close();
            continue;
        }
        working_.identity = ident;
        working_.endpoint_label = ep.in_name == ep.out_name ? ep.in_name : (ep.in_name + " / " + ep.out_name);
        if (ident.catalog_sha256 != catalog_.sha256()) {
            disconnect_locked(ConnectionState::fingerprint_mismatch,
                              "Firmware editor catalog SHA-256 mismatch; update Slate firmware or VST3.");
            return false;
        }
        session_generation_ = ident.session_generation;
        mutation_tx_ = 1u;
        (void)renew_session();
        working_.state = ConnectionState::connected;
        working_.has_pending_confirm = false;
        working_.last_error.clear();
        working_.last_status_message = "Connected to " + working_.endpoint_label;
        if (!apply_live(true)) {
            working_.state = ConnectionState::disconnected;
            transport_->close();
            continue;
        }
        return true;
    }
    return false;
}

bool ConnectionOwner::apply_live(bool resync) {
    DecodedReply rep{};
    LiveStatus live{};
    if (!transact(wire::Command::live_status, wire::Target::device, next_read_tx(), 0u, {}, rep, kLiveStatusTimeoutMs) ||
        rep.status != wire::Status::ok || !parse_live_status_reply(rep.payload, live))
        return false;
    const LiveStatus prev = working_.live;
    working_.update_live(live);
    working_.has_live = true;
    if (live.session_generation != session_generation_ && live.session_generation != 0) {
        session_generation_ = live.session_generation;
        mutation_tx_ = 1u;
    }
    if (live.pending_confirm_token == 0) working_.has_pending_confirm = false;
    for (size_t t = 0; t < capture_pending_.size(); ++t)
        if (resync || live.timbre[t].sound_incarnation != prev.timbre[t].sound_incarnation) capture_pending_[t] = true;
    publish_snapshot();
    if (resync || live.media_epoch != working_.asset_epoch || live.media_status != prev.media_status)
        (void)fetch_all_assets();
    if (resync) refresh_all();
    sync_morph_b_names(live, prev, resync);
    publish_snapshot();
    return true;
}

bool ConnectionOwner::fetch_all_assets() {
    working_.asset_banks.clear();
    working_.asset_epoch = working_.live.media_epoch;
    if (!working_.live.media_mounted()) return false;
    std::vector<AssetBank> banks;
    for (uint32_t start = 0u; start < slate::wavetable_format::max_banks;) {
        DecodedReply rep{};
        AssetPage page{};
        const auto count = std::min<uint32_t>(wire::asset_list_max_count, slate::wavetable_format::max_banks - start);
        if (!poll_until_settled(wire::Command::asset_list, wire::Target::device, next_read_tx(),
                                build_asset_list_body(static_cast<uint8_t>(start), static_cast<uint8_t>(count),
                                                      start == 0 ? 0u : working_.asset_epoch),
                                rep, kAssetListTimeoutMs) ||
            rep.status != wire::Status::ok || !parse_asset_list_reply(rep.payload, page) ||
            page.media_epoch != working_.asset_epoch || page.start_index != start || page.scanned_count != count)
            return false;
        std::move(page.entries.begin(), page.entries.end(), std::back_inserter(banks));
        start += page.scanned_count;
    }
    working_.asset_banks = std::move(banks);
    return true;
}

void ConnectionOwner::build_refresh_list() {
    refresh_.clear();
    refresh_cursor_ = 0;
    for (const auto& p : catalog_.all_params()) {
        if (p.is_indexed()) continue;
        for (uint8_t t = 0u; t < slate::voice_allocation_timbre_count; ++t)
            if (p.scope != ParamScope::timbre || p.active_for_engine(working_.live.timbre[t].active_engine))
                refresh_.push_back({target_of(p, t), p.address});
    }
    std::sort(refresh_.begin(), refresh_.end());
    refresh_.erase(std::unique(refresh_.begin(), refresh_.end()), refresh_.end());
}

bool ConnectionOwner::refresh_step() {
    if (refresh_cursor_ >= refresh_.size()) return true;
    const wire::Target target = refresh_[refresh_cursor_].target;
    std::vector<uint16_t> addresses;
    for (size_t i = refresh_cursor_; i < refresh_.size() && refresh_[i].target == target &&
         addresses.size() < wire::parameter_read_max_count; ++i)
        addresses.push_back(refresh_[i].address);
    DecodedReply rep{};
    std::vector<ScalarWireValue> values;
    if (!transact(wire::Command::parameter_read, target, next_read_tx(), 0u,
                  build_parameter_read_body(addresses), rep, kParameterReadTimeoutMs) ||
        rep.status != wire::Status::ok || !parse_parameter_read_reply(rep.payload, values) ||
        values.empty() || values.size() > addresses.size()) {
        refresh_cursor_ = refresh_.size();
        return false;
    }
    bool changed = false;
    for (size_t i = 0; i < values.size(); ++i)
        if (!values[i].bytes.empty()) changed = store_value({target, addresses[i]}, std::move(values[i])) || changed;
    refresh_cursor_ += values.size();
    if (changed) publish_snapshot();
    return true;
}

bool ConnectionOwner::store_value(const ParamKey& key, ScalarWireValue value) {
    ScalarWireValue& stored = working_.values[key];
    if (stored.codec == value.codec && stored.bytes == value.bytes) return false;
    stored = std::move(value);
    return true;
}

bool ConnectionOwner::adopt_write(const DecodedReply& rep, const ParamKey& key) {
    uint8_t flags = 0;
    ScalarWireValue actual{};
    return accepted(rep.status) && parse_parameter_write_reply(rep.payload, flags, actual) && !actual.bytes.empty() &&
           store_value(key, std::move(actual));
}

void ConnectionOwner::refresh_all() {
    build_refresh_list();
    while (refresh_cursor_ < refresh_.size() && running_.load(std::memory_order_relaxed))
        if (!refresh_step()) return;
}

void ConnectionOwner::resolve_morph_b_name(uint8_t timbre, const LiveStatus& live) {
    std::string& name = working_.morph_b_names[timbre];
    name.clear();
    const auto& ts = live.timbre[timbre];
    if (!live.media_mounted() || ts.morph_slot == 0u || ts.morph_state == wire::morph_state_unloaded) return;
    DecodedReply rep{};
    const auto body = build_catalog_list_body(wire::library_program_kind, ts.morph_bank, ts.morph_slot,
                                              1u, live.active_project, live.media_epoch);
    std::vector<CatalogProgramEntry> entries;
    if (!poll_until_settled(wire::Command::catalog_list, wire::Target::device, next_read_tx(), body,
                            rep, kCatalogListTimeoutMs) || rep.status != wire::Status::ok ||
        !parse_catalog_program_reply(rep.payload, entries))
        return;
    for (const auto& entry : entries)
        if (entry.slot == ts.morph_slot && entry.occupied()) name = entry.name;
}

void ConnectionOwner::sync_morph_b_names(const LiveStatus& live, const LiveStatus& prev, bool force) {
    for (uint8_t t = 0u; t < slate::voice_allocation_timbre_count; ++t) {
        const bool changed = force ||
            live.timbre[t].morph_bank != prev.timbre[t].morph_bank ||
            live.timbre[t].morph_slot != prev.timbre[t].morph_slot ||
            live.timbre[t].morph_state != prev.timbre[t].morph_state ||
            live.active_project != prev.active_project ||
            live.media_epoch != prev.media_epoch ||
            live.media_status != prev.media_status;
        if (changed) resolve_morph_b_name(t, live);
    }
}

void ConnectionOwner::export_program_slpo(uint8_t timbre) {
    const wire::Target target = target_for_timbre(timbre);
    const uint16_t tx = next_mutation_tx();
    DecodedReply rep{};
    if (!poll_until_settled(wire::Command::export_begin, target, tx,
                            build_session_body(session_generation_), rep, kExportBeginTimeoutMs) ||
        rep.status != wire::Status::ok)
        return;
    uint32_t obj_len = 0;
    if (!parse_u32_reply(rep.payload, obj_len) || obj_len == 0u || obj_len > wire::program_transfer_max_bytes)
        return;
    std::vector<uint8_t> blob;
    blob.reserve(obj_len);
    uint16_t seq = 1u;
    while (blob.size() < obj_len) {
        if (!transact(wire::Command::export_chunk, target, tx, seq,
                      build_session_body(session_generation_), rep, kTransferReplyTimeoutMs) ||
            rep.status != wire::Status::ok)
            return;
        blob.insert(blob.end(), rep.payload.begin(), rep.payload.end());
        ++seq;
    }
    if (blob.size() == obj_len) working_.synced_program_slpo[timbre] = std::move(blob);
}

bool ConnectionOwner::import_program_slpo(uint8_t timbre, const std::vector<uint8_t>& blob) {
    if (blob.empty() || blob.size() > wire::program_transfer_max_bytes) return false;
    const wire::Target target = target_for_timbre(timbre);
    const auto& ts = working_.live.timbre[timbre];
    uint16_t tx = 0;
    DecodedReply rep{};
    if (!mutate(wire::Command::import_begin, target,
                build_import_begin_sound_body(session_generation_, ts.sound_incarnation, ts.sound_revision,
                                              static_cast<uint32_t>(blob.size())),
                rep, kTransferReplyTimeoutMs, &tx) ||
        rep.status != wire::Status::ok)
        return false;
    uint16_t seq = 1u;
    for (size_t off = 0; off < blob.size(); off += wire::chunk_bytes, ++seq) {
        const size_t n = std::min<size_t>(wire::chunk_bytes, blob.size() - off);
        if (!transact(wire::Command::import_chunk, target, tx, seq,
                      build_import_chunk_body(session_generation_, blob.data() + off, n), rep, kTransferReplyTimeoutMs) ||
            rep.status != wire::Status::ok)
            return false;
    }
    if (!poll_until_settled(wire::Command::import_commit, target, tx, build_session_body(session_generation_), rep,
                            kSettleTimeoutMs, seq))
        return false;
    if (rep.status != wire::Status::confirm) return rep.status == wire::Status::ok;
    if (!take_confirm(rep)) return false;
    working_.last_status_message = "Confirmation required for restore";
    return true;
}

void ConnectionOwner::drain_automation() {
    std::map<uint32_t, double> latest;
    {
        std::lock_guard<std::mutex> lock(ui_mutex_);
        latest.swap(ui_automation_);
    }
    {
        std::lock_guard<std::mutex> lock(clients_mutex_);
        for (auto& ch : clients_) {
            AutomationEvent ev{};
            while (ch->automation_queue.pop(ev)) latest[ev.vst_param_id] = ev.normalized;
        }
    }
    if (latest.empty()) return;
    bool updated = false;
    const auto address_of = [this](const AutomationLane& lane) {
        const bool timbre_target = lane.target == wire::Target::a || lane.target == wire::Target::b;
        return lane.address_for_engine(timbre_target ? working_.live.timbre[lane.timbre].active_engine : 0u);
    };
    const auto dependent_lane = [this, &address_of](uint32_t param_id) {
        const auto* lane = catalog_.find_lane(param_id);
        const auto* param = lane ? catalog_.find_by_address(address_of(*lane)) : nullptr;
        return param != nullptr && param->follows_bank();
    };
    bool bank_written = false;
    for (const bool dependent : {false, true}) {
    if (dependent && bank_written) (void)apply_live(false);
    for (const auto& [param_id, norm] : latest) {
        if (dependent_lane(param_id) != dependent) continue;
        const auto* lane = catalog_.find_lane(param_id);
        if (!lane) continue;
        const uint16_t addr = address_of(*lane);
        if (addr == AutomationLane::kUnusedAddress) continue;
        const auto* param = catalog_.find_by_address(addr);
        if (!param) continue;
        if (!slate_editor::bank_enables(working_, *param, lane->target)) continue;
        const ScalarWireValue wire_val =
            catalog_.denormalize(slate_editor::frame_bounded_param(working_, *param, lane->target), norm);
        bank_written = bank_written || param->bank_kinds != 0u;
        DecodedReply rep{};
        if (mutate(wire::Command::parameter_write, lane->target,
                   build_parameter_write_body(session_generation_, addr, 0u, 0u, wire_val), rep,
                   kParameterWriteTimeoutMs))
            updated = adopt_write(rep, {lane->target, addr}) || updated;
    }
    }
    if (updated) publish_snapshot();
}

void ConnectionOwner::execute_ui_command(const UiCommand& cmd) {
    if (working_.state != ConnectionState::connected) return;
    const bool replaces_sound = cmd.kind == UiCommandKind::library_program ||
                                cmd.kind == UiCommandKind::library_project ||
                                cmd.kind == UiCommandKind::restore_daw_programs;
    if (replaces_sound && !end_auditions(blocking_auditions(cmd))) {
        working_.last_status_message = "Could not end the audition";
        publish_snapshot();
        return;
    }
    const auto* param = cmd.kind == UiCommandKind::parameter_write_guarded ? catalog_.find_by_address(cmd.address) : nullptr;
    const bool library = cmd.kind == UiCommandKind::library_program || cmd.kind == UiCommandKind::library_project ||
                         cmd.kind == UiCommandKind::library_pattern ||
                         (param && (param->bank_kinds || param->follows_bank()));
    if (library && cmd.library_generation != working_.library_generation) {
        working_.last_status_message = "Library changed. Refresh before retrying.";
        publish_snapshot();
        return;
    }
    DecodedReply rep{};
    switch (cmd.kind) {
    case UiCommandKind::sync_all: {
        if (apply_live(true)) {
            working_.last_status_message = "Synced from Slate";
            publish_snapshot();
        }
        break;
    }
    case UiCommandKind::parameter_write_guarded: {
        if (mutate(wire::Command::parameter_write, cmd.target,
                   build_parameter_write_body(session_generation_, cmd.address, cmd.guard_a, cmd.guard_b, cmd.scalar),
                   rep, kParameterWriteTimeoutMs)) {
            if (rep.status == wire::Status::confirm) {
                if (take_confirm(rep)) publish_snapshot();
            } else if (accepted(rep.status)) {
                if (adopt_write(rep, {cmd.target, cmd.address})) publish_snapshot();
            } else {
                working_.last_status_message = "Edit rejected (resyncing)";
                publish_snapshot();
            }
        }
        break;
    }
    case UiCommandKind::sequencer_action: {
        if (mutate(wire::Command::sequencer_action, wire::Target::shared,
                   build_sequencer_action_body(session_generation_, cmd.seq_action, cmd.timbre,
                                               cmd.index, cmd.expected_rev),
                   rep, kReplyTimeoutMs)) {
            working_.last_status_message = accepted(rep.status)
                ? "Sequencer action applied" : "Sequencer action rejected";
            publish_snapshot();
        }
        break;
    }
    case UiCommandKind::pattern_status_read: {
        if (transact(wire::Command::pattern_status, wire::Target::pattern, next_read_tx(), 0u,
                     build_pattern_status_body(cmd.pattern_kind, cmd.timbre, 1u), rep, kPatternStatusTimeoutMs) &&
            rep.status == wire::Status::ok && cmd.timbre < 2u) {
            PatternStatusReply ps{};
            if (parse_pattern_status_reply(rep.payload, ps)) {
                working_.pattern_status[cmd.timbre] = ps;
                working_.pattern_status_loaded[cmd.timbre] = true;
                publish_snapshot();
            }
        }
        break;
    }
    case UiCommandKind::catalog_refresh: {
        const uint8_t proj = working_.live.active_project;
        const uint32_t epoch = working_.live.media_epoch;
        const uint8_t kind = cmd.pattern_kind;
        const auto read = [&](std::vector<uint8_t> body, uint8_t bank) {
            return poll_until_settled(wire::Command::catalog_list, wire::Target::device, next_read_tx(),
                                      body, rep, kCatalogListTimeoutMs) && rep.status == wire::Status::ok &&
                   catalog_reply_matches(rep.payload, working_.live, kind, bank);
        };
        const bool project = kind == wire::library_project_kind;
        const bool program = kind == wire::library_program_kind;
        CatalogBanks banks{project ? uint8_t{0} : cmd.bank, {}};
        const uint8_t page_entries = project ? wire::catalog_list_project_max_entries :
            program ? wire::catalog_list_program_max_entries : wire::catalog_list_pattern_max_entries;
        const auto list = [&](auto& all, auto parse, auto number) {
            all.clear();
            const auto total = project ? slate::preset::project_count : slate::preset::slot_max;
            for (uint16_t offset = 0; offset < total; offset += page_entries) {
                const auto count = static_cast<uint8_t>(std::min<uint16_t>(page_entries, total - offset));
                const auto start = static_cast<uint8_t>(project ? offset : offset + 1);
                std::decay_t<decltype(all)> page;
                if (!read(build_catalog_list_body(kind, banks.listed, start, count, proj, epoch), banks.listed) ||
                    rep.payload[wire::catalog_header_total_slots_offset] != total ||
                    !parse(rep.payload, page) || page.size() != count) return false;
                for (uint8_t i = 0; i < count; ++i)
                    if (page[i].*number != start + i) return false;
                std::move(page.begin(), page.end(), std::back_inserter(all));
            }
            return true;
        };
        const bool complete = project ?
            list(working_.catalog_projects, parse_catalog_project_reply, &CatalogProjectEntry::project) :
            read(build_catalog_banks_body(kind, proj, epoch), 0) &&
            rep.payload[wire::catalog_header_total_slots_offset] == slate::preset::bank_count &&
            parse_catalog_banks_reply(rep.payload, banks.populated) &&
            rep.payload[wire::catalog_header_returned_count_offset] == banks.populated.size() &&
            (program ? list(working_.catalog_programs, parse_catalog_program_reply, &CatalogProgramEntry::slot) :
                       list(working_.catalog_patterns[kind], parse_catalog_pattern_reply, &CatalogPatternEntry::slot));
        if (!complete) {
            working_.invalidate_library();
            working_.last_status_message = "Incomplete catalog. Refresh to retry.";
        } else if (!project) working_.catalog_banks[kind] = std::move(banks);
        publish_snapshot();
        break;
    }
    case UiCommandKind::library_program: {
        const bool named = cmd.program_action == wire::ProgramAction::save ||
                           cmd.program_action == wire::ProgramAction::rename;
        const auto& sound = working_.live.timbre[cmd.timbre];
        const auto body = build_library_program_body(session_generation_, cmd.program_action,
                                                     working_.live.active_project, working_.live.media_epoch,
                                                     cmd.bank, cmd.slot, sound.sound_incarnation,
                                                     sound.sound_revision, named ? &cmd.text : nullptr);
        const bool settled = mutate(wire::Command::library_action, target_for_timbre(cmd.timbre), body, rep,
                                    kLibraryActionTimeoutMs);
        settle_action(settled, rep, "Program", named);
        break;
    }
    case UiCommandKind::library_project: {
        const auto body = build_library_project_body(session_generation_, cmd.project_action,
                                                     working_.live.active_project, working_.live.media_epoch, cmd.slot);
        const bool settled = mutate(wire::Command::library_action, wire::Target::device, body, rep,
                                    kLibraryProjectTimeoutMs);
        settle_action(settled, rep, "Project", cmd.project_action == wire::ProjectAction::save);
        break;
    }
    case UiCommandKind::library_pattern: {
        const bool named = cmd.pattern_action == wire::LibraryPatternAction::save_as ||
                           cmd.pattern_action == wire::LibraryPatternAction::rename;
        const auto body = build_library_pattern_body(session_generation_, cmd.pattern_kind, cmd.pattern_action,
                                                     working_.live.active_project, working_.live.media_epoch,
                                                     cmd.timbre, cmd.index, cmd.guard_a, cmd.guard_b,
                                                     cmd.bank, cmd.slot, named ? &cmd.text : nullptr);
        const bool settled = mutate(wire::Command::library_action, wire::Target::pattern, body, rep,
                                    kLibraryActionTimeoutMs);
        settle_action(settled, rep, "Pattern", named || cmd.pattern_action == wire::LibraryPatternAction::save ||
                                               cmd.pattern_action == wire::LibraryPatternAction::erase);
        break;
    }
    case UiCommandKind::device_action: {
        const auto body = build_device_action_body(session_generation_, cmd.device_action);
        const bool settled = mutate(wire::Command::device_action, wire::Target::device, body, rep,
                                    kDeviceActionTimeoutMs);
        settle_action(settled, rep, "Device");
        break;
    }
    case UiCommandKind::confirm_decision: {
        const bool is_maint_confirm = working_.has_pending_confirm &&
                                      working_.pending_confirm.reason == wire::ConfirmReason::enter_maintenance &&
                                      cmd.confirm_decision == wire::ConfirmDecision::confirm;
        const auto body = build_confirm_decision_body(session_generation_, cmd.confirm_token, cmd.confirm_decision);
        if (is_maint_confirm) {
            (void)transport_->send_sysex(encode_request(wire::Command::confirm_decision, wire::Target::device,
                                                        next_mutation_tx(), 0u, body));
            disconnect_locked(ConnectionState::disconnected, "Entered Maintenance mode");
            return;
        }
        if (mutate(wire::Command::confirm_decision, cmd.target, body, rep, kConfirmDecisionTimeoutMs)) {
            if (rep.status == wire::Status::confirm) {
                take_confirm(rep);
            } else {
                if (cmd.confirm_decision == wire::ConfirmDecision::confirm && working_.has_pending_confirm &&
                    working_.pending_confirm.reason == wire::ConfirmReason::overwrite_slot)
                    working_.invalidate_library();
                working_.has_pending_confirm = false;
                working_.last_status_message = accepted(rep.status)
                    ? "Confirmed" : "Cancelled";
            }
            publish_snapshot();
        }
        break;
    }
    case UiCommandKind::usb_audio_set: {
        std::vector<uint8_t> body{static_cast<uint8_t>(cmd.flag ? 1u : 0u)};
        (void)transact(wire::Command::usb_audio, wire::Target::device, next_read_tx(), 0u, body, rep, kReplyTimeoutMs);
        working_.last_status_message = "USB Audio updated";
        publish_snapshot();
        break;
    }
    case UiCommandKind::restore_daw_programs: {
        bool ok = true;
        for (uint8_t t = 0u; t < slate::voice_allocation_timbre_count; ++t) {
            if (!cmd.slpo_programs[t].empty()) {
                if (!import_program_slpo(t, cmd.slpo_programs[t])) ok = false;
                if (working_.has_pending_confirm) break;
            }
        }
        if (!working_.has_pending_confirm) {
            working_.last_status_message = ok ? "Restored DAW state to Slate" : "DAW state restore failed";
            (void)apply_live(true);
        }
        publish_snapshot();
        break;
    }
    }
}

void ConnectionOwner::count_failure() {
    if (++consecutive_failures_ >= kMaxPollFailures)
        disconnect_locked(ConnectionState::disconnected, "Lost USB connection to Slate");
}

void ConnectionOwner::capture_programs() {
    if (working_.has_pending_confirm) return;
    for (const auto& timbre : working_.live.timbre)
        if (timbre.audition_active()) return;
    for (uint8_t t = 0u; t < capture_pending_.size(); ++t) {
        if (!capture_pending_[t]) continue;
        capture_pending_[t] = false;
        export_program_slpo(t);
        publish_snapshot();
    }
}

void ConnectionOwner::worker_loop() {
    auto next_poll = std::chrono::steady_clock::now();
    while (running_.load(std::memory_order_relaxed)) {
        if (working_.state != ConnectionState::connected) {
            if (!probe_and_connect()) {
                std::unique_lock<std::mutex> lock(ui_mutex_);
                ui_cv_.wait_for(lock, std::chrono::milliseconds(kProbeIntervalMs),
                                [&] { return !running_.load(std::memory_order_relaxed); });
            } else {
                next_poll = std::chrono::steady_clock::now();
            }
            continue;
        }

        woken_.store(false, std::memory_order_release);
        drain_automation();

        UiCommand cmd{};
        bool have_cmd = false;
        {
            std::lock_guard<std::mutex> lock(ui_mutex_);
            if (!ui_queue_.empty()) {
                cmd = std::move(ui_queue_.front());
                ui_queue_.pop_front();
                have_cmd = true;
            }
        }
        if (have_cmd) execute_ui_command(cmd);
        if (working_.state != ConnectionState::connected) continue;

        const bool viewed = viewers_.load(std::memory_order_relaxed) > 0;
        const auto now = std::chrono::steady_clock::now();
        if (viewed && refresh_cursor_ < refresh_.size()) {
            if (!refresh_step()) count_failure();
        } else if (now >= next_poll) {
            next_poll = now + std::chrono::milliseconds(viewed ? kViewPollIntervalMs : kIdlePollIntervalMs);
            if (!apply_live(false)) {
                count_failure();
                continue;
            }
            consecutive_failures_ = 0;
            capture_programs();
            if (viewed) build_refresh_list();
        } else if (!have_cmd) {
            std::unique_lock<std::mutex> lock(ui_mutex_);
            ui_cv_.wait_until(lock, next_poll, [&] {
                return !ui_queue_.empty() || !ui_automation_.empty() || woken_.load(std::memory_order_acquire) ||
                       !running_.load(std::memory_order_relaxed);
            });
        }
    }
}

} // namespace slate_editor
