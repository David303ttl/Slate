# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Shared display geometry and MIDI scalar representation."""
from pathlib import Path

from slate_tools.common.files import read_json
from slate_tools.common.generated_artifacts import synchronize
from slate_tools.common.licensing import licensed_artifacts
from slate_tools.common.paths import PRESET_LIMITS, ROOT, USB_DEFINITION as USB_DEFINITION_PATH
from slate_tools.generation import wire_layouts

DIRECTORY = Path('firmware/generated/common')
DISPLAY_DEFINITION = Path('definitions/platform/display.json')
MIDI_DEFINITION = Path('definitions/midi/wire.json')
USB_DEFINITION = USB_DEFINITION_PATH.relative_to(ROOT)
USB_NAME_CHARACTERS = 126
LOCKED_DISPLAY_COLUMNS = 20
LOCKED_DISPLAY_ROWS = 4
LOCKED_MIDI_DATA_BITS = 7
PARAMETER_CONTROLLERS = {
    'data_entry_msb', 'data_entry_lsb', 'data_increment', 'data_decrement',
    'nrpn_lsb', 'nrpn_msb', 'rpn_lsb', 'rpn_msb', 'reset_all_controllers',
}
PROTOCOL_CONTROLLERS = {
    'bank_select_msb', 'mod_wheel', 'breath', 'expression',
    'bank_select_lsb', 'sustain', 'all_sound_off', 'all_notes_off', 'omni_on',
}
RECALL_LIBRARIES = ('program', 'acid_pattern', 'linear_pattern', 'euclidean_pattern')
ORIGINAL_GROUP = 'original'
REQUIRED_FLAG_TABLES = {
    'identify_features', 'parameter_write_reply', 'live_status_device', 'live_status_state',
    'live_status_capture', 'catalog_project', 'catalog_slot',
}


def display_geometry(root=ROOT):
    data = read_json(root / DISPLAY_DEFINITION)
    if (set(data) != {'schema', 'columns', 'rows'} or type(data['schema']) is not int
            or data['schema'] != 1 or any(type(data[key]) is not int for key in ('columns', 'rows'))
            or (data['columns'], data['rows']) != (LOCKED_DISPLAY_COLUMNS, LOCKED_DISPLAY_ROWS)):
        raise ValueError('display geometry schema/dimensions')
    return data['columns'], data['rows']


def usb_names(root=ROOT):
    data = read_json(root / USB_DEFINITION)
    names = {key: value for key, value in data.items() if key != 'schema'}
    if data.get('schema') != 1 or set(names) != {'product_name', 'editor_cable_name'}:
        raise ValueError('USB names schema/fields')
    for key, name in names.items():
        if (type(name) is not str or not 0 < len(name) <= USB_NAME_CHARACTERS or not name.isascii()
                or not name.isprintable() or set(name) & set('"\'\\')):
            raise ValueError(f'USB {key} must be printable ASCII without quotes or backslashes')
    return names


def usb_names_header(names):
    lines = ['/* Generated from definitions/platform/usb.json. Do not edit. */',
             '#ifndef SLATE_GENERATED_USB_NAMES_H', '#define SLATE_GENERATED_USB_NAMES_H', '#include <stdint.h>']
    for key, name in names.items():
        symbol = f'SLATE_USB_{key.upper()}'
        encoded = ','.join(f"'{character}',0" for character in name)
        lines += [f'#define {symbol} "{name}"', f'#define {symbol}_UTF16LE {encoded}',
                  f'#define {symbol}_UTF16LE_BYTES UINT32_C({len(name.encode("utf-16-le"))})']
    return '\n'.join([*lines, '#endif', ''])


