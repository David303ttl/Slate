# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Decode bounded profile pages and assemble one immutable measurement window."""
import struct

from slate_tools.common.files import read_json
from slate_tools.common.paths import ROOT

FORMAT = read_json(ROOT / 'firmware/generated/diagnostics/diagnostic_format.json')
PROFILE = FORMAT['profile']
ATTRIBUTION_GROUPS = PROFILE['groups']['engine'] | PROFILE['groups']['dsp'] | PROFILE['groups']['foreground']
WIRE = PROFILE['wire']
CONSTANTS = PROFILE['constants']
WORD_BYTES = FORMAT['constants']['word_bytes']
WORD_BITS = WORD_BYTES * 8
UINT32_MAX = (1 << WORD_BITS) - 1
EVENT_RECORD_CAPACITY = sum(name.startswith('event_offsets_') for name in WIRE['peak_fields']) * WORD_BYTES
EVENT_OFFSET_BITS = 8
EVENT_OFFSETS_PER_WORD = WORD_BYTES
SCOPES = PROFILE['scopes']
FROZEN = PROFILE['states'].index('frozen')
TIMBRE_MASK = 3
MAXIMUM_MEMBERS = 4


def event_offsets(record, prefix, count, frames):
    if not 0 <= count <= EVENT_RECORD_CAPACITY:
        raise ValueError('profile admitted event count exceeds its bound')
    offsets = [((record[f'{prefix}_{i // EVENT_OFFSETS_PER_WORD}'] >>
                 ((i % EVENT_OFFSETS_PER_WORD) * EVENT_OFFSET_BITS)) & ((1 << EVENT_OFFSET_BITS) - 1))
               for i in range(EVENT_RECORD_CAPACITY)]
    selected = offsets[:count]
    if any(offset >= frames for offset in selected) or selected != sorted(selected) or any(offsets[count:]):
        raise ValueError('invalid ordered admitted event offsets')
    return selected


