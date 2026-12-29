# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Deterministic C/C++ parameter ABI and metadata rendering."""

import json
import struct
from pathlib import Path
from slate_tools.common.licensing import licensed_artifacts
from slate_tools.common.paths import MIDI_MAP, PRESET_LIMITS, ROOT
from slate_tools.generation import editor_catalog, preset_bindings, randomize_metadata, shared_contracts
from slate_tools.generation.wavetable_format import FORMAT
from slate_tools.generation.parameter_validation import (symbol, require, ENGINE_NAMES, ENGINE_MASKS, MIDI_CC_COUNT, GENERATED_FLOAT_DECIMAL_DIGITS,
                                  PROJECTION_CONSTANTS, COMPOSITION_DOMAINS, TYPE_SYMBOLS, LAW_SYMBOLS, MORPH_KIND_SYMBOLS,
                                  ENVELOPE_ROLES, ENVELOPE_BINDINGS, KICK_GRAPHS,
                                  default_contexts, physical_bounds, logarithmic_coefficients, UNIT_SUFFIXES, UI_SECTIONS,
                                  DISPLAY_PROJECTIONS, PANEL_FORMATS, UPDATE_CLASSES, UI_ACTIONS, OWNER_CONTEXTS,
                                  parameter_law, editor_scale_window, validate_editor_scales, LINEAR_DIVISION, LINEAR_STEP_INDEX, whole_note_fractions,
                                  MIDI_NRPN_CAPABILITY_ENGINES, midi_nrpn_coverage,
                                  generated_panel_bindings, editor_zero_position,
                                  MIDI_COARSE_VALUE_BITS,
                                  NRPN_NULL_SELECTION_ADDRESS, NRPN_ALLOCATABLE_ADDRESS_COUNT,
                                  MIDI_FINE_VALUE_COUNT, MIDI_NRPN_UNASSIGNED_CHOICE_CODE,
                                  MIDI_NRPN_ADDRESS_RADIX)

DIRECTORY = Path('firmware/generated/parameters')
MIDI_MAP_PATH = MIDI_MAP.relative_to(ROOT)
REFERENCE_DIRECTORY = Path('docs/generated/parameters')
TEMPLATES = Path(__file__).resolve().parent / "templates"


SLATE_PAGE_MEMBER_MARK = '#'

def real(value):
    return format(float(value), f'.{GENERATED_FLOAT_DECIMAL_DIGITS}e') + 'f'


def literal(value):
    if type(value) is bool:
        return str(value).lower()
    if type(value) is str:
        return json.dumps(value)
    return str(value)


def _map_nrpn_projection(parameter, domain):
    if 'bank_kinds' in parameter:
        return {'kind': 'absolute_bank_number',
                'minimum': parameter['native']['min'],
                'maximum': parameter['native']['max'],
                'position_count': domain['position_count']}
    if domain['kind'] == 'choice_codes':
        return {'kind': domain['kind'], 'choices': [
            {'name': choice['name'], 'code': choice['nrpn_code']} for choice in parameter['choices']]}
    if domain['kind'] == 'boolean_codes':
        return {'kind': domain['kind'], 'values': [{'name': 'false', 'code': 0}, {'name': 'true', 'code': 1}]}
    projection = {
        'kind': domain['kind'],
        'position_count': domain['position_count'],
        'wire_grid': 'ordered_panel_domain',
    }
    if domain['kind'] == 'editor_scale':
        projection['scale'] = parameter['law']['editor_scale']
        projection['first_index'] = domain['first_index']
    else:
        projection.update({
            'minimum': parameter['native']['min'],
            'maximum': parameter['native']['max'],
            'position_step': domain['fine_step'],
            'panel_encoder_coarse_step': domain['coarse_step'],
        })
    return projection


def _controller_map(definition, allocations, nrpn_bindings):
    nrpn = []
    for name, binding in sorted(nrpn_bindings.items(), key=lambda item: allocations[('nrpn', item[0])][0]):
        address = allocations[('nrpn', name)][0]
        parameter = binding['parameter']
        entry = {
            'address': address,
            'address_msb': address // MIDI_NRPN_ADDRESS_RADIX,
            'address_lsb': address % MIDI_NRPN_ADDRESS_RADIX,
            'span': binding['span'],
            'parameter': name,
            'target_scope': parameter['owner'],
            'engines': list(parameter['engines']),
            'active_engines': list(binding['engines']),
            'resolution_bits': binding['resolution_bits'],
            'requires_fine': binding['requires_fine'],
            'projection': _map_nrpn_projection(parameter, binding['projection']),
        }
        law = parameter_law(definition, parameter)
        physical_min, physical_max = physical_bounds(parameter, definition)
        entry['domain'] = {'native': parameter['native'], 'law': law['kind'],
                           'physical': {'min': physical_min, 'max': physical_max, 'unit': law['unit']}}
        if 'bank_parameter' in parameter:
            entry['bank_parameter'] = parameter['bank_parameter']
            entry['bank_kind'] = parameter['bank_kind']
        if 'bank_kinds' in parameter:
            entry['bank_kinds'] = parameter['bank_kinds']
            if parameter['midi'].get('cc_pair'):
                entry['cc_pair'] = list(parameter['midi']['cc_pair'])
        if binding['index_domain']:
            entry['index_domain'] = binding['index_domain']
            entry['index_dimensions'] = binding['index_dimensions']
        if parameter['midi'].get('owner_constraint'):
            entry['owner_constraint'] = parameter['midi']['owner_constraint']
        nrpn.append(entry)
    editor_scales = validate_editor_scales(definition['editor_scales'])
    cc = []
    for parameter in sorted(definition['parameters'], key=lambda record: record['name']):
        if parameter['owner'] == 'timbre':
            engines = [engine for engine in MIDI_NRPN_CAPABILITY_ENGINES if engine in parameter['engines']]
        elif parameter['owner'] == 'performance' and parameter['midi']['cc']:
            engines = list(MIDI_NRPN_CAPABILITY_ENGINES)
        else:
            continue
        if not engines:
            continue
        projection = parameter['midi'].get('cc_projection', {})
        route = nrpn_bindings.get(parameter['name'])
        for controller in sorted(parameter['midi']['cc']):
            if (projection.get('kind') == 'switch' and
                    controller == projection.get('controller', parameter['midi']['cc'][0])):
                value_projection = {'kind': 'switch', 'off': projection['off'], 'on': projection['on']}
            elif not route or projection.get('kind') == 'native_range':
                value_projection = {'kind': 'native_range'}
            else:
                value_projection = _map_nrpn_projection(parameter, route['projection'])
                native = parameter['native']
                if native['min'] < 0 < native['max'] and editor_zero_position(parameter, editor_scales) >= 0:
                    value_projection['center_wire'] = MIDI_NRPN_ADDRESS_RADIX // 2
            cc.append({
                'controller': controller,
                'parameter': parameter['name'],
                'target_scope': parameter['owner'],
                'engines': list(parameter['engines']),
                'active_engines': engines,
                'projection': value_projection,
                **({'bank_parameter': parameter['bank_parameter'],
                    'bank_kind': parameter['bank_kind']} if 'bank_parameter' in parameter else {}),
            })
    cc.sort(key=lambda entry: (entry['controller'], entry['parameter']))
    cc_pairs = []
    for parameter in sorted(definition['parameters'], key=lambda record: record['name']):
        pair = parameter['midi'].get('cc_pair')
        if pair:
            cc_pairs.append({'high_cc': pair[0], 'low_cc': pair[1],
                             'parameter': parameter['name'],
                             'engines': list(parameter['engines'])})
    owner_constraints = {}
    for entry in nrpn:
        constraint = entry.get('owner_constraint')
        if constraint is not None:
            owner_constraints.setdefault(constraint, []).append(entry['parameter'])
    return {
        'schema_version': 1,
        'scope': 'midi_013',
        'nrpn_null_address': NRPN_NULL_SELECTION_ADDRESS,
        'supported_engines': list(MIDI_NRPN_CAPABILITY_ENGINES),
        'midi_groups': dict(definition['midi_groups']),
        'editor_scales': {name: values for name, values in sorted(editor_scales.items())},
        'owner_constraints': {
            name: {'parameters': sorted(parameters)}
            for name, parameters in sorted(owner_constraints.items())
        },
        'nrpn': nrpn,
        'cc': cc,
        'cc_pairs': cc_pairs,
    }