def midi_wire_definition(root=ROOT):
    data = read_json(root / MIDI_DEFINITION)
    if (set(data) != {'schema', 'data_bits', 'parameter_controllers', 'protocol_controllers',
                      'recall_libraries', 'public_sysex'} or
            type(data['schema']) is not int or data['schema'] != 1 or
            type(data['data_bits']) is not int or data['data_bits'] != LOCKED_MIDI_DATA_BITS):
        raise ValueError('MIDI wire scalar representation')
    controllers = data['parameter_controllers']
    protocol = data['protocol_controllers']
    recall = data['recall_libraries']
    if (type(controllers) is not dict or set(controllers) != PARAMETER_CONTROLLERS or
            not all(type(cc) is int and 0 <= cc < 1 << data['data_bits'] for cc in controllers.values()) or
            len(set(controllers.values())) != len(controllers)):
        raise ValueError('MIDI parameter controller assignments')
    if (type(protocol) is not dict or set(protocol) != PROTOCOL_CONTROLLERS or
            not all(type(cc) is int and 0 <= cc < 1 << data['data_bits'] for cc in protocol.values()) or
            len(set(protocol.values())) != len(protocol) or
            set(protocol.values()) & set(controllers.values())):
        raise ValueError('MIDI protocol controller assignments')
    if (type(recall) is not dict or set(recall) != set(RECALL_LIBRARIES) or
            not all(type(code) is int and 0 <= code < 1 << data['data_bits'] for code in recall.values()) or
            len(set(recall.values())) != len(recall)):
        raise ValueError('MIDI recall library assignments')
    return data


def _unique_codes(table, label, limit, *, first=0):
    values = list(table.values()) if isinstance(table, dict) else None
    if (not values or len(set(values)) != len(values) or
            any(type(value) is not int or not first <= value < limit for value in values)):
        raise ValueError(f'public SysEx {label}')
    return table


def _locked_layouts(layouts, columns, rows):
    locked = {'session': 4, 'reset_token': 4, 'pattern_selector': 3, 'pattern_identity': 11, 'confirm': 17,
              'identify_reply': 62, 'pattern_status_reply': 175, 'live_status_header': 31,
              'asset_selection': 4, 'live_status_timbre': 69, 'live_status_reply': 169, 'usb_audio_reply': 3,
              'panel_event': 3, 'panel_reply': columns * rows, 'asset_entry': 19,
              'catalog_header': 10, 'catalog_project_entry': 4, 'catalog_banks_request': 6,
              'catalog_banks_reply': 26, 'pattern_library_source': 3, 'catalog_program_entry': 23,
              'catalog_pattern_entry': 17, 'sequencer_action_request': 11, 'import_begin_sound_request': 16,
              'import_begin_pattern_request': 19, 'library_program': 21, 'library_program_named': 41,
              'library_project': 12, 'library_pattern': 22, 'library_pattern_slot': 24,
              'library_pattern_named': 39, 'device_action_request': 5, 'confirm_decision_request': 9,
              'session_renew_request': 4, 'catalog_list_request': 9, 'asset_list_request': 6}
    if {name: layouts[name].size for name in locked} != locked:
        raise ValueError('public SysEx layout sizes')


def _text_bytes(layouts, layout, field):
    return next(item.size for item in layouts[layout].fields if item.name == field)


