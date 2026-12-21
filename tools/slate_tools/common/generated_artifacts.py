# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Shared deterministic artifact writing and nonmutating freshness checks."""

from pathlib import Path


def synchronize(root, directory, artifacts, *, check, error_type, label):
    artifacts = {Path(path): content for path, content in artifacts.items()}
    destination = root / directory
    existing = {p.relative_to(root) for p in destination.rglob('*') if p.is_file()} if destination.exists() else set()
    unexpected = existing - set(artifacts)
    if unexpected:
        raise error_type(f'unexpected generated {label} artifact: {sorted(unexpected)[0]}')
    if check:
        for path, expected in artifacts.items():
            if not (root / path).is_file() or (root / path).read_bytes() != expected:
                raise error_type(f'missing/stale generated {label} artifact: {path}')
    else:
        destination.mkdir(parents=True, exist_ok=True)
        for path, content in artifacts.items():
            output = root / path
            if not output.is_file() or output.read_bytes() != content:
                output.write_bytes(content)
    return True
