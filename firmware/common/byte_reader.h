/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_BYTE_READER_H
#define SLATE_BYTE_READER_H
#include <stdint.h>

namespace slate {
struct ByteReader {
    void* context;
    bool (*read)(void*, uint32_t offset, uint8_t* destination, uint32_t bytes);

    bool read_at(uint32_t limit, uint32_t offset, uint8_t* destination, uint32_t bytes) const {
        return offset <= limit && bytes <= limit - offset &&
               read != nullptr && read(context, offset, destination, bytes);
    }
};
}
#endif
