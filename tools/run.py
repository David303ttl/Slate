# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Internal isolated Python entry for device worker subprocesses."""

import os
import sys

TOOLS_DIRECTORY = os.path.dirname(os.path.abspath(__file__))
if TOOLS_DIRECTORY not in sys.path:
    sys.path.insert(0, TOOLS_DIRECTORY)

sys.stdout.reconfigure(encoding="utf-8")
sys.stderr.reconfigure(encoding="utf-8")

from slate_tools.contract import main
sys.exit(main())
