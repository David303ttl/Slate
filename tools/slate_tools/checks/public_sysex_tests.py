# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Public SysEx wire vectors, generated editor catalog and typed client requests."""

from copy import deepcopy
import json
from pathlib import Path
import re
import struct
import tempfile

from slate_tools.build import toolchain
from slate_tools.checks import parameter_surface_checks
from slate_tools.common.paths import ROOT
from slate_tools.device import public_sysex as sysex
from slate_tools.device.public_sysex import Client, COMMANDS, LAYOUTS, TARGETS, WIRE, decode, frame, pack, unpack
from slate_tools.generation import editor_catalog, parameters, shared_contracts, wire_layouts

NRPN_NULL_ADDRESS = (1 << 14) - 1
FORBIDDEN_SYMBOLS = re.compile(r'\b(pattern_action|PatternAction|pattern_action_flags|PatternActionFlags|'
                               r'sequencer_status|SequencerStatus)\b')
FORBIDDEN_SOURCES = ('definitions/midi/wire.json', 'firmware/generated/common/public_sysex_format.h',
                     'firmware/generated/midi/editor_catalog.json', 'firmware/generated/midi/editor_catalog.h',
                     'tools/slate_tools/device/public_sysex.py')
CATALOG_KEYS = {'actions', 'automation', 'catalog_kinds', 'confirm_reasons', 'device_parameters', 'nrpn_parameters',
                'pattern_kinds', 'program_categories', 'permissions', 'schema_version', 'statuses', 'targets', 'wire'}
FORBIDDEN_CATALOG_KEYS = {'fingerprint', 'sha256', 'timestamp', 'generated_at', 'path', 'build'}
# Pinned frames computed independently from the protocol specification.
IDENTIFY_FRAME = 'f07d0201010100010000000000296503f7'
RENEW_FRAME = 'f07d02010112000200000004000078563412032403f7'
USB_ONLY = {'panel', 'reboot', 'session_renew', 'asset_list', 'catalog_list', 'device_action',
            'confirm_decision'}
STATEFUL = ['parameter_write', 'export_begin', 'export_chunk', 'import_begin', 'import_chunk', 'import_commit',
            'abort', 'library_action', 'sequencer_action', 'device_action', 'confirm_decision']
REQUEST_BOUNDS = {
    'identify': (0, 0), 'parameter_read': (0, 192), 'parameter_write': (16, 192), 'export_begin': (4, 15),
    'export_chunk': (4, 4), 'import_begin': (16, 19), 'import_chunk': (4, 192), 'import_commit': (4, 4),
    'abort': (4, 4), 'library_action': (12, 41), 'pattern_status': (3, 3), 'live_status': (0, 0),
    'sequencer_action': (11, 11), 'rom_dfu': (0, 4), 'usb_audio': (0, 1), 'panel': (0, 3), 'reboot': (0, 4),
    'session_renew': (4, 4), 'asset_list': (6, 6), 'catalog_list': (6, 9),
    'device_action': (5, 5), 'confirm_decision': (9, 9),
}
# Byte offsets and sizes from the command table of the protocol specification.
SPEC_LAYOUTS = {
    'identify_reply': (62, {'command_bitmap': 0, 'max_body_bytes': 8, 'program_max_bytes': 10,
                            'pattern_max_bytes': 14, 'pattern_kind_mask': 18, 'feature_flags': 22,
                            'catalog_sha256': 26, 'session_generation': 58}),
    'parameter_write_request': (16, {'session_generation': 0, 'address': 4, 'guard_a': 6, 'guard_b': 10,
                                     'codec': 14, 'length': 15, 'value': 16}),
    'parameter_write_reply': (3, {'flags': 0, 'codec': 1, 'length': 2, 'value': 3}),
    'import_begin_sound_request': (16, {'session_generation': 0, 'expected_sound_incarnation': 4,
                                        'expected_sound_revision': 8, 'object_length': 12}),
    'import_begin_pattern_request': (19, {'session_generation': 0, 'identity': 4, 'object_length': 15}),
    'import_chunk_request': (4, {'session_generation': 0, 'data': 4}),
    'library_header': (11, {'session_generation': 0, 'kind': 4, 'action': 5, 'expected_project': 6,
                            'expected_media_epoch': 7}),
    'library_program': (21, {'header': 0, 'bank': 11, 'slot': 12, 'expected_sound_incarnation': 13,
                             'expected_sound_revision': 17}),
    'library_program_named': (41, {'name': 21}),
    'library_project': (12, {'target_project': 11}),
    'library_pattern': (22, {'identity': 11}),
    'library_pattern_slot': (24, {'bank': 22, 'slot': 23}),
    'library_pattern_named': (39, {'bank': 22, 'slot': 23, 'name': 24}),
    'live_status_header': (31, {'media_epoch': 5, 'media_status': 9, 'stored_bpm': 12, 'device_flags': 16,
                                'capture_owner': 17, 'pending_confirm_token': 20, 'pending_confirm_reason': 24,
                                'pending_confirm_target': 25, 'asset_pending': 26, 'config_revision': 27}),
    'live_status_timbre': (69, {'sound_incarnation': 1, 'sound_revision': 5, 'state_flags': 9, 'seq_mode': 10,
                                'working_length': 12, 'phrase_identity': 16, 'source_steps': 20,
                                'consumed_events': 24, 'program_bank': 28, 'program_slot': 29, 'sound_name': 30,
                                'wavetable_selections': 50, 'morph_bank': 66, 'morph_slot': 67, 'morph_state': 68}),
    'live_status_reply': (169, {'header': 0, 'timbre': 31}),
    'sequencer_action_request': (11, {'session_generation': 0, 'action': 4, 'timbre': 5, 'index': 6,
                                      'expected_phrase_identity': 7}),
    'asset_list_request': (6, {'start_index': 0, 'max_count': 1, 'expected_media_epoch': 2}),
    'asset_list_reply': (7, {'media_epoch': 0, 'start_index': 4, 'scanned_count': 5, 'returned_count': 6,
                             'entries': 7}),
    'asset_entry': (19, {'bank_number': 0, 'kind': 1, 'frame_count': 2, 'name': 3}),
    'asset_selection': (4, {'bank_number': 0, 'kind': 1, 'frame_count': 2, 'effective_frame': 3}),
    'catalog_list_request': (9, {'kind': 0, 'bank': 1, 'start_slot': 2, 'max_entries': 3, 'expected_project': 4,
                                 'expected_media_epoch': 5}),
    'catalog_banks_request': (6, {'kind': 0, 'expected_project': 1, 'expected_media_epoch': 2}),
    'catalog_header': (10, {'kind': 0, 'active_project': 1, 'bank': 2, 'media_epoch': 3, 'total_slots': 7,
                            'returned_count': 8, 'media_error': 9}),
    'catalog_banks_reply': (26, {'header': 0, 'bitmap': 10}),
    'pattern_library_source': (3, {'source_kind': 0, 'bank': 1, 'slot': 2}),
    'device_action_request': (5, {'session_generation': 0, 'action': 4}),
    'confirm': (17, {'confirm_token': 0, 'reason': 4, 'target': 5, 'kind': 6, 'bank': 7, 'slot_or_project': 8,
                     'observed_revision': 9, 'media_epoch': 13}),
    'confirm_decision_request': (9, {'session_generation': 0, 'confirm_token': 4, 'decision': 8}),
    'session_renew_request': (4, {'expected_generation': 0}),
    'pattern_status_reply': (175, {'selector': 0, 'playing': 3, 'editor': 12, 'staged': 21, 'queued': 30,
                                   'pending': 39, 'job': 40, 'working': 41, 'active_library': 169,
                                   'queued_library': 172}),
}


