/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "spsc_cursor.h"
#include <assert.h>
#include <stdint.h>

int main(void) {
    struct slate_spsc_cursor cursor = {0};
    const uint32_t start = UINT32_MAX - UINT32_C(1);
    slate_spsc_reset(&cursor, start);
    assert(slate_spsc_occupancy(&cursor) == 0);

    struct slate_spsc_position position = slate_spsc_producer(&cursor);
    assert(position.read == start && position.write == start);
    slate_spsc_publish(&cursor, UINT32_MAX);
    position = slate_spsc_consumer(&cursor);
    assert(position.read == start && position.write == UINT32_MAX);
    assert(position.write - position.read == 1);
    slate_spsc_release(&cursor, UINT32_MAX);

    position = slate_spsc_producer(&cursor);
    assert(position.read == UINT32_MAX && position.write == UINT32_MAX);
    slate_spsc_publish(&cursor, 0);
    position = slate_spsc_consumer(&cursor);
    assert(position.read == UINT32_MAX && position.write == 0);
    assert(position.write - position.read == 1);
    slate_spsc_release(&cursor, 0);
    assert(slate_spsc_occupancy(&cursor) == 0);

    position = slate_spsc_producer(&cursor);
    assert(position.read == 0 && position.write == 0);
    slate_spsc_publish(&cursor, 1);
    position = slate_spsc_consumer(&cursor);
    assert(position.read == 0 && position.write == 1);
    slate_spsc_release(&cursor, 1);
    assert(slate_spsc_occupancy(&cursor) == 0);
}
