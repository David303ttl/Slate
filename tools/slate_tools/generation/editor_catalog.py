# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Host editor catalog and its SHA-256 fingerprint, derived from the generated MIDI contracts."""

from hashlib import sha256
import json
from pathlib import Path

from slate_tools.common.licensing import licensed_artifacts
from slate_tools.common.paths import ROOT
from slate_tools.generation import shared_contracts, wire_layouts
from slate_tools.generation.parameter_validation import (ENGINE_NAMES, PUBLIC_SCALAR_BAND, UI_SECTIONS,
                                                         family_member_pages, parameter_page_names, require, symbol)

DIRECTORY = Path('firmware/generated/midi')
CATALOG_PATH = DIRECTORY / 'editor_catalog.json'
HEADER_PATH = DIRECTORY / 'editor_catalog.h'
DIGEST_BYTES = 32
FEATURE_FLAGS = 'identify_features'
IMAGE_FEATURES = {'cable1'}


def _scalars(definition, allocations):
    """Public editor scalars ordered by address; owner `global` is device-wide, any other owner per timbre."""
    rows = []
    for parameter in definition['parameters']:
        if not parameter['midi'].get('public', False):
            continue
        identity = allocations['public', parameter['name']][0]
        row = {'name': parameter['name'], 'address': PUBLIC_SCALAR_BAND['first'] + identity,
               'scope': 'device' if parameter['owner'] == 'global' else 'timbre',
               'type': parameter['type'], 'native': parameter['native'], 'defaults': parameter['defaults'],
               'persisted': parameter['persistence']['enabled']}
        if parameter['choices']:
            row['choices'] = [choice['name'] for choice in parameter['choices']]
        rows.append(row)
    return sorted(rows, key=lambda row: row['address'])


AUTOMATION_ROOT_UNIT = 0
TIMBRE_TARGETS = ('a', 'b')
LANE_OWNER_SCOPES = {'timbre': 'timbre', 'performance': 'timbre', 'global': 'shared'}


def _panel_position(parameter, pages, member_pages):
    """Sort key of a parameter's first panel place: section, page order, family member, slot."""
    places = [(UI_SECTIONS.index(pages[ui['page']]['section']), pages[ui['page']]['order'], ui.get('member', 0),
               ui['slot']) for ui in parameter['ui']]
    if not places:
        member = member_pages.get(parameter['name'], (None, 0))[1]
        places = [(UI_SECTIONS.index(pages[page]['section']), pages[page]['order'], member, 0)
                  for page in parameter_page_names(parameter, member_pages)]
    require(places, f'{parameter["name"]}: automation lane has no panel place')
    return min(places)


