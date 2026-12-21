# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Validate and explicitly write or nonmutatingly check canonical parameters."""

import argparse
from copy import deepcopy
from pathlib import Path
import sys

from slate_tools.generation.parameter_validation import (
    ParameterError, eligible_modulation_ccs, load_json, midi_group_mask, validate, whole_note_fractions,
)
from slate_tools.generation.parameter_rendering import DIRECTORY, REFERENCE_DIRECTORY, render
from slate_tools.generation import editor_catalog, envelope_shapes, fm_algorithms, fm_ratios, scales
from slate_tools.generation.wavetable_format import FORMAT, MAX_FRAMES
from slate_tools.common.generated_artifacts import synchronize

from slate_tools.common.paths import ROOT
DEFINITIONS = ROOT / 'definitions/parameters'


def resolve_choice_catalogs(definition):
    catalogs = definition.pop('choice_catalogs', None)
    if type(catalogs) is not dict or not catalogs:
        raise ParameterError('parameters: expected shared choice catalogs')
    long_divisions = catalogs.pop('modulation_division_long', None)
    if type(long_divisions) is not list or not long_divisions:
        raise ParameterError('parameters: expected long modulation divisions')
    regular_divisions = catalogs.get('regular_division')
    if type(regular_divisions) is not list or not regular_divisions:
        raise ParameterError('parameters: expected regular divisions')
    fractions = whole_note_fractions(regular_divisions)
    modulation_divisions = list(long_divisions)
    modulation_divisions.extend(
        choice for choice, (numerator, denominator) in zip(regular_divisions, fractions)
        if numerator * 32 >= denominator and numerator <= 16 * denominator
    )
    catalogs['envelope_shape'] = envelope_shapes.choices()
    catalogs['fm_algorithm'] = fm_algorithms.choices()
    catalogs['fm_ratio'] = fm_ratios.choices()
    catalogs['scale'] = scales.choices()
    fm_algorithms.check_route_parameters(definition['parameters'])
    catalogs['modulation_division'] = [
        {**choice, 'nrpn_code': index}
        for index, choice in enumerate(modulation_divisions)
    ]
    source_rows = definition.get('modulation_sources', [])
    catalogs['modulation_source'] = [
        {'name': row['token'], 'label': row['label'],
         'compact_label': row.get('compact_label', row['label']), 'nrpn_code': index}
        for index, row in enumerate(source_rows)
    ] + [{'name': 'NONE', 'label': 'None', 'nrpn_code': len(source_rows)}]
    destinations = sorted(
        (parameter for parameter in definition['parameters']
         if parameter['modulation']['destination']),
        key=lambda parameter: parameter['name'])
    catalogs['modulation_destination'] = [
        {'name': parameter['modulation']['token'],
         'label': parameter['modulation'].get(
             'label', parameter['display'].get('compact_label', parameter['display']['label'])),
         'nrpn_code': index}
        for index, parameter in enumerate(destinations)
    ] + [{'name': 'NONE', 'label': 'None', 'nrpn_code': len(destinations)}]
    catalogs['eligible_modulation_cc'] = [
        {'name': f'CC{controller}', 'label': f'CC{controller}'}
        for controller in eligible_modulation_ccs(definition)
    ]
    referenced = set()
    parameters = list(definition.get('parameters', []))
    for family in definition.get('parameter_families', []):
        parameters.extend(field['parameter'] for field in family['fields'])
    for parameter in parameters:
        catalog_name = parameter.pop('choice_catalog', None)
        if catalog_name is None:
            continue
        if type(catalog_name) is not str or catalog_name not in catalogs:
            raise ParameterError(f"{parameter.get('name', 'parameter')}: unknown choice catalog")
        if parameter.get('choices') != []:
            raise ParameterError(f"{parameter.get('name', 'parameter')}: catalog choices cannot be overridden")
        choices = catalogs[catalog_name]
        if type(choices) is not list or not choices:
            raise ParameterError(f"{catalog_name}: expected choice list")
        parameter['choices'] = deepcopy(choices)
        if parameter['type'] == 'enum':
            last_choice = len(choices) - 1
            parameter['native']['max'] = last_choice
            parameter['law']['physical_max'] = last_choice
        referenced.add(catalog_name)
    if referenced != set(catalogs):
        raise ParameterError('parameters: unused shared choice catalog')
    return definition


INDEX_TOKEN = '{index}'


def _indexed(value, index):
    """Substitute a family member index in every template string; an exact token is an integer slot."""
    if isinstance(value, dict):
        return {key: _indexed(item, index) for key, item in value.items()}
    if isinstance(value, list):
        return [_indexed(item, index) for item in value]
    if value == INDEX_TOKEN:
        return int(index)
    if isinstance(value, str):
        return value.replace(INDEX_TOKEN, index)
    return value


