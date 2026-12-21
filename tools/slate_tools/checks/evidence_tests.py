# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Atomic JSON replacement and campaign checkpoint checks."""

import json
from pathlib import Path
from tempfile import TemporaryDirectory
from unittest.mock import patch

from slate_tools.common.generated_artifacts import synchronize
from slate_tools.common.files import JsonlEvidence, read_json, write_json


def run():
    with TemporaryDirectory(prefix='slate-evidence-') as temporary:
        directory = Path(temporary)
        destination = directory / 'receipt.json'
        original = dict(state='previous')
        write_json(destination, original)

        with patch('slate_tools.common.files.os.replace', side_effect=OSError('replace failed')):
            try:
                write_json(destination, dict(state='replacement'))
            except OSError:
                pass
            else:
                raise RuntimeError('atomic JSON replacement ignored an os.replace failure')
        assert read_json(destination) == original
        assert not list(directory.glob('.receipt.json.*.tmp'))

        try:
            write_json(destination, dict(value=object()))
        except TypeError:
            pass
        else:
            raise RuntimeError('atomic JSON replacement accepted a non-serializable value')
        assert read_json(destination) == original
        assert not list(directory.glob('.receipt.json.*.tmp'))

        campaign = JsonlEvidence(directory, 'campaign', dict(image='verified-image', cases=['a', 'b']))
        immutable_metadata = campaign.metadata_path.read_bytes()
        first = dict(kind='workload', case='a', passed=True)
        second = dict(kind='workload', case='b', passed=False)
        campaign.append(first)
        assert campaign.observations_path.read_text(encoding='utf-8').splitlines() == [
            json.dumps(first, separators=(',', ':'), ensure_ascii=False)]
        assert not campaign.summary_path.exists()
        campaign.append(second)
        assert campaign.observations_path.read_text(encoding='utf-8').splitlines() == [
            json.dumps(first, separators=(',', ':'), ensure_ascii=False),
            json.dumps(second, separators=(',', ':'), ensure_ascii=False)]
        assert campaign.record_count == 2
        assert campaign.metadata_path.read_bytes() == immutable_metadata
        summary = dict(observation_count=campaign.record_count, passed=False)
        campaign.finish(summary)
        assert read_json(campaign.summary_path) == summary
        for action in (lambda: campaign.append(dict(kind='late')), lambda: campaign.finish(summary)):
            try:
                action()
            except RuntimeError:
                pass
            else:
                raise RuntimeError('finalized campaign evidence accepted another write')
        generated = Path('generated/example.h')
        synchronize(directory, generated.parent, {generated: b'current\n'}, check=False,
                    error_type=RuntimeError, label='fixture')
        generated_path = directory / generated
        timestamp = generated_path.stat().st_mtime_ns
        with patch.object(Path, 'write_bytes', side_effect=AssertionError('unchanged artifact rewritten')):
            synchronize(directory, generated.parent, {generated: b'current\n'}, check=False,
                        error_type=RuntimeError, label='fixture')
        assert generated_path.stat().st_mtime_ns == timestamp
        synchronize(directory, generated.parent, {generated: b'changed\n'}, check=False,
                    error_type=RuntimeError, label='fixture')
        assert generated_path.read_bytes() == b'changed\n'
    print('PASS campaign evidence: atomic replacement failures and flushed JSONL checkpoints')
