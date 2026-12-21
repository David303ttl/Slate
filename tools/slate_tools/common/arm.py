# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""ARM Thumb vector representation shared by image validation and recovery."""

THUMB_ENTRY_BIT = 1
THUMB_INSTRUCTION_MIN_BYTES = 2


def thumb_entry_in_range(vector, start, end):
    address = vector & ~THUMB_ENTRY_BIT
    return bool(vector & THUMB_ENTRY_BIT) and start <= address and address + THUMB_INSTRUCTION_MIN_BYTES <= end
