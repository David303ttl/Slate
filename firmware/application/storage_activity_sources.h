/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_STORAGE_ACTIVITY_SOURCES_H
#define SLATE_STORAGE_ACTIVITY_SOURCES_H

#include "preset_lifecycle.h"
#include "public_catalog.h"
#include "public_object_transfer.h"

namespace slate {
struct StorageActivitySources {
    const PresetLifecycle& presets;
    const PresetOperation& operation;
    const PublicObjectTransfer& object;
    const CatalogScan& catalog;
    const PresetStorageWorkspace& workspace;
    const WaveBankWork& banks;
    bool panel_confirming;
    bool fixture_active;

    StorageActivity current() const {
        return presets.storage_activity(operation, object.active(), catalog.active(), workspace.active(),
                                        banks.edit_active(), panel_confirming, fixture_active);
    }
};
}
#endif
