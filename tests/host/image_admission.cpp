/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "image_admission.h"
#include "memory_layout.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {
uint8_t image_bytes[SLATE_LAYOUT_FLASH_APPLICATION_SIZE_BYTES + 1];

struct Reader {
    uint32_t size;
    uint32_t fail_offset;
    uint32_t maximum_offset;
    uint32_t total_bytes;
    bool outside_allocation;
};

bool read_image(void* context, uint32_t offset, uint8_t* destination, uint32_t count) {
    auto& reader = *static_cast<Reader*>(context);
    if (offset > SLATE_LAYOUT_FLASH_APPLICATION_SIZE_BYTES ||
        count > SLATE_LAYOUT_FLASH_APPLICATION_SIZE_BYTES - offset) {
        reader.outside_allocation = true;
        return false;
    }
    if (offset > reader.size || count > reader.size - offset ||
        (reader.fail_offset != UINT32_MAX && offset <= reader.fail_offset &&
         count > reader.fail_offset - offset)) return false;
    if (offset + count > reader.maximum_offset) reader.maximum_offset = offset + count;
    reader.total_bytes += count;
    for (uint32_t index = 0; index < count; ++index) destination[index] = image_bytes[offset + index];
    return true;
}
}

int main(int argc, char** argv) {
    if (argc < 3) return 2;
    FILE* file = fopen(argv[2], "rb");
    if (file == nullptr) return 3;
    const auto size = static_cast<uint32_t>(fread(image_bytes, 1, sizeof(image_bytes), file));
    fclose(file);
    if (strcmp(argv[1], "hash") == 0) {
        slate::Sha256 hash;
        slate::sha256_init(hash);
        const uint32_t chunk = argc > 3 ? static_cast<uint32_t>(strtoul(argv[3], nullptr, 0)) : 1;
        if (chunk == 0) return 4;
        for (uint32_t offset = 0; offset < size;) {
            const uint32_t count = size - offset < chunk ? size - offset : chunk;
            slate::sha256_update(hash, image_bytes + offset, count);
            offset += count;
        }
        uint8_t digest[slate::sha256_digest_bytes];
        slate::sha256_finish(hash, digest);
        for (const auto byte : digest) printf("%02x", byte);
        puts("");
        return 0;
    }
    Reader reader{size, argc > 3 ? static_cast<uint32_t>(strtoul(argv[3], nullptr, 0)) : UINT32_MAX,
                  0, 0, false};
    slate::ImageWorkspace workspace;
    const auto result = slate::admit_image({&reader, read_image}, workspace);
    printf("%u %u %u %u %u %u\n", static_cast<unsigned>(result.reason), result.transfer.stack,
           result.transfer.reset, reader.maximum_offset, reader.total_bytes,
           reader.outside_allocation ? 1 : 0);
    return 0;
}
