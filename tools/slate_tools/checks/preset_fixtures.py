# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Reusable preset record fixtures and framing constants for host check suites."""

from slate_tools.common import preset_files
from slate_tools.images.preset_oracle import frame

SLOTS = range(1, preset_files.local_limits()['slot_max'] + 1)
MAX_SLOT = SLOTS[-1]
PROJECT_MAX = preset_files.PROJECT_COUNT
PROJECT_SLOT = 1  # A Project file holds its one record in slot one.
LOCAL_SYNTHETIC = bytes.fromhex(
    '534c54520100010080000000180000009209800f494e495400000000000000000000000000000000008000ff'
)
PORTABLE_SYNTHETIC = bytes.fromhex(
    '534c504f01000100180000005c5fc6b7494e495400000000000000000000000000000000008000ff'
)

__all__ = ['LOCAL_SYNTHETIC', 'MAX_SLOT', 'PORTABLE_SYNTHETIC', 'PROJECT_MAX', 'PROJECT_SLOT', 'SLOTS', 'frame']