def crc16(data):
    """Bitwise CRC-16/CCITT-FALSE, independent of the production framing helpers."""
    crc = 0xFFFF
    for byte in data:
        crc ^= byte << 8
        for _ in range(8):
            crc = (crc << 1 ^ 0x1021 if crc & 0x8000 else crc << 1) & 0xFFFF
    return crc


def reference_frame(command, target, transaction, sequence, body):
    """Frame laid out directly from the protocol specification."""
    content = bytes((2, 1, 1, command, target, transaction & 0x7F, transaction >> 7, sequence & 0x7F,
                     sequence >> 7, len(body) & 0x7F, len(body) >> 7))
    for start in range(0, len(body), 7):
        group = body[start:start + 7]
        content += bytes((sum((byte >> 7) << index for index, byte in enumerate(group)),
                          *(byte & 0x7F for byte in group)))
    crc = crc16(content)
    return b'\xf0\x7d' + content + bytes((crc & 0x7F, crc >> 7 & 0x7F, crc >> 14)) + b'\xf7'


def sample_field(field):
    if field.kind == 'scalar':
        return {'B': 0xA5, 'H': 0xBEEF, 'I': 0xDEADBEEF, 'Q': 0x0123456789ABCDEF, 'f': 1.5}[field.arg]
    if field.kind == 'bytes':
        return bytes(0x80 | (index * 7 & 0x7F) for index in range(field.size))
    if field.kind == 'text':
        return ('Slate Editor Name 0123456789' * 4)[:field.size]
    if field.kind == 'tail':
        return bytes((0x81, 0x02, 0xF3, 0x00, 0xFF))
    if field.kind == 'entries':
        return [sample(field.arg), sample(field.arg)]
    return sample(field.arg) if field.count is None else [sample(field.arg) for _ in range(field.count)]


def sample(layout):
    return {field.name: sample_field(field) for field in LAYOUTS[layout].fields}


