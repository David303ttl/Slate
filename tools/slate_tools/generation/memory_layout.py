# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Validate and generate the fixed target memory layout artifacts."""

from __future__ import annotations

import argparse
import sys
from pathlib import Path

from slate_tools.common.generated_artifacts import synchronize
from slate_tools.generation.memory_layout_rendering import GENERATED_DIRECTORY, render_artifacts
from slate_tools.generation.memory_layout_validation import (
    DEFAULT_DEFINITION_PATH, LayoutError, load_layout, load_validated_layout, validate_layout,
)

from slate_tools.common.paths import ROOT


def generate(*, check: bool = False, definition_path: str | Path | None = None,
             output_root: str | Path | None = None) -> bool:
    """Write artifacts or verify byte freshness without mutating files."""
    layout, model = load_validated_layout(definition_path)
    artifacts = render_artifacts(layout, model)
    root = Path(output_root).resolve() if output_root is not None else ROOT
    return synchronize(root, GENERATED_DIRECTORY, artifacts, check=check,
                       error_type=LayoutError, label='target')


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--write", action="store_true", help="write generated target artifacts")
    mode.add_argument("--check", action="store_true", help="check byte freshness without writing")
    parser.add_argument("--definition", type=Path, default=DEFAULT_DEFINITION_PATH)
    parser.add_argument("--output-root", type=Path, default=ROOT)
    arguments = parser.parse_args()
    try:
        generate(check=arguments.check, definition_path=arguments.definition,
                 output_root=arguments.output_root)
    except (LayoutError, OSError) as error:
        print(f"FAIL tools/slate_tools/generation/memory_layout.py: {error}", file=sys.stderr)
        return 1
    mode_name = "check" if arguments.check else "write"
    print(f"PASS memory layout {mode_name}: {GENERATED_DIRECTORY.as_posix()}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