def decode(data):
    if len(data) % WORD_BYTES or len(data) > FORMAT['constants']['max_payload_bytes']:
        raise ValueError('invalid profile page length')
    words = struct.unpack('<' + 'I' * (len(data) // WORD_BYTES), data)
    count = CONSTANTS['header_words']
    if len(words) < count:
        raise ValueError('short profile header')
    header = dict(zip(WIRE['header_fields'], words[:count]))
    if (header['tag'] != CONSTANTS['tag'] or header['version'] != PROFILE['version'] or
            header['schema_id'] != PROFILE['schema_id'] or
            header['page_count'] != CONSTANTS['page_count'] or
            header['state'] >= len(PROFILE['states']) or
            header['groups'] & ~sum(PROFILE['groups'].values()) or
            header['flags'] & ~sum(PROFILE['flags'].values())):
        raise ValueError('unsupported profile schema or header')
    page = header['page_index']
    body = words[count:]
    if page in (0, CONSTANTS['status_page']):
        if len(body) != CONSTANTS['metadata_words']:
            raise ValueError('incorrect profile metadata length')
        metadata = dict(zip(WIRE['metadata_fields'], body))
        admission = metadata.pop('admission_context')
        for index, name in enumerate(('events', 'timbres', 'a_members', 'b_members')):
            metadata['admission_' + name] = (admission >> (index * EVENT_OFFSET_BITS)) & ((1 << EVENT_OFFSET_BITS) - 1)
        if metadata['scope_count'] != len(SCOPES):
            raise ValueError('incorrect profile scope count')
        if not all(metadata[key] for key in ('core_clock_hz', 'block_frames', 'block_budget_cycles')):
            raise ValueError('profile audio timebase unavailable')
        for source, destination in (('source_identity', 'source_identity_sha256'), ('image_digest', 'image_digest_sha256')):
            metadata[destination] = b''.join(metadata.pop(f'{source}_{index}').to_bytes(WORD_BYTES, 'little')
                for index in range(CONSTANTS['identity_words'])).hex()
        metadata['histogram'] = [metadata.pop(f'histogram_{index}')
            for index in range(len(PROFILE['histogram_percent']) + 1)]
        header['metadata'] = metadata
    elif 1 <= page <= CONSTANTS['peak_pages']:
        first = (page - 1) * CONSTANTS['peak_scopes_per_page']
        expected = min(CONSTANTS['peak_scopes_per_page'], len(SCOPES) - first)
        if len(body) != CONSTANTS['peak_words'] + expected:
            raise ValueError('incorrect profile peak length')
        peak = dict(zip(WIRE['peak_fields'], body[:CONSTANTS['peak_words']]))
        if peak['flags'] & ~sum(PROFILE['block_flags'].values()):
            raise ValueError('unknown producer peak flags')
        header['peak'] = peak
        header['scope_cycles'] = dict(zip(range(first, first + expected), body[CONSTANTS['peak_words']:]))
    elif CONSTANTS['peak_pages'] < page < CONSTANTS['page_count']:
        first = (page - CONSTANTS['peak_pages'] - 1) * CONSTANTS['statistics_per_page']
        expected = min(CONSTANTS['statistics_per_page'], len(SCOPES) - first)
        if len(body) != expected * CONSTANTS['statistics_words']:
            raise ValueError('incorrect profile statistics length')
        records = []
        for index in range(expected):
            base = index * CONSTANTS['statistics_words']
            record = dict(zip(WIRE['statistics_fields'], body[base:base + CONSTANTS['statistics_words']]))
            if record['scope'] != first + index:
                raise ValueError('out-of-order profile scope')
            record['total_cycles'] = record.pop('cycles_low') | (record.pop('cycles_high') << WORD_BITS)
            records.append(record)
        header['statistics'] = records
    else:
        raise ValueError('out-of-range profile page')
    if page != CONSTANTS['status_page'] and (header['state'] != FROZEN or not header['epoch']):
        raise ValueError('profile page is not frozen')
    return header


def assemble(pages):
    if len(pages) != CONSTANTS['page_count']:
        raise ValueError('incomplete profile page set')
    identity_fields = [name for name in WIRE['header_fields'] if name != 'page_index']
    identity = {name: pages[0][name] for name in identity_fields}
    if identity['state'] != FROZEN or not identity['epoch']:
        raise ValueError('profile window is not frozen')
    if not identity['flags'] & PROFILE['flags']['available']:
        raise ValueError('profile timebase unavailable')
    for index, page in enumerate(pages):
        if page['page_index'] != index or any(page[name] != identity[name] for name in identity_fields):
            raise ValueError('duplicate, out-of-order or mixed-epoch profile pages')
    metadata = pages[0]['metadata']
    peak = pages[1]['peak']
    scope_cycles = {}
    statistics = []
    for page in pages[1:]:
        if 'peak' in page:
            if page['peak'] != peak:
                raise ValueError('incoherent producer peak context')
            scope_cycles.update(page['scope_cycles'])
        else:
            statistics.extend(page['statistics'])
    if len(scope_cycles) != len(SCOPES) or [row['scope'] for row in statistics] != list(range(len(SCOPES))):
        raise ValueError('incomplete profile scopes')
    overflow = bool(identity['flags'] & PROFILE['flags']['overflow'])
    if not overflow:
        blocks = metadata['blocks']
        if (not blocks or
                ((metadata['last_block'] - metadata['first_block']) & UINT32_MAX) + 1 != blocks or
                sum(metadata['histogram']) != blocks or
                ((peak['block'] - metadata['first_block']) & UINT32_MAX) >= blocks):
            raise ValueError('incoherent profile block bounds or histogram')
        producer = next(row for row, scope in zip(statistics, SCOPES) if scope['name'] == 'producer')
        if (producer['invocations'] != blocks or producer['active_blocks'] != blocks or
                producer['maximum_cycles'] != peak['cycles'] or
                scope_cycles[producer['scope']] != peak['cycles']):
            raise ValueError('incoherent complete producer statistics')
        collector = next(row for row, scope in zip(statistics, SCOPES) if scope['name'] == 'collector_commit')
        if collector['invocations'] != blocks or collector['active_blocks'] != blocks:
            raise ValueError('incomplete collector observations')
        for row, scope in zip(statistics, SCOPES):
            if (row['active_blocks'] > blocks or row['maximum_cycles'] > row['total_cycles'] or
                    (not row['invocations'] and any(row[key] for key in ('total_cycles', 'active_blocks', 'maximum_cycles', 'processed_frames'))) or
                    (PROFILE['groups'][scope['group']] & ~identity['groups'] and row['invocations'])):
                raise ValueError('incoherent profile scope statistics')
        event_offsets(peak, 'event_offsets', peak['events'], metadata['block_frames'])
        event_offsets(metadata, 'admission_offsets', metadata['admission_events'], metadata['block_frames'])
        if (peak['event_timbres'] & ~TIMBRE_MASK or metadata['admission_timbres'] & ~TIMBRE_MASK or
                any(row[key] > MAXIMUM_MEMBERS for row, keys in
                    ((peak, ('a_members', 'b_members')),
                     (metadata, ('admission_a_members', 'admission_b_members'))) for key in keys)):
            raise ValueError('invalid admitted timbre/member context')
        if metadata['admission_events'] and ((metadata['admission_block'] - metadata['first_block']) & UINT32_MAX) >= blocks:
            raise ValueError('admitted prefix lies outside the frozen window')
    return dict(identity, metadata=metadata, peak=dict(peak, scope_cycles=scope_cycles),
                statistics=statistics, overflow=overflow,
                conversion_fault=bool(identity['flags'] & PROFILE['flags']['conversion_fault']))
