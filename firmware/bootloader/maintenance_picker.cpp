/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "maintenance_picker.h"
#include "elapsed_time.h"
#include "maintenance_install.h"
#include "platform_adapters.h"
#include "display.h"
#include "display_text.h"
#include "entry_timing.h"
#include "interrupts.h"
#include "maintenance.h"
#include "recovery.h"
#include "reset_contract.h"
#include <cstring>

namespace slate {
namespace {
using boot_platform::fail_platform;
constexpr uint32_t install_us = 120 * SLATE_MICROSECONDS_PER_SECOND;
constexpr uint32_t notice_us = SLATE_MICROSECONDS_PER_SECOND;
constexpr uint32_t panel_scan_us = SLATE_PANEL_SCAN_MS * SLATE_MICROSECONDS_PER_MILLISECOND;
constexpr uint32_t picker_title_row = 0, file_row = 1, select_row = 2, help_row = 3;
void show_picker(const char* title, const char* message, const char* help = maintenance_back,
                 const char* select = "");
struct Picker {
    UsbMsc& key;
    PanelInput& input;
    uint32_t panel_us, epoch, started_us, duration_us;
    bool cancellable, cancelled;

    MenuInput panel(uint32_t now) {
        if (!elapsed(now, panel_us, panel_scan_us)) return {};
        panel_us = now;
        slate_panel_state raw{};
        if (!slate_platform_panel_sample(&raw)) fail_platform();
        return scan_input(input, raw, now);
    }
    bool service(uint32_t now) {
        key.step(now);
        if (cancellable && panel(now).back) cancelled = true;
        const auto media = key.status();
        return !cancelled && !elapsed(now, started_us, duration_us) && media.state == MediaState::ready && media.epoch == epoch;
    }
    static bool current(void* context) {
        return static_cast<Picker*>(context)->service(slate_platform_time_us());
    }
    static bool sector(void* context, uint32_t lba, uint8_t* bytes) {
        auto& picker = *static_cast<Picker*>(context);
        uint32_t now = slate_platform_time_us();
        SectorRequest request{};
        if (!picker.service(now) || picker.key.read(picker.epoch, lba, now, request) != SectorStatus::pending) return false;
        for (;;) {
            now = slate_platform_time_us();
            if (!picker.service(now)) return false;
            const auto result = picker.key.take(request);
            if (result.status == SectorStatus::pending) continue;
            if (result.status != SectorStatus::ok) return false;
            std::memcpy(bytes, result.bytes, msc_sector_bytes);
            return true;
        }
    }
};

void show_picker(const char* title, const char* message, const char* help, const char* select) {
    char cells[SLATE_DISPLAY_COLUMNS * SLATE_DISPLAY_ROWS];
    for (char& cell : cells) cell = ' ';
    write_display_row(cells, picker_title_row, title);
    write_display_row(cells, file_row, message);
    write_display_row(cells, select_row, select);
    write_display_row(cells, help_row, help);
    if (!slate_platform_display_write(cells, sizeof(cells))) fail_platform();
}
void show_firmware_slot(uint8_t slot) {
    if (!slot) {
        show_picker(maintenance_firmware_title, maintenance_firmware_empty);
        return;
    }
    char name[MaintenanceFiles::name_bytes + 1];
    MaintenanceFiles::display_name(slot, name);
    show_picker(maintenance_firmware_title, name, maintenance_firmware_install, maintenance_firmware_select);
}

uint8_t select_slot(uint32_t occupied, uint8_t slot, int direction) {
    if (!occupied) return 0;
    do {
        if (direction > 0) slot = slot == MaintenanceFiles::slots ? 1 : slot + 1;
        else slot = slot <= 1 ? MaintenanceFiles::slots : slot - 1;
    } while (!(occupied & (uint32_t{1} << (slot - 1))));
    return slot;
}
[[noreturn]] void return_to_maintenance() {
    (void)slate_platform_request_reset(SLATE_RESET_MAINTENANCE);
    fail_platform();
}
[[noreturn]] void leave_firmware_picker(bool failed) {
    if (failed) {
        show_picker(maintenance_firmware_title, maintenance_firmware_error, "");
        const uint32_t start = slate_platform_time_us();
        while (slate_platform_time_us() - start < notice_us)
            if (!slate_platform_wait_us(panel_scan_us)) fail_platform();
    }
    return_to_maintenance();
}
}
void run_maintenance_picker(MaintenanceFiles& files, UsbMsc& key, PanelInput& input, const ImageReader& flash,
                            ImageWorkspace& image) {
    const uint32_t started_us = slate_platform_time_us();
    slate_host_port_init(started_us);
    slate_platform_interrupt_enable();
    Picker picker{key, input, started_us, 0, 0, 0, false, false};
    const MaintenanceMedia reader{&picker, Picker::sector, Picker::current};
    uint8_t selected = 0;
    show_picker(maintenance_firmware_title, maintenance_drive_wait);
    for (;;) {
        const uint32_t now = slate_platform_time_us();
        key.step(now);
        const auto event = picker.panel(now);
        if (event.back) return_to_maintenance();
        const auto media = key.status();
        if (media.state == MediaState::rejected) leave_firmware_picker(true);
        if (media.state != MediaState::ready) {
            if (picker.epoch) {
                picker.epoch = 0;
                selected = 0;
                show_picker(maintenance_firmware_title, maintenance_drive_wait);
            }
            continue;
        }
        if (media.epoch != picker.epoch) {
            picker.epoch = media.epoch;
            picker.started_us = now - media.enumeration_us;
            picker.duration_us = fat::mount_us;
            picker.cancellable = true;
            if (!files.mount(reader, media.last_lba)) leave_firmware_picker(!picker.cancelled);
            picker.started_us = slate_platform_time_us();
            picker.duration_us = fat::job_duration_us;
            if (!files.browse()) leave_firmware_picker(!picker.cancelled);
            picker.cancellable = false;
            selected = select_slot(files.occupied(), 0, 1);
            show_firmware_slot(selected);
            continue;
        }
        if (event.browse && selected) {
            selected = select_slot(files.occupied(), selected, event.browse);
            show_firmware_slot(selected);
        }
        if (event.confirm && selected) {
            picker.started_us = now;
            picker.duration_us = install_us;
            show_picker(maintenance_firmware_title, maintenance_firmware_busy, "");
            if (!files.open(selected) || !install_firmware(files, flash, image))
                leave_firmware_picker(true);
            slate_platform_reset();
        }
    }
}
}