def wire_vectors():
    """Every command frames, packs and checksums every request and reply layout."""
    assert [record['code'] for record in WIRE['commands'].values()] == list(range(1, 23))
    assert sysex.REPLY_BIT == 0x40 and sysex.MAX_BODY == 192 and sysex.CHUNK == 188
    assert WIRE['stateful_commands'] == STATEFUL
    assert {name for name, record in WIRE['commands'].items() if record['usb_only']} == USB_ONLY
    assert {name: tuple(bounds) for name, bounds in WIRE['request_bounds'].items()} == REQUEST_BOUNDS
    assert WIRE['confirm_reasons'] == {'discard_sound': 1, 'discard_project': 2, 'overwrite_slot': 3,
                                       'enter_maintenance': 4, 'discard_capture': 5}
    assert WIRE['confirm_decisions'] == {'cancel': 0, 'confirm': 1}
    assert WIRE['commands']['confirm_decision']['group'] == 'original'
    assert WIRE['flags']['parameter_write_reply'] == {'coupled_changed': 0}
    assert WIRE['flags']['live_status_device'] == {'usb_audio_enabled': 0, 'usb_audio_reconnecting': 1,
                                                 'usb_audio_failed': 2, 'config_dirty': 3}
    assert WIRE['codes']['catalog_program_engine_mask'] == 0x0F
    assert LAYOUTS['asset_entry'].size == 19 and LAYOUTS['asset_list_request'].size == 6
    assert LAYOUTS['asset_list_reply'].size + WIRE['paging']['asset_list_max_count'] * LAYOUTS['asset_entry'].size == 159
    page = pack('asset_list_request', start_index=255, max_count=8, expected_media_epoch=0x78563412)
    assert page == struct.pack('<BBI', 255, 8, 0x78563412)
    edge_entry = pack('asset_entry', bank_number=255, kind=2, frame_count=32, name='SINGLE MAX')
    assert len(edge_entry) == 19 and edge_entry[:3] == bytes((255, 2, 32))
    assert shared_contracts.public_sysex_lines(WIRE)
    for name, (size, fields) in SPEC_LAYOUTS.items():
        layout = LAYOUTS[name]
        assert layout.size == size, name
        assert {field.name: field.offset for field in layout.fields if field.name in fields} == fields, name
    for name, record in WIRE['commands'].items():
        code, target = record['code'], TARGETS[record['targets'][0]]
        for direction, layouts, bit, lead in (('request', record['request'], 0, b''),
                                              ('reply', record['reply'] or (), sysex.REPLY_BIT, b'\x00')):
            for layout in layouts:
                values = sample(layout)
                body = lead + pack(layout, **values)
                assert len(body) <= sysex.MAX_BODY, (name, layout)
                wire = frame(code | bit, target, 0x1234, 5, body)
                assert wire == reference_frame(code | bit, target, 0x1234, 5, body), (name, direction, layout)
                assert len(wire) <= 256 and all(byte < 0x80 for byte in wire[1:-1])
                assert decode(wire) == ((code | bit, target, 0x1234, 5), body)
                assert unpack(layout, body[len(lead):]) == values, (name, layout)
    # Largest bodies of each variable run fill the frame exactly.
    for command, layout, fixed in (('parameter_write', 'parameter_write_request', 16),
                                   ('import_chunk', 'import_chunk_request', 4)):
        values = sample(layout)
        values[LAYOUTS[layout].fields[-1].name] = bytes(0x80 | index for index in range(sysex.MAX_BODY - fixed))
        body = pack(layout, **values)
        assert len(body) == sysex.MAX_BODY == REQUEST_BOUNDS[command][1]
        assert decode(frame(COMMANDS[command], TARGETS['a'], 1, body=body))[1] == body
    status_body = bytes((WIRE['statuses']['confirm'],)) + pack('confirm', **sample('confirm'))
    assert decode(frame(COMMANDS['import_commit'] | sysex.REPLY_BIT, TARGETS['a'], 9, body=status_body))[1] == status_body
    for bad in (0, 0x4000):
        try:
            frame(1, TARGETS['device'], bad)
        except ValueError:
            pass
        else:
            raise AssertionError('out-of-range transaction accepted')
    try:
        frame(1, TARGETS['device'], 1, body=bytes(sysex.MAX_BODY + 1))
    except ValueError:
        pass
    else:
        raise AssertionError('oversize public SysEx body accepted')
    # Pinned frames: identify request and a session renewal for generation 0x12345678.
    assert frame(COMMANDS['identify'], TARGETS['device'], 1).hex() == IDENTIFY_FRAME
    renew = frame(COMMANDS['session_renew'], TARGETS['device'], 2, body=pack('session_renew_request',
                                                                            expected_generation=0x12345678))
    assert renew.hex() == RENEW_FRAME and decode(renew)[1] == bytes.fromhex('78563412')
    corrupt = bytearray(renew)
    corrupt[-3] ^= 1
    try:
        decode(bytes(corrupt))
    except ValueError:
        pass
    else:
        raise AssertionError('corrupt CRC accepted')
    # Text fields pad with NUL (including empty slots), reject non-printable bytes and unpack strips padding.
    assert pack('catalog_pattern_entry', slot=1, flags=0x80, name='AB')[2:] == b'AB' + bytes(13)
    assert unpack('catalog_pattern_entry', pack('catalog_pattern_entry', slot=1, flags=0x80, name='AB'))['name'] == 'AB'
    empty_slot = pack('catalog_pattern_entry', slot=1, flags=0, name='')
    assert empty_slot[2:] == bytes(15) and unpack('catalog_pattern_entry', empty_slot)['name'] == ''
    for bad in ('x' * 16, 'tab\t', 'a\x00b'):
        try:
            pack('catalog_pattern_entry', slot=1, flags=0, name=bad)
        except ValueError:
            continue
        raise AssertionError('invalid text field accepted')


def guard_vectors():
    """Guards and confirmation tokens occupy their documented positions and survive 7-bit packing."""
    for guard_a, guard_b in ((0, 0), (0xFFFFFFFF, 0xFFFFFFFF), (0x80000001, 0x7F7F7F7F)):
        body = pack('parameter_write_request', session_generation=0xCAFEBABE, address=0x4005, guard_a=guard_a,
                    guard_b=guard_b, codec=2, length=3, value=b'\x81\x02\xff')
        assert struct.unpack_from('<IHIIBB', body) == (0xCAFEBABE, 0x4005, guard_a, guard_b, 2, 3)
        assert body[16:] == b'\x81\x02\xff' and len(body) == 19
        assert decode(frame(COMMANDS['parameter_write'], TARGETS['device'], 3, body=body))[1] == body
    token = pack('confirm_decision_request', session_generation=1, confirm_token=0xF00DFACE, decision=1)
    assert token == struct.pack('<IIB', 1, 0xF00DFACE, 1)
    confirm = pack('confirm', confirm_token=0xF00DFACE, reason=WIRE['confirm_reasons']['enter_maintenance'],
                   target=TARGETS['device'], kind=0, bank=0, slot_or_project=0, observed_revision=0, media_epoch=9)
    assert confirm == struct.pack('<IBBBBBII', 0xF00DFACE, 4, 0, 0, 0, 0, 0, 9) and len(confirm) == 17
    program = pack('library_program_named', header=dict(session_generation=5, kind=1, action=3,
                                                         expected_project=3, expected_media_epoch=0xAABBCCDD),
                   bank=3, slot=128, expected_sound_incarnation=6, expected_sound_revision=7,
                   name='Twenty Characters 00')
    assert len(program) == 41 and tuple(program[11:13]) == (3, 128) and program[21:] == b'Twenty Characters 00'[:20]