def public_sysex_definition(root=ROOT, limits=None):
    """Validate the public SysEx definition; `limits` replaces the generated preset limits read from `root`."""
    data = midi_wire_definition(root)['public_sysex']
    expected = {
        'manufacturer', 'model', 'device', 'version', 'reply_bit', 'max_body_bytes', 'session_generation_bytes',
        'transfer_max_sources', 'idle_timeout_us', 'absolute_timeout_us', 'receipt_timeout_us',
        'reset_token_timeout_us', 'confirm_timeout_us', 'reply_defer_timeout_us', 'public_scalar_band',
        'targets', 'statuses', 'commands', 'layouts', 'library_families', 'pending_classes',
        'sequencer_action_parameter', 'sequencer_usb_actions', 'device_actions', 'confirm_decisions',
        'confirm_reasons', 'flags', 'codes', 'paging',
    }
    if set(data) != expected:
        raise ValueError('public SysEx schema fields')
    transfer_sources = data['transfer_max_sources']
    if transfer_sources != {'program': 'program_portable_max_bytes', 'pattern': 'pattern_portable_max_bytes'}:
        raise ValueError('public SysEx transfer bounds')
    if limits is None:
        limits = read_json(root / PRESET_LIMITS.relative_to(ROOT))
    if any(type(limits.get(source)) is not int or limits[source] <= 0 for source in transfer_sources.values()):
        raise ValueError('public SysEx transfer bound source')
    data['transfer_max_bytes'] = {kind: limits[source] for kind, source in transfer_sources.items()}
    # A Pattern identity names its kind by the record kind byte of the generated Pattern kind table.
    kinds = {entry['key']: entry['kind'] for entry in limits['pattern_kinds']}
    if (not kinds or len(set(kinds.values())) != len(kinds) or
            any(type(kind) is not int or not 0 < kind < 32 for kind in kinds.values())):
        raise ValueError('public SysEx Pattern kinds')
    data['pattern_kinds'] = kinds
    manufacturer = data['manufacturer']
    if (len(manufacturer) not in (1, 3) or (manufacturer[0] == 0) != (len(manufacturer) == 3)
            or any(type(value) is not int or not 0 <= value < 128 for value in manufacturer)
            or manufacturer == [125] and data['model'] == 1):
        raise ValueError('public SysEx identity')
    size = data['max_body_bytes']
    if not 0 < size <= 192 or size + (size + 6) // 7 + len(manufacturer) + 16 > 256:
        raise ValueError('public SysEx frame size')
    _unique_codes(data['targets'], 'targets', 128)
    _unique_codes(data['statuses'], 'statuses', 128)
    if data['pending_classes'] != {'none': 0, 'content': 1, 'structural': 2}:
        raise ValueError('public SysEx publication classes')
    for key in ('sequencer_usb_actions', 'device_actions', 'confirm_decisions', 'confirm_reasons'):
        _unique_codes(data[key], key, 256)
    layouts = data['compiled'] = wire_layouts.compile_layouts(data['layouts'])
    columns, rows = display_geometry(root)
    _locked_layouts(layouts, columns, rows)
    commands = data['commands']
    if (type(commands) is not dict or sorted(record['code'] for record in commands.values()) !=
            list(range(1, len(commands) + 1)) or len(commands) >= data['reply_bit']):
        raise ValueError('public SysEx commands')
    parameters = read_json(root / Path('definitions/parameters/parameters.json'))
    midi_groups = data['midi_groups'] = parameters['midi_groups']
    stateful, unbound = set(), set()
    data['request_bounds'], data['reply_bounds'] = {}, {}
    for name, record in commands.items():
        valid_group = (record['group'] == ORIGINAL_GROUP if name == 'confirm_decision'
                       else record['group'] in midi_groups)
        if (set(record) - {'confirm'} != {'code', 'group', 'usb_only', 'targets', 'request', 'reply'} or
                not valid_group or type(record['usb_only']) is not bool or
                type(record.get('confirm', False)) is not bool or not record['targets'] or
                not set(record['targets']) <= set(data['targets']) or not record['request'] or
                not set(record['request']) <= set(layouts)):
            raise ValueError(f'public SysEx command: {name}')
        requests = [wire_layouts.bounds(layouts, layout, size) for layout in record['request']]
        replies = [wire_layouts.bounds(layouts, layout, size - 1) for layout in record['reply'] or ()]
        data['request_bounds'][name] = [min(low for low, _ in requests), max(high for _, high in requests)]
        data['reply_bounds'][name] = ([min(low for low, _ in replies), max(high for _, high in replies)]
                                      if replies else [0, size - 1])
        if record['reply'] is not None and not set(record['reply']) <= set(layouts):
            raise ValueError(f'public SysEx command reply: {name}')
        for layout in record['request']:
            leaves = wire_layouts.leaves(layouts, layout)
            sessions = [(offset, field.size) for _, offset, field in leaves if field.name == 'session_generation']
            if sessions not in ([], [(0, data['session_generation_bytes'])]):
                raise ValueError(f'public SysEx session position: {layout}')
            (stateful if sessions else unbound).add(name)
    if stateful & unbound:
        raise ValueError('public SysEx session binding: ' + ', '.join(sorted(stateful & unbound)))
    # Every request of a stateful command opens with the session generation.
    data['stateful_commands'] = sorted(stateful, key=lambda name: commands[name]['code'])
    data['chunk_bytes'] = size - layouts['import_chunk_request'].fields[0].size
    if (commands['import_chunk']['request'] != ['import_chunk_request'] or
            layouts['import_chunk_request'].fields[0].size != data['session_generation_bytes']):
        raise ValueError('public SysEx chunk')
    for name in ('rom_dfu', 'reboot'):
        record = commands[name]
        if (record['group'] != 'editor' or record['request'] != ['empty', 'reset_token'] or
                record['reply'] != ['reset_token']):
            raise ValueError(f'public SysEx {name} reset')
    if (type(data['reset_token_timeout_us']) is not int or
            not 0 < data['reset_token_timeout_us'] <= data['idle_timeout_us']):
        raise ValueError('public SysEx reset token')
    if (commands['usb_audio']['group'] != 'editor' or data['request_bounds']['usb_audio'] != [0, 1] or
            not commands['panel']['usb_only'] or data['request_bounds']['panel'] != [0, 3]):
        raise ValueError('public SysEx USB Audio and panel control')
    identity = layouts['pattern_identity'].fields[:3]
    if [(f.name, f.type) for f in identity] != [(f.name, f.type) for f in layouts['pattern_selector'].fields]:
        raise ValueError('public SysEx Pattern selector')
    names = {'program': limits['program_name_bytes'], 'pattern': limits['pattern_name_bytes']}
    for layout, field, label in (('library_program_named', 'name', 'program'),
                                 ('live_status_timbre', 'sound_name', 'program'),
                                 ('catalog_program_entry', 'name', 'program'),
                                 ('library_pattern_named', 'name', 'pattern'),
                                 ('catalog_pattern_entry', 'name', 'pattern')):
        if _text_bytes(layouts, layout, field) != names[label]:
            raise ValueError(f'public SysEx {label} name width: {layout}')
    families = data['library_families']
    library_layouts = set(commands['library_action']['request'])
    used, family_kinds = set(), []
    if set(families) != {'program', 'project', 'pattern'}:
        raise ValueError('public SysEx library families')
    for family, record in families.items():
        if (set(record) != {'kind', 'targets', 'usb_only', 'actions'} or type(record['usb_only']) is not bool or
                (record['kind'] is None) != (family == 'pattern') or not record['actions'] or
                not set(record['targets']) <= set(commands['library_action']['targets'])):
            raise ValueError(f'public SysEx library family: {family}')
        if record['kind'] is not None:
            family_kinds.append(record['kind'])
        _unique_codes({name: action['code'] for name, action in record['actions'].items()},
                      f'library actions: {family}', 256)
        for action in record['actions'].values():
            if (set(action) - {'usb_only'} != {'code', 'request'} or action['request'] not in library_layouts or
                    layouts[action['request']].fields[0].arg != 'library_header'):
                raise ValueError(f'public SysEx library action: {family}')
            used.add(action['request'])
    if used != library_layouts or len(set(family_kinds + list(kinds.values()))) != len(family_kinds) + len(kinds):
        raise ValueError('public SysEx library request layouts')
    action_parameter_name = data['sequencer_action_parameter']
    action_parameter = next((parameter for parameter in parameters['parameters']
                             if parameter['name'] == action_parameter_name), None)
    if (action_parameter_name != 'linear.structure_action' or action_parameter is None or
            action_parameter['owner'] != 'performance' or action_parameter['type'] != 'enum' or
            action_parameter['midi']['nrpn'] or not action_parameter['choices']):
        raise ValueError('public SysEx Sequencer action parameter')
    structure = {choice['name']: index for index, choice in enumerate(action_parameter['choices'])}
    if tuple(structure) != ('insert_before', 'insert_after', 'delete'):
        raise ValueError('public SysEx Sequencer structure actions')
    data['sequencer_actions'] = {**structure, **data['sequencer_usb_actions']}
    if len(set(data['sequencer_actions'].values())) != len(data['sequencer_actions']):
        raise ValueError('public SysEx Sequencer action codes')
    if set(data['flags']) != REQUIRED_FLAG_TABLES:
        raise ValueError('public SysEx flag tables')
    for table, bits in data['flags'].items():
        if (type(bits) is not dict or any(type(bit) is not int or not 0 <= bit < 32 for bit in bits.values())
                or len(set(bits.values())) != len(bits)):
            raise ValueError(f'public SysEx flags: {table}')
    fixed = data['codes']
    if (set(fixed) != {'media_status', 'capture_owner_none', 'catalog_program_engine_mask', 'morph_state'} or
            type(fixed['capture_owner_none']) is not int or
            type(fixed['catalog_program_engine_mask']) is not int or
            not 0 < fixed['catalog_program_engine_mask'] < 128):
        raise ValueError('public SysEx codes')
    _unique_codes(fixed['media_status'], 'media status codes', 256)
    _unique_codes(fixed['morph_state'], 'morph state codes', 256)
    paging = data['paging']
    if paging.get('asset_list_max_count') != 8:
        raise ValueError('public SysEx asset page size')
    entries = paging['catalog_list_max_entries']
    entry_layouts = {'project': 'catalog_project_entry', 'program': 'catalog_program_entry',
                     'pattern': 'catalog_pattern_entry'}
    if (set(paging) != {'asset_list_max_count', 'parameter_read_max_count', 'catalog_list_max_entries'} or
            set(entries) != set(entry_layouts) or
            not 0 < paging['parameter_read_max_count'] <= (size - 1) // layouts['parameter_address'].size or
            layouts['asset_list_reply'].size + paging['asset_list_max_count'] * layouts['asset_entry'].size > size - 1 or
            layouts['live_status_reply'].size > size - 1 or
            any(layouts['catalog_header'].size + count * layouts[entry_layouts[kind]].size > size - 1
                for kind, count in entries.items())):
        raise ValueError('public SysEx paging')
    band = data['public_scalar_band']
    if (set(band) != {'first', 'count'} or band['first'] != 1 << 2 * midi_data_bits(root) or
            not 0 < band['count'] <= 256 or band['first'] + band['count'] > 1 << 16):
        raise ValueError('public SysEx scalar band')
    return data