def _automation(definition, mapping, scalars):
    """DAW automation units and lanes: one lane per automatable scalar, panel ordered.

    A field of several engines has its own lane, inactive on the others; single-engine fields of one section share
    engine slots, the n-th slot carrying each engine's n-th field. A lane's VST parameter ID is its index.
    """
    records = {parameter['name']: parameter for parameter in definition['parameters']}
    pages = {page['name']: page for page in definition['pages']}
    member_pages = family_member_pages(definition)
    position = {name: _panel_position(records[name], pages, member_pages) for name in records
                if parameter_page_names(records[name], member_pages)}
    shared, timbre = [], []
    for row in mapping['nrpn']:
        parameter = records[row['parameter']]
        if row['span'] != 1 or parameter.get('operation') == 'engine_selection':
            continue
        (shared if LANE_OWNER_SCOPES[row['target_scope']] == 'shared' else timbre).append(parameter)
    device = [records[row['name']] for row in scalars
              if row['scope'] == 'device' and records[row['name']]['midi'].get('automation', False)]
    units = [{'id': AUTOMATION_ROOT_UNIT + 1, 'parent': AUTOMATION_ROOT_UNIT, 'name': 'Global'}]
    lanes = []

    def lane(unit, target, timbre_index, engine_parameters):
        lanes.append({'id': len(lanes), 'unit': unit, 'target': target, 'timbre': timbre_index,
                      'parameters': engine_parameters})

    global_unit = units[0]['id']
    for parameter in sorted(shared, key=lambda item: position[item['name']]):
        lane(global_unit, 'shared', 0, {'': parameter['name']})
    for parameter in sorted(device, key=lambda item: position[item['name']]):
        lane(global_unit, 'device', 0, {'': parameter['name']})
    sections = sorted({position[parameter['name']][0] for parameter in timbre})
    for timbre_index, target in enumerate(TIMBRE_TARGETS):
        timbre_unit = len(units) + 1
        units.append({'id': timbre_unit, 'parent': AUTOMATION_ROOT_UNIT, 'name': f'Timbre {target.upper()}'})
        for section in sections:
            unit = len(units) + 1
            units.append({'id': unit, 'parent': timbre_unit, 'name': UI_SECTIONS[section].capitalize()})
            members = sorted((parameter for parameter in timbre if position[parameter['name']][0] == section),
                             key=lambda item: position[item['name']])
            common = [parameter for parameter in members if len(parameter['engines']) != 1]
            for parameter in common:
                engines = parameter['engines']
                lane(unit, target, timbre_index,
                     {'': parameter['name']} if not engines or set(engines) == set(ENGINE_NAMES) else
                     {engine: parameter['name'] for engine in engines})
            specific = {engine: [parameter['name'] for parameter in members
                                 if parameter not in common and engine in parameter['engines']]
                        for engine in ENGINE_NAMES}
            for slot in range(max(len(names) for names in specific.values())):
                lane(unit, target, timbre_index,
                     {engine: names[slot] for engine, names in specific.items() if slot < len(names)})
    return {'root_unit': AUTOMATION_ROOT_UNIT, 'units': units, 'lanes': lanes}


def build(definition, allocations, mapping, limits, root=ROOT):
    """The catalog document; excludes the fingerprint, timestamps, build paths and live device state."""
    scalars = _scalars(definition, allocations)
    sysex = shared_contracts.public_sysex_definition(root, limits)
    features = sysex['flags'][FEATURE_FLAGS]
    require(set(features) == set(ENGINE_NAMES) | IMAGE_FEATURES,
            'editor catalog: identify feature flags differ from the executable engines')
    layouts = sysex['compiled']
    require(next(field.size for field in layouts['identify_reply'].fields if field.name == 'catalog_sha256') ==
            DIGEST_BYTES, 'editor catalog: identify digest width')
    commands = sysex['commands']
    families = sysex['library_families']
    entries = sysex['paging']['catalog_list_max_entries']
    entry_layouts = {'project': 'catalog_project_entry', 'program': 'catalog_program_entry',
                     'pattern': 'catalog_pattern_entry'}
    catalog_kinds = {'project': {'kind': families['project']['kind'], 'entry': entry_layouts['project'],
                                 'max_entries': entries['project']},
                     'program': {'kind': families['program']['kind'], 'entry': entry_layouts['program'],
                                 'max_entries': entries['program']}}
    catalog_kinds.update({kind['key']: {'kind': kind['kind'], 'entry': entry_layouts['pattern'],
                                        'max_entries': entries['pattern']} for kind in limits['pattern_kinds']})
    wire_keys = ('manufacturer', 'model', 'device', 'version', 'reply_bit', 'max_body_bytes',
                 'session_generation_bytes', 'chunk_bytes', 'idle_timeout_us', 'absolute_timeout_us',
                 'receipt_timeout_us', 'reset_token_timeout_us', 'confirm_timeout_us', 'reply_defer_timeout_us',
                 'public_scalar_band', 'transfer_max_bytes', 'pending_classes', 'flags', 'codes', 'paging')
    return {
        'schema_version': shared_contracts.midi_wire_definition(root)['schema'],
        'wire': {**{key: sysex[key] for key in wire_keys},
                 'commands': {name: {'code': record['code'], 'targets': record['targets'],
                                     'request': record['request'], 'reply': record['reply'],
                                     'request_bytes': sysex['request_bounds'][name],
                                     'confirm': record.get('confirm', False)}
                              for name, record in commands.items()},
                 'layouts': wire_layouts.describe(layouts),
                 'stateful_commands': sysex['stateful_commands']},
        'permissions': {'groups': sysex['midi_groups'],
                        'commands': {name: {'group': record['group'], 'usb_only': record['usb_only']}
                                     for name, record in commands.items()}},
        'targets': sysex['targets'],
        'statuses': sysex['statuses'],
        'actions': {'library': {family: {'kind': record['kind'], 'targets': record['targets'],
                                         'usb_only': record['usb_only'],
                                         'actions': {name: {'code': action['code'], 'request': action['request'],
                                                            'usb_only': action.get('usb_only', record['usb_only'])}
                                                     for name, action in record['actions'].items()}}
                                for family, record in families.items()},
                    'sequencer': {name: {'code': code, 'usb_only': name in sysex['sequencer_usb_actions']}
                                  for name, code in sysex['sequencer_actions'].items()},
                    'device': sysex['device_actions'], 'confirm_decision': sysex['confirm_decisions']},
        'confirm_reasons': sysex['confirm_reasons'],
        'catalog_kinds': catalog_kinds,
        'program_categories': limits['program_categories'],
        'pattern_kinds': limits['pattern_kinds'],
        'device_parameters': scalars,
        'nrpn_parameters': mapping['nrpn'],
        'automation': _automation(definition, mapping, scalars),
    }