def forbidden_symbols_absent():
    """The commands, flags and client calls outside the editor contract are absent."""
    for name in FORBIDDEN_SOURCES:
        text = (ROOT / name).read_text(encoding='utf-8')
        assert not FORBIDDEN_SYMBOLS.search(text), (name, FORBIDDEN_SYMBOLS.search(text).group())
    assert not {'pattern_action', 'sequencer_status'} & set(COMMANDS)
    assert not any(hasattr(Client, name) for name in ('pattern_action', 'sequencer_status'))
    assert COMMANDS['library_action'] == 10 and COMMANDS['live_status'] == 12


def walk_keys(value):
    if isinstance(value, dict):
        for key, item in value.items():
            yield key
            yield from walk_keys(item)
    elif isinstance(value, list):
        for item in value:
            yield from walk_keys(item)


def catalog_vectors():
    """The host catalog is canonical, deterministic and bound to the digest embedded in firmware."""
    path = ROOT / editor_catalog.CATALOG_PATH
    raw = path.read_bytes()
    catalog = json.loads(raw)
    assert set(catalog) == CATALOG_KEYS and b'\r' not in raw and raw.endswith(b'}\n')
    assert raw == (json.dumps(catalog, sort_keys=True, separators=(',', ':'), ensure_ascii=False) + '\n').encode()
    assert not FORBIDDEN_CATALOG_KEYS & set(walk_keys(catalog))
    header = (ROOT / editor_catalog.HEADER_PATH).read_text(encoding='utf-8')
    embedded = bytes(int(value, 16) for value in re.findall(r'0x([0-9a-f]{2})', header))
    assert len(embedded) == 32 and embedded == editor_catalog.generated_digest()
    assert catalog['wire']['chunk_bytes'] == 188 and catalog['wire']['max_body_bytes'] == 192
    # Per-kind portable Pattern maxima and the Program maximum bound every SLPO transfer.
    limits = json.loads((ROOT / 'firmware/generated/parameters/preset_limits.json').read_text(encoding='utf-8'))
    assert catalog['program_categories'] == limits['program_categories']
    kinds = {kind['key']: kind['portable_max_bytes'] for kind in catalog['pattern_kinds']}
    assert kinds == {kind['key']: kind['portable_max_bytes'] for kind in limits['pattern_kinds']}
    assert max(kinds.values()) == limits['pattern_portable_max_bytes'] == WIRE['transfer_max_bytes']['pattern']
    assert catalog['wire']['transfer_max_bytes']['program'] == limits['program_portable_max_bytes']
    assert set(catalog['catalog_kinds']) == {'program', 'project', *kinds}
    # The USB-only scalar band lies above every NRPN address.
    scalars = catalog['device_parameters']
    first, count = WIRE['public_scalar_band']['first'], WIRE['public_scalar_band']['count']
    assert first == 0x4000 and count == 0x100 and first > NRPN_NULL_ADDRESS
    assert [row['address'] for row in scalars] == list(range(first, first + len(scalars)))
    assert sum(row['scope'] == 'device' for row in scalars) == 22 and sum(row['scope'] == 'timbre' for row in scalars) == 4
    assert {'output.mode', 'output.master_gain', 'transport.clock_source', 'transport.launch', 'preset.startup_project',
            'system.screensaver', 'midi.receive_channel', 'midi.program_receive',
            'midi.pattern_receive'} <= {row['name'] for row in scalars}
    pattern_receive = next(row for row in scalars if row['name'] == 'midi.pattern_receive')
    assert pattern_receive['scope'] == 'timbre'
    nrpn = catalog['nrpn_parameters']
    assert nrpn and max(row['address'] + row['span'] - 1 for row in nrpn) < NRPN_NULL_ADDRESS
    assert not {row['name'] for row in scalars} & {row['parameter'] for row in nrpn}
    assert catalog['permissions']['commands']['panel'] == {'group': 'editor', 'usb_only': True}
    assert catalog['permissions']['commands']['confirm_decision'] == {'group': 'original', 'usb_only': True}
    # Verify schema-level public scalar isolation and documentation-boundary rules directly.
    assert parameter_surface_checks.check_public_scalar_bands(*parameters.inputs()) == 11
    assert parameter_surface_checks.check_documentation_output_boundary() == 2
    # Two clean generations are byte-identical to the committed artifacts.
    with tempfile.TemporaryDirectory() as first_root, tempfile.TemporaryDirectory() as second_root:
        for root in (first_root, second_root):
            parameters.generate(output_root=root)
        outputs = [(Path(root) / editor_catalog.CATALOG_PATH).read_bytes() for root in (first_root, second_root)]
        assert outputs[0] == outputs[1] == raw
        assert (Path(first_root) / editor_catalog.HEADER_PATH).read_bytes() == \
            (ROOT / editor_catalog.HEADER_PATH).read_bytes()