def _enum(name, table, rename=None):
    values = ', '.join(f'{(rename or {}).get(key, key)} = {value}' for key, value in table.items())
    return f'enum class {name} : uint8_t {{ {values} }};'


def _switch(signature, cases, default):
    lines = [signature, '    switch (value) {']
    lines += [f'    case {case}: return {result};' for case, result in cases]
    return lines + [f'    default: return {default};', '    }', '}']


def public_sysex_lines(sysex):
    """C++ namespace body: scalar limits, enums, layout offsets and per-command dispatch tables."""
    layouts, commands, families = sysex['compiled'], sysex['commands'], sysex['library_families']
    band = sysex['public_scalar_band']
    lines = ['inline constexpr uint8_t manufacturer[]{' + ', '.join(map(str, sysex['manufacturer'])) + '};']
    scalars = {key: value for key, value in sysex.items() if type(value) is int}
    scalars.update(chunk_bytes=sysex['chunk_bytes'], public_scalar_first=band['first'],
                   public_scalar_count=band['count'],
                   program_transfer_max_bytes=sysex['transfer_max_bytes']['program'],
                   pattern_transfer_max_bytes=sysex['transfer_max_bytes']['pattern'])
    lines += [f'inline constexpr uint32_t {key} = {value}u;' for key, value in scalars.items()]
    code_names = {'delete': 'delete_step'}
    lines += [_enum('Command', {name: record['code'] for name, record in commands.items()}),
              _enum('Target', sysex['targets']), _enum('Status', sysex['statuses']),
              _enum('PendingClass', sysex['pending_classes']),
              _enum('ProgramAction', {name: action['code'] for name, action in families['program']['actions'].items()}),
              _enum('ProjectAction', {name: action['code'] for name, action in families['project']['actions'].items()}),
              _enum('LibraryPatternAction',
                    {name: action['code'] for name, action in families['pattern']['actions'].items()}),
              _enum('SequencerAction', sysex['sequencer_actions'], code_names),
              _enum('DeviceAction', sysex['device_actions']),
              _enum('ConfirmDecision', sysex['confirm_decisions']),
              _enum('ConfirmReason', sysex['confirm_reasons'])]
    lines += [f'inline constexpr uint8_t library_{family}_kind = {record["kind"]}u;'
              for family, record in families.items() if record['kind'] is not None]
    for table, bits in sysex['flags'].items():
        lines += [f'inline constexpr uint32_t {table}_{name}_mask = UINT32_C(1) << {bit};'
                  for name, bit in bits.items()]
    for table in ('media_status', 'morph_state'):
        lines += [f'inline constexpr uint8_t {table}_{name} = {value}u;'
                  for name, value in sysex['codes'][table].items()]
    lines.append(f'inline constexpr uint8_t capture_owner_none = {sysex["codes"]["capture_owner_none"]}u;')
    lines.append(f'inline constexpr uint8_t catalog_program_engine_mask = {sysex["codes"]["catalog_program_engine_mask"]}u;')
    lines.append('inline constexpr uint16_t original_permission_group = 0u;')
    paging = sysex['paging']
    lines.append(f'inline constexpr uint8_t asset_list_max_count = {paging["asset_list_max_count"]}u;')
    lines.append(f'inline constexpr uint8_t parameter_read_max_count = {paging["parameter_read_max_count"]}u;')
    lines += [f'inline constexpr uint8_t catalog_list_{kind}_max_entries = {count}u;'
              for kind, count in paging['catalog_list_max_entries'].items()]
    for name, layout in layouts.items():
        lines.append(f'inline constexpr uint16_t {name}_bytes = {layout.size}u;')
        lines += [f'inline constexpr uint16_t {name}_{field.name}_offset = {field.offset}u;'
                  for field in layout.fields]
    for name, (low, high) in sysex['request_bounds'].items():
        lines += [f'inline constexpr uint16_t {name}_request_min_bytes = {low}u;',
                  f'inline constexpr uint16_t {name}_request_max_bytes = {high}u;']
    bitmap = sum(1 << (record['code'] - 1) for record in commands.values())
    lines.append(f'inline constexpr uint64_t command_capability_bitmap = UINT64_C({bitmap});')
    def group_expression(name, record):
        if record['group'] == ORIGINAL_GROUP:
            return 'original_permission_group'
        return f'{1 << sysex["midi_groups"][record["group"]]}u'

    for function, result in (('command_group', group_expression),
                             ('minimum_request_bytes', lambda name, record: f'{name}_request_min_bytes'),
                             ('maximum_request_bytes', lambda name, record: f'{name}_request_max_bytes')):
        lines += _switch(f'constexpr uint16_t {function}(Command value) {{',
                         [(f'Command::{name}', result(name, record)) for name, record in commands.items()], '0u')
    lines += _switch('constexpr bool session_bound(Command value) {',
                     [(f'Command::{name}', 'true') for name in sysex['stateful_commands']], 'false')
    lines += _switch('constexpr bool usb_only(Command value) {',
                     [(f'Command::{name}', 'true') for name, record in commands.items() if record['usb_only']],
                     'false')
    for enum, family in (('ProgramAction', 'program'), ('ProjectAction', 'project'),
                         ('LibraryPatternAction', 'pattern')):
        actions = families[family]['actions']
        lines += _switch(f'constexpr uint16_t library_request_bytes({enum} value) {{',
                         [(f'{enum}::{name}', f'{action["request"]}_bytes') for name, action in actions.items()], '0u')
    lines += _switch('constexpr bool usb_only(LibraryPatternAction value) {',
                     [(f'LibraryPatternAction::{name}', 'true')
                      for name, action in families['pattern']['actions'].items() if action.get('usb_only')],
                     'false')
    lines += _switch('constexpr bool usb_only(SequencerAction value) {',
                     [(f'SequencerAction::{name}', 'true') for name in sysex['sequencer_usb_actions']], 'false')
    lines += _switch('constexpr bool valid_sequencer_action(SequencerAction value) {',
                     [(f'SequencerAction::{code_names.get(name, name)}', 'true')
                      for name in sysex['sequencer_actions']], 'false')
    seen = set()
    for line in lines:
        if line.startswith('inline constexpr '):
            identifier = line.split()[3].split('[')[0]
            if identifier in seen:
                raise ValueError(f'public SysEx duplicate generated symbol: {identifier}')
            seen.add(identifier)
    return lines


