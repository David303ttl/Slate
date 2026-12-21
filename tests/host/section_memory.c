/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "section_memory.h"
#include <string.h>

int main(void)
{
    /* Odd bounds and adjacent sentinels model noinit/reset bytes outside sections. */
    const uint8_t load[] = { 12, 34, 56 };
    uint8_t memory[] = { 0xA5, 0xA5, 0xA5, 0xA5, 0xA5 };
    const uint8_t copied[] = { 0xA5, 12, 34, 56, 0xA5 };
    const uint8_t cleared[] = { 0xA5, 0, 0, 0, 0xA5 };
    slate_copy_section(memory + 1, memory + 4, load);
    if (memcmp(memory, copied, sizeof memory) != 0) { return 1; }
    slate_copy_section(memory, memory, load);
    if (memcmp(memory, copied, sizeof memory) != 0) { return 1; }
    slate_clear_section(memory + 1, memory + 4);
    if (memcmp(memory, cleared, sizeof memory) != 0) { return 1; }
    slate_clear_section(memory, memory);
    return memcmp(memory, cleared, sizeof memory) != 0;
}