def definition_rejections():
    """Malformed wire definitions fail before any artifact is produced."""
    original = json.loads((ROOT / shared_contracts.MIDI_DEFINITION).read_text(encoding='utf-8'))
    with tempfile.TemporaryDirectory() as directory:
        root = Path(directory)
        for relative in (shared_contracts.MIDI_DEFINITION, Path('definitions/parameters/parameters.json'),
                         Path('definitions/platform/display.json'),
                         Path('firmware/generated/parameters/preset_limits.json')):
            (root / relative).parent.mkdir(parents=True, exist_ok=True)
            (root / relative).write_bytes((ROOT / relative).read_bytes())
        assert shared_contracts.public_sysex_definition(root)['chunk_bytes'] == 188

        def rejected(edit):
            data = deepcopy(original)
            edit(data['public_sysex'])
            (root / shared_contracts.MIDI_DEFINITION).write_text(json.dumps(data), encoding='utf-8')
            try:
                shared_contracts.public_sysex_definition(root)
            except ValueError:
                return
            raise AssertionError('malformed public SysEx definition accepted')

        rejected(lambda d: d['commands']['abort'].update(code=d['commands']['panel']['code']))
        rejected(lambda d: d['commands']['identify'].update(request=['missing_layout']))
        rejected(lambda d: d['commands']['identify'].update(group='unknown_group'))
        rejected(lambda d: d['commands']['identify'].update(group='original'))
        rejected(lambda d: d['commands']['confirm_decision'].update(group='editor'))
        rejected(lambda d: d['layouts'].update(session=[['session_generation', 'u16']]))
        rejected(lambda d: d['layouts'].update(abort_late=[['x', 'u8'], ['session_generation', 'u32']]) or
                 d['commands']['abort'].update(request=['abort_late']))
        rejected(lambda d: d['layouts'].update(export_chunk_reply=[['data', 'bytes:*'], ['after', 'u8']]))
        rejected(lambda d: d['flags'].pop('parameter_write_reply'))
        rejected(lambda d: d['codes'].pop('catalog_program_engine_mask'))
        rejected(lambda d: d['layouts'].update(library_program_named=[
            *d['layouts']['library_program_named'][:-1], ['name', 'text:21']]))
        rejected(lambda d: d['public_scalar_band'].update(first=0x3FFF))
        rejected(lambda d: d['paging']['catalog_list_max_entries'].update(program=9))
        rejected(lambda d: d['paging'].update(asset_list_max_count=9))
        rejected(lambda d: d['library_families']['program']['actions']['save'].update(code=0))
        rejected(lambda d: d.update(unknown_pattern_action_flags={'confirm': 1}))
        rejected(lambda d: d['sequencer_usb_actions'].update(capture_arm=0))
    for bad in ({'x': 'u8*0'}, {'x': 'u128'}, {'x': 'text:*'}, {'x': 'missing*2'}):
        try:
            wire_layouts.compile_layouts({'bad': [[name, kind] for name, kind in bad.items()]})
        except ValueError:
            continue
        raise AssertionError('invalid layout type accepted')


class OutgoingFixture:
    def __init__(self):
        self.frames = []

    def sysex(self, wire):
        self.frames.append(wire)


