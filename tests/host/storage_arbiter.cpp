/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "host_test.h"
#include "storage_arbiter.h"
#include <cassert>

namespace {
using slate::StorageActivity;
using slate::StorageArbiter;
using slate::StorageClass;

bool reference_admits(StorageClass operation, const StorageActivity& a, uint8_t target_mask) {
    const bool audition_target = a.audition && (a.audition_mask & target_mask) != 0u;
    switch (operation) {
    case StorageClass::preset_job:
        return !(a.object || a.catalog || a.preset || a.storage_job || a.bank_edit || a.fixture);
    case StorageClass::preset_save:
        return !(a.object || a.catalog || a.preset || a.storage_job || a.bank_edit || a.fixture || audition_target);
    case StorageClass::preset_recall:
        return !(a.preset_outside_startup || audition_target);
    case StorageClass::pattern_job:
        return !(a.object || a.catalog || a.preset || a.storage_job || a.fixture || audition_target);
    case StorageClass::midi_recall:
        return !(a.object || a.catalog || a.preset || a.storage_job || a.fixture || audition_target);
    case StorageClass::object_transfer:
        return !(a.object || a.catalog || a.preset || a.storage_job || a.audition ||
                 a.panel_confirm || a.public_confirm || a.fixture);
    case StorageClass::catalog_scan:
        return !(a.object || a.catalog || a.preset || a.storage_job || a.bank_edit || a.fixture);
    case StorageClass::asset_list:
        return !(a.object || a.catalog || a.preset || a.storage_job || a.bank_edit);
    case StorageClass::bank_edit:
        return !(a.preset || a.bank_edit);
    case StorageClass::bank_edit_load:
        return !(a.preset || a.bank_edit || a.storage_job);
    case StorageClass::bank_browse:
        return !(a.object || a.catalog || a.preset || a.storage_job || a.bank_edit || a.fixture);
    case StorageClass::library_action:
        return !(a.panel_confirm || a.public_confirm || a.library || a.catalog || a.object ||
                 a.preset_outside_startup || a.storage_job || audition_target);
    case StorageClass::library_project_action:
        return !(a.panel_confirm || a.public_confirm || a.library || a.catalog || a.object ||
                 a.preset_outside_startup || a.storage_job || a.audition || a.bank_edit);
    case StorageClass::pattern_launch:
        return !a.preset_outside_startup;
    case StorageClass::public_import_commit:
        return !(a.panel_confirm || a.public_confirm || a.bank_edit);
    case StorageClass::confirm_prompt:
        return !(a.panel_confirm || a.public_confirm);
    case StorageClass::device_maintenance:
        return !(a.panel_confirm || a.public_confirm || a.storage_job);
    }
    return false;
}
}

SLATE_TEST(admission_matches_reference_for_every_activity) {
    constexpr StorageClass classes[] = {
        StorageClass::preset_job,
        StorageClass::preset_save,
        StorageClass::preset_recall,
        StorageClass::pattern_job,
        StorageClass::midi_recall,
        StorageClass::object_transfer,
        StorageClass::catalog_scan,
        StorageClass::asset_list,
        StorageClass::bank_edit,
        StorageClass::bank_edit_load,
        StorageClass::bank_browse,
        StorageClass::library_action,
        StorageClass::library_project_action,
        StorageClass::pattern_launch,
        StorageClass::public_import_commit,
        StorageClass::confirm_prompt,
        StorageClass::device_maintenance,
    };
    constexpr uint8_t audition_masks[] = {0u, 1u, 2u};
    constexpr uint8_t target_masks[] = {0u, 1u, 2u, 3u};
    constexpr uint32_t combinations = 1u << 11u;
    for (uint32_t mask = 0; mask < combinations; ++mask) {
        for (const uint8_t audition_mask : audition_masks) {
            const StorageActivity activity{
                (mask & (1u << 0u)) != 0u,
                (mask & (1u << 1u)) != 0u,
                (mask & (1u << 2u)) != 0u,
                (mask & (1u << 3u)) != 0u,
                (mask & (1u << 4u)) != 0u,
                (mask & (1u << 5u)) != 0u,
                (mask & (1u << 6u)) != 0u,
                (mask & (1u << 7u)) != 0u,
                (mask & (1u << 8u)) != 0u,
                (mask & (1u << 9u)) != 0u,
                (mask & (1u << 10u)) != 0u,
                audition_mask,
            };
            for (const uint8_t target_mask : target_masks) {
                for (const auto operation : classes)
                    assert(StorageArbiter::admits(operation, activity, target_mask) ==
                           reference_admits(operation, activity, target_mask));
            }
        }
    }
}

SLATE_TEST(unknown_class_is_refused) {
    assert(!StorageArbiter::admits(static_cast<StorageClass>(255u), {}));
}