def canonical(catalog):
    return (json.dumps(catalog, sort_keys=True, separators=(',', ':'), ensure_ascii=False) + '\n').encode('utf-8')


def digest(catalog_bytes):
    return sha256(catalog_bytes).digest()


def render(definition, allocations, mapping, limits, root=ROOT):
    document = build(definition, allocations, mapping, limits, root)
    catalog = canonical(document)
    values = ', '.join(f'0x{byte:02x}' for byte in digest(catalog))
    scalars = document['device_parameters']
    automation = document['automation']
    entries = ',\n'.join(
        f'    {{{row["address"]}u, SLATE_PARAMETER_{symbol(row["name"])}, '
        f'ScalarScope::{row["scope"]}}}'
        for row in scalars)
    header = (f'/* Generated from {CATALOG_PATH.as_posix()}. Do not edit. */\n'
              '#ifndef SLATE_GENERATED_EDITOR_CATALOG_H\n#define SLATE_GENERATED_EDITOR_CATALOG_H\n'
              '#include "parameters.h"\n#include <stddef.h>\n#include <stdint.h>\n'
              'namespace slate::editor_catalog {\n'
              f'inline constexpr uint8_t sha256[{DIGEST_BYTES}]{{{values}}};\n'
              'enum class ScalarScope : uint8_t { device = 0, timbre = 1 };\n'
              'struct Scalar {\n'
              '    uint16_t address;\n'
              '    uint16_t parameter;\n'
              '    ScalarScope scope;\n'
              '};\n'
              f'inline constexpr size_t scalar_count = {len(scalars)}u;\n'
              f'inline constexpr int32_t automation_root_unit = {automation["root_unit"]};\n'
              f'inline constexpr size_t automation_unit_count = {len(automation["units"])}u;\n'
              f'inline constexpr size_t automation_lane_count = {len(automation["lanes"])}u;\n'
              f'inline constexpr Scalar scalars[scalar_count]{{\n{entries}\n}};\n'
              'constexpr const Scalar* find_scalar(uint16_t address) {\n'
              '    if (scalar_count == 0u || address < scalars[0].address) return nullptr;\n'
              '    const size_t offset = static_cast<size_t>(address - scalars[0].address);\n'
              '    if (offset < scalar_count && scalars[offset].address == address) return &scalars[offset];\n'
              '    for (size_t index = 0; index < scalar_count; ++index)\n'
              '        if (scalars[index].address == address) return &scalars[index];\n'
              '    return nullptr;\n'
              '}\n'
              '}\n#endif\n')
    return licensed_artifacts({CATALOG_PATH: catalog, HEADER_PATH: header.encode()})


def generated_digest(root=ROOT):
    """SHA-256 of the committed catalog, the value a device reports in `identify`."""
    return digest((Path(root) / CATALOG_PATH).read_bytes())
