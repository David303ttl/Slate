# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Single repository and tooling path owner."""

import os
from pathlib import Path
import sys

# A frozen Slate Manager bundle carries its runtime definitions at repository-relative paths.
ROOT = Path(sys._MEIPASS) if getattr(sys, "frozen", False) else Path(__file__).resolve().parents[3]
TOOLS = ROOT / "tools"
LOCK_PATH = TOOLS / "environment" / "toolchain.lock.json"
TOOLCHAIN_ROOT = Path(os.environ.get("SLATE_TOOLCHAIN_DIR") or ROOT / ".toolchain")
BUILD = ROOT / "build"
DISTR = ROOT / "distr"
PROGRAM_BANK_PACKAGE = ROOT / "banks"
MEMORY_LAYOUT = ROOT / "firmware/generated/target/memory_layout.json"