def midi_data_bits(root=ROOT):
    return midi_wire_definition(root)['data_bits']


def render(root=ROOT):
    columns, rows = display_geometry(root)
    midi = midi_wire_definition(root)
    bits = midi['data_bits']
    cc_definitions = ''.join(f'#define SLATE_MIDI_CC_{name.upper()} UINT8_C({cc})\n'
                             for name, cc in {**midi['protocol_controllers'],
                                              **midi['parameter_controllers']}.items())
    recall_definitions = ''.join(f'#define SLATE_MIDI_RECALL_LIBRARY_{name.upper()} UINT8_C({code})\n'
                                 for name, code in sorted(midi['recall_libraries'].items(), key=lambda item: item[1]))
    recall_definitions += f'#define SLATE_MIDI_RECALL_LIBRARY_COUNT UINT8_C({len(midi["recall_libraries"])})\n'
    geometry = f'''/* Generated from definitions/platform/display.json. Do not edit. */
#ifndef SLATE_GENERATED_DISPLAY_GEOMETRY_H
#define SLATE_GENERATED_DISPLAY_GEOMETRY_H
#include <stdint.h>
#define SLATE_DISPLAY_COLUMNS UINT32_C({columns})
#define SLATE_DISPLAY_ROWS UINT32_C({rows})
#endif
'''
    wire = f'''/* Generated from definitions/midi/wire.json. Do not edit. */
#ifndef SLATE_GENERATED_MIDI_WIRE_H
#define SLATE_GENERATED_MIDI_WIRE_H
#include <stdint.h>
#define SLATE_MIDI_DATA_BITS UINT32_C({bits})
#define SLATE_MIDI_DATA_MASK ((UINT32_C(1) << SLATE_MIDI_DATA_BITS) - 1)
{cc_definitions}{recall_definitions}#endif
'''
    public = ['/* Generated from definitions/midi/wire.json. Do not edit. */',
              '#ifndef SLATE_GENERATED_PUBLIC_SYSEX_H', '#define SLATE_GENERATED_PUBLIC_SYSEX_H',
              '#include <stdint.h>', 'namespace slate::public_sysex {']
    public.extend(public_sysex_lines(public_sysex_definition(root)))
    public.extend(['}', '#endif', ''])
    return licensed_artifacts({DIRECTORY / 'display_geometry.h': geometry.encode(),
                               DIRECTORY / 'midi_wire.h': wire.encode(),
                               DIRECTORY / 'usb_names.h': usb_names_header(usb_names(root)).encode(),
                               DIRECTORY / 'public_sysex_format.h': '\n'.join(public).encode()})


def generate(*, check=False, root=ROOT):
    return synchronize(root, DIRECTORY, render(), check=check, error_type=ValueError, label='shared contracts')