def expand_parameter_families(definition):
    families = definition.get('parameter_families', [])
    if type(families) is not list:
        raise ParameterError('parameter_families: expected a list')
    parameters = list(definition['parameters'])
    names = set()
    page_families = {page['name']: page.get('family') for page in definition.get('pages', [])}
    for family in families:
        if type(family) is not dict or set(family) != {'name', 'count', 'digits', 'page', 'fields'}:
            raise ParameterError('parameter_families: invalid family fields')
        family_name = family['name']
        count = family['count']
        digits = family['digits']
        fields = family['fields']
        if type(family_name) is not str or type(count) is not int or count <= 0 or \
                type(digits) is not int or digits <= 0 or type(fields) is not list or not fields:
            raise ParameterError('parameter_families: invalid family bounds')
        field_names = set()
        for field in fields:
            if type(field) is not dict or set(field) != {'name', 'parameter'} or \
                    type(field['name']) is not str or '{index}' not in field['parameter'].get('name', ''):
                raise ParameterError(f'{family_name}: invalid indexed parameter template')
            if field['name'] in field_names:
                raise ParameterError(f'{family_name}: duplicate field name')
            field_names.add(field['name'])
            for index in range(1, count + 1):
                parameter = _indexed(deepcopy(field['parameter']), f'{index:0{digits}d}')
                first_cc = parameter.get('midi', {}).pop('cc_first', None)
                if first_cc is not None:
                    if type(first_cc) is not int or parameter['midi'].get('cc') != []:
                        raise ParameterError(f'{parameter["name"]}: invalid family cc_first')
                    parameter['midi']['cc'] = [first_cc + index - 1]
                for ui in parameter.get('ui', []):
                    if page_families.get(ui.get('page')) == family_name:
                        ui['member'] = index
                if parameter['name'] in names:
                    raise ParameterError(f'{parameter["name"]}: duplicate generated parameter family member')
                names.add(parameter['name'])
                parameters.append(parameter)
    definition['parameters'] = parameters
    return definition


def inputs():
    definition = expand_parameter_families(load_json(DEFINITIONS / 'parameters.json'))
    definition = resolve_choice_catalogs(definition)
    definition['nrpn_layout'] = load_json(DEFINITIONS / 'nrpn_layout.json')
    mask = midi_group_mask(definition['midi_groups'])
    first_bank = FORMAT['initial_bank_id']
    last_bank = first_bank + FORMAT['max_banks'] - 1
    for parameter in definition['parameters']:
        if parameter['persistence']['codec'] == 'asset_ref':
            for section, low, high in (('native', 'min', 'max'), ('law', 'physical_min', 'physical_max')):
                domain = parameter[section]
                if (domain[low], domain[high]) != ('initial_bank_id', 'last_bank_id'):
                    raise ParameterError(f"{parameter['name']}: inconsistent bank number domain")
                domain[low], domain[high] = first_bank, last_bank
            for context, value in parameter['defaults'].items():
                if value == 'initial_bank_id':
                    parameter['defaults'][context] = first_bank
        if parameter['native']['max'] == 'max_frames':
            if parameter['law']['physical_max'] != 'max_frames':
                raise ParameterError(f"{parameter['name']}: inconsistent wavetable frame domain")
            if 'bank_parameter' not in parameter or parameter.get('bank_kind') != 'single':
                raise ParameterError(f"{parameter['name']}: wavetable frame domain requires a SINGLE bank")
            parameter['native']['max'] = parameter['law']['physical_max'] = MAX_FRAMES
        if parameter['native']['max'] == 'midi_groups':
            for section, key in (('native', 'max'), ('defaults', 'startup'), ('law', 'physical_max')):
                if parameter[section][key] != 'midi_groups':
                    raise ParameterError(f"{parameter['name']}: inconsistent MIDI group domain")
                parameter[section][key] = mask
    return definition, load_json(DEFINITIONS / 'identities.json')


def generate(*, check=False, output_root=ROOT):
    definition, ledger = inputs()
    artifacts = render(definition, validate(definition, ledger))
    if DIRECTORY / 'preset_bindings.h' not in artifacts:
        raise ParameterError('parameters: missing executable preset bindings')
    root = Path(output_root)
    for directory in (DIRECTORY, REFERENCE_DIRECTORY, editor_catalog.DIRECTORY):
        if check and directory == REFERENCE_DIRECTORY:
            continue
        outputs = {path: data for path, data in artifacts.items() if path.parent == directory}
        synchronize(root, directory, outputs, check=check, error_type=ParameterError, label='parameter')
    return True


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument('--write', action='store_true')
    mode.add_argument('--check', action='store_true')
    args = parser.parse_args()
    try:
        generate(check=args.check)
    except (OSError, ValueError) as error:
        print(f'FAIL parameters: {error}', file=sys.stderr)
        return 1
    print('PASS parameters: ' + ('check' if args.check else 'write'))
    return 0


if __name__ == '__main__':
    sys.exit(main())
