# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Slate Manager entry point: firmware update, preset file librarian and wavetable bank preparation."""
from pathlib import Path
import sys

if not getattr(sys, 'frozen', False):
    if not sys.flags.isolated or not sys.flags.no_site:
        raise SystemExit('Run with the pinned Python: python -I -S tools/slate_manager.py')
    sys.path.insert(0, str(Path(__file__).resolve().parent))

from slate_tools.manager.runtime import self_check

if __name__ == '__main__':
    if sys.argv[1:2] == ['--self-check'] and len(sys.argv) <= 3:
        raise SystemExit(self_check(sys.argv[2] if len(sys.argv) == 3 else None))
    from slate_tools.manager.app import main
    raise SystemExit(main())
