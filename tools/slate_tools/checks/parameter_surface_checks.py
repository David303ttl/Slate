# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Shared validation checks for public scalar address bands and documentation output boundaries."""

from copy import deepcopy
from unittest.mock import patch

from slate_tools.generation import editor_catalog, parameters
from slate_tools.generation.parameter_validation import (
    NRPN_ALLOCATABLE_ADDRESS_COUNT, NRPN_NULL_SELECTION_ADDRESS, PUBLIC_SCALAR_BAND,
    ParameterError, require, validate,
)


def check_documentation_output_boundary():
    """Verify check-mode freshness skips generated docs while write-mode emits them."""
    with patch.object(parameters, 'synchronize') as synchronize:
        parameters.generate(check=True)
        require([call.args[1] for call in synchronize.call_args_list] ==
                [parameters.DIRECTORY, editor_catalog.DIRECTORY],
                'parameter freshness check consumed generated documentation')
    with patch.object(parameters, 'synchronize') as synchronize:
        parameters.generate(check=False)
        require([call.args[1] for call in synchronize.call_args_list] ==
                [parameters.DIRECTORY, parameters.REFERENCE_DIRECTORY, editor_catalog.DIRECTORY],
                'parameter generation omitted generated documentation output')
    return 2


def check_public_scalar_bands(definition, ledger):
    """Public editor scalars live above the NRPN space; NRPN and CC routes can never reach them."""
    checks = 0
    allocations = validate(definition, ledger)
    public = [parameter['name'] for parameter in definition['parameters'] if parameter['midi'].get('public', False)]
    first, count = PUBLIC_SCALAR_BAND['first'], PUBLIC_SCALAR_BAND['count']
    require(first == 0x4000 and count == 0x100 and first > NRPN_NULL_SELECTION_ADDRESS
            and first + count <= 1 << 16, 'public scalar band overlaps the NRPN address space')
    require(sorted(allocations['public', name][0] for name in public) == list(range(len(public)))
            and len(public) == sum(key[0] == 'public' for key in allocations),
            'public scalar allocations are not one dense active band')
    require(all(not entry['midi']['nrpn'] and not entry['midi']['cc']
                for entry in definition['parameters'] if entry['midi'].get('public', False)),
            'a public scalar has an NRPN or CC route')
    require(all(allocation[0] + allocation[2] <= NRPN_ALLOCATABLE_ADDRESS_COUNT
                for key, allocation in allocations.items() if key[0] == 'nrpn'),
            'an NRPN allocation reaches the null selection or the public band')

    def rejects(case, mutation):
        nonlocal checks
        d, l = deepcopy((definition, ledger))
        mutation(d, l)
        try:
            validate(d, l)
        except ParameterError:
            checks += 1
            return
        raise RuntimeError(f'parameters: {case}: malformed public scalar accepted')

    def record(d, name):
        return next(p for p in d['parameters'] if p['name'] == name)

    rejects('public NRPN route', lambda d, _: record(d, 'engine.sub.articulation.portamento_mode')['midi'].update(public=True))
    rejects('public scalar with an NRPN placement', lambda d, _: d['nrpn_layout']['blocks'].append(
        {'label': 'fixture_public', 'msb': 127, 'fields': ['output.mode']}))
    rejects('public CC route', lambda d, _: record(d, 'output.mode')['midi'].update(cc=[3]))
    rejects('public timbre-owned parameter', lambda d, _: record(d, 'output.timbre_level')['midi'].update(
        public=True, nrpn=False))
    rejects('automation lane on a timbre field', lambda d, _: record(d, 'output.timbre_level')['midi'].update(
        automation=True))
    rejects('unallocated public scalar', lambda d, _: record(d, 'system.screensaver')['midi'].update(public=False)
            or record(d, 'transport.command')['midi'].update(public=True))
    rejects('missing public allocation', lambda d, l: l['events'].remove(
        {'action': 'allocate', 'space': 'public', 'name': 'midi.receive_channel'}))
    rejects('public allocation without a public scalar', lambda d, l: l['events'].append(
        {'action': 'allocate', 'space': 'public', 'name': 'transport.command'}))
    rejects('public identity reuse', lambda d, l: l['events'].append(
        {'action': 'allocate', 'space': 'public', 'name': 'output.mode'}))
    rejects('public band exhaustion', lambda d, l: l['events'].extend(
        {'action': 'allocate', 'space': 'public', 'name': f'fixture.public_{index}'} for index in range(count)))
    rejects('public span', lambda d, l: l['events'].append(
        {'action': 'allocate', 'space': 'public', 'name': 'fixture.span', 'span': 2}))
    return checks
