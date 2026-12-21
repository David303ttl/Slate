/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "storage_arbiter.h"

namespace slate {
namespace {
constexpr uint16_t bit_object = 1u << 0u;
constexpr uint16_t bit_catalog = 1u << 1u;
constexpr uint16_t bit_preset = 1u << 2u;
constexpr uint16_t bit_preset_outside_startup = 1u << 3u;
constexpr uint16_t bit_storage_job = 1u << 4u;
constexpr uint16_t bit_bank_edit = 1u << 5u;
constexpr uint16_t bit_audition = 1u << 6u;
constexpr uint16_t bit_panel_confirm = 1u << 7u;
constexpr uint16_t bit_public_confirm = 1u << 8u;
constexpr uint16_t bit_library = 1u << 9u;
constexpr uint16_t bit_fixture = 1u << 10u;

constexpr uint16_t activity_mask(const StorageActivity& activity) {
    return (activity.object ? bit_object : 0u) |
           (activity.catalog ? bit_catalog : 0u) |
           (activity.preset ? bit_preset : 0u) |
           (activity.preset_outside_startup ? bit_preset_outside_startup : 0u) |
           (activity.storage_job ? bit_storage_job : 0u) |
           (activity.bank_edit ? bit_bank_edit : 0u) |
           (activity.audition ? bit_audition : 0u) |
           (activity.panel_confirm ? bit_panel_confirm : 0u) |
           (activity.public_confirm ? bit_public_confirm : 0u) |
           (activity.library ? bit_library : 0u) |
           (activity.fixture ? bit_fixture : 0u);
}

struct Policy {
    uint16_t blockers;
    bool checks_audition_target;
};

constexpr Policy policy_for(StorageClass operation) {
    switch (operation) {
    case StorageClass::preset_job:
        return {bit_object | bit_catalog | bit_preset | bit_storage_job | bit_bank_edit | bit_fixture, false};
    case StorageClass::preset_save:
        return {bit_object | bit_catalog | bit_preset | bit_storage_job | bit_bank_edit | bit_fixture, true};
    case StorageClass::preset_recall:
        return {bit_preset_outside_startup, true};
    case StorageClass::pattern_job:
        return {bit_object | bit_catalog | bit_preset | bit_storage_job | bit_fixture, true};
    case StorageClass::midi_recall:
        return {bit_object | bit_catalog | bit_preset | bit_storage_job | bit_fixture, true};
    case StorageClass::object_transfer:
        return {bit_object | bit_catalog | bit_preset | bit_storage_job | bit_audition |
                bit_panel_confirm | bit_public_confirm | bit_fixture, false};
    case StorageClass::catalog_scan:
        return {bit_object | bit_catalog | bit_preset | bit_storage_job | bit_bank_edit | bit_fixture, false};
    case StorageClass::asset_list:
        return {bit_object | bit_catalog | bit_preset | bit_storage_job | bit_bank_edit, false};
    case StorageClass::bank_edit:
        return {bit_preset | bit_bank_edit, false};
    case StorageClass::bank_edit_load:
        return {bit_preset | bit_bank_edit | bit_storage_job, false};
    case StorageClass::bank_browse:
        return {bit_object | bit_catalog | bit_preset | bit_storage_job | bit_bank_edit | bit_fixture, false};
    case StorageClass::library_action:
        return {bit_object | bit_catalog | bit_preset_outside_startup | bit_storage_job |
                bit_panel_confirm | bit_public_confirm | bit_library, true};
    case StorageClass::library_project_action:
        return {bit_object | bit_catalog | bit_preset_outside_startup | bit_storage_job |
                bit_panel_confirm | bit_public_confirm | bit_library | bit_audition | bit_bank_edit, false};
    case StorageClass::pattern_launch:
        return {bit_preset_outside_startup, false};
    case StorageClass::public_import_commit:
        return {bit_panel_confirm | bit_public_confirm | bit_bank_edit, false};
    case StorageClass::confirm_prompt:
        return {bit_panel_confirm | bit_public_confirm, false};
    case StorageClass::device_maintenance:
        return {bit_storage_job | bit_panel_confirm | bit_public_confirm, false};
    }
    return {UINT16_MAX, false};
}
}

bool StorageArbiter::admits(StorageClass operation, const StorageActivity& activity, uint8_t target_mask) {
    const auto policy = policy_for(operation);
    if (policy.blockers == UINT16_MAX) return false;
    if ((activity_mask(activity) & policy.blockers) != 0u) return false;
    if (policy.checks_audition_target && activity.audition &&
        (activity.audition_mask & target_mask) != 0u)
        return false;
    return true;
}
}
