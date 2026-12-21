# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Print profile scope statistics from one workload measurement directory."""
import argparse
import json
from pathlib import Path
import sys

if not sys.flags.isolated or not sys.flags.no_site:
    raise SystemExit('Run with the pinned Python: python -I -S tools/profile_scopes.py')
sys.path.insert(0, str(Path(__file__).resolve().parent))

from slate_tools.common.paths import ROOT

HARDWARE = ROOT / 'build' / 'hardware'
OBSERVATIONS = '*-observations.jsonl'


def newest_measurement():
    candidates = sorted(path.parent for path in HARDWARE.glob(f'*/{OBSERVATIONS}'))
    if not candidates:
        raise SystemExit(f'no measurement observations under {HARDWARE}')
    return candidates[-1]


def scope_lists(value):
    if isinstance(value, dict):
        if isinstance(value.get('scopes'), list):
            yield value['scopes']
        for child in value.values():
            yield from scope_lists(child)
    elif isinstance(value, list):
        for child in value:
            yield from scope_lists(child)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('directory', type=Path, nargs='?', help='Measurement directory; default newest')
    parser.add_argument('--scopes', nargs='+', help='Print only these scope names')
    arguments = parser.parse_args()
    directory = arguments.directory or newest_measurement()
    print(directory)
    for path in sorted(directory.glob(OBSERVATIONS)):
        for line in path.read_text(encoding='utf-8').splitlines():
            for scopes in scope_lists(json.loads(line)):
                rows = [scope for scope in scopes if scope.get('invocations') and
                        (arguments.scopes is None or scope['name'] in arguments.scopes)]
                for scope in rows:
                    print(f"{scope['name']:28} n={scope['invocations']:>8} "
                          f"mean={scope['average_per_invocation']:>10.0f} peak={scope['maximum_cycles']:>8}")
                if rows:
                    print('--')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