class ClientFixture(Client):
    def __init__(self):
        super().__init__(None, OutgoingFixture())
        self.requests = []
        self.completions = []
        self.digest = editor_catalog.generated_digest()
        self.export_data = bytes(index & 0xFF for index in range(WIRE['transfer_max_bytes']['pattern']))
        self.panel_cells = ('TOOLS' + ' ' * 75).encode('ascii')
        self.asset_epoch = 7
        self.asset_pages_served = 0
        self.asset_swap_after = None
        self.asset_banks = [dict(bank_number=number, kind=1 + number % 2, frame_count=16, name=f'Bank{number:03d}')
                            for number in (0, 2, 127, 128, 255)]

    def request(self, command, target, transaction=None, sequence=0, body=b'', timeout=None):
        if transaction is None:
            transaction = self.next_id()
        self.requests.append((command, target, transaction, sequence, body))
        if command == 'sequencer_action':
            return 'staged', pack('sequencer_action_reply', resulting_phrase_identity=42)
        if command == 'parameter_write':
            parsed = unpack('parameter_write_request', body)
            if parsed['address'] == 0x4000 and parsed['guard_a'] == 99:
                return 'confirm', pack('confirm', confirm_token=0x11223344, reason=1, target=TARGETS[target],
                                       kind=0, bank=0, slot_or_project=0, observed_revision=5, media_epoch=6)
            return 'ok', pack('parameter_write_reply', flags=1, codec=parsed['codec'], length=parsed['length'],
                              value=parsed['value'])
        if command == 'catalog_list' and len(body) == LAYOUTS['catalog_banks_request'].size:
            req = unpack('catalog_banks_request', body)
            header = dict(kind=req['kind'], active_project=req['expected_project'], bank=0,
                          media_epoch=req['expected_media_epoch'], total_slots=128, returned_count=2, media_error=0)
            return 'ok', pack('catalog_banks_reply', header=header, bitmap=bytes((0x01, 0, 0x02)) + bytes(13))
        if command == 'catalog_list':
            req = unpack('catalog_list_request', body)
            header = dict(kind=req['kind'], active_project=req['expected_project'], bank=req['bank'],
                          media_epoch=req['expected_media_epoch'], total_slots=16 if req['kind'] == 2 else 128,
                          returned_count=1, media_error=0)
            if req['kind'] == 2:
                return 'ok', pack('catalog_project_reply', header=header,
                                  entries=[dict(project=req['start_slot'], flags=0x01, reserved=0)])
            if req['kind'] == 1:
                return 'ok', pack('catalog_program_reply', header=header,
                                  entries=[dict(slot=req['start_slot'], flags_engine=0x81, name='CatalogProg', category=1)])
            return 'ok', pack('catalog_pattern_reply', header=header,
                              entries=[dict(slot=req['start_slot'], flags=0x80, name='CatalogPat')])
        if command == 'library_action':
            if body[4] == 2 and body[5] == 0:
                return 'confirm', pack('confirm', confirm_token=0xAABBCCDD, reason=4, target=TARGETS['device'],
                                       kind=2, bank=0, slot_or_project=body[11], observed_revision=0, media_epoch=1)
            return 'ok', b''
        if command == 'confirm_decision':
            parsed = unpack('confirm_decision_request', body)
            return ('ok' if parsed['decision'] == 1 else 'cancelled'), b''
        if command == 'device_action':
            parsed = unpack('device_action_request', body)
            if parsed['action'] == WIRE['device_actions']['enter_maintenance']:
                return 'confirm', pack('confirm', confirm_token=0x55667788, reason=5, target=TARGETS['device'],
                                       kind=0, bank=0, slot_or_project=0, observed_revision=1, media_epoch=1)
            return 'ok', b''
        return 'ok', b''

    def complete(self, command, target, transaction=None, sequence=0, body=b'', timeout=None):
        self.completions.append((command, target, transaction, sequence, body))
        if command == 'parameter_read':
            return pack('parameter_read_reply', count=1,
                        entries=pack('scalar_record', codec=2, length=4, value=struct.pack('<i', 7)))
        if command == 'export_begin':
            return pack('object_length', object_length=len(self.export_data))
        if command == 'export_chunk':
            offset = (sequence - 1) * sysex.CHUNK
            return self.export_data[offset:offset + sysex.CHUNK]
        if command == 'pattern_status':
            selector = unpack('pattern_selector', body)
            resident = dict(slot=0, incarnation=0, revision=0)
            return pack('pattern_status_reply', selector=selector, playing=resident, editor=resident,
                        staged=resident, queued=resident, pending=WIRE['pending_classes']['none'],
                        job=WIRE['statuses']['ok'],
                        working=[dict(incarnation=7 + index, revision=8) for index in range(16)],
                        active_library=dict(source_kind=0, bank=0, slot=0),
                        queued_library=dict(source_kind=0, bank=0, slot=0))
        if command == 'identify':
            limits = WIRE['transfer_max_bytes']
            kinds = sum(1 << kind for kind in sysex.PATTERN_KINDS.values())
            return pack('identify_reply', command_bitmap=(1 << len(COMMANDS)) - 1, max_body_bytes=sysex.MAX_BODY,
                        program_max_bytes=limits['program'], pattern_max_bytes=limits['pattern'],
                        pattern_kind_mask=kinds, feature_flags=0, catalog_sha256=self.digest,
                        session_generation=0x01020304)
        if command == 'session_renew':
            expected = unpack('session_renew_request', body)['expected_generation']
            return pack('session_renew_reply', session_generation=expected + 1)
        if command == 'live_status':
            reply = sample('live_status_reply')
            for index, timbre in enumerate(reply['timbre']):
                timbre.update(sound_incarnation=100 + index, sound_revision=200 + index,
                              phrase_identity=11 + 10 * index, source_steps=12 + 10 * index,
                              consumed_events=13 + 10 * index, sound_name='Program')
            return pack('live_status_reply', **reply)
        if command == 'panel':
            return self.panel_cells
        if command == 'asset_list':
            request = unpack('asset_list_request', body)
            self.asset_pages_served += 1
            if self.asset_pages_served == self.asset_swap_after:
                self.asset_epoch += 1
            start = request['start_index']
            assert request['expected_media_epoch'] == (7 if start else 0)
            scanned = min(request['max_count'], 256 - start)
            entries = [bank for bank in self.asset_banks if start <= bank['bank_number'] < start + scanned]
            return pack('asset_list_reply', media_epoch=self.asset_epoch, start_index=start, scanned_count=scanned,
                        returned_count=len(entries), entries=entries)
        if command in ('rom_dfu', 'reboot'):
            return b'\x12\x34\x56\x78'
        return b''


def ledger_continues_across_processes():
    from slate_tools.device import transaction_ledger as ledger

    class Port(OutgoingFixture):
        name = 'ledger-port'

    saved = ledger.LEDGER
    with tempfile.TemporaryDirectory() as directory:
        ledger.LEDGER = Path(directory) / 'ids.json'
        try:
            ledger.forget()
            first = Client(None, Port())
            ids = [first.next_id() for _ in range(ledger.RESERVE + 3)]
            assert ids == list(range(1, len(ids) + 1))
            # A second client in the process shares the counter; a new process resumes above the reserved ceiling.
            assert Client(None, Port()).next_id() == ids[-1] + 1
            ledger._used.clear()
            ledger._ceilings.clear()
            resumed = Client(None, Port()).next_id()
            assert resumed > ids[-1]
            # A device restart forgets the records.
            ledger.forget()
            assert Client(None, Port()).next_id() == 1
        finally:
            ledger.LEDGER = saved
            ledger._used.clear()
            ledger._ceilings.clear()


