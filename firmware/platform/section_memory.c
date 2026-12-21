/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "section_memory.h"

void slate_copy_section(uint8_t *destination, const uint8_t *end, const uint8_t *source)
{
    while (destination != end) {
        *destination++ = *source++;
    }
}

void slate_clear_section(uint8_t *destination, const uint8_t *end)
{
    while (destination != end) {
        *destination++ = 0;
    }
}
