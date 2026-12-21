/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "application_flash.h"
#include "application_format.h"
#include "memory_layout.h"

_Static_assert(SLATE_APPLICATION_IMAGE_ALIGNMENT_BYTES == sizeof(uint32_t), "word-aligned application package");
_Static_assert(SLATE_APPLICATION_COMMIT_OFFSET_BYTES % sizeof(uint32_t) == 0 &&
               SLATE_APPLICATION_COMMIT_OFFSET_BYTES + sizeof(uint32_t) <= SLATE_LAYOUT_APPLICATION_METADATA_SECTOR_SIZE_BYTES,
               "commit word in the first application erase sector");
_Static_assert(SLATE_LAYOUT_FLASH_APPLICATION_FIRST_SECTOR_INDEX + 1 == SLATE_LAYOUT_FLASH_SECTOR_GROUP_2_FIRST_SECTOR_INDEX,
               "application begins with the metadata sector followed by large sectors");

static const slate_flash_region application = {
    SLATE_LAYOUT_FLASH_APPLICATION_START_ADDRESS, SLATE_LAYOUT_FLASH_APPLICATION_SIZE_BYTES,
    SLATE_LAYOUT_FLASH_APPLICATION_FIRST_SECTOR_INDEX, SLATE_LAYOUT_FLASH_APPLICATION_SECTOR_COUNT,
    SLATE_APPLICATION_COMMIT_OFFSET_BYTES, SLATE_APPLICATION_COMMIT_VALUE
};

bool slate_application_flash_erase(uint32_t sector) { return slate_flash_erase(&application, sector); }
bool slate_application_flash_program(uint32_t offset, const uint8_t* bytes, uint32_t count) {
    return slate_flash_program(&application, offset, bytes, count);
}
bool slate_application_flash_commit(void) { return slate_flash_commit(&application); }
