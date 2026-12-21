/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_PUBLIC_CATALOG_H
#define SLATE_PUBLIC_CATALOG_H

#include "midi_service.h"
#include "preset_storage_workspace.h"
#include "public_midi.h"
#include "storage_arbiter.h"

namespace slate {
class PresetLifecycle;
class WaveBankWork;

class CatalogScan {
public:
    enum class Phase : uint8_t { idle, scanning, ready };

    bool active() const { return phase_ == Phase::scanning; }
    bool busy() const { return phase_ != Phase::idle; }
    public_sysex::Source source() const { return source_; }
    bool active_for(public_sysex::Source source) const { return active() && source_ == source; }
    bool matches_source(public_sysex::Source source) const { return busy() && source_ == source; }
    bool matches_port(slate_midi_port port) const { return busy() && source_.port == port; }

    void cancel(Fat32& storage, WaveBankWork& bank_work, PresetStorageWorkspace& storage_job);
    void renew_source(const slate_midi_capture_epoch (&before)[SLATE_MIDI_PORT_COUNT],
                      const MidiInputBoundary& boundary);

    void handle_asset_list(const public_sysex::Request& request, public_sysex::Reply& reply, uint32_t now,
                           Fat32& storage, WaveBankWork& bank_work, const StorageActivity& activity);
    void handle_catalog_list(const public_sysex::Request& request, public_sysex::Reply& reply, uint32_t now,
                             Fat32& storage, WaveBankWork& bank_work, PresetStorageWorkspace& storage_job,
                             uint8_t active_project, const StorageActivity& activity);
    void service(uint32_t now, bool source_allowed, Fat32& storage, WaveBankWork& bank_work,
                 PresetStorageWorkspace& storage_job, PresetLifecycle& presets);

private:
    void service_asset_list(uint32_t now, Fat32& storage, WaveBankWork& bank_work);
    void finish_scan(PresetStorageWorkspace& storage_job);
    void abort_scan(FatStatus status, PresetStorageWorkspace& storage_job);
    bool page_done(uint16_t exclusive_limit) const;
    void write_slot_entry(uint8_t slot, FatStatus status, const preset::Candidate& candidate, bool has_bytes);

    public_sysex::Source source_{};
    uint32_t started_{}, progress_{}, epoch_{};
    FatHandle handle_{};
    uint16_t id_{}, reply_size_{};
    preset::Kind kind_{};
    uint8_t start_{}, max_entries_{}, cursor_{}, probe_step_{}, returned_{}, project_{}, bank_{}, media_error_{};
    bool banks_scan_{}, assets_{};
    Phase phase_{};
    uint8_t reply_[public_sysex::catalog_list_max_reply_bytes]{};
};
}
#endif
