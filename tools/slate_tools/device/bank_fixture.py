# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Factory USB library checks for bank selection, recall and editor qualification."""
import time

from slate_tools.device.public_sysex import TRANSACTION_SECONDS, WIRE
from slate_tools.images import official_banks, wavetable_bank


CATALOG_READY_SECONDS = 20
CATALOG_POLL_SECONDS = 0.5


def factory_sources():
    """Return the factory wavetable bank files by bank number."""
    return official_banks.catalog().wave_paths


def boundary_banks():
    """Return the lowest and highest factory bank numbers."""
    numbers = sorted(factory_sources())
    return numbers[0], numbers[-1]


def missing_bank():
    """Return the first bank number above the factory banks, which the key does not hold."""
    return max(factory_sources()) + 1


def check_bank_catalog(client):
    """Check all pages of one media epoch against the factory bank files."""
    sources = factory_sources()
    page = client.all_assets()
    actual = {entry['bank_number']: entry for entry in page['banks']}
    if len(actual) != len(page['banks']) or actual.keys() != sources.keys():
        raise ValueError(f'USB bank catalog differs from the factory banks: {sorted(actual)}')
    verified = {path: wavetable_bank.verify(path) for path in set(sources.values())}
    rows = []
    for number, source in sorted(sources.items()):
        bank = verified[source]
        entry = actual[number]
        if (entry['name'], entry['kind'], entry['frame_count']) != (bank.name, bank.kind, bank.frames):
            raise ValueError(f'USB bank {number} metadata differs from {source.name}')
        rows.append(dict(bank=number, name=bank.name, kind=bank.kind, frame_count=bank.frames))
    return dict(media_epoch=page['media_epoch'], banks=rows)


def wait_bank_catalog(client, timeout=CATALOG_READY_SECONDS):
    """Check the bank catalog once the key is mounted after boot."""
    mounted = WIRE['codes']['media_status']['mounted']
    deadline = time.monotonic() + timeout
    while client.live_status()['header']['media_status'] != mounted:
        if time.monotonic() >= deadline:
            raise TimeoutError('the key did not mount')
        time.sleep(CATALOG_POLL_SECONDS)
    return check_bank_catalog(client)


def wait_bank_selection(client, bank, expected, timeout=TRANSACTION_SECONDS, *, index=0, frame=None, timbre=0):
    """Wait until a timbre oscillator plays the bank's published kind, frame count and optional frame."""
    wanted = dict(bank_number=bank, kind=expected['kind'], frame_count=expected['frame_count'])
    if frame is not None:
        wanted['effective_frame'] = frame

    def published(status):
        selection = status['timbre'][timbre]['wavetable_selections'][index]
        return not status['header']['asset_pending'] and wanted.items() <= selection.items()

    status = client.wait_status(published, f'OSC{index + 1} did not publish {wanted}', timeout)
    return status['timbre'][timbre]['wavetable_selections'][index]


def require_idle_sound(status):
    """Require clean timbres with no capture, confirmation or bank load in progress."""
    if len(status['timbre']) != 2:
        raise ValueError('live status does not contain both timbres')
    states = WIRE['flags']['live_status_state']
    unsafe = sum(1 << states[name] for name in ('program_dirty', 'project_dirty', 'audition', 'editor_audition'))
    if any(row['state_flags'] & unsafe for row in status['timbre']):
        raise ValueError('starting Project has unsaved or auditioned sound state')
    header = status['header']
    if (header['capture_owner'] != WIRE['codes']['capture_owner_none'] or header['capture_flags'] or
            header['pending_confirm_token'] or header['asset_pending']):
        raise ValueError('starting Project has active capture, confirmation or bank loading')
