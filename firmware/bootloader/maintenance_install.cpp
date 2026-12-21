/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "maintenance_install.h"
#include "application_flash.h"
#include "bytes_equal.h"
#include "memory_layout.h"
#include <algorithm>
#include <cstring>

namespace slate {
namespace {
bool erase_uncommitted(MaintenanceFiles& file, const ByteReader& flash, uint32_t first, uint32_t sectors,
                       uint32_t commit_offset, bool (*erase)(uint32_t)) {
    if (!file.current() || !erase(first)) return false;
    slate_flash_sync();
    uint32_t commit;
    if (!flash.read(flash.context, commit_offset, reinterpret_cast<uint8_t*>(&commit), sizeof(commit)) ||
        commit != UINT32_MAX) return false;
    for (uint32_t index = 1; index < sectors; ++index)
        if (!file.current() || !erase(first + index)) return false;
    return true;
}

bool program_uncommitted(MaintenanceFiles& file, uint32_t length, uint8_t* buffer, uint32_t chunk_bytes,
                          bool (*program)(uint32_t, const uint8_t*, uint32_t)) {
    const auto source = file.reader();
    file.rewind();
    for (uint32_t offset = 0; offset < length;) {
        const uint32_t count = std::min(chunk_bytes, length - offset);
        if (!source.read_at(length, offset, buffer, count) ||
            !file.current() || !program(offset, buffer, count)) return false;
        offset += count;
    }
    slate_flash_sync();
    return true;
}

}

bool install_firmware(MaintenanceFiles& file, const ImageReader& flash, ImageWorkspace& workspace) {
    const uint32_t length = file.length();
    if (!length || admit_image(file.reader(), workspace, ImageCommit::present, length).reason != ImageReason::valid)
        return false;
    uint8_t digest[sha256_digest_bytes];
    std::memcpy(digest, workspace.chunk, sizeof(digest));

    slate_flash_init();
    if (!erase_uncommitted(file, flash, SLATE_LAYOUT_FLASH_APPLICATION_FIRST_SECTOR_INDEX,
                           SLATE_LAYOUT_FLASH_APPLICATION_SECTOR_COUNT, SLATE_APPLICATION_COMMIT_OFFSET_BYTES,
                           slate_application_flash_erase) ||
        !program_uncommitted(file, length, workspace.chunk, sizeof(workspace.chunk), slate_application_flash_program))
        return false;
    const auto installed = admit_image(flash, workspace, ImageCommit::erased, length);
    return installed.reason == ImageReason::valid && bytes_equal(digest, workspace.chunk, sizeof(digest)) &&
        file.current() && slate_application_flash_commit();
}
}