def client_requests():
    class BusyPage(Client):
        pending = None

        def request(self, command, target, transaction=None, **kwargs):
            assert command == 'asset_list' and transaction is not None
            if self.pending is None:
                self.pending = transaction
                return 'busy', b''
            assert transaction == self.pending
            return 'ok', pack('asset_list_reply', media_epoch=7, start_index=0, scanned_count=1,
                              returned_count=0, entries=[])

    assert BusyPage(None, OutgoingFixture()).asset_list(0, 1)['scanned_count'] == 1
    client = ClientFixture()
    try:
        client.export('a')
    except ValueError:
        pass
    else:
        raise AssertionError('stateful request sent before identify')
    mask = client.verify_identity()
    assert mask and client.session_generation == 0x01020304
    client.digest = bytes(32)
    try:
        client.verify_identity()
    except ValueError:
        pass
    else:
        raise AssertionError('catalog fingerprint mismatch accepted')
    client.digest = editor_catalog.generated_digest()
    client.verify_identity()
    assert client.renew_session() == 0x01020305 and client.session_body() == pack('session', session_generation=0x01020305)
    client.verify_identity()

    for target in ('a', 'b'):
        client.export_data = bytes(WIRE['transfer_max_bytes']['program'])
        assert client.export(target) == client.export_data
        assert client.sound_guard(target) == (100 + 'ab'.index(target), 200 + 'ab'.index(target))
        client.upload(target, client.export_data, guard=client.sound_guard(target))
        assert client.completions[-1][0:2] == ('import_chunk', target)
        begin = next(call for call in reversed(client.completions) if call[0] == 'import_begin')
        assert unpack('import_begin_sound_request', begin[4]) == dict(
            session_generation=0x01020304, expected_sound_incarnation=100 + 'ab'.index(target),
            expected_sound_revision=200 + 'ab'.index(target), object_length=len(client.export_data))
    try:
        client.upload('a', client.export_data)
    except ValueError:
        pass
    else:
        raise AssertionError('unguarded A/B import accepted')
    for command, _, _, _, body in client.completions:
        if command in ('export_begin', 'export_chunk', 'import_chunk', 'import_commit'):
            assert struct.unpack_from('<I', body)[0] == 0x01020304

    client.export_data = bytes(index & 0xFF for index in range(WIRE['transfer_max_bytes']['pattern']))
    status = client.pattern_status(sysex.ACID_PATTERN, 0, 1)
    assert status['working'][1] == {'incarnation': 7, 'revision': 8} and status['working'][16]['incarnation'] == 22
    assert status['pending'] == 'none' and status['job'] == 'ok' and status['playing'] is None
    selector = next(call for call in client.completions if call[0] == 'pattern_status')[4]
    assert len(selector) == LAYOUTS['pattern_selector'].size

    imported = bytes(WIRE['transfer_max_bytes']['pattern'])
    for key, record_kind in sysex.PATTERN_KINDS.items():
        assert client.export_pattern(key, 0, 1, 3, 4) == client.export_data
        begin = [call for call in client.completions if call[0] == 'export_begin'][-1]
        identity = unpack('export_begin_pattern_request', begin[4])['identity']
        assert identity == dict(kind=record_kind, timbre=0, slot=1, incarnation=3, revision=4)
        transaction = client.import_pattern(key, 0, 1, 3, 4, imported)
        assert client.completions[-1][0:4] == ('import_commit', 'pattern', transaction,
                                               -(-len(imported) // sysex.CHUNK) + 1)
        begin = next(call for call in client.completions if call[0] == 'import_begin' and call[2] == transaction)
        parsed = unpack('import_begin_pattern_request', begin[4])
        assert parsed['identity']['kind'] == record_kind and parsed['object_length'] == len(imported)
    try:
        client.export_pattern('unknown_pattern', 0, 1, 0, 0)
    except ValueError:
        pass
    else:
        raise AssertionError('unknown Pattern kind accepted')
    try:
        client.import_pattern(sysex.ACID_PATTERN, 0, 1, 3, 4, imported + b'\x00')
    except ValueError:
        pass
    else:
        raise AssertionError('oversize Pattern record accepted')

    live = client.live_status()
    assert live['timbre'][0]['phrase_identity'] == 11 and live['timbre'][0]['source_steps'] == 12
    assert live['timbre'][1]['consumed_events'] == 23 and live['timbre'][1]['sound_name'] == 'Program'
    status, identity = client.sequencer_action('insert_after', 1, 63, 11, transaction=12)
    assert (status, identity) == ('staged', 42)
    command, target, _, _, body = client.requests[-1]
    assert (command, target) == ('sequencer_action', 'shared')
    assert unpack('sequencer_action_request', body) == dict(
        session_generation=0x01020304, action=sysex.SEQUENCER_ACTIONS['insert_after'], timbre=1, index=63,
        expected_phrase_identity=11)
    client.sequencer_action('capture_arm', 0, 0, 0)
    assert client.requests[-1][4][4] == 16

    assert client.panel_frame() == client.panel_cells.decode('ascii')
    controls = sysex.panel_controls()
    assert client.panel_event(controls['encoder_delta'], 0, -2) == client.panel_cells.decode('ascii')
    assert unpack('panel_event', client.completions[-1][4]) == dict(kind=controls['encoder_delta'], control=0,
                                                                      value=0xFE)
    try:
        client.panel_event(controls['encoder_delta'], 0, 128)
    except ValueError:
        pass
    else:
        raise AssertionError('out-of-range panel delta accepted')
    for command_name in ('rom_dfu', 'reboot'):
        getattr(client, command_name)()
        header, body = decode(client.outgoing.frames[-1])
        assert header[0] == COMMANDS[command_name] and header[1] == TARGETS['device'] and body == b'\x12\x34\x56\x78'

    read_reply = client.parameter_read('device', 0x4000)
    assert read_reply == {'codec': 2, 'length': 4, 'value': struct.pack('<i', 7)}
    write_status, write_reply = client.parameter_write('device', 0x4000, 2, struct.pack('<i', 1), guard=(5, 0))
    assert write_status == 'ok' and write_reply == {'flags': 1, 'codec': 2, 'length': 4, 'value': struct.pack('<i', 1)}
    confirm_status, confirm_reply = client.parameter_write('device', 0x4000, 2, struct.pack('<i', 1), guard=(99, 0))
    assert confirm_status == 'confirm' and confirm_reply['confirm_token'] == 0x11223344

    assets = client.all_assets()
    assert assets['media_epoch'] == 7 and [b['bank_number'] for b in assets['banks']] == [0, 2, 127, 128, 255]
    assert client.asset_pages_served == 32
    client.asset_pages_served = 0
    client.asset_swap_after = 2
    try:
        client.all_assets()
    except ValueError:
        pass
    else:
        raise AssertionError('pages of two media were merged')

    client.sequencer_action('transport_start')
    assert unpack('sequencer_action_request', client.requests[-1][4])['timbre'] == WIRE['codes']['capture_owner_none']
    proj_cat = client.catalog_list('project', 0, 16, expected_project=0, expected_media_epoch=1)
    assert proj_cat['entries'][0]['flags'] == 0x01
    prog_cat = client.catalog_list('program', 1, 7, expected_project=0, expected_media_epoch=1)
    assert prog_cat['entries'][0]['name'] == 'CatalogProg'
    assert prog_cat['entries'][0]['category'] == 1
    pat_cat = client.catalog_list(sysex.ACID_PATTERN, 1, 10, bank=17, expected_project=0, expected_media_epoch=1)
    assert pat_cat['entries'][0]['name'] == 'CatalogPat' and pat_cat['header']['bank'] == 17
    banks = client.catalog_banks(sysex.ACID_PATTERN, expected_project=0, expected_media_epoch=1)
    assert banks['banks'] == [0, 17] and banks['header']['returned_count'] == 2
    assert client.library_program('a', 'save', 128, bank=3, guard=(100, 200), name='Twenty Char Program!',
                                  expected_project=0, expected_media_epoch=1) == ('ok', b'')
    saved = unpack('library_program_named', client.requests[-1][4])
    assert (saved['bank'], saved['slot']) == (3, 128)
    assert client.catalog_banks('program', expected_project=0, expected_media_epoch=1)['header']['kind'] == 1
    st, cf = client.library_project('load', 2, expected_project=0, expected_media_epoch=1)
    assert st == 'confirm' and cf['confirm_token'] == 0xAABBCCDD and cf['reason'] == 4
    assert client.confirm_decision('device', cf['confirm_token'], True) == ('ok', b'')
    assert client.confirm_decision('device', cf['confirm_token'], False) == ('cancelled', b'')
    assert client.library_pattern('save_as', sysex.ACID_PATTERN, 0, 1, 7, 8, catalog_bank=3, catalog_slot=2,
                                  name='AcidPatternName', expected_project=0, expected_media_epoch=1) == ('ok', b'')
    assert unpack('library_pattern_named', client.requests[-1][4])['bank'] == 3

    assert client.device_action('panic') == ('ok', b'')
    assert client.device_action('save_config') == ('ok', b'')
    m_status, m_confirm = client.device_action('enter_maintenance')
    assert m_status == 'confirm' and m_confirm['confirm_token'] == 0x55667788 and m_confirm['reason'] == 5
    client.confirm_maintenance(m_confirm['confirm_token'])
    header, body = decode(client.outgoing.frames[-1])
    assert header[0] == COMMANDS['confirm_decision'] and header[1] == TARGETS['device']
    assert unpack('confirm_decision_request', body)['confirm_token'] == 0x55667788


def generated_headers_compile():
    """Generated public SysEx and editor catalog headers compile cleanly under C++17 with no symbol collisions."""
    profile = toolchain.compiler_profile('host')
    includes = ['-I' + str(ROOT / path) for path in (
        'firmware/generated/common', 'firmware/generated/midi', 'firmware/generated/parameters')]
    compiler = [toolchain.tool('SLATE_HOST_CXX'), *profile['cxxFlags'],
                *toolchain.load_lock()['commonCompileFlags'], *includes]
    probe = '\n'.join((
        '#include "public_sysex_format.h"',
        '#include "editor_catalog.h"',
        'using namespace slate::public_sysex;',
        'using namespace slate::editor_catalog;',
        'static_assert(chunk_bytes == 188u);',
        'static_assert(export_chunk_reply_bytes == 0u);',
        'static_assert(command_group(Command::confirm_decision) == original_permission_group);',
        'static_assert(command_group(Command::confirm_decision) == 0u);',
        'static_assert(parameter_write_reply_coupled_changed_mask == 1u);',
        'static_assert(live_status_device_usb_audio_enabled_mask == 1u);',
        'static_assert(live_status_device_usb_audio_reconnecting_mask == 2u);',
        'static_assert(live_status_device_usb_audio_failed_mask == 4u);',
        'static_assert(live_status_device_config_dirty_mask == 8u);',
        'static_assert(catalog_program_engine_mask == 0x0Fu);',
        'static_assert(sizeof(sha256) == 32u);',
        'static_assert(scalar_count == 26u);',
        'static_assert(find_scalar(0x3FFFu) == nullptr);',
        'static_assert(find_scalar(0x4000u)->parameter == SLATE_PARAMETER_OUTPUT_MODE);',
        'static_assert(find_scalar(0x4000u)->scope == ScalarScope::device);',
        'static_assert(find_scalar(0x4013u)->parameter == SLATE_PARAMETER_MIDI_RECEIVE_CHANNEL);',
        'static_assert(find_scalar(0x4013u)->scope == ScalarScope::timbre);',
        'static_assert(find_scalar(0x4015u)->parameter == SLATE_PARAMETER_MIDI_PATTERN_RECEIVE);',
        'static_assert(find_scalar(0x4016u)->parameter == SLATE_PARAMETER_TRANSPORT_LAUNCH);',
        'static_assert(find_scalar(0x4016u)->scope == ScalarScope::device);',
        'static_assert(find_scalar(0x401Au) == nullptr);',
        '',
    ))
    with tempfile.TemporaryDirectory() as directory:
        source = Path(directory) / 'probe.cpp'
        source.write_text(probe, encoding='utf-8')
        toolchain.run([*compiler, '-fsyntax-only', str(source)], capture=True)


def run():
    wire_vectors()
    guard_vectors()
    forbidden_symbols_absent()
    definition_rejections()
    catalog_vectors()
    client_requests()
    ledger_continues_across_processes()
    generated_headers_compile()
    print('PASS public SysEx wire vectors, editor catalog, generated C++ headers and typed client requests')
