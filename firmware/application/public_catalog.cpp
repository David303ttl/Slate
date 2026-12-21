/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "public_catalog.h"
#include "byte_order.h"
#include "elapsed_time.h"
#include "preset_lifecycle.h"
#include "public_library.h"
#include "storage_arbiter.h"
#include "wave_bank_work.h"
#include <cstring>

namespace slate {
using namespace public_sysex;
namespace {
struct SlotEntryLayout {
    uint8_t bytes;
    uint8_t slot_offset;
    uint8_t flags_offset;
    uint8_t name_offset;
    uint8_t name_bytes;
};

constexpr SlotEntryLayout program_entry_layout{
    catalog_program_entry_bytes,
    catalog_program_entry_slot_offset,
    catalog_program_entry_flags_engine_offset,
    catalog_program_entry_name_offset,
    preset::program_name_bytes
};
constexpr SlotEntryLayout pattern_entry_layout{
    catalog_pattern_entry_bytes,
    catalog_pattern_entry_slot_offset,
    catalog_pattern_entry_flags_offset,
    catalog_pattern_entry_name_offset,
    acid_pattern_name_capacity
};
}

void CatalogScan::cancel(Fat32& storage, WaveBankWork& bank_work, PresetStorageWorkspace& storage_job) {
    if (handle_.identity) storage.close(handle_);
    if (active() && assets_) bank_work.pages().cancel(storage);
    if (active()) storage_job.cancel_unwritten(StorageWorkspaceOwner::catalog, storage);
    storage_job.release(StorageWorkspaceOwner::catalog);
    *this = {};
}

void CatalogScan::renew_source(const slate_midi_capture_epoch (&before)[SLATE_MIDI_PORT_COUNT],
                             const MidiInputBoundary& boundary) {
    const auto port = static_cast<uint8_t>(source_.port);
    if (port < SLATE_MIDI_PORT_COUNT && source_.generation == before[port].generation)
        source_.generation = boundary.generations[port];
}

void CatalogScan::finish_scan(PresetStorageWorkspace& storage_job) {
    reply_[catalog_header_returned_count_offset] = returned_;
    reply_[catalog_header_media_error_offset] = media_error_;
    phase_ = Phase::ready;
    storage_job.release(StorageWorkspaceOwner::catalog);
}

void CatalogScan::abort_scan(FatStatus status, PresetStorageWorkspace& storage_job) {
    media_error_ = static_cast<uint8_t>(status);
    finish_scan(storage_job);
}

bool CatalogScan::page_done(uint16_t exclusive_limit) const {
    return cursor_ >= max_entries_ || static_cast<uint16_t>(start_) + cursor_ >= exclusive_limit;
}

void CatalogScan::write_slot_entry(uint8_t slot, FatStatus status, const preset::Candidate& candidate,
                                   bool has_bytes) {
    const bool program = kind_ == preset::Kind::program;
    const auto& layout = program ? program_entry_layout : pattern_entry_layout;
    auto* entry = reply_ + reply_size_;
    std::memset(entry, 0, layout.bytes);
    entry[layout.slot_offset] = slot;
    if (status == FatStatus::loaded) {
        entry[layout.flags_offset] = static_cast<uint8_t>(
            catalog_slot_occupied_mask |
            (program ? (static_cast<uint8_t>(candidate.sounds[0].engine) & catalog_program_engine_mask) : 0u));
        if (program) entry[catalog_program_entry_category_offset] = candidate.name.category;
        std::memcpy(entry + layout.name_offset, program ? candidate.name.text : candidate.pattern_name.text,
                    layout.name_bytes);
    } else if ((status == FatStatus::damaged || status == FatStatus::version) && has_bytes) {
        entry[layout.flags_offset] = static_cast<uint8_t>(catalog_slot_occupied_mask);
    }
    reply_size_ = static_cast<uint16_t>(reply_size_ + layout.bytes);
}

void CatalogScan::handle_asset_list(const Request& request, Reply& reply, uint32_t now,
                                    Fat32& storage, WaveBankWork& bank_work, const StorageActivity& activity) {
    const auto respond = [&reply](Status status) { reply.status = status; };
    if (request.message.sequence) return respond(Status::sequence);
    if (request.message.target != Target::device) return respond(Status::unsupported);
    const auto count = request.body[asset_list_request_max_count_offset];
    if (request.size != asset_list_request_bytes || count == 0 || count > asset_list_max_count)
        return respond(Status::invalid);
    const auto id = request.message.transaction;
    if (assets_ && source_ == request.source && id_ == id) {
        if (active()) {
            progress_ = now;
            return respond(Status::busy);
        }
        reply.size = reply_size_;
        std::memcpy(reply.body, reply_, reply.size);
        respond(reply_size_ != 0 ? Status::ok : Status::rejected);
        *this = {};
        return;
    }
    const uint32_t expected = le32(request.body + asset_list_request_expected_media_epoch_offset);
    const auto available = storage.availability(storage.epoch());
    if ((available != FatStatus::ready && available != FatStatus::busy) ||
        (expected != 0 && expected != storage.epoch())) return respond(Status::rejected);
    if (!StorageArbiter::admits(StorageClass::asset_list, activity)) return respond(Status::busy);
    bank_work.cancel_browse(storage);
    *this = {};
    source_ = request.source;
    id_ = id;
    started_ = progress_ = now;
    epoch_ = storage.epoch();
    start_ = request.body[asset_list_request_start_index_offset];
    max_entries_ = count;
    assets_ = true;
    phase_ = Phase::scanning;
    respond(Status::busy);
}

void CatalogScan::service_asset_list(uint32_t now, Fat32& storage, WaveBankWork& bank_work) {
    static_assert(asset_list_reply_bytes + asset_list_max_count * asset_entry_bytes <= sizeof(reply_));
    static_assert(wavetable_format::header_name_bytes == asset_entry_bytes - asset_entry_name_offset);
    if (probe_step_ == 0) {
        if (bank_work.pages().begin(storage, epoch_, start_, max_entries_, now) == FatStatus::busy)
            return;
        probe_step_ = 1;
    }
    bank_work.pages().step(storage, now);
    if (bank_work.pages().status() == FatStatus::pending) return;
    phase_ = Phase::ready;
    const auto* page = bank_work.pages().page(storage);
    if (page == nullptr) return;
    store_le32(reply_ + asset_list_reply_media_epoch_offset, page->epoch);
    reply_[asset_list_reply_start_index_offset] = page->first;
    reply_[asset_list_reply_scanned_count_offset] = page->scanned;
    reply_[asset_list_reply_returned_count_offset] = page->count;
    for (uint8_t i = 0; i < page->count; ++i) {
        const auto& entry = page->entries[i];
        auto* wire = reply_ + asset_list_reply_entries_offset + i * asset_entry_bytes;
        wire[asset_entry_bank_number_offset] = entry.number;
        wire[asset_entry_kind_offset] = entry.kind;
        wire[asset_entry_frame_count_offset] = entry.frames;
        std::memcpy(wire + asset_entry_name_offset, entry.name, wavetable_format::header_name_bytes);
    }
    reply_size_ = static_cast<uint16_t>(asset_list_reply_bytes + page->count * asset_entry_bytes);
}

void CatalogScan::handle_catalog_list(const Request& request, Reply& reply, uint32_t now,
                                      Fat32& storage, WaveBankWork& bank_work, PresetStorageWorkspace& storage_job,
                                      uint8_t active_project, const StorageActivity& activity) {
    if (request.message.sequence) { reply.status = Status::sequence; return; }
    if (request.message.target != Target::device) { reply.status = Status::unsupported; return; }
    // A bank-occupancy request names the kind alone; a page request also names the bank, first slot and count.
    const bool banks_scan = request.size == catalog_banks_request_bytes;
    if (!banks_scan && request.size != catalog_list_request_bytes) { reply.status = Status::invalid; return; }
    const auto kind_wire = request.body[banks_scan ? catalog_banks_request_kind_offset : catalog_list_request_kind_offset];
    const auto bank = banks_scan ? uint8_t{0} : request.body[catalog_list_request_bank_offset];
    const auto start = banks_scan ? uint8_t{1} : request.body[catalog_list_request_start_slot_offset];
    const auto max_entries = banks_scan ? uint8_t{1} : request.body[catalog_list_request_max_entries_offset];
    const auto expected_project = request.body[banks_scan ? catalog_banks_request_expected_project_offset :
                                                            catalog_list_request_expected_project_offset];
    const auto expected_epoch = load_le(request.body + (banks_scan ? catalog_banks_request_expected_media_epoch_offset :
                                                                    catalog_list_request_expected_media_epoch_offset), sizeof(uint32_t));
    const bool is_project = kind_wire == library_project_kind;
    const auto kind = static_cast<preset::Kind>(kind_wire);
    const bool banked = preset::banked_kind(kind);
    if (!is_project && !banked) { reply.status = Status::invalid; return; }
    const uint8_t page_max = is_project ? catalog_list_project_max_entries :
                             kind == preset::Kind::program ? catalog_list_program_max_entries :
                             catalog_list_pattern_max_entries;
    const bool valid_start = is_project ? start < preset::project_count : (start >= 1u && start <= preset::slot_max);
    if (!valid_start || max_entries == 0 || max_entries > page_max || expected_project >= preset::project_count ||
        bank >= (banked ? preset::bank_count : 1) || (banks_scan && !banked)) {
        reply.status = Status::invalid;
        return;
    }
    const uint8_t total_slots = banks_scan ? preset::bank_count : is_project ? preset::project_count : preset::slot_max;
    if (expected_epoch != storage.epoch() || (!is_project && expected_project != active_project)) {
        reply.status = Status::rejected;
        return;
    }
    const auto id = request.message.transaction;
    if (!assets_ && phase_ == Phase::ready && source_ == request.source && id_ == id) {
        reply.size = reply_size_;
        std::memcpy(reply.body, reply_, reply.size);
        *this = {};
        return;
    }
    if (active() && source_ == request.source && id_ == id) {
        progress_ = now;
        reply.status = Status::busy;
        return;
    }
    if (activity.bank_edit) { reply.status = Status::busy; return; }
    bank_work.cancel_browse(storage);
    const auto available = storage.availability(storage.epoch());
    if (available != FatStatus::ready) {
        if (available == FatStatus::busy) { reply.status = Status::busy; return; }
        std::memset(reply.body, 0, catalog_header_bytes);
        reply.body[catalog_header_kind_offset] = kind_wire;
        reply.body[catalog_header_active_project_offset] = active_project;
        reply.body[catalog_header_bank_offset] = bank;
        reply.put_le(catalog_header_media_epoch_offset, storage.epoch(), sizeof(uint32_t));
        reply.body[catalog_header_total_slots_offset] = total_slots;
        reply.body[catalog_header_returned_count_offset] = 0;
        reply.body[catalog_header_media_error_offset] = static_cast<uint8_t>(available);
        reply.size = catalog_header_bytes;
        return;
    }
    if (!StorageArbiter::admits(StorageClass::catalog_scan, activity) ||
        (!banks_scan && !is_project && !storage_job.acquire(StorageWorkspaceOwner::catalog))) {
        reply.status = Status::busy;
        return;
    }
    *this = {};
    source_ = request.source;
    id_ = id;
    started_ = progress_ = now;
    epoch_ = storage.epoch();
    kind_ = kind;
    start_ = start;
    max_entries_ = max_entries;
    project_ = active_project;
    bank_ = bank;
    banks_scan_ = banks_scan;
    phase_ = Phase::scanning;
    reply_[catalog_header_kind_offset] = kind_wire;
    reply_[catalog_header_active_project_offset] = active_project;
    reply_[catalog_header_bank_offset] = bank;
    store_le32(reply_ + catalog_header_media_epoch_offset, epoch_);
    reply_[catalog_header_total_slots_offset] = total_slots;
    reply_size_ = catalog_header_bytes;
    reply.status = Status::busy;
}

void CatalogScan::service(uint32_t now, bool source_allowed, Fat32& storage, WaveBankWork& bank_work,
                          PresetStorageWorkspace& storage_job, PresetLifecycle& presets) {
    if (!active()) return;
    if (elapsed(now, progress_, idle_timeout_us) || elapsed(now, started_, absolute_timeout_us) ||
        !source_allowed || epoch_ != storage.epoch()) {
        cancel(storage, bank_work, storage_job);
        return;
    }
    if (assets_) return service_asset_list(now, storage, bank_work);
    if (banks_scan_) {
        if (!handle_.identity) {
            const auto admitted = storage.scan_banks(epoch_, kind_, project_, now, handle_,
                                                     reply_ + catalog_banks_reply_bitmap_offset);
            if (admitted != FatStatus::busy && admitted != FatStatus::pending)
                abort_scan(admitted, storage_job);
            return;
        }
        const auto status = storage.status();
        if (status == FatStatus::pending) return;
        FatPage page{};
        const bool found = status == FatStatus::page && storage.page(handle_, page);
        storage.close(handle_);
        handle_ = {};
        if (!found) media_error_ = static_cast<uint8_t>(status);
        else returned_ = static_cast<uint8_t>(page.occupied);
        reply_size_ = catalog_banks_reply_bytes;
        finish_scan(storage_job);
        return;
    }
    if (kind_ == preset::Kind::project) {
        if (page_done(preset::project_count)) return finish_scan(storage_job);
        const uint8_t project = static_cast<uint8_t>(start_ + cursor_);
        if (!handle_.identity) {
            const auto admitted = storage.open(epoch_, preset::Kind::project, preset::project_record_slot, now,
                                               handle_, project);
            if (admitted != FatStatus::busy && admitted != FatStatus::pending) abort_scan(admitted, storage_job);
            return;
        }
        const auto status = storage.status();
        if (status == FatStatus::pending) return;
        storage.close(handle_);
        handle_ = {};
        if (status != FatStatus::bytes && status != FatStatus::missing) return abort_scan(status, storage_job);
        auto* entry = reply_ + reply_size_;
        entry[catalog_project_entry_project_offset] = project;
        entry[catalog_project_entry_flags_offset] = status == FatStatus::bytes ? catalog_project_project_mask : 0;
        entry[catalog_project_entry_reserved_offset] = 0;
        entry[catalog_project_entry_reserved_offset + 1] = 0;
        reply_size_ = static_cast<uint16_t>(reply_size_ + catalog_project_entry_bytes);
        ++returned_;
        ++cursor_;
        if (page_done(preset::project_count)) finish_scan(storage_job);
        return;
    }

    constexpr uint16_t slot_exclusive_limit = preset::slot_max + 1u;
    if (probe_step_ == 0) {
        if (page_done(slot_exclusive_limit)) return finish_scan(storage_job);
        const uint8_t slot = static_cast<uint8_t>(start_ + cursor_);
        if (!presets.initialize_candidate(kind_)) return abort_scan(FatStatus::recall_fault, storage_job);
        const auto res = presets.recall_candidate(storage_job, StorageWorkspaceOwner::catalog, storage,
                                                  epoch_, kind_, slot, now, project_, bank_);
        if (res == FatStatus::busy) return;
        if (res != FatStatus::pending) return abort_scan(res, storage_job);
        probe_step_ = 1;
        return;
    }
    if (storage_job.active()) return;
    const auto status = storage_job.status();
    if (status != FatStatus::loaded && status != FatStatus::missing &&
        status != FatStatus::damaged && status != FatStatus::version)
        return abort_scan(status, storage_job);
    const uint8_t slot = static_cast<uint8_t>(start_ + cursor_);
    write_slot_entry(slot, status, presets.candidate(), storage_job.bytes() != 0);
    ++returned_;
    ++cursor_;
    probe_step_ = 0;
    if (page_done(slot_exclusive_limit)) finish_scan(storage_job);
}
}
