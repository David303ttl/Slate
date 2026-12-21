/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_STORAGE_ARBITER_H
#define SLATE_STORAGE_ARBITER_H
#include <cstdint>

namespace slate {
enum class StorageClass : uint8_t {
    preset_job,
    preset_save,
    preset_recall,
    pattern_job,
    midi_recall,
    object_transfer,
    catalog_scan,
    asset_list,
    bank_edit,
    bank_edit_load,
    bank_browse,
    library_action,
    library_project_action,
    pattern_launch,
    public_import_commit,
    confirm_prompt,
    device_maintenance
};

struct StorageActivity {
    bool object;
    bool catalog;
    bool preset;
    bool preset_outside_startup;
    bool storage_job;
    bool bank_edit;
    bool audition;
    bool panel_confirm;
    bool public_confirm;
    bool library;
    bool fixture;
    uint8_t audition_mask{};
};

class StorageArbiter {
public:
    static bool admits(StorageClass operation, const StorageActivity& activity, uint8_t target_mask = 0);
};
}
#endif