def _engine_controller_reference(mapping):
    fields = {row['parameter']: row for row in mapping['nrpn']}
    lines = [
        '# Engine MIDI controller map', '',
        'Use the timbre receive channel on DIN or USB. One CC value is 7-bit. '
        'For NRPN send CC99/98 for the address, then CC6 for the value MSB and CC38 for fine data. '
        'Utility Base and Width require both data bytes. The shared filter owner resolves the coupled window.',
        '', 'Ranges below give native endpoints or stable choice codes. A numeric CC samples the panel grid '
        'across 0–127 unless marked native. Envelope times use the nonuniform envelope-time grid. '
        'Centered controls reach zero at 64. The NRPN column gives address MSB/LSB and value bits.',
        '', 'Engine ids are the `engine.selector.engine` choice, its NRPN value and the `EngineId` reported by live status and catalog replies.',
        '', '| Engine | Id |', '| --- | ---: |',
        *(f'| {engine} | {index} |' for index, engine in enumerate(mapping['supported_engines'])),
        '', '| CC | Engines | Field | CC values or range | NRPN MSB/LSB | Bits |',
        '| ---: | --- | --- | --- | --- | ---: |',
    ]
    for cc in mapping['cc']:
        field = fields.get(cc['parameter'])
        if not field:
            continue
        native = field['domain']['native']
        physical = field['domain']['physical']
        projection = cc['projection']
        kind = projection['kind']
        if kind == 'switch':
            meaning = f"0–63 {projection['off']}, 64–127 {projection['on']}"
        elif kind == 'choice_codes':
            meaning = ', '.join(f"{c['code']} {c['name']}" for c in projection['choices'])
        else:
            meaning = f"{native['min']:g}…{native['max']:g} {native['unit']}"
            if field.get('bank_kind') == 'morph':
                meaning = '0…1 MORPH position'
            elif field.get('bank_kind') == 'single':
                meaning = '1…selected SINGLE bank frame count'
            if physical['unit'] == 'hertz' and native['unit'] != 'hertz':
                meaning += f" ({physical['min']:g}…{physical['max']:g} Hz, {field['domain']['law']})"
            elif native['unit'] == 'normalized' and (physical['min'], physical['max']) != (native['min'], native['max']):
                meaning += f" ({physical['min']:g}…{physical['max']:g} {physical['unit']})"
            if 'center_wire' in projection:
                meaning += ', 64 = 0'
            if kind == 'native_range':
                meaning += ', native'
        engines = ', '.join(cc['active_engines'])
        lines.append(f"| {cc['controller']} | {engines} | `{cc['parameter']}` | {meaning} | "
                     f"{field['address_msb']}/{field['address_lsb']} | {field['resolution_bits']} |")
    if mapping['cc_pairs']:
        lines.extend(('', 'Wavetable bank numbers use paired high and low CCs. The high CC value is 0 or 1 and sets bank bit 7. '
                      'The following low CC supplies bits 0 through 6. Another message on the same input and channel discards an incomplete pair.'))
        for pair in mapping['cc_pairs']:
            lines.append(f"CC{pair['high_cc']} then CC{pair['low_cc']} selects `{pair['parameter']}` as an absolute global bank number.")
    return '\n'.join(lines) + '\n'


def _engine_metadata_header(definition, by_name):
    engines = definition['engines']
    selector = by_name.get(preset_bindings.ENGINE_SELECTOR)
    require(selector is not None and selector.get('defaults'),
            f'{preset_bindings.ENGINE_SELECTOR}: canonical default required')
    default_names = set(selector['defaults'].values())
    require(len(default_names) == 1, f'{preset_bindings.ENGINE_SELECTOR}: contexts disagree on default engine')
    default_name = next(iter(default_names))
    by_engine_name = {engine['name']: engine['enumerator'] for engine in engines}
    require(default_name in by_engine_name, f'{preset_bindings.ENGINE_SELECTOR}: unknown default engine {default_name}')
    default_engine = by_engine_name[default_name]
    enumerators = '\n'.join(
        f'    {engine["enumerator"]} = {index}u,'
        for index, engine in enumerate(engines)
    )
    metadata_rows = '\n'.join(
        f'    {{EngineId::{engine["enumerator"]}, {literal(engine["name"])}, '
        f'static_cast<uint8_t>(SLATE_ENGINE_PARAMETER_ENGINE_{engine["name"].upper()}), '
        f'static_cast<uint8_t>(SLATE_PARAMETER_ENGINE_{engine["name"].upper()}), '
        f'static_cast<uint8_t>(SLATE_CONTEXT_{symbol(engine["default_context"])}), '
        f'{literal(engine["single_instance"])}}},'
        for engine in engines
    )
    template = (TEMPLATES / 'engine_metadata.h.in').read_text(encoding='utf-8')
    return (template
            .replace('@DEFAULT_ENGINE@', default_engine)
            .replace('@ENUMERATORS@', enumerators)
            .replace('@METADATA@', metadata_rows))


