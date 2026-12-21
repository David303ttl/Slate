/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_PRESET_STORAGE_WORKSPACE_H
#define SLATE_PRESET_STORAGE_WORKSPACE_H

#include "preset_storage.h"

namespace slate {
enum class StorageWorkspaceOwner : uint8_t {
    none,
    lifecycle,
    catalog,
    object_transfer,
    fixture
};

class PresetStorageWorkspace {
public:
    StorageWorkspaceOwner owner() const { return owner_; }
    bool active() const { return job_.active(); }
    bool leased() const { return owner_ != StorageWorkspaceOwner::none; }
    bool busy() const { return leased() || job_.active(); }

    bool acquire(StorageWorkspaceOwner requester) {
        if (busy_for(requester)) return false;
        owner_ = requester;
        return true;
    }

    void release(StorageWorkspaceOwner requester) {
        if (owner_ == requester && !job_.active()) owner_ = StorageWorkspaceOwner::none;
    }

    preset::Codec* borrow_codec(StorageWorkspaceOwner requester) {
        return acquire(requester) && !job_.active() ? &job_.codec() : nullptr;
    }

    FatStatus recall(StorageWorkspaceOwner requester, Fat32& fs, uint32_t epoch, preset::Kind kind,
                     uint16_t slot, uint32_t now_us, preset::Candidate& destination,
                     uint8_t project = 0, uint8_t bank = 0) {
        return leased_job(requester, [&] { return job_.recall(fs, epoch, kind, slot, now_us, destination, project, bank); });
    }

    FatStatus check_slot(StorageWorkspaceOwner requester, Fat32& fs, uint32_t epoch, preset::Kind kind,
                         uint16_t slot, uint32_t now_us, uint8_t project, uint8_t bank) {
        return leased_job(requester, [&] { return job_.check_slot(fs, epoch, kind, slot, now_us, project, bank); });
    }

    FatStatus save(StorageWorkspaceOwner requester, Fat32& fs, uint32_t epoch, preset::Kind kind,
                   uint16_t slot, uint32_t now_us, const preset::Candidate& source,
                   uint8_t project = 0, uint8_t bank = 0) {
        return leased_job(requester, [&] { return job_.save(fs, epoch, kind, slot, now_us, source, project, bank); });
    }

    FatStatus delete_pattern(StorageWorkspaceOwner requester, Fat32& fs, uint32_t epoch, preset::Kind kind,
                             uint16_t slot, uint32_t now_us, uint8_t project, uint8_t bank) {
        return leased_job(requester, [&] { return job_.delete_pattern(fs, epoch, kind, slot, now_us, project, bank); });
    }

    void cancel_unwritten(StorageWorkspaceOwner requester, Fat32& fs) {
        if (owner_ != requester) return;
        job_.cancel_unwritten(fs);
        release(requester);
    }

    void step(Fat32& fs, uint32_t now_us) { job_.step(fs, now_us); }
    FatStatus status() const { return job_.status(); }
    FatHandle handle() const { return job_.handle(); }
    uint32_t checksum() const { return job_.checksum(); }
    uint16_t bytes() const { return job_.bytes(); }

private:
    bool busy_for(StorageWorkspaceOwner requester) const {
        return requester == StorageWorkspaceOwner::none ||
               (owner_ != StorageWorkspaceOwner::none && owner_ != requester) ||
               (job_.active() && owner_ != requester);
    }

    template<class Start>
    FatStatus leased_job(StorageWorkspaceOwner requester, Start start) {
        const bool already_owned = owner_ == requester;
        if (!acquire(requester)) return FatStatus::busy;
        const auto result = start();
        if (result != FatStatus::pending && !already_owned) release(requester);
        return result;
    }

    preset::StorageJob job_{};
    StorageWorkspaceOwner owner_{StorageWorkspaceOwner::none};
};
}
#endif
