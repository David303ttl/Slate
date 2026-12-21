/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_STORAGE_FIXTURE_H
#define SLATE_STORAGE_FIXTURE_H
#if defined(SLATE_TIMING)
#include "diagnostic_midi.h"
#include "fat32.h"
#include "preset_lifecycle.h"
#include "preset_storage_workspace.h"
#include "usb_msc.h"

namespace slate {
class StorageFixture {
public:
    struct Media {
        UsbMsc& msc;
        Fat32& storage;
        PresetStorageWorkspace& workspace;
        PresetLifecycle& presets;
    };
    struct LiveRequest {
        bool active;
        bool capture;
        preset::Kind kind;
        uint8_t timbre;
        preset::CatalogAddress address;
    };

    bool active() const { return file_.active || reads_.remaining != 0; }
    void service(const Media& media, uint32_t now_us);
    LiveRequest admit(DiagnosticOperation operation, DiagnosticMscRequest args, const Media& media, uint32_t now_us);
    void live_admitted(FatStatus admission, const Media& media, uint32_t now_us);
    void report(DiagnosticMidi& diagnostic, const Media& media, uint8_t dirty_mask) const;

private:
    struct FatJob {
        FatHandle handle{};
        FatStatus admission{}, result{};
        FatPage page{};
        uint32_t started_us{}, elapsed_us{}, digest{}, bytes{};
        uint8_t project{}, bank{};
        bool active{}, interrupted{}, preset{}, live{};
    } file_{};
    struct SectorReads {
        SectorRequest request{};
        SectorStatus admission{SectorStatus::absent};
        SectorStatus result{SectorStatus::absent};
        uint32_t lba{}, remaining{}, completed{}, digest{}, elapsed_us{}, maximum_us{};
    } reads_{};

    void service_reads(UsbMsc& msc, uint32_t now_us);
    void service_file(const Media& media, uint32_t now_us);
    void start_file(FatStatus admission, const Media& media, uint32_t now_us);
};
}
#endif
#endif