def render(definition, allocations):
    records = sorted(({**p, 'law': parameter_law(definition, p)} for p in definition['parameters']),
                     key=lambda p: p['name'])
    panel_bindings = generated_panel_bindings(definition)
    nrpn_bindings = midi_nrpn_coverage(definition, allocations, panel_bindings)
    contexts = sorted(definition['contexts'])
    pages = sorted(definition['pages'], key=lambda page: (UI_SECTIONS.index(page['section']), page['order'], page['name']))
    scale_values = validate_editor_scales(definition['editor_scales'])

    ids = [f'#define SLATE_PARAMETER_COUNT {len(records)}u',
           f'#define SLATE_PARAMETER_CONTEXT_COUNT {len(contexts)}u',
           f'#define SLATE_PARAMETER_SCHEMA_VERSION {definition["schema_version"]}u',
           f'#define SLATE_PARAMETER_NRPN_NULL_ADDRESS {NRPN_NULL_SELECTION_ADDRESS}u',
           f'#define SLATE_PARAMETER_NRPN_ADDRESS_COUNT {MIDI_FINE_VALUE_COUNT}u',
           f'#define SLATE_PARAMETER_NRPN_ALLOCATABLE_ADDRESS_COUNT {NRPN_ALLOCATABLE_ADDRESS_COUNT}u',
           f'#define SLATE_PARAMETER_NRPN_ADDRESS_RADIX {MIDI_NRPN_ADDRESS_RADIX}u',
           f'#define SLATE_PARAMETER_NRPN_UNASSIGNED_CHOICE_CODE {MIDI_NRPN_UNASSIGNED_CHOICE_CODE}u']
    route = next(p for p in definition['parameters'] if p['name'].startswith('engine.fm.route_'))
    ids.append(f'#define SLATE_FM_ROUTE_MAXIMUM {real(route["native"]["max"])}')
    index_domain_ids = {domain: ordinal + 1 for ordinal, domain in
                        enumerate(sorted(definition['nrpn_index_domains']))}
    ids.append('#define SLATE_PARAMETER_NRPN_INDEX_DOMAIN_NONE 0u')
    ids.extend(f'#define SLATE_PARAMETER_NRPN_INDEX_DOMAIN_{symbol(domain)} {index}u'
               for domain, index in index_domain_ids.items())
    ids.append(f'#define SLATE_PARAMETER_NRPN_BINDING_COUNT {len(nrpn_bindings)}u')
    modulation_sources = definition['modulation_sources']
    ids.append(f'#define SLATE_MODULATION_SOURCE_COUNT {len(modulation_sources)}u')
    for source_index, source in enumerate(modulation_sources):
        ids.append(f'#define SLATE_MODULATION_SOURCE_{symbol(source["name"])} {source_index}u')
    destination_parameters = sorted(
        (parameter for parameter in records if parameter['modulation']['destination']),
        key=lambda parameter: parameter['name'])
    ids.append(f'#define SLATE_MODULATION_DESTINATION_COUNT {len(destination_parameters)}u')
    families = {family['name']: family for family in definition.get('parameter_families', [])}
    for family_index, family in enumerate(definition.get('parameter_families', [])):
        ids.append(f'#define SLATE_PARAMETER_FAMILY_{symbol(family["name"])} {family_index}u')
    ids.append(f'#define SLATE_PARAMETER_FAMILY_COUNT {len(families)}u')
    ids.append(f'#define SLATE_PARAMETER_FAMILY_MEMBER_LIMIT {max(f["count"] for f in families.values())}u')
    ids.append(f'#define SLATE_MODULATION_ROUTE_COUNT {families["mod_route"]["count"]}u')
    ids.append(f'#define SLATE_MODULATION_SEQUENCE_STEP_COUNT {families["mod_sequence_step"]["count"]}u')
    modulation_division_parameter = next(parameter for parameter in records
                                          if parameter['name'] == 'mod.lfo.1.division')
    modulation_fractions = whole_note_fractions(modulation_division_parameter['choices'])
    ids.append(f'#define SLATE_MODULATION_DIVISION_COUNT {len(modulation_fractions)}u')
    ids.append('#define SLATE_MODULATION_DIVISION_FRACTIONS {' + ', '.join(
        f'{{{numerator}u, {denominator}u}}' for numerator, denominator in modulation_fractions) + '}')
    for parameter_name in ('mod.lfo.1.division', 'mod.lfo.2.division', 'mod.lfo.3.division',
                           'mod.sequence.division'):
        prefix = 'SLATE_PARAMETER_' + symbol(parameter_name)
        ids.append(f'#define {prefix}_COUNT SLATE_MODULATION_DIVISION_COUNT')
        ids.append(f'#define {prefix}_FRACTIONS SLATE_MODULATION_DIVISION_FRACTIONS')
    scalar_bytes = max((len(choice['name'].encode('ascii'))
                        for parameter in records
                        if parameter['name'] in nrpn_bindings or parameter['midi'].get('public', False)
                        for choice in parameter.get('choices', ())), default=preset_bindings.SCALAR_BYTES)
    scalar_bytes = max(scalar_bytes, preset_bindings.SCALAR_BYTES)
    if scalar_bytes + preset_bindings.FIELD_HEADER_BYTES > \
            shared_contracts.midi_wire_definition()['public_sysex']['max_body_bytes']:
        raise ValueError('public editor scalar exceeds the decoded MIDI body')
    ids.append(f'#define SLATE_PARAMETER_MIDI_PUBLIC_SCALAR_MAX_BYTES {scalar_bytes}u')
    ids.append('#define SLATE_PARAMETER_FILTER_CEILING_HZ ' + real(definition['filter_frequency_law']['physical_max']))
    ids.extend(f'#define SLATE_PARAMETER_ENGINE_{engine.upper()} {mask}u' for engine, mask in ENGINE_MASKS.items())
    ids.append(f'#define SLATE_ENGINE_PARAMETER_ENGINE_COUNT {len(ENGINE_NAMES)}u')
    ids.append('#define SLATE_ENVELOPE_ROLE_COUNT SLATE_PARAMETER_ENVELOPE_ROLE_COUNT')
    ids.append('#define SLATE_ENVELOPE_BINDING_ABSENT SLATE_ENGINE_PARAMETER_MAX_COUNT')
    ids.append('#define SLATE_ENVELOPE_TIME_POSITION_COUNT SLATE_PARAMETER_ENVELOPE_TIME_POSITION_COUNT')
    engine_records = {}
    for engine_index, engine in enumerate(ENGINE_NAMES):
        applicable = [(index, p) for index, p in enumerate(records)
                      if p['owner'] == 'timbre' and engine in p['engines']
                      and p.get('operation', 'value') == 'value']
        engine_records[engine] = applicable
        ids.append(f'#define SLATE_ENGINE_PARAMETER_ENGINE_{engine.upper()} {engine_index}u')
        ids.append(f'#define SLATE_ENGINE_PARAMETER_{engine.upper()}_COUNT {len(applicable)}u')
        for local_index, (_, parameter) in enumerate(applicable):
            ids.append(f'#define SLATE_ENGINE_PARAMETER_{engine.upper()}_{symbol(parameter["name"])} {local_index}u')
    ids.append(f'#define SLATE_ENGINE_PARAMETER_MAX_COUNT {max(map(len, engine_records.values()))}u')
    for owner, owner_contexts in OWNER_CONTEXTS.items():
        prefix = {'system': 'SYSTEM_TARGET', 'global': 'RUNTIME', 'performance': 'PERFORMANCE_TARGET'}[owner]
        ids.extend(f'#define SLATE_PARAMETER_{prefix}_{context.upper()} {index}u'
                   for index, context in enumerate(owner_contexts))
    ids.extend(('#define SLATE_PARAMETER_ANY_PROVIDER (-1)', f'#define SLATE_PARAMETER_PAGE_COUNT {len(pages)}u'))
    for index, page in enumerate(pages):
        ids.append(f'#define SLATE_PARAMETER_PAGE_{symbol(page["name"])} {index}u')
    for label, value in PROJECTION_CONSTANTS.items():
        token = real(value) if type(value) is float else f'{value}u'
        ids.append(f'#define SLATE_PARAMETER_{label} {token}')
    for i, context in enumerate(contexts):
        ids.append(f'#define SLATE_CONTEXT_{symbol(context)} {i}u')

    data = ['extern "C" const char *const slate_parameter_contexts[SLATE_PARAMETER_CONTEXT_COUNT] = {' +
            ', '.join(map(literal, contexts)) + '};']
    for scale_name, values in sorted(scale_values.items()):
        data.append(f'static const float editor_scale_{symbol(scale_name).lower()}[] = {{' +
                    ', '.join(real(value) for value in values) + '};')

    inactive_condition_rows = []
    inactive_condition_spans = []
    by_name = {p['name']: p for p in records}
    for p in records:
        rules = p.get('inactive_when', [])
        offset = len(inactive_condition_rows)
        for rule in rules:
            target = by_name[rule['parameter']]
            target_id = f'SLATE_PARAMETER_{symbol(target["name"])}'
            ignore_cc = literal(bool(rule.get('ignore_cc', False)))
            if 'in' in rule or 'not_in' in rule:
                invert = '1u' if 'not_in' in rule else '0u'
                tokens = [c['name'] for c in target['choices']]
                mask = sum(1 << tokens.index(c) for c in rule.get('in', rule.get('not_in', [])))
                inactive_condition_rows.append(
                    f'    {{{target_id}, SLATE_PARAMETER_CONDITION_ENUM_MASK, {invert}, {ignore_cc}, {mask}u, 0.0f}}')
            else:
                inactive_condition_rows.append(
                    f'    {{{target_id}, SLATE_PARAMETER_CONDITION_CONTINUOUS_EQUAL, 0u, {ignore_cc}, 0u, {real(rule["equals"])}}}')
        inactive_condition_spans.append((offset, len(rules)))
    ids.append(f'#define SLATE_PARAMETER_INACTIVE_CONDITION_COUNT {len(inactive_condition_rows)}u')
    ids.append(f'#define SLATE_PARAMETER_INACTIVE_CONDITION_STORAGE_COUNT {max(1, len(inactive_condition_rows))}u')
    if not inactive_condition_rows:
        inactive_condition_rows.append(
            '    {SLATE_PARAMETER_COUNT, SLATE_PARAMETER_CONDITION_ENUM_MASK, 0u, false, 0u, 0.0f}')
    data.append('extern "C" const slate_parameter_condition slate_parameter_inactive_conditions['
                'SLATE_PARAMETER_INACTIVE_CONDITION_STORAGE_COUNT] = {\n' +
                ',\n'.join(inactive_condition_rows) + '\n};')
    rows = []
    ui_entries = []
    ui_offsets = {}
    for binding in panel_bindings:
        parameter_index = binding['parameter_index']
        ui_offsets.setdefault(parameter_index, len(ui_entries))
        ui_entries.append('{' + ', '.join((f'{parameter_index}u', f'{binding["page_index"]}u',
                                           str(binding['provider_choice']), f'{binding["slot"]}u',
                                           f'{binding["engine_mask"]}u', literal(binding['read_only']),
                                           f'{binding["lcd_end_column"]}u',
                                           'SLATE_PARAMETER_GESTURE_' + binding['gesture'].upper(),
                                           f'{binding["member"]}u')) + '}')
    interned_arrays = {}
    for index, p in enumerate(records):
        stem = f'parameter_{index}'
        prefix = f'SLATE_PARAMETER_{symbol(p["name"])}'
        ids.append(f'#define {prefix} {index}u')
        if p['name'] in nrpn_bindings:
            ids.append(f'#define {prefix}_NRPN_ADDRESS {allocations[("nrpn", p["name"])][0]}u')
        for ordinal, choice in enumerate(p['choices']):
            ids.append(f'#define {prefix}_{symbol(choice["name"])} {ordinal}')
        if p['name'] == LINEAR_STEP_INDEX:
            ids.append(f'#define {prefix}_MAXIMUM {p["native"]["max"]}u')
            count = p['native']['max'] - p['native']['min'] + 1
            ids.append(f'#define {prefix}_COUNT {count}u')
        if p['name'] == LINEAR_DIVISION:
            fractions = whole_note_fractions(p['choices'])
            ids.append(f'#define {prefix}_COUNT {len(fractions)}u')
            ids.append(f'#define {prefix}_FRACTIONS {{'
                       + ', '.join(f'{{{numerator}u, {denominator}u}}' for numerator, denominator in fractions) + '}')

        def array(suffix, ctype, entries):
            if not entries:
                return 'nullptr'
            key = (ctype, tuple(entries))
            if key in interned_arrays:
                return interned_arrays[key]
            label = stem + '_' + suffix
            data.append(f'static const {ctype} {label}[] = {{' + ', '.join(entries) + '};')
            interned_arrays[key] = label
            return label

        choices = array('choices', 'slate_parameter_choice',
                        ['{' + ', '.join((*map(literal, (c['name'], c['label'], c.get('compact_label', c['label']))),
                                           f'{c.get("nrpn_code", MIDI_NRPN_UNASSIGNED_CHOICE_CODE)}u',
                                           f'{len(c["name"].encode("ascii"))}u')) + '}'
                         for c in p['choices']])
        ui = f'&slate_parameter_ui_bindings[{ui_offsets[index]}]' if p['ui'] else 'nullptr'
        cc = array('cc', 'uint8_t', [str(c) for c in sorted(p['midi']['cc'])])
        cc_projection = p['midi'].get('cc_projection', {})
        cc_switch = []
        if cc_projection.get('kind') == 'switch':
            cc_switch = [f'{prefix}_{symbol(cc_projection[state])}' for state in ('off', 'on')]
        cc_switch_values = array('cc_switch', 'uint8_t', cc_switch)
        tokens = [c['name'] for c in p['choices']]
        defaults = []
        parameter_contexts = default_contexts(definition, p['owner'])
        for context in parameter_contexts:
            value = p['defaults'][context]
            if tokens:
                value = tokens.index(value)
            if p['owner'] != 'timbre':
                token = real(value) if p['type'] == 'continuous' else str(value)
                ids.append(f'#define {prefix}_DEFAULT_{symbol(context)} {token}')
            defaults.append(real(value))
        default_array = array('defaults', 'float', defaults)
        points = array('points', 'slate_parameter_point',
                       ['{' + real(x) + ', ' + real(y) + '}' for x, y in p['law'].get('points', [])])
        mod, law, native = p['modulation'], p['law'], p['native']
        composition = COMPOSITION_DOMAINS[mod['domain']] if mod['destination'] else (0, 0)
        external = lambda space: allocations.get((space, p['name']), (0, False))[0]
        nrpn_route = nrpn_bindings.get(p['name'])
        editor_positions = 'nullptr'
        editor_count = '0u'
        if 'editor_scale' in law:
            first, window = editor_scale_window(p, scale_values)
            editor_positions = f'editor_scale_{symbol(law["editor_scale"]).lower()}' + (f' + {first}' if first else '')
            editor_count = f'{len(window)}u'
        fixed = 'fixed_value' in p
        display = p['display']
        projection = display.get('projection', 'physical')
        display_unit = ('percent' if projection == 'percent' else native['unit'] if projection == 'native' else law['unit'])
        low, high = physical_bounds(p)
        log_minimum, log_span = logarithmic_coefficients(low, high) if law['kind'] == 'log' else (0, 0)
        midi_scope = {'timbre': 'TIMBRE', 'performance': 'PERFORMANCE', 'global': 'GLOBAL', 'system': 'SYSTEM'}[p['owner']]
        nrpn_engine_mask = (sum(ENGINE_MASKS[engine] for engine in nrpn_route['engines'])
                            if nrpn_route else 0)
        choice_count = len(p['choices'])
        cc_count = len(p['midi']['cc'])
        point_count = len(law.get('points', []))
        if choice_count > 0xFFFF or point_count > 0xFFFF or cc_count > 0xFF:
            raise ValueError(f'parameter {p["name"]} exceeds generated descriptor count width')
        firmware_values = [
            literal(p['display']['kind']),
            literal(display.get('compact_label', display['label'])),
            literal(UNIT_SUFFIXES.get(display_unit, '')),
            literal(display['off_label']) if 'off_label' in display else 'nullptr',
            choices,
            cc,
            cc_switch_values,
            default_array,
            points,
            editor_positions,
            *(real(native[k]) for k in ('min', 'max', 'step')),
            real(native.get('active_min', native['min'])),
            real(p.get('fixed_value', 0.0)),
            *(real(bound) for bound in composition),
            real(mod.get('depth_min', 0)), real(mod.get('depth_max', 0)),
            real(low), real(high),
            real(log_minimum), real(log_span),
            real(p.get('editor', {}).get('step', p['native']['step'])),
            real(p.get('editor', {}).get('fine_step', p.get('editor', {}).get('step', p['native']['step']))),
            f'{editor_zero_position(p, scale_values)}',
            f'{choice_count}u',
            f'{nrpn_route["span"] if nrpn_route else 1}u',
            f'{nrpn_route["index_slot_stride"] if nrpn_route else 0}u',
            f'{point_count}u',
            editor_count,
            f'{inactive_condition_spans[index][0]}u',
            f'{inactive_condition_spans[index][1]}u',
            'SLATE_PARAMETER_OPERATION_' + p.get('operation', 'value').upper(),
            TYPE_SYMBOLS[p['type']],
            'SLATE_PARAMETER_MIDI_SCOPE_' + midi_scope,
            'SLATE_MODULATION_DESTINATION_' + mod.get('kind', 'none').upper(),
            str(sum(ENGINE_MASKS[e] for e in p['engines'])),
            str(p['display']['decimals']),
            'SLATE_PARAMETER_DISPLAY_' + projection.upper(),
            'SLATE_PARAMETER_PANEL_' + display.get('panel_format', 'standard').upper(),
            f'{cc_count}u',
            str(cc_projection.get('controller', p['midi']['cc'][0] if cc_switch else 0)),
            f'SLATE_PARAMETER_NRPN_INDEX_DOMAIN_{symbol(nrpn_route["index_domain"])}' if nrpn_route and nrpn_route['index_domain'] else 'SLATE_PARAMETER_NRPN_INDEX_DOMAIN_NONE',
            f'{nrpn_engine_mask}u',
            f'{nrpn_route["resolution_bits"] if nrpn_route else MIDI_COARSE_VALUE_BITS}u',
            f'{len(parameter_contexts)}u',
            LAW_SYMBOLS[law['kind']],
            MORPH_KIND_SYMBOLS[p.get('morph', 'none')],
            literal(display.get('sign', 'negative') == 'always'),
            literal(fixed),
            literal(cc_projection.get('kind') == 'native_range' or not nrpn_route),
            literal(p['midi']['nrpn']), literal(nrpn_route is not None),
            literal(nrpn_route['requires_fine'] if nrpn_route else False),
            literal(mod['destination']),
            literal(p.get('availability') == 'executable'),
            literal(law['inverse']),
        ]
        host_values = [
            literal(p['name']),
            literal(p['namespace']),
            literal(p['owner']),
            literal(native['unit']),
            literal(p['display']['label']),
            ui,
            str(len(p['ui'])),
            literal(p['persistence']['codec']),
            literal(p['persistence']['scope']),
            literal(law['unit']),
            str(external('nrpn')) + 'u',
            str(external('persistence')) + 'u',
            'SLATE_PARAMETER_' + p['update'].upper(),
            literal(p['persistence']['enabled']),
            literal(p['panel']),
            literal(mod['source']),
        ]
        rows.append('    {' + ', '.join(firmware_values) + ' SLATE_PARAMETER_HOST_FIELDS(' +
                    ', '.join(host_values) + ')}')
    data.append('extern "C" const slate_parameter_descriptor slate_parameters[SLATE_PARAMETER_COUNT] = {\n' +
                ',\n'.join(rows) + '\n};')
    source_domain_rows = [
        '    {SLATE_MODULATION_SOURCE_DOMAIN_' + source['domain'].upper() + ', ' +
        str(sum(ENGINE_MASKS[engine] for engine in source.get('engines', ENGINE_NAMES))) + 'u}'
        for source in modulation_sources
    ]
    data.append('extern "C" const slate_modulation_source_metadata '
                'slate_modulation_sources[SLATE_MODULATION_SOURCE_COUNT] = {\n' +
                ',\n'.join(source_domain_rows) + '\n};')
    destination_ids = ', '.join(
        f'SLATE_PARAMETER_{symbol(parameter["name"])}'
        for parameter in destination_parameters)
    data.append('extern "C" const uint16_t '
                'slate_modulation_destination_parameters[SLATE_MODULATION_DESTINATION_COUNT] = {' +
                destination_ids + '};')
    envelope_destinations = ', '.join(
        '1u' if (control.get('segment'), control.get('field')) in ENVELOPE_BINDINGS else '0u'
        for control in (parameter.get('envelope_control', {}) for parameter in destination_parameters))
    data.append('extern "C" const uint8_t '
                'slate_modulation_destination_is_envelope[SLATE_MODULATION_DESTINATION_COUNT] = {' +
                envelope_destinations + '};')
    capture_kinds = ', '.join(
        'SLATE_MODULATION_CAPTURE_' + p['modulation'].get('capture', 'none').upper()
        for p in destination_parameters)
    data.append('extern "C" const uint8_t '
                'slate_modulation_destination_capture[SLATE_MODULATION_DESTINATION_COUNT] = {' +
                capture_kinds + '};')
    family_array_specs = (
        ('mod_route', 'source', 'slate_modulation_route_source_parameters', 'SLATE_MODULATION_ROUTE_COUNT'),
        ('mod_route', 'destination', 'slate_modulation_route_destination_parameters', 'SLATE_MODULATION_ROUTE_COUNT'),
        ('mod_route', 'depth', 'slate_modulation_route_depth_parameters', 'SLATE_MODULATION_ROUTE_COUNT'),
        ('mod_sequence_step', 'value', 'slate_modulation_sequence_step_parameters',
         'SLATE_MODULATION_SEQUENCE_STEP_COUNT'),
    )
    for family_name, field_name, array_name, array_count in family_array_specs:
        family = families[family_name]
        field = next(field for field in family['fields'] if field['name'] == field_name)
        template_name = field['parameter']['name']
        parameter_ids = [
            'SLATE_PARAMETER_' + symbol(template_name.replace(
                '{index}', f'{index:0{family["digits"]}d}'))
            for index in range(1, family['count'] + 1)
        ]
        data.append(f'extern "C" const uint16_t {array_name}[{array_count}] = {{' +
                    ', '.join(parameter_ids) + '};')
    nrpn_route_rows = []
    for parameter_name, binding in sorted(nrpn_bindings.items(),
                                          key=lambda item: allocations[('nrpn', item[0])][0]):
        address = allocations[('nrpn', parameter_name)][0]
        engine_mask = sum(ENGINE_MASKS[engine] for engine in binding['engines'])
        nrpn_route_rows.append(f'    {{{address}u, {binding["span"]}u, '
                               f'SLATE_PARAMETER_{symbol(parameter_name)}, {engine_mask}u}}')
    if not nrpn_route_rows:
        nrpn_route_rows.append('    {SLATE_PARAMETER_NRPN_NULL_ADDRESS, 0u, SLATE_PARAMETER_COUNT, 0u}')
    data.append('static const slate_parameter_nrpn_route slate_parameter_nrpn_routes['
                f'{max(1, len(nrpn_bindings))}u] = {{\n' + ',\n'.join(nrpn_route_rows) + '\n};')
    cc_routes = {}
    for parameter in records:
        if parameter['owner'] in ('timbre', 'performance'):
            for cc in parameter['midi']['cc']:
                cc_routes.setdefault(cc, []).append(parameter)
    cc_lines = ['extern "C" uint32_t slate_parameter_cc_binding(uint8_t engine_mask, uint8_t controller) {']
    if not cc_routes:
        cc_lines.extend(('    (void)engine_mask;', '    (void)controller;'))
    else:
        cc_lines.append('    switch (controller) {')
    for cc, parameters in sorted(cc_routes.items()):
        # CC routes with the same number may target disjoint engine layouts.
        cc_lines.append(f'    case {cc}:')
        for parameter in parameters:
            if parameter['owner'] == 'performance':
                cc_lines.append(f'        if (engine_mask != 0) '
                                f'return SLATE_PARAMETER_{symbol(parameter["name"])};')
            else:
                mask = ' | '.join(f'SLATE_PARAMETER_ENGINE_{engine.upper()}' for engine in parameter['engines'])
                cc_lines.append(f'        if ((engine_mask & ({mask})) != 0) '
                                f'return SLATE_PARAMETER_{symbol(parameter["name"])};')
        cc_lines.append('        break;')
    if cc_routes:
        cc_lines.extend(('    default: break;', '    }'))
    cc_lines.extend(('    return SLATE_PARAMETER_COUNT;', '}'))
    data.append('\n'.join(cc_lines))
    cc_defined_lines = ['extern "C" bool slate_parameter_cc_defined(uint8_t controller) {',
                        '    switch (controller) {']
    cc_defined_controllers = set(cc_routes)
    for parameter in records:
        cc_defined_controllers.update(parameter['midi'].get('cc_pair', ()))
    cc_defined_lines.extend(f'    case {controller}: return true;' for controller in sorted(cc_defined_controllers))
    cc_defined_lines.extend(('    default: return false;', '    }', '}'))
    data.append('\n'.join(cc_defined_lines))
    bank_selectors = [parameter for parameter in records if 'bank_kinds' in parameter]
    bank_conditions = [parameter for parameter in records if 'bank_parameter' in parameter]
    ids.append(f'#define SLATE_PARAMETER_BANK_SELECTOR_COUNT {len(bank_selectors)}u')
    ids.append('#define SLATE_PARAMETER_BANK_SELECTOR_STORAGE_COUNT '
               '(SLATE_PARAMETER_BANK_SELECTOR_COUNT > 0u ? SLATE_PARAMETER_BANK_SELECTOR_COUNT : 1u)')
    data.append('extern "C" const slate_parameter_bank_selector '
                'slate_parameter_bank_selectors[SLATE_PARAMETER_BANK_SELECTOR_STORAGE_COUNT] = {\n' +
                ',\n'.join('    {' + ', '.join((
                    'SLATE_PARAMETER_' + symbol(parameter['name']),
                    str(sum(1 << (FORMAT[kind]['kind'] - 1)
                            for kind in parameter['bank_kinds'])) + 'u')) + '}'
                            for parameter in bank_selectors) +
                ('' if bank_selectors else '    {SLATE_PARAMETER_COUNT, 0u}') + '\n};')
    ids.append(f'#define SLATE_PARAMETER_BANK_CONDITION_COUNT {len(bank_conditions)}u')
    ids.append('#define SLATE_PARAMETER_BANK_CONDITION_STORAGE_COUNT '
               '(SLATE_PARAMETER_BANK_CONDITION_COUNT > 0u ? SLATE_PARAMETER_BANK_CONDITION_COUNT : 1u)')
    data.append('extern "C" const slate_parameter_bank_condition '
                'slate_parameter_bank_conditions[SLATE_PARAMETER_BANK_CONDITION_STORAGE_COUNT] = {\n' +
                ',\n'.join('    {' + ', '.join((
                    'SLATE_PARAMETER_' + symbol(parameter['name']),
                    'SLATE_PARAMETER_' + symbol(parameter['bank_parameter']),
                    f'{FORMAT[parameter["bank_kind"]]["kind"]}u')) + '}'
                            for parameter in bank_conditions) +
                ('' if bank_conditions else '    {SLATE_PARAMETER_COUNT, SLATE_PARAMETER_COUNT, 0u}') + '\n};')
    cc_pairs = [parameter for parameter in records if parameter['midi'].get('cc_pair')]
    ids.append(f'#define SLATE_PARAMETER_CC_PAIR_COUNT {len(cc_pairs)}u')
    ids.append('#define SLATE_PARAMETER_CC_PAIR_STORAGE_COUNT '
               '(SLATE_PARAMETER_CC_PAIR_COUNT > 0u ? SLATE_PARAMETER_CC_PAIR_COUNT : 1u)')
    data.append('extern "C" const slate_parameter_cc_pair '
                'slate_parameter_cc_pairs[SLATE_PARAMETER_CC_PAIR_STORAGE_COUNT] = {\n' +
                ',\n'.join('    {' + ', '.join((
                    f'{parameter["midi"]["cc_pair"][0]}u',
                    f'{parameter["midi"]["cc_pair"][1]}u',
                    f'{sum(ENGINE_MASKS[engine] for engine in parameter["engines"])}u',
                    'SLATE_PARAMETER_' + symbol(parameter['name']))) + '}'
                            for parameter in cc_pairs) +
                ('' if cc_pairs else '    {0u, 0u, 0u, SLATE_PARAMETER_COUNT}') + '\n};')
    cc_pair_binding = ['extern "C" uint32_t slate_parameter_cc_pair_binding('
                       'uint8_t engine_mask, uint8_t high_cc, uint8_t low_cc) {']
    if cc_pairs:
        cc_pair_binding.extend((
            '    for (uint16_t index = 0u; index < SLATE_PARAMETER_CC_PAIR_COUNT; ++index) {',
            '        const slate_parameter_cc_pair *pair = &slate_parameter_cc_pairs[index];',
            '        if (pair->high_cc == high_cc && pair->low_cc == low_cc &&',
            '            (pair->engine_mask & engine_mask) != 0u) return pair->parameter_index;',
            '    }'))
    else:
        cc_pair_binding.extend(('    (void)engine_mask;', '    (void)high_cc;', '    (void)low_cc;'))
    cc_pair_binding.extend(('    return SLATE_PARAMETER_COUNT;', '}'))
    data.append('\n'.join(cc_pair_binding))
    source_cc_a = next(p for p in records if p['name'] == 'midi.source_cc.a')
    eligible_ccs = tuple(int(choice['name'][2:]) for choice in source_cc_a['choices'])
    ids.append(f'#define SLATE_MODULATION_ELIGIBLE_CC_COUNT {len(eligible_ccs)}u')
    data.append('extern "C" const uint8_t slate_modulation_eligible_ccs[SLATE_MODULATION_ELIGIBLE_CC_COUNT] = {' +
                ', '.join(f'{controller}u' for controller in eligible_ccs) + '};')
    # A non-printable sentinel keeps the table from forming text that image audits read as a host path.
    choice_of = {controller: choice for choice, controller in enumerate(eligible_ccs)}
    ids.append(f'#define SLATE_MIDI_CONTROLLER_COUNT {MIDI_CC_COUNT}u')
    choice_table = ', '.join(f'{choice_of[controller]}u' if controller in choice_of else 'UINT8_MAX'
                             for controller in range(MIDI_CC_COUNT))
    data.append('extern "C" uint8_t slate_parameter_modulation_cc_choice(uint8_t controller) {\n'
                f'    static const uint8_t choices[SLATE_MIDI_CONTROLLER_COUNT] = {{{choice_table}}};\n'
                '    const uint8_t choice = controller < SLATE_MIDI_CONTROLLER_COUNT ? choices[controller] : UINT8_MAX;\n'
                '    return choice == UINT8_MAX ? SLATE_MODULATION_ELIGIBLE_CC_COUNT : choice;\n'
                '}')
    data.append('extern "C" bool slate_parameter_cc_eligible_modulation(uint8_t controller) {\n'
                '    return slate_parameter_modulation_cc_choice(controller) < SLATE_MODULATION_ELIGIBLE_CC_COUNT;\n'
                '}')
    ids.append(f'#define SLATE_PARAMETER_UI_BINDING_COUNT {len(ui_entries)}u')
    data.append('extern "C" const slate_parameter_ui slate_parameter_ui_bindings[SLATE_PARAMETER_UI_BINDING_COUNT] = {\n' +
                ',\n'.join('    ' + row for row in ui_entries) + '\n};')
    # Page-major binding positions keep table order within each page for first-match lookup.
    page_order = sorted(range(len(panel_bindings)), key=lambda index: panel_bindings[index]['page_index'])
    page_first = [0] * (len(pages) + 1)
    for binding in panel_bindings:
        page_first[binding['page_index'] + 1] += 1
    for page_index in range(len(pages)):
        page_first[page_index + 1] += page_first[page_index]
    data.append('static const uint16_t page_binding_positions[SLATE_PARAMETER_UI_BINDING_COUNT] = {' +
                ', '.join(f'{index}u' for index in page_order) + '};')
    data.append('static const uint16_t page_binding_first[SLATE_PARAMETER_PAGE_COUNT + 1u] = {' +
                ', '.join(f'{index}u' for index in page_first) + '};')
    page_rows = []
    parameter_names = {parameter['name'] for parameter in definition['parameters']}
    family_ids = {family['name']: (index, family['count'])
                  for index, family in enumerate(definition.get('parameter_families', []))}
    for page in pages:
        mask = sum(ENGINE_MASKS[engine] for engine in page['engines'])
        selector = page.get('alternate_selector')
        family_id, family_members = family_ids.get(page.get('family'), (None, 0))
        page_rows.append('    {' + ', '.join((literal(page['name']),
                        literal(page['label'].replace('{index}', SLATE_PAGE_MEMBER_MARK)), literal(page['owner']),
                        literal({'timbre': 'SOUND', 'system': 'SYSTEM', 'global': 'RUNTIME',
                                 'performance': 'PERFORMANCE'}[page['owner']]),
                        'SLATE_PARAMETER_SECTION_' + page['section'].upper(), f'{page["order"]}u', f'{mask}u',
                        'SLATE_PARAMETER_ACTION_' + page['action'].upper(),
                        ('SLATE_PARAMETER_' + symbol(selector) if selector in parameter_names
                         else 'SLATE_PARAMETER_COUNT'),
                        (f'{family_id}u' if family_id is not None else 'SLATE_PARAMETER_FAMILY_COUNT'),
                        f'{family_members}u',
                        (f'SLATE_PARAMETER_GRAPH_{page["graph_view"].upper()}' if 'graph_view' in page
                         else 'SLATE_PARAMETER_GRAPH_COUNT'))) + '}')
    data.append('extern "C" const slate_parameter_page slate_parameter_pages[SLATE_PARAMETER_PAGE_COUNT] = {\n' +
                ',\n'.join(page_rows) + '\n};')

    engine_layout_rows = []
    engine_local_indices = {}
    for engine in ENGINE_NAMES:
        applicable = engine_records[engine]
        engine_local_indices[engine] = {parameter['name']: local for local, (_, parameter) in enumerate(applicable)}
        if applicable:
            label = f'engine_{engine}_parameters'
            descriptor_pointers = ', '.join(f'&slate_parameters[{index}]' for index, _ in applicable)
            data.append(f'static const slate_parameter_descriptor *const {label}[] = {{{descriptor_pointers}}};')
            pointer = label
        else:
            pointer = 'nullptr'
        local_indices = ['SLATE_ENGINE_PARAMETER_MAX_COUNT'] * len(records)
        for local_index, (catalog_index, _) in enumerate(applicable):
            local_indices[catalog_index] = f'{local_index}u'
        local_indices_label = f'engine_{engine}_local_indices'
        data.append(f'static const uint16_t {local_indices_label}[] = {{{", ".join(local_indices)}}};')
        context = next(entry['default_context'] for entry in definition['engines'] if entry['name'] == engine)
        default_bits, continuous_words = [], [0] * ((len(applicable) + 31) // 32)
        for local, (_, parameter) in enumerate(applicable):
            value = parameter['defaults'][context]
            if parameter['choices']:
                value = [choice['name'] for choice in parameter['choices']].index(value)
            if parameter['type'] == 'continuous':
                continuous_words[local // 32] |= 1 << (local % 32)
                word = struct.unpack('<I', struct.pack('<f', float(real(value)[:-1])))[0]
            else:
                word = int(float(real(value)[:-1])) & 0xFFFFFFFF
            default_bits.append(f'0x{word:08x}u')
        if applicable:
            data.append(f'static const uint32_t engine_{engine}_default_bits[] = {{{", ".join(default_bits)}}};')
            data.append(f'static const uint32_t engine_{engine}_continuous_words[] = '
                        f'{{{", ".join(f"0x{word:08x}u" for word in continuous_words)}}};')
            tables = f'engine_{engine}_default_bits, engine_{engine}_continuous_words'
        else:
            tables = 'nullptr, nullptr'
        engine_layout_rows.append(
            f'    {{{pointer}, {local_indices_label}, {tables}, {len(applicable)}u, {ENGINE_MASKS[engine]}u}}')
    data.append('extern "C" const slate_engine_parameter_layout '
                'slate_engine_parameter_layouts[SLATE_ENGINE_PARAMETER_ENGINE_COUNT] = {\n' +
                ',\n'.join(engine_layout_rows) + '\n};')

    by_envelope_binding = {tuple(p['envelope_control'][key] for key in ('role', 'segment', 'field')): p
                           for p in records if 'envelope_control' in p}
    engine_binding_rows = []
    for engine in ENGINE_NAMES:
        role_rows = []
        for role in ENVELOPE_ROLES:
            indices = [engine_local_indices[engine].get(by_envelope_binding[(role, segment, field)]['name'],
                                                        'SLATE_ENVELOPE_BINDING_ABSENT')
                       for segment, field in ENVELOPE_BINDINGS]
            role_rows.append('        {' + ', '.join(f'{index}u' if type(index) is int else index
                                                       for index in indices) + '}')
        engine_binding_rows.append('    {\n' + ',\n'.join(role_rows) + '\n    }')
    data.append('extern "C" const slate_engine_envelope_binding '
                'slate_engine_envelope_bindings[SLATE_ENGINE_PARAMETER_ENGINE_COUNT][SLATE_ENVELOPE_ROLE_COUNT] = {\n' +
                ',\n'.join(engine_binding_rows) + '\n};')

    randomize_ids, randomize_data = randomize_metadata.render(definition, records, real)
    ids.extend(randomize_ids)
    data.append(randomize_data)
    header = (TEMPLATES / 'parameter_api.h.in').read_text(encoding='utf-8').replace('@IDENTITIES@', '\n'.join(ids))
    header = header.replace('@TYPE_SYMBOLS@', ', '.join(TYPE_SYMBOLS.values()))
    header = header.replace('@LAW_SYMBOLS@', ', '.join(LAW_SYMBOLS.values()))
    header = header.replace('@MORPH_SYMBOLS@', ', '.join(MORPH_KIND_SYMBOLS.values()))
    header = header.replace('@ENVELOPE_ROLE_SYMBOLS@', ', '.join(
        f'SLATE_ENVELOPE_ROLE_{role.upper()}' for role in ENVELOPE_ROLES))
    header = header.replace('@GRAPH_SYMBOLS@', ', '.join(
        [f'SLATE_PARAMETER_GRAPH_{role.upper()} = SLATE_ENVELOPE_ROLE_{role.upper()}' for role in ENVELOPE_ROLES] +
        [f'SLATE_PARAMETER_GRAPH_{graph.upper()}' for graph in KICK_GRAPHS] + ['SLATE_PARAMETER_GRAPH_COUNT']))
    for placeholder, prefix, vocabulary in (('UPDATE', '', UPDATE_CLASSES), ('DISPLAY', 'DISPLAY_', DISPLAY_PROJECTIONS),
                                           ('PANEL', 'PANEL_', PANEL_FORMATS), ('SECTION', 'SECTION_', UI_SECTIONS),
                                           ('ACTION', 'ACTION_', UI_ACTIONS)):
        header = header.replace(f'@{placeholder}_SYMBOLS@', ', '.join('SLATE_PARAMETER_' + prefix + value.upper()
                                                                 for value in vocabulary))
    header = header.replace('*/\n', '*/\n// Generated from definitions/parameters; do not edit.\n', 1)
    source = (TEMPLATES / 'parameter_runtime.cpp.in').read_text(encoding='utf-8').replace('@DATA@', '\n'.join(data))
    source = source.replace('*/\n', '*/\n// Generated from definitions/parameters; do not edit.\n', 1)
    mapping = _controller_map(definition, allocations, nrpn_bindings)
    artifacts = {REFERENCE_DIRECTORY / 'engine_midi.md': _engine_controller_reference(mapping).encode('utf-8'),
            DIRECTORY / 'parameters.h': header.encode('utf-8'),
            DIRECTORY / 'parameters.cpp': source.encode('utf-8'),
            DIRECTORY / 'engine_metadata.h': _engine_metadata_header(definition, by_name).encode('utf-8'),
            MIDI_MAP_PATH: (json.dumps(mapping,
                                       indent=2, ensure_ascii=True) + '\n').encode('utf-8')}
    bindings = preset_bindings.render(definition, allocations, engine_local_indices)
    if bindings is not None:
        header, local_limits = bindings
        template = (TEMPLATES / 'preset_bindings.h.in').read_text(encoding='utf-8')
        codec_enum = 'enum class ScalarCodec : uint8_t { ' + ', '.join(
            f'{name} = {value}' for name, value in preset_bindings.SCALAR_CODECS.items()
        ) + ' };'
        artifacts[DIRECTORY / 'preset_bindings.h'] = (
            template.replace('@SCALAR_CODEC@', codec_enum).replace('@BINDINGS@', header).encode('utf-8')
        )
        artifacts[PRESET_LIMITS.relative_to(ROOT)] = (json.dumps(local_limits, indent=2) + '\n').encode('utf-8')
        artifacts.update(editor_catalog.render(definition, allocations, mapping, local_limits))
    return licensed_artifacts(artifacts)
