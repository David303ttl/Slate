/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "storage_fixture.h"
#if defined(SLATE_TIMING)
#include "fnv_digest.h"
#include "timing.h"
#include "usb_host_port.h"
#include <climits>

namespace slate {
namespace {
constexpr unsigned diagnostic_bank_shift = CHAR_BIT + CHAR_BIT;
}

void StorageFixture::service(const Media& media, uint32_t now_us) {
    service_reads(media.msc, now_us);
    service_file(media, now_us);
}

void StorageFixture::service_reads(UsbMsc& msc, uint32_t now_us) {
    auto& reads = reads_;
    if (reads.remaining == 0) return;
    const auto result = msc.take(reads.request);
    if (result.status == SectorStatus::pending) return;
    reads.result = result.status;
    reads.elapsed_us = result.elapsed_us;
    if (result.elapsed_us > reads.maximum_us) reads.maximum_us = result.elapsed_us;
    if (result.status != SectorStatus::ok) {
        reads.remaining = 0;
        return;
    }
    reads.digest = digest_bytes(fnv_offset, result.bytes, msc_sector_bytes);
    ++reads.completed;
    if (--reads.remaining != 0) {
        reads.result = msc.read(reads.request.epoch, reads.lba, now_us, reads.request);
        if (reads.result != SectorStatus::pending) reads.remaining = 0;
    }
}

void StorageFixture::service_file(const Media& media, uint32_t now_us) {
    auto& file = file_;
    auto& workspace = media.workspace;
    if (file.active && file.preset) {
        if (file.live) {
            if (media.presets.active()) {
                if (workspace.active()) file.handle = workspace.handle();
                return;
            }
            file.result = media.presets.result();
        } else {
            if (workspace.active()) return;
            file.result = workspace.status();
        }
        file.active = false;
        file.interrupted = file.result == FatStatus::stale;
        file.elapsed_us = now_us - file.started_us;
        if (file.handle.identity) {
            file.bytes = workspace.bytes();
            file.digest = workspace.checksum();
        }
        workspace.release(StorageWorkspaceOwner::fixture);
        return;
    }
    auto& storage = media.storage;
    if (file.handle.epoch && file.handle.epoch != storage.epoch()) {
        const bool interrupted = file.active;
        file = {};
        file.interrupted = interrupted;
        file.result = FatStatus::stale;
        return;
    }
    if (!file.active) return;
    const auto state = storage.status();
    if (state == FatStatus::pending) return;
    if (state == FatStatus::bytes) {
        uint8_t bytes[SLATE_HOST_PACKET_BYTES];
        const auto count = storage.read(file.handle, bytes, sizeof(bytes));
        file.digest = digest_bytes(file.digest, bytes, count);
        file.bytes += count;
        return;
    }
    file.result = state;
    file.elapsed_us = now_us - file.started_us;
    file.active = false;
    if (state == FatStatus::page) storage.page(file.handle, file.page);
    if (state == FatStatus::end) storage.close(file.handle);
}

void StorageFixture::start_file(FatStatus admission, const Media& media, uint32_t now_us) {
    file_.admission = admission;
    file_.result = admission;
    file_.active = admission == FatStatus::pending;
    service_file(media, now_us);
}

StorageFixture::LiveRequest StorageFixture::admit(DiagnosticOperation operation, DiagnosticMscRequest args,
                                                  const Media& media, uint32_t now_us) {
    const auto status = media.msc.status();
    auto& file = file_;
    auto& presets = media.presets;
    if (operation >= DiagnosticOperation::fat_browse) {
        const bool live_load = operation == DiagnosticOperation::preset_load_a ||
            operation == DiagnosticOperation::preset_load_b;
        if (file.active || reads_.remaining || (presets.active() && !(presets.startup_active() && live_load))) {
            file.admission = FatStatus::busy;
            return {};
        }
        file = {};
        file.digest = fnv_offset;
        file.started_us = now_us;
        const auto kind = static_cast<preset::Kind>(args.lba & UINT8_MAX);
        // A Program or Pattern request names the project folder in bits 8..15 (zero selects the active project,
        // otherwise the one-based number) and a bank in bits 16..23; live operations address the active
        // project. A Project request names its one-based project number in the count.
        const uint32_t requested_project = (args.lba >> CHAR_BIT) & UINT8_MAX;
        const auto bank = static_cast<uint8_t>(args.lba >> diagnostic_bank_shift);
        const bool project_kind = kind == preset::Kind::project;
        const auto project = static_cast<uint8_t>(project_kind ? args.count - 1 :
            requested_project ? requested_project - 1 : presets.active_project());
        const auto slot = static_cast<uint16_t>(args.count);
        const auto record_slot = project_kind ? preset::project_record_slot : slot;
        file.project = kind == preset::Kind::config ? 0 : project;
        file.bank = bank;
        if (requested_project > preset::project_count || args.count > preset::slot_max ||
            (project_kind && (args.count == 0 || args.count > preset::project_count))) {
            start_file(FatStatus::range, media, now_us);
            return {};
        }
        if (operation >= DiagnosticOperation::preset_load_a) {
            file.preset = file.live = true;
            const uint8_t timbre = operation == DiagnosticOperation::preset_load_b ||
                operation == DiagnosticOperation::preset_capture_b ? 1 : 0;
            return {true, operation >= DiagnosticOperation::preset_capture_a, kind, timbre,
                    {bank, static_cast<uint8_t>(slot)}};
        }
        FatStatus admission{};
        if (operation >= DiagnosticOperation::preset_recall) {
            file.preset = true;
            if (operation == DiagnosticOperation::preset_recall)
                admission = presets.recall_candidate(media.workspace, StorageWorkspaceOwner::fixture, media.storage,
                                                     status.epoch, kind, record_slot, now_us, file.project, file.bank);
            else {
                const auto engine = operation == DiagnosticOperation::preset_save ? EngineId::subtractive : EngineId::acid;
                admission = presets.initialize_candidate(kind, engine) ?
                    media.workspace.save(StorageWorkspaceOwner::fixture, media.storage, status.epoch, kind, record_slot,
                                         now_us, presets.candidate(), file.project, file.bank) : FatStatus::range;
            }
            if (admission == FatStatus::pending) file.handle = media.workspace.handle();
        } else if (operation == DiagnosticOperation::fat_browse)
            admission = media.storage.browse(status.epoch, kind, record_slot, now_us, file.handle, file.project, file.bank);
        else admission = media.storage.open(status.epoch, kind, record_slot, now_us, file.handle, file.project, file.bank);
        start_file(admission, media, now_us);
        return {};
    }
    if (operation == DiagnosticOperation::msc_read) {
        auto& reads = reads_;
        if (reads.remaining != 0 || file.active || presets.active() || media.storage.status() == FatStatus::pending)
            reads.admission = SectorStatus::busy;
        else {
            reads = {};
            reads.lba = args.lba;
            reads.admission = args.count == 0 || args.count > diagnostic_format::msc_max_reads
                ? SectorStatus::range : media.msc.read(status.epoch, args.lba, now_us, reads.request);
            reads.result = reads.admission;
            if (reads.admission == SectorStatus::pending) reads.remaining = args.count;
        }
    }
    return {};
}

void StorageFixture::live_admitted(FatStatus admission, const Media& media, uint32_t now_us) {
    if (media.workspace.active()) file_.handle = media.workspace.handle();
    start_file(admission, media, now_us);
}

void StorageFixture::report(DiagnosticMidi& diagnostic, const Media& media, uint8_t dirty_mask) const {
    const auto status = media.msc.status();
    const auto& reads = reads_;
    const auto& file = file_;
    const auto irq = timing_host_irq_snapshot();
    using Field = DiagnosticMscField;
    const auto word = [&](Field field, uint32_t value) { set_diagnostic_msc_reply(diagnostic, field, value); };
    word(Field::tag, diagnostic_format::msc_tag);
    word(Field::state, static_cast<uint32_t>(status.state));
    word(Field::attached, status.attached);
    word(Field::epoch, status.epoch);
    word(Field::last_lba, status.last_lba);
    word(Field::enumeration_us, status.enumeration_us);
    word(Field::vendor, status.vendor);
    word(Field::product, status.product);
    word(Field::admission, static_cast<uint32_t>(reads.admission));
    word(Field::request, reads.request.identity);
    word(Field::lba, reads.lba);
    word(Field::remaining, reads.remaining);
    word(Field::completed, reads.completed);
    word(Field::result, static_cast<uint32_t>(reads.result));
    word(Field::digest, reads.digest);
    word(Field::read_us, reads.elapsed_us);
    word(Field::maximum_read_us, reads.maximum_us);
    word(Field::host_irq_samples, irq.samples);
    word(Field::host_irq_current_cycles, irq.current);
    word(Field::host_irq_maximum_cycles, irq.maximum);
    slate_host_debug debug{};
    slate_host_debug_snapshot(&debug);
    word(Field::controller, debug.controller);
    word(Field::fault_phase, debug.fault_phase);
    word(Field::port, debug.port);
    word(Field::reset, debug.reset);
    word(Field::irq, debug.irq);
    word(Field::core_config, debug.core_config);
    word(Field::phy_config, debug.phy_config);
    word(Field::clock_enable, debug.clock_enable);
    word(Field::pin_mode, debug.pin_mode);
    word(Field::pin_alternate, debug.pin_alternate);
    word(Field::pin_input, debug.pin_input);
    word(Field::channel_events, debug.channel_events);
    word(Field::channel_size, debug.channel_size);
    word(Field::fat_state, static_cast<uint32_t>(media.storage.status()));
    word(Field::fat_admission, static_cast<uint32_t>(file.admission));
    word(Field::fat_result, static_cast<uint32_t>(file.result));
    word(Field::fat_epoch, file.handle.epoch);
    word(Field::fat_request, file.handle.identity);
    word(Field::fat_occupied, file.page.occupied);
    word(Field::fat_bytes, file.bytes);
    word(Field::fat_digest, file.digest);
    word(Field::fat_elapsed_us, file.elapsed_us);
    word(Field::fat_interrupted, file.interrupted);
    word(Field::program_project, file.project);
    word(Field::preset_dirty_mask, dirty_mask);
    uint32_t startup_elapsed_us{};
    FatStatus startup_config{}, startup_result{};
    media.presets.startup_telemetry(startup_elapsed_us, startup_config, startup_result);
    word(Field::startup_config, static_cast<uint32_t>(startup_config));
    word(Field::startup_result, static_cast<uint32_t>(startup_result));
    word(Field::startup_elapsed_us, startup_elapsed_us);
}
}
#endif
