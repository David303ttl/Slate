# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Schema, identity, freshness and production-source parameter tests."""

from slate_tools.build import toolchain
from copy import deepcopy
import itertools
import json
import re
from pathlib import Path
import tempfile

from slate_tools.generation import editor_catalog, parameters
from slate_tools.generation.preset_bindings import ENGINE_SELECTOR
from slate_tools.generation.parameter_validation import (
    FLOAT32_MAX_NATIVE_GRID_INTERVALS, FLOAT32_MIN_GRID_STEP,
    MIDI_FINE_VALUE_COUNT, MIDI_NRPN_ADDRESS_RADIX, NRPN_ALLOCATABLE_ADDRESS_COUNT, NRPN_NULL_SELECTION_ADDRESS,
    ENGINE_MASKS, ENGINE_NAMES, MIDI_CC_COUNT, MIDI_NRPN_CAPABILITY_OWNERS, RESERVED_CC,
    MODULATION_PROTOCOL_RESERVED_CC, MODULATION_SOURCE_CC_PARAMETERS, eligible_modulation_ccs,
    MIDI_LSB_CC_COUNT, MIDI_LSB_FIRST_CC, MIDI_STANDARD_PREFIX_CC, MIDI_VELOCITY_PREFIX_CC,
    ParameterError, SCHEMA_VERSION, IDENTITY_SCHEMA_VERSION,
    generated_panel_bindings, identities, index_domain_span, nrpn_allocations, expand_layout_pattern,
    DYNAMIC_PAGE_PARAMETER_PREFIXES, load_json, midi_nrpn_coverage, midi_required_parameters, validate,
    validate_editor_scales,
    float32_spacing_toward)
from slate_tools.generation.parameter_rendering import MIDI_MAP_PATH, render, DIRECTORY
from slate_tools.images.wavetable_author import factory_single_numbers
from slate_tools.build import production
from slate_tools.checks import arm_fixture_support, parameter_surface_checks
from slate_tools.common.paths import ROOT
DEFAULT_NEAR_ZERO = 0.00000001
DEFAULT_NEAR_INTEGER_BELOW = 0.99999999
DEFAULT_NEAR_INTEGER_ABOVE = 1.00000001
DEFAULT_NEAR_DISCRETE_MAXIMUM = 1.99999999
FRACTIONAL_INTEGER_DEFAULT_JSON_TOKEN = '0.99999999999999999'
INTEGER_DEFAULT_JSON_TOKEN = '1'
FLOAT_INTEGER_DEFAULT_JSON_TOKEN = '1.0'
EXTERNAL_IDENTITY_FIXTURE_NAMES = ('engine.sub.articulation.transition', 'engine.sub.osc.sub_shape')


def require(condition, message):
    if not condition:
        raise RuntimeError('parameters: ' + message)


def _schema_rejections(definition, ledger):
    checks = 0
    definition = deepcopy(definition)
    first = ('mod.lfo.1.shape', 'engine.sub.articulation.transition')
    selected = {p['name']: p for p in definition['parameters'] if p['name'] in first}
    definition['parameters'] = ([selected[name] for name in first] +
                                [p for p in definition['parameters'] if p['name'] not in selected])

    def rejects(case, mutation):
        nonlocal checks
        d, l = deepcopy((definition, ledger))
        mutation(d, l)
        try:
            validate(d, l)
        except ParameterError:
            checks += 1
            return
        raise RuntimeError(f'parameters: {case}: malformed definition accepted')

    def field(d, name):
        return next(p for p in d['parameters'] if p['name'] == name)

    rejects('missing morph on timbre value', lambda d, _: field(d, 'engine.sub.articulation.transition').pop('morph'))
    rejects('invalid morph on enum', lambda d, _: field(d, 'engine.sub.articulation.transition').update(morph='native'))
    rejects('morph on global parameter', lambda d, _: field(d, 'transport.internal_tempo').update(morph='native'))
    rejects('randomize on global parameter',
            lambda d, _: field(d, 'transport.internal_tempo').update(randomize={'exclude': True}))
    rejects('randomize range inverted',
            lambda d, _: field(d, 'filter.synthesis.lowpass.cutoff').update(randomize={'min': 0.9, 'max': 0.2}))
    rejects('randomize range outside native',
            lambda d, _: field(d, 'filter.synthesis.lowpass.cutoff').update(randomize={'min': 0, 'max': 2}))
    rejects('randomize range on enum',
            lambda d, _: field(d, 'filter.synthesis.lowpass.type').update(randomize={'min': 0, 'max': 1}))
    rejects('audible on unnormalized level', lambda d, _: field(d, 'accent.level').update(randomize={'audible': True}))
    rejects('exclude with range',
            lambda d, _: field(d, 'output.timbre_level').update(randomize={'exclude': True, 'min': 0, 'max': 1}))
    rejects('unknown page randomize group',
            lambda d, _: next(p for p in d['pages'] if p['name'] == 'sound.filter').update(randomize='pitch'))
    rejects('page randomize repeats its section group',
            lambda d, _: next(p for p in d['pages'] if p['name'] == 'sound.filter').update(randomize='osc'))
    rejects('randomize audible floor at full level', lambda d, _: d['randomize'].update(audible_floor=1))
    rejects('randomize without routes', lambda d, _: d['randomize'].update(route_count_max=0))

    def destination(d, token):
        return next(p for p in d['parameters'] if p['modulation'].get('token') == token)['modulation']

    rejects('duplicate route label', lambda d, _: destination(d, 'FM_PORTA').update(label='SGLD'))
    rejects('wide route label', lambda d, _: destination(d, 'FM_PORTA').update(label='FMGLID'))

    cutoff = 'filter.synthesis.lowpass.cutoff'
    mirror = dict(page='perf.output', slot=3, mirror=True)

    def free_mirror_slot(d):
        field(d, 'engine.sub.velocity.curve').update(ui=[dict(page='mod.steps', slot=1)])
        return field(d, cutoff)

    layout = deepcopy(definition)
    free_mirror_slot(layout)['ui'].append(mirror)
    validate(layout, ledger)
    rejects('undeclared PERF mirror', lambda d, _: free_mirror_slot(d)['ui'].append(dict(page='perf.output', slot=3)))
    rejects('mirror without home', lambda d, _: free_mirror_slot(d).update(ui=[mirror]))
    page = next(p for p in layout['pages'] if p['name'] == 'sound.sub.art')
    page['alternate_selector'] = 'engine.sub.articulation.portamento_mode'
    field(layout, 'engine.sub.articulation.portamento_time')['ui'][0].update(slot=1, gesture='alternate')
    field(layout, 'engine.sub.pitch.bend_range')['ui'][0].update(slot=1, gesture='third')
    validate(layout, ledger)
    rejects('third binding on binary selector',
            lambda d, _: field(d, 'mod.lfo.1.run_mode')['ui'][0].update(slot=2, gesture='third'))

    frame_name = 'engine.wt.osc1.frame'
    rejects('frame bank naming a non-bank field',
            lambda d, _: field(d, frame_name).update(bank_parameter=frame_name))
    rejects('frame bank naming no field',
            lambda d, _: field(d, frame_name).update(bank_parameter='engine.wt.osc9.bank'))
    rejects('frame bank of another engine',
            lambda d, _: field(d, frame_name).update(bank_parameter='engine.fm.op1.bank'))
    rejects('frame bank with wrong kind',
            lambda d, _: field(d, frame_name).update(bank_kind='morph'))
    rejects('frame field without bank kind',
            lambda d, _: field(d, frame_name).pop('bank_kind'))
    rejects('FM frame links to another operator',
            lambda d, _: field(d, 'engine.fm.op1.frame').update(bank_parameter='engine.fm.op2.bank'))

    def remove_bank_links(d, _):
        for record in d['parameters'] + [item['parameter'] for family in d.get('parameter_families', [])
                                         for item in family['fields']]:
            record.pop('bank_parameter', None)
            record.pop('bank_kind', None)

    rejects('bank frame domain without a bank link', remove_bank_links)

    def fm_morph_selector(d, _):
        field(d, 'engine.fm.op1.bank')['bank_kinds'] = ['morph']

    rejects('FM bank accepts MORPH', fm_morph_selector)

    def fm_bank_coarse_nrpn(d, _):
        field(d, 'engine.fm.op1.bank')['midi'].pop('nrpn_requires_fine')

    rejects('FM bank lacks 14-bit NRPN', fm_bank_coarse_nrpn)

    def duplicate_bank_pair(d, _):
        field(d, 'engine.wt.osc2.bank')['midi']['cc_pair'] = \
            field(d, 'engine.wt.osc1.bank')['midi']['cc_pair'][:]

    rejects('duplicate paired CC route', duplicate_bank_pair)

    def ordinary_cc_collision(d, _):
        field(d, 'engine.wt.osc1.level')['midi']['cc'] = [85]

    rejects('paired CC collides with direct CC', ordinary_cc_collision)

    def fm_cc_pair(d, _):
        field(d, 'engine.fm.op1.bank')['midi']['cc_pair'] = [85, 111]

    rejects('FM bank exposes paired CC', fm_cc_pair)

    def configure_numeric_default(d, kind, unit, maximum, default):
        parameter = d['parameters'][0]
        parameter.update(type=kind, choices=[])
        if 'morph' in parameter:
            parameter['morph'] = 'native' if kind == 'continuous' else 'snap'
        parameter['native'] = dict(unit=unit, min=0, max=maximum, step=1)
        parameter['defaults'] = {context: default for context in d['contexts']}
        parameter['law'].update(unit=unit, physical_min=0, physical_max=maximum)
        parameter['display']['kind'] = 'number'
        parameter['persistence']['codec'] = 'float32' if kind == 'continuous' else 'int32'

    def raw_numeric_default(kind, unit, maximum, token, path):
        fixture = deepcopy(definition)
        configure_numeric_default(fixture, kind, unit, maximum, 1)
        serialized = json.dumps(fixture)
        authored_default = '"acid.initial": 1'
        require(authored_default in serialized, 'numeric default fixture has no target context')
        path.write_text(serialized.replace(authored_default, f'"acid.initial": {token}', 1), encoding='utf-8')

    mutations = [
        ('divergent filter ceiling', lambda d,l: next(p for p in d['parameters']
          if p['name'] == 'filter.utility.width')['law'].update(physical_max=20000)),
        ('page listing an engine with no bound parameter', lambda d,l: next(
            page for page in d['pages'] if page['name'] == 'sound.utility')['engines'].insert(0, 'acid')),
        ('unknown definition field', lambda d,l: d.update(extra=True)),
        ('boolean schema version', lambda d,l: d.update(schema_version=True)),
        ('unsupported schema version', lambda d,l: d.update(schema_version=SCHEMA_VERSION + 1)),
        ('duplicate context', lambda d,l: d['contexts'].append(d['contexts'][0])),
        ('empty engines', lambda d,l: d.update(engines=[])),
        ('duplicate engine name', lambda d,l: d['engines'].append(deepcopy(d['engines'][0]))),
        ('engine order differs from selector choices', lambda d,l: d['engines'].reverse()),
        ('reserved engine enumerator', lambda d,l: d['engines'][0].update(enumerator='unbound')),
        ('duplicate engine enumerator', lambda d,l: d['engines'][0].update(enumerator=d['engines'][1]['enumerator'])),
        ('unknown engine default context', lambda d,l: d['engines'][0].update(default_context='unknown.context')),
        ('nonboolean engine single_instance', lambda d,l: d['engines'][0].update(single_instance=1)),
        ('duplicate parameter', lambda d,l: d['parameters'].append(deepcopy(d['parameters'][0]))),
        ('unknown parameter field', lambda d,l: d['parameters'][0].update(extra=True)),
        ('unknown parameter operation', lambda d,l: d['parameters'][0].update(operation='engine_switch')),
        ('invalid semantic name', lambda d,l: d['parameters'][0].update(name='bad-name')),
        ('namespace mismatch', lambda d,l: d['parameters'][0].update(namespace='wrong')),
        ('unsupported parameter type', lambda d,l: d['parameters'][0].update(type='integer')),
        ('unknown native unit', lambda d,l: d['parameters'][0]['native'].update(unit='unknown')),
        ('minimum excludes default', lambda d,l: d['parameters'][0]['native'].update(min=1)),
        ('invalid discrete step', lambda d,l: d['parameters'][0]['native'].update(step=0.3)),
        ('NaN maximum', lambda d,l: d['parameters'][0]['native'].update(max=float('nan'))),
        ('infinite maximum', lambda d,l: d['parameters'][0]['native'].update(max=float('inf'))),
        ('float32 overflow', lambda d,l: d['parameters'][0]['native'].update(max=1e40)),
        ('integer conversion overflow', lambda d,l: d['parameters'][0]['native'].update(max=10**1000)),
        ('unknown default choice', lambda d,l: d['parameters'][0]['defaults'].update({'acid.initial': 'unknown'})),
        ('missing context default', lambda d,l: d['parameters'][0]['defaults'].pop('acid.initial')),
        ('incompatible law', lambda d,l: d['parameters'][0]['law'].update(kind='log')),
        ('nonboolean inverse flag', lambda d,l: d['parameters'][0]['law'].update(inverse=1)),
        ('incompatible display kind', lambda d,l: d['parameters'][0]['display'].update(kind='number')),
        ('excessive decimal precision', lambda d,l: d['parameters'][0]['display'].update(decimals=7)),
        ('display unit mismatch', lambda d,l: d['parameters'][0]['display'].update(unit='seconds')),
        ('UI slot overflow', lambda d,l: d['parameters'][0]['ui'][0].update(slot=5)),
        ('duplicate UI binding', lambda d,l: d['parameters'][1].update(ui=deepcopy(d['parameters'][0]['ui']))),
        ('reserved MIDI CC', lambda d,l: d['parameters'][0]['midi'].update(cc=[6])),
        ('CC projection without route', lambda d,l: d['parameters'][1]['midi'].update(cc=[])),
        ('unknown CC switch choice', lambda d,l: d['parameters'][1]['midi']['cc_projection'].update(on='unknown')),
        ('CC editor projection without scale', lambda d,l: d['parameters'][1]['midi'].update(
            cc_projection={'kind': 'editor_scale'})),
        ('nonboolean NRPN identifier', lambda d,l: d['parameters'][0]['midi'].update(nrpn='yes')),
        ('authored public editor flag', lambda d,l: d['parameters'][0]['midi'].update(sysex='yes')),
        ('authored external persistence flag', lambda d,l: d['parameters'][0]['persistence'].update(external=True)),
        ('incompatible persistence codec', lambda d,l: d['parameters'][0]['persistence'].update(codec='float32')),
        ('invalid modulation destination', lambda d,l: d['parameters'][0]['modulation'].update(destination=True)),
        ('duplicate choice name', lambda d,l: d['parameters'][0]['choices'][1].update(name='sine')),
        ('unknown panel field', lambda d,l: d['parameters'][0].update(panel=1)),
        ('nonstring native unit', lambda d,l: d['parameters'][0]['native'].update(unit=[])),
        ('empty parameter catalog', lambda d,l: d.update(parameters=[])),
        ('normalized context collision', lambda d,l: d['contexts'].extend(['collision.name', 'collision_name'])),
        ('normalized parameter collision', lambda d,l: d['parameters'][1].update(name='mod.lfo_1.shape')),
    ]
    for case, mutation in mutations:
        rejects(case, mutation)

    def parameter(d, name):
        return next(p for p in d['parameters'] if p['name'] == name)

    def rename_page(d, l):
        previous = d['pages'][0]['name']
        d['pages'][0]['name'] = 'count'
        for p in d['parameters']:
            for binding in p['ui']:
                if binding['page'] == previous:
                    binding['page'] = 'count'

    rejects('reserved generated page symbol', rename_page)

    for case, mutation in (
        ('unknown page field', lambda d: d['pages'][0].update(extra=True)),
        ('undeclared cross-owner page binding', lambda d: next(page for page in d['pages']
          if page['name'] == 'perf.output').pop('parameter_owners')),
        ('unknown page section', lambda d: d['pages'][0].update(section='extra')),
        ('unknown page action', lambda d: d['pages'][0].update(action='execute')),
        ('timbre page label width', lambda d: d['pages'][0].update(label='NINECHARS')),
        ('per-page layout override', lambda d: d['pages'][0].update(layout='wide')),
        ('compact field label overflow', lambda d: parameter(d,'engine.sub.osc.pulse_level')['display'].update(compact_label='PULSE')),
        ('compact field value overflow', lambda d: parameter(d,'engine.sub.osc.pulse_level')['display'].update(decimals=1)),
        ('choice value overflow', lambda d: parameter(d,'mod.lfo.1.shape')['choices'][1].update(compact_label='FILTER CUT')),
        ('source selector overflow', lambda d: d['modulation_sources'][0].update(compact_label='LFO ONE')),
        ('adjacent values crowd out the gutter', lambda d: parameter(d,'env.filter.amount')['display'].pop('panel_format')),
        ('unsupported panel format', lambda d: parameter(d,'env.filter.amount')['display'].update(panel_format='extra')),
        ('page order collision', lambda d: d['pages'][1].update(order=d['pages'][0]['order'])),
        ('page identity collision', lambda d: d['pages'][1].update(name=d['pages'][0]['name'])),
        ('unknown binding page', lambda d: d['parameters'][0]['ui'][0].update(page='unknown.page')),
        ('wrong binding owner', lambda d: d['pages'][0].update(owner='global', engines=[])),
        ('overwide compact label', lambda d: d['parameters'][0]['display'].update(compact_label='ABCDEFGH')),
        ('unsupported display projection', lambda d: d['parameters'][0]['display'].update(projection='amplitude')),
        ('unsupported display sign', lambda d: d['parameters'][0]['display'].update(sign='optional')),
        ('unsupported update class', lambda d: d['parameters'][0].update(update='sample')),
        ('invalid SUB token spelling', lambda d: parameter(d,'engine.sub.osc.register')['choices'][0].update(name='REGISTER-16')),
        ('upper-case parameter name', lambda d: parameter(d,'engine.sub.osc.register').update(name='engine.sub.osc.REGISTER')),
        ('uppercase enum token changes default identity', lambda d:
         d['parameters'][0]['choices'][1].update(name='TRIANGLE')),
        ('invalid SUB token default', lambda d: parameter(d,'engine.sub.osc.register')['defaults'].update({'sub.neutral':'register_8'})),
        ('NaN continuous default', lambda d: parameter(d,'engine.sub.osc.pulse_width')['defaults'].update({'sub.neutral':float('nan')})),
        ('infinite continuous default', lambda d: parameter(d,'engine.sub.osc.pulse_width')['defaults'].update({'sub.neutral':float('inf')})),
        ('out-of-range default', lambda d: parameter(d,'engine.sub.osc.pulse_width')['defaults'].update({'sub.neutral':1.01})),
        ('missing System target', lambda d: parameter(d,'midi.receive_channel')['defaults'].pop('b')),
        ('System default channel overflow', lambda d: parameter(d,'midi.receive_channel')['defaults'].update(b=17)),
        ('System field in sound layout', lambda d: parameter(d,'midi.receive_channel').update(engines=['sub'])),
        ('global field in sound layout', lambda d: parameter(d,'output.master_gain').update(engines=['sub'])),
        ('System field in sound persistence', lambda d: parameter(d,'midi.receive_channel')['persistence'].update(scope='timbre_sound')),
        ('runtime persistence scope', lambda d: parameter(d,'output.master_gain')['persistence'].update(enabled=True,codec='float32',scope='system_config')),
        ('unknown editor field', lambda d: parameter(d,'engine.sub.osc.pulse_width')['editor'].update(extra=True)),
        ('zero editor step', lambda d: parameter(d,'engine.sub.osc.pulse_width')['editor'].update(step=0)),
        ('NaN editor step', lambda d: parameter(d,'engine.sub.osc.pulse_width')['editor'].update(step=float('nan'))),
        ('infinite fine step', lambda d: parameter(d,'engine.sub.osc.pulse_width')['editor'].update(fine_step=float('inf'))),
        ('too many detents', lambda d: parameter(d,'engine.sub.osc.pulse_width')['editor'].update(fine_step=0.000001)),
        ('off-grid editor endpoint', lambda d: parameter(d,'engine.sub.osc.pulse_width')['editor'].update(step=0.03)),
        ('portamento envelope grid', lambda d: parameter(d,'engine.sub.articulation.portamento_time')['law'].update(editor_scale='envelope_time')),
        ('unknown availability policy', lambda d: parameter(d,'mod.lfo.1.shape').update(availability='catalog')),
        ('unknown bound provider', lambda d: parameter(d,'filter.synthesis.lowpass.cutoff')['ui'][0].update(provider='unknown')),
        ('editable release marked read-only', lambda d: parameter(d,'env.amp.release.duration')['ui'][0].update(read_only=True)),
        ('observed transport status marked editable', lambda d: parameter(d,'transport.status')['ui'][0].update(read_only=False)),
        ('second panel home', lambda d: parameter(d,'env.filter.decay.duration')['ui'].append(
            {'page': 'sound.acid.osc', 'slot': 4})),
        ('alternate field without selector', lambda d: next(page for page in d['pages']
          if page['name'] == 'mod.lfo.1').pop('alternate_selector')),
        ('alternate selector off its page', lambda d: next(page for page in d['pages']
          if page['name'] == 'mod.lfo.1').update(alternate_selector='mod.lfo.2.timebase')),
        ('multi-choice alternate selector', lambda d: next(page for page in d['pages']
          if page['name'] == 'mod.lfo.1').update(alternate_selector='mod.lfo.1.shape')),
        ('member page without indexed label', lambda d: next(page for page in d['pages']
          if page['name'] == 'env.fm.op.ad').update(label='OP A/D')),
        ('unknown page family', lambda d: next(page for page in d['pages']
          if page['name'] == 'env.fm.op.ad').update(family='fm_carrier')),
        ('indexed label without family', lambda d: next(page for page in d['pages']
          if page['name'] == 'sound.fm.level').update(label='LVL{index}')),
        ('unknown graph view', lambda d: next(page for page in d['pages']
          if page['name'] == 'env.amp.ad').update(graph_view='mod3')),
        ('envelope graph of another role', lambda d: next(page for page in d['pages']
          if page['name'] == 'env.amp.ad').update(graph_view='filter')),
        ('second page of one graph', lambda d: next(page for page in d['pages']
          if page['name'] == 'mod.env.2').update(graph_view='mod1')),
        ('graph view on a family page', lambda d: next(page for page in d['pages']
          if page['name'] == 'env.fm.op.ad').update(graph_view='amp')),
        ('kick graph on a shared page', lambda d: next(page for page in d['pages']
          if page['name'] == 'env.amp.ad').update(graph_view='kick_body')),
        ('member page outside SOUND or ENV', lambda d: next(page for page in d['pages']
          if page['name'] == 'env.fm.op.ad').update(section='perf')),
        ('overlapping MIDI receive ownership', lambda d: parameter(d,'transport.clock_source')['ui'][0].update(slot=1)),
        ('unreduced division fraction', lambda d: parameter(d,'linear.division')['choices'][0].update(label='4/2')),
        ('oversized division label', lambda d: parameter(d,'linear.division')['choices'][0].update(label='100/23')),
        ('generated page symbol collision', lambda d: d['parameters'][0].update(name='page.perf.dynamics',namespace='page')),
        ('generated default symbol collision', lambda d: d['parameters'][0].update(name='midi.receive_channel.default_a',namespace='midi')),
    ):
        rejects(case, lambda d,l, mutation=mutation: mutation(d))

    for role in ('amp', 'filter'):
        for field, expected in (('attack.duration', 0.01), ('decay.duration', 0.2),
                                ('sustain_ramp.target', 0.5), ('release.duration', 0.2)):
            require(all(value == expected for value in parameter(definition, f'env.{role}.{field}')['defaults'].values()),
                    f'env.{role}.{field}: ADSR initialization changed')
    rejects('missing ADSR binding', lambda d,l: parameter(d,'env.amp.attack.duration').pop('envelope_control'))
    rejects('envelope stages on different engines', lambda d,l: parameter(d,'env.filter.attack.duration')['engines'].pop())
    rejects('unknown modulation source engine', lambda d,l: d['modulation_sources'][5].update(engines=['unknown']))
    rejects('empty modulation source engines', lambda d,l: d['modulation_sources'][5].update(engines=[]))
    rejects('envelope editor step mismatch', lambda d,l: d['editor_scales'][0]['segments'][1].update(step_value=0.004))
    rejects('fixed frequency editor step mismatch', lambda d,l: d['editor_scales'][1]['segments'][0].update(step_value=0.02))
    rejects('native range off its editor scale', lambda d,l: parameter(d,'engine.kick.click.decay')['native'].update(min=0.00055))
    rejects('native grid on an editor scale', lambda d,l: parameter(d,'engine.kick.click.hp')['native'].update(step=30))
    rejects('active_min not above minimum', lambda d,l: parameter(d,'engine.kick.click.hp')['native'].update(active_min=0))
    rejects('default inside active_min gap', lambda d,l: parameter(d,'engine.kick.click.hp')['defaults'].update({'kick.neutral': 15}))
    rejects('editor scale inside active_min gap', lambda d,l: parameter(d,'engine.kick.click.hp')['native'].update(active_min=40))
    rejects('editor scale unit mismatch', lambda d,l: parameter(d,'engine.kick.click.decay')['law'].update(editor_scale='percussion_frequency'))
    rejects('modulation envelope duration used as destination', lambda d,l:
        parameter(d,'env.mod1.attack.duration').update(modulation=deepcopy(
            parameter(d,'engine.sub.osc.pulse_width')['modulation'])))
    # Normalized C symbols must be unique across parameter and choice names.
    rejects('normalized parameter choice collision', lambda d,l: d['parameters'][1].update(name='mod.route.01.source.none'))
    for semantic_name in ('engine.acid', 'law.linear', 'midi.coarse_value_bits',
                          'midi.fine_value_bits', 'display.radix', 'quantization.half_step',
                          'context.count', 'schema.version'):
        rejects(f"reserved generated identity {semantic_name}", lambda d,l, semantic_name=semantic_name: d['parameters'][0].update(
            name=semantic_name, namespace=semantic_name.split('.')[0]))
    with tempfile.TemporaryDirectory() as directory:
        raw_fixture = Path(directory) / 'parameters.json'
        for kind, unit, maximum in (('bool', 'boolean', 1), ('discrete', 'count', 2)):
            raw_numeric_default(kind, unit, maximum, INTEGER_DEFAULT_JSON_TOKEN, raw_fixture)
            integer_default = load_json(raw_fixture)
            require(type(integer_default['parameters'][0]['defaults']['acid.initial']) is int,
                    'integer JSON default token was not retained as an integer')
            validate(integer_default, ledger)
            for token in (FLOAT_INTEGER_DEFAULT_JSON_TOKEN, FRACTIONAL_INTEGER_DEFAULT_JSON_TOKEN):
                raw_numeric_default(kind, unit, maximum, token, raw_fixture)
                fractional_default = load_json(raw_fixture)
                require(type(fractional_default['parameters'][0]['defaults']['acid.initial']) is float,
                        'decimal JSON default fixture did not parse as float')
                if token == FRACTIONAL_INTEGER_DEFAULT_JSON_TOKEN:
                    require(fractional_default['parameters'][0]['defaults']['acid.initial'] == 1.0,
                            'fractional JSON default no longer exercises float rounding')
                try:
                    validate(fractional_default, ledger)
                except ParameterError:
                    checks += 1
                else:
                    raise RuntimeError('parameters: decimal integer default token accepted')
    for kind, unit, maximum, defaults in (
            ('bool', 'boolean', 1, (DEFAULT_NEAR_ZERO, DEFAULT_NEAR_INTEGER_BELOW)),
            ('discrete', 'count', 2, (DEFAULT_NEAR_INTEGER_BELOW, DEFAULT_NEAR_INTEGER_ABOVE,
                                      DEFAULT_NEAR_DISCRETE_MAXIMUM))):
        for default in defaults:
            rejects(f"nonintegral {kind} default {default!r}", lambda d,l, kind=kind, unit=unit, maximum=maximum, default=default:
                    configure_numeric_default(d, kind, unit, maximum, default))
    continuous = deepcopy(definition)
    configure_numeric_default(continuous, 'continuous', 'normalized', 2, DEFAULT_NEAR_INTEGER_ABOVE)
    validate(continuous, ledger)
    rejects('missing persistence scope', lambda d,l: d['parameters'][0]['persistence'].pop('scope'))
    rejects('unknown persistence scope', lambda d,l: d['parameters'][0]['persistence'].update(scope='unknown'))
    rejects('enabled persistence without scope', lambda d,l: d['parameters'][0]['persistence'].update(scope='none'))
    rejects('global owner with timbre binding', lambda d,l: d['parameters'][0].update(owner='global'))
    rejects('disabled persistence with allocated identity', lambda d,l: d['parameters'][0]['persistence'].update(enabled=False, codec='none'))
    transient = deepcopy(definition)
    transient['parameters'][0]['persistence'].update(enabled=False, codec='none', scope='none')
    retired_storage = deepcopy(ledger)
    retired_storage['events'].append({'action': 'retire', 'space': 'persistence',
                                      'name': transient['parameters'][0]['name']})
    validate(transient, retired_storage)
    event = {'action': 'allocate', 'space': 'persistence', 'name': definition['parameters'][0]['name']}
    retired = dict(event, action='retire')
    for events in ([event, event], [retired], [event, retired, event], [event, retired, retired],
                   [dict(event, space='nrpn')]):
        try:
            identities({'schema_version': IDENTITY_SCHEMA_VERSION, 'events': events})
        except ParameterError:
            checks += 1
        else:
            raise RuntimeError('parameters: malformed identity ledger accepted')
    published = deepcopy(definition)
    family_names = {
        field['parameter']['name'].replace('{index}', f'{index:0{family["digits"]}d}')
        for family in published.get('parameter_families', [])
        for field in family['fields']
        for index in range(1, family['count'] + 1)
    }
    published['parameters'] = [parameter for parameter in published['parameters']
                               if parameter['name'] not in family_names]
    published['parameter_families'] = []
    static_pages = [page for page in published['pages']
                    if 'family' not in page and page['name'] not in DYNAMIC_PAGE_PARAMETER_PREFIXES]
    published['pages'] = static_pages
    _disable_external_identities(published['parameters'])
    index_dimensions = {dimension for dimensions in definition['nrpn_index_domains'].values()
                        for dimension in dimensions}
    for parameter in published['parameters']:
        if parameter['name'] not in index_dimensions:
            parameter['ui'] = []
    published['parameters'][0]['ui'] = deepcopy(definition['parameters'][0]['ui'])
    _fit_pages(published, static_pages)
    published['parameters'][0]['midi'].update(nrpn=True, cc=[16])
    _sync_source_cc_choices(published['parameters'])
    history = dict(schema_version=1, events=[])
    published['nrpn_layout'] = _fitted_nrpn_layout(published)
    require(validate(published, history)[('nrpn', event['name'])] == (0, True, 1), 'allocation failed')
    published['parameters'][0]['midi']['cc'] = [74]
    _sync_source_cc_choices(published['parameters'])
    validate(published, history)
    for cc in (0, 1, 6, 32, 38, 64, 96, 97, 98, 99, 100, 101, *range(120, 128)):
        invalid = deepcopy(published)
        invalid['parameters'][0]['midi']['cc'] = [cc]
        try: validate(invalid, history)
        except ParameterError: checks += 1
        else: raise RuntimeError(f'parameters: reserved CC{cc} accepted')
    published['parameters'][0]['persistence'] = deepcopy(definition['parameters'][0]['persistence'])
    allocation = validate(published, dict(schema_version=1, events=[event]))
    require(allocation[('persistence', event['name'])] == (0, True, 1)
            and allocation[('nrpn', event['name'])] == (0, True, 1), 'identity spaces coupled')
    _disable_persistence(published['parameters'][0])
    published['parameters'][0]['midi']['nrpn'] = False
    published['parameters'][0]['ui'] = []
    published['parameters'][1]['midi'].update(nrpn=True, cc=[68])
    published['parameters'][1]['ui'] = deepcopy(definition['parameters'][1]['ui'])
    _sync_source_cc_choices(published['parameters'])
    _fit_pages(published, static_pages)
    try:
        validate(published, history)
    except ParameterError:
        checks += 1
    else:
        raise RuntimeError('parameters: layout placed a parameter without an NRPN route')
    published['nrpn_layout'] = _fitted_nrpn_layout(published)
    allocations = validate(published, history)
    require(allocations[('nrpn', published['parameters'][1]['name'])] == (0, True, 1)
            and ('nrpn', event['name']) not in allocations, 'layout is the sole NRPN address owner')
    return checks


def _fit_pages(candidate, pages=None):
    """Keep the static pages the candidate still binds, listing only the engines that bind them."""
    pages = candidate['pages'] if pages is None else pages
    page_engines = {}
    for parameter in candidate['parameters']:
        for ui in parameter['ui']:
            page_engines.setdefault(ui['page'], set()).update(parameter['engines'])
    dynamic = {family['page'] for family in candidate.get('parameter_families', [])} | set(DYNAMIC_PAGE_PARAMETER_PREFIXES)
    candidate['pages'] = [
        page if 'family' in page or page['name'] in dynamic else
        dict(page, engines=[engine for engine in page['engines'] if engine in page_engines[page['name']]])
        for page in pages if page['name'] in page_engines or 'family' in page or page['name'] in dynamic]


def _fitted_nrpn_layout(candidate, first=()):
    """One block per NRPN parameter, `first` leading, for a fixture whose routes differ from the shipped layout."""
    records = {parameter['name']: parameter for parameter in candidate['parameters']}
    spans = {name: index_domain_span(dimensions, records)
             for name, dimensions in candidate['nrpn_index_domains'].items()}
    names = [parameter['name'] for parameter in candidate['parameters'] if parameter['midi']['nrpn']]
    names = [name for name in first if name in names] + [name for name in names if name not in first]
    blocks, msb, used = [], 0, 0

    def close_block():
        nonlocal msb, used
        if used:
            msb += -(-used // MIDI_NRPN_ADDRESS_RADIX)
            used = 0

    for name in names:
        span = spans.get(records[name]['midi'].get('nrpn_index_domain'), 1)
        if used + span > MIDI_NRPN_ADDRESS_RADIX:
            close_block()
        if not used:
            blocks.append({'label': f'fixture_{len(blocks)}', 'msb': msb, 'fields': []})
        blocks[-1]['fields'].append(name)
        used += span
    return {'schema_version': 1, 'blocks': blocks}


def _validate_fitted(candidate, ledger, nrpn_first=()):
    """Validate a fixture whose parameter subset leaves some static pages and NRPN placements unbound."""
    _fit_pages(candidate)
    candidate['nrpn_layout'] = _fitted_nrpn_layout(candidate, nrpn_first)
    return validate(candidate, ledger)


def _choice_catalog_checks():
    source = load_json(ROOT / 'definitions/parameters/parameters.json')
    regular = next(parameter for parameter in source['parameters'] if parameter['name'] == 'linear.division')
    source_division = next(parameter for parameter in source['parameters']
                           if parameter['name'] == 'euclidean.source_division')
    require(regular['choice_catalog'] == source_division['choice_catalog'] == 'regular_division' and
            regular['choices'] == source_division['choices'] == [],
            'regular division choices are not authored once')
    resolved = parameters.resolve_choice_catalogs(deepcopy(source))
    regular = next(parameter for parameter in resolved['parameters'] if parameter['name'] == 'linear.division')
    source_division = next(parameter for parameter in resolved['parameters']
                           if parameter['name'] == 'euclidean.source_division')
    require('choice_catalogs' not in resolved and 'choice_catalog' not in regular and
            'choice_catalog' not in source_division and regular['choices'] == source_division['choices'] and
            len(regular['choices']) == 23,
            'regular division choice catalog did not resolve consistently')
    modulation = next(parameter for parameter in resolved['parameters']
                      if parameter['name'] == 'mod.lfo.1.division')
    sequence = next(parameter for parameter in resolved['parameters']
                    if parameter['name'] == 'mod.sequence.division')
    require(modulation['choices'] == sequence['choices']
            and len(modulation['choices']) == 21
            and [choice['label'] for choice in modulation['choices'][:3]] == ['16/1', '8/1', '4/1']
            and len(regular['choices']) == 23,
            'modulation divisions do not share the generated subset and preserve performance divisions')
    checks = 2
    for mutation in (
        lambda d: next(p for p in d['parameters'] if p['name'] == 'euclidean.source_division').update(
            choice_catalog='missing'),
        lambda d: next(p for p in d['parameters'] if p['name'] == 'euclidean.source_division').update(
            choices=[{'name': 'override', 'label': 'Override'}]),
        lambda d: d['choice_catalogs'].update(unused=[{'name': 'unused', 'label': 'Unused'}]),
    ):
        invalid = deepcopy(source)
        mutation(invalid)
        try:
            parameters.resolve_choice_catalogs(invalid)
        except ParameterError:
            checks += 1
        else:
            raise RuntimeError('parameters: invalid shared choice catalog accepted')
    return checks


def _fm_ratio_checks():
    """The ratio catalog fills the 7-bit choice domain in ascending order; malformed catalogs are rejected."""
    from slate_tools.common.files import read_json
    from slate_tools.generation import fm_ratios
    ratios = fm_ratios.load()
    choices = fm_ratios.choices()
    require(len(ratios) == fm_ratios.MAXIMUM_RATIOS and
            [choice['nrpn_code'] for choice in choices] == list(range(len(ratios))),
            'FM ratio choice codes are not the table indices')
    by_label = {ratio['label']: ratio['value'] for ratio in ratios}
    require(by_label['1'] == 1.0 and by_label['4:3'] == 4 / 3 and by_label['3:2'] == 1.5 and
            abs(by_label['SQ2'] ** 2 - 2.0) < 1e-12 and
            ratios[0]['value'] == fm_ratios.MINIMUM_RATIO and ratios[-1]['value'] == fm_ratios.MAXIMUM_RATIO and
            choices[ratios.index(next(r for r in ratios if r['value'] == 1.0))]['name'] == fm_ratios.unity_name(),
            'FM ratio catalog lost an anchor entry')
    entries = read_json(ROOT / fm_ratios.DEFINITION)['ratios']
    rejected = (
        ['1', '2:4'], ['1', '0'], ['1', '1'], ['2', '1'], ['1', '17'], ['1:9', '1'], ['1', '201:200'], ['1', 'e'],
        ['1', '3:1:1'], ['1', '2:1'], ['1', 2], ['2'], [],
        [str(index + 1) for index in range(fm_ratios.MAXIMUM_RATIOS + 1)],
    )
    for rejection in rejected:
        try:
            fm_ratios.parse_catalog(rejection)
        except ValueError:
            continue
        raise RuntimeError(f'FM ratios: invalid catalog accepted: {rejection}')
    require(fm_ratios.parse_catalog(entries) == ratios, 'FM ratio catalog does not reload identically')
    return len(rejected) + 3


def _fm_algorithm_checks():
    """Every row's map parses to its masks; malformed routes, groups and drawings are rejected."""
    from slate_tools.generation import dsp, fm_algorithms, fm_ratios, oscillator_waveforms, scales
    algorithms = fm_algorithms.load()
    for algorithm in algorithms:
        immediate, delayed = fm_algorithms.map_edges(algorithm['name'], fm_algorithms._cells(algorithm))
        require((immediate, delayed) == (fm_algorithms._mask_edges(algorithm['immediate']),
                                         fm_algorithms._mask_edges(algorithm['delayed'])),
                f"FM algorithm {algorithm['name']} map does not reproduce its masks")
    routes = fm_algorithms.routes(algorithms)
    require(len(algorithms) == 34 and set(routes) == {(s, d) for s in range(1, 5)
                                                     for d in range(1, 5) if s != d}, 'FM route coverage')
    for algorithm in algorithms:
        edges = {routes[index] for index in fm_algorithms.algorithm_routes(algorithm, routes)}
        immediate, delayed = fm_algorithms.map_edges(algorithm['name'], fm_algorithms._cells(algorithm))
        require(edges == {(s + 1, d + 1) for s, d in immediate | delayed}, 'FM route membership')
    from slate_tools.generation.parameters import inputs
    fields = [p for p in inputs()[0]['parameters'] if p['name'].startswith('engine.fm.route_')]
    wrong = deepcopy(fields[0])
    wrong['modulation']['token'] = fields[1]['modulation']['token']
    extra = dict(fields[0], name='engine.fm.route_1_1')
    for invalid in (fields[1:], fields + fields[:1], fields + [extra], [wrong] + fields[1:]):
        try:
            fm_algorithms.check_route_parameters(invalid)
        except ValueError:
            continue
        raise RuntimeError('FM algorithms: inconsistent route binding accepted')
    groups = {algorithm['name']: algorithm['groups'] for algorithm in algorithms}
    require(groups['mutual'] == [(1, 2)] and groups['inner_loop'] == [(1, 3)] and
            groups['full_loop'] == [(0, 3)] and groups['dual_mutual'] == [(0, 1), (2, 3)] and
            groups['cascade'] == [(0, 1), (2, 3)] and groups['loop_fork'] == [(0, 1)] and
            groups['loop_merge'] == [(2, 3)] and groups['trio_drive'] == [(0, 2)] and
            not groups['full_matrix'],
            'FM algorithm stepped groups differ from their cycles')
    require([choice['label'] for choice in fm_algorithms.choices()][:2] == ['A01', 'A02'],
            'FM algorithm labels are not generated in catalog order')
    serial = next(algorithm for algorithm in algorithms if algorithm['name'] == 'serial')
    plain = {key: serial[key] for key in ('name', 'title', 'immediate', 'delayed', 'map')}
    mutations = (
        dict(delayed=[0, 4, 0, 0], map=['', '1--->2--->3--->4', '     *====v']),
        dict(immediate=[2, 0, 8, 0], delayed=[0, 0, 0, 2], map=['', '1--->2    3--->4', '     ^=========*']),
        dict(immediate=[2, 4, 8, 0], delayed=[0, 0, 0, 1], map=['', '1--->2--->3--->4', '^======-=======*']),
        dict(map=['', '1--->2--->3--->4', '  ~']),
        dict(map=['+----v', '1--->2--->3--->4', '']),
        dict(map=['', '1--->2--->3--->4', '1']),
        dict(title='TWELVE CHARS'),
        dict(map=['', '1--->2--->3    4', '']),
    )
    for mutation in mutations:
        try:
            fm_algorithms.validate_algorithm({**deepcopy(plain), **mutation})
        except ValueError:
            continue
        raise RuntimeError(f'FM algorithms: invalid row accepted: {mutation}')
    non_contiguous = {(0, 2), (2, 0)}
    try:
        fm_algorithms.stepped_groups(non_contiguous, set())
    except ValueError:
        pass
    else:
        raise RuntimeError('FM algorithms: non-contiguous stepped group accepted')
    with tempfile.TemporaryDirectory() as directory:
        root = Path(directory)
        for path in (fm_algorithms.DEFINITION, fm_ratios.DEFINITION, scales.DEFINITION,
                     oscillator_waveforms.DEFINITION,
                     Path('definitions/dsp/envelope_shapes.json')):
            (root / path).parent.mkdir(parents=True, exist_ok=True)
            (root / path).write_bytes((ROOT / path).read_bytes())
        dsp.generate(root=root)
        dsp.generate(check=True, root=root)
        (root / fm_algorithms.HEADER).write_bytes(b'stale')
        try:
            dsp.generate(check=True, root=root)
        except ValueError:
            pass
        else:
            raise RuntimeError('FM algorithms: stale generated header accepted')
    return len(mutations) + 6 + _fm_ratio_checks() + _scale_checks()


def _scale_checks():
    """The scale catalog starts chromatic, maps choice codes to table indices and rejects malformed entries."""
    from slate_tools.generation import scales
    catalog = scales.load()
    choices = scales.choices()
    require([choice['nrpn_code'] for choice in choices] == list(range(len(catalog))) and
            catalog[0]['mask'] == (1 << scales.PITCH_CLASSES) - 1 and
            next(scale for scale in catalog if scale['name'] == 'major')['mask'] == 0xAB5,
            'scale catalog lost its chromatic default, choice codes or major mask')
    chromatic = {'name': 'chromatic', 'label': 'Chromatic', 'compact_label': 'CHRO', 'intervals': list(range(12))}
    major = {'name': 'major', 'label': 'Major', 'compact_label': 'MAJ', 'intervals': [0, 2, 4, 5, 7, 9, 11]}
    rejected = (
        [], [major], [chromatic, {**major, 'intervals': [2, 4]}], [chromatic, {**major, 'intervals': [0, 12]}],
        [chromatic, {**major, 'intervals': [0, 4, 2]}], [chromatic, {**major, 'intervals': [0, 2, 2]}],
        [chromatic, {**major, 'compact_label': 'MAJOR'}], [chromatic, {**major, 'name': 'chromatic'}],
        [chromatic, {**major, 'intervals': list(range(12))}], [chromatic, {**major, 'extra': 1}],
    )
    for rejection in rejected:
        try:
            scales.parse_catalog(rejection)
        except ValueError:
            continue
        raise RuntimeError(f'scales: invalid catalog accepted: {rejection}')
    return len(rejected) + 1


def _generation_checks(definition, ledger):
    checks = 0
    allocations = validate(definition, ledger)
    artifacts = render(definition, allocations)
    midi_map = json.loads(artifacts[MIDI_MAP_PATH].decode('utf-8'))
    required = midi_required_parameters(definition)
    require(len(midi_map['nrpn']) == len(required) and midi_map['scope'] == 'midi_013'
            and midi_map['supported_engines'] == list(ENGINE_NAMES),
            'generated MIDI map does not match the supported MIDI-013 panel surface')
    records = {parameter['name']: parameter for parameter in definition['parameters']}
    wavetable_banks = ('engine.wt.osc1.bank', 'engine.wt.osc2.bank')
    fm_banks = tuple(f'engine.fm.op{index}.bank' for index in range(1, 5))
    bank_names = set(wavetable_banks + fm_banks)
    require(bank_names <= records.keys(), 'WT or FM bank selectors are incomplete')
    for name in wavetable_banks:
        bank = records[name]
        require((bank['native']['min'], bank['native']['max']) == (0, 255)
                and set(bank['defaults'].values()) == {0}
                and bank['bank_kinds'] == ['morph', 'single']
                and bank['persistence']['codec'] == 'asset_ref'
                and bank['midi']['nrpn'] and bank['midi']['nrpn_requires_fine']
                and bank['midi']['cc'] == [], f'{name}: bank endpoints, kinds or absolute selectors')
    first_single = factory_single_numbers()[0]
    for name in fm_banks:
        bank = records[name]
        require((bank['native']['min'], bank['native']['max']) == (0, 255)
                and bank['defaults']['fm.neutral'] == first_single
                and bank['bank_kinds'] == ['single']
                and bank['persistence']['codec'] == 'asset_ref'
                and bank['midi']['nrpn'] and bank['midi']['nrpn_requires_fine']
                and bank['midi']['cc'] == [] and 'cc_pair' not in bank['midi'],
                f'{name}: FM banks must select SINGLE with absolute NRPN')
    expected_pairs = {
        'engine.wt.osc1.bank': [85, 111],
        'engine.wt.osc2.bank': [87, 33],
    }
    require({name: records[name]['midi'].get('cc_pair') for name in wavetable_banks} == expected_pairs,
            'Wavetable bank CC pairs changed')
    expected_conditions = {}
    for index in (1, 2):
        expected_conditions[f'engine.wt.osc{index}.position'] = (f'engine.wt.osc{index}.bank', 'morph')
        expected_conditions[f'engine.wt.osc{index}.frame'] = (f'engine.wt.osc{index}.bank', 'single')
    for index in range(1, 5):
        expected_conditions[f'engine.fm.op{index}.frame'] = (f'engine.fm.op{index}.bank', 'single')
    actual_conditions = {name: (p['bank_parameter'], p['bank_kind']) for name, p in records.items()
                         if 'bank_parameter' in p or 'bank_kind' in p}
    require(actual_conditions == expected_conditions,
            'bank-kind field dependencies do not match WT and FM controls')
    checks += 1
    bank_nrpn = {entry['parameter']: entry for entry in midi_map['nrpn'] if entry['parameter'] in bank_names}
    require(bank_nrpn.keys() == bank_names and all(
        entry['resolution_bits'] == 14 and entry['requires_fine']
        and entry['projection']['kind'] == 'absolute_bank_number'
        and entry['domain']['native']['min'] == 0 and entry['domain']['native']['max'] == 255
        for entry in bank_nrpn.values()), 'generated bank NRPN bindings do not cover absolute 0–255')
    source_rows = definition['modulation_sources']
    require([row['token'] for row in source_rows] ==
            ['L1', 'L2', 'L3', 'M1', 'M2', 'AE', 'FE', 'VEL', 'KEY', 'PB', 'RND', 'SEQ',
             'MW', 'AT', 'BR', 'EXP', 'CCA', 'CCB', 'CCC', 'CCD']
            and [row['domain'] for row in source_rows] ==
            ['bipolar', 'bipolar', 'bipolar', 'unipolar', 'unipolar', 'unipolar',
             'unipolar', 'unipolar', 'bipolar', 'bipolar', 'bipolar', 'bipolar'] + ['unipolar'] * 8,
            'modulation source identities or domains changed')
    route_fields = ('source', 'destination', 'depth')
    require(all(f'mod.route.{index:02d}.{field}' in records
                for index in range(1, 9) for field in route_fields)
            and all(f'mod.sequence.step.{index:02d}' in records for index in range(1, 17))
            and all(f'mod.lfo.{index}.{field}' in records
                    for index in range(1, 4)
                    for field in ('rate', 'shape', 'timebase', 'division', 'run_mode'))
            and all(f'env.mod{index}.{field}' in records
                    for index in range(1, 3)
                    for field in ('attack.duration', 'decay.duration',
                                  'sustain_ramp.target', 'release.duration')),
            'expanded modulation controls are incomplete')
    lfo_rate = records['mod.lfo.1.rate']
    require(lfo_rate['midi']['cc'] == [14]
            and all(not parameter['midi']['cc']
                    for parameter in definition['parameters']
                    if parameter['name'].startswith(('mod.', 'env.mod1.', 'env.mod2.'))
                    and parameter['name'] != 'mod.lfo.1.rate'),
            'new modulation controls claim standard direct CC assignments')
    level = records['output.timbre_level']
    mute = records['output.timbre_mute']
    mode = records['output.mode']
    pattern_receive = records['midi.pattern_receive']
    require(pattern_receive['owner'] == 'system' and pattern_receive['type'] == 'bool'
            and pattern_receive['defaults'] == {'a': 0, 'b': 0}
            and pattern_receive['persistence'] == {'enabled': True, 'codec': 'int32', 'scope': 'system_config'}
            and pattern_receive['ui'] == [{'page': 'midi.receive', 'slot': 4}]
            and pattern_receive['midi']['public'] and pattern_receive['midi']['nrpn_excluded']
            and 'midi.pattern_receive' not in {entry['parameter'] for entry in midi_map['nrpn']},
            'Pattern receive is missing its per-timbre System Config contract')
    require((level['native']['min'], level['native']['max']) == (-60, 12),
            'Timbre Level range does not cover the generated output trim contract')
    require(mute['owner'] == 'performance' and mute['type'] == 'bool'
            and mute['defaults'] == {'a': 0, 'b': 0}
            and mute['persistence'] == {'enabled': True, 'codec': 'int32', 'scope': 'project'}
            and mute['ui'] == [{'page': 'perf.output', 'slot': 2}],
            'Timbre Mute is missing its per-timbre Performance contract')
    mute_route = next(entry for entry in midi_map['nrpn']
                      if entry['parameter'] == 'output.timbre_mute')
    require(mute_route['target_scope'] == 'performance'
            and mute_route['projection']['kind'] == 'boolean_codes'
            and mute_route['address'] == allocations['nrpn', 'output.timbre_mute'][0],
            'Timbre Mute NRPN route does not match its generated Performance identity')
    require(mode['owner'] == 'global' and mode['type'] == 'enum'
            and [choice['name'] for choice in mode['choices']] == ['mix', 'split']
            and mode['defaults'] == {'startup': 'mix'}
            and mode['persistence'] == {'enabled': True, 'codec': 'enum_token', 'scope': 'system_config'}
            and mode['ui'] == [{'page': 'setup.general', 'slot': 4}]
            and 'output.mode' not in {entry['parameter'] for entry in midi_map['nrpn']},
            'Output Mode is missing its panel-only System Config contract')
    generated_source = artifacts[DIRECTORY / 'parameters.cpp'].decode('utf-8')
    absent = ', '.join(['SLATE_ENVELOPE_BINDING_ABSENT'] * 4)
    amp_engines = sum(ENGINE_MASKS[engine] for engine in ('acid', 'sub', 'wavetable'))
    require(f'{{{absent}}},' in generated_source and generated_source.count(absent) == 2
            and f'{{SLATE_MODULATION_SOURCE_DOMAIN_UNIPOLAR, {amp_engines}u}}' in generated_source,
            'generated tables omit the absent FM and Kick AMP bindings or the per-engine AE source mask')
    generated_header = artifacts[DIRECTORY / 'parameters.h'].decode('utf-8')
    require('SLATE_PARAMETER_OUTPUT_TIMBRE_MUTE' in generated_header
            and 'SLATE_PARAMETER_OUTPUT_MODE_MIX' in generated_header
            and 'SLATE_PARAMETER_OUTPUT_MODE_SPLIT' in generated_header
            and allocations['persistence', 'output.timbre_mute'][0] <
                allocations['persistence', 'output.mode'][0],
            'generated output controls do not expose their current identities and choices')
    require('SLATE_PARAMETER_CC_PAIR_COUNT' in generated_header
            and 'slate_parameter_cc_pairs' in generated_source
            and 'SLATE_PARAMETER_BANK_CONDITION_COUNT' in generated_header
            and 'slate_parameter_bank_conditions' in generated_source
            and 'SLATE_PARAMETER_BANK_SELECTOR_COUNT' in generated_header
            and 'slate_parameter_bank_selectors' in generated_source,
            'generated bank selector, pair or kind-condition tables are missing')
    scales = validate_editor_scales(definition['editor_scales'])
    require(midi_map['editor_scales']['envelope_time'] == scales['envelope_time']
            and midi_map['editor_scales']['fixed_frequency'] == scales['fixed_frequency'],
            'generated MIDI map omitted the generated editor scale positions')
    utility = [entry for entry in midi_map['nrpn'] if entry.get('owner_constraint')]
    require({entry['parameter'] for entry in utility} == {'filter.utility.base', 'filter.utility.width'}
            and all(entry['requires_fine'] for entry in utility),
            'Utility owner constraint was mixed with the pair-required wire rule')
    require(midi_map['owner_constraints']['coupled_utility_window'] == {
        'parameters': ['filter.utility.base', 'filter.utility.width'],
    }, 'generated MIDI map omitted the Utility owner constraint')
    acid_domains = {entry['parameter']: (entry.get('index_domain'), entry['span'])
                    for entry in midi_map['nrpn'] if entry['parameter'].startswith('acid.')}
    require(acid_domains == {
        'acid.root': (None, 1),
        'acid.length': ('acid_slot', 16), 'acid.meter': ('acid_slot', 16),
        'acid.grid': ('acid_slot', 16),
        'acid.pitch_note': ('acid_pitch_cell', 1024),
        'acid.pitch_octave': ('acid_pitch_cell', 1024),
        'acid.pitch_accent': ('acid_pitch_cell', 1024),
        'acid.pitch_slide': ('acid_pitch_cell', 1024),
        'acid.time_kind': ('acid_time_cell', 1024),
        'acid.time_condition': ('acid_time_cell', 1024),
    }, 'generated ACID NRPNs do not cover scalar, slot and slot-position domains')
    require(all(row['index_dimensions'] for row in midi_map['nrpn']
                if row['parameter'] in {'acid.length', 'acid.pitch_note', 'acid.time_kind'}),
            'generated ACID NRPN map omitted its flat index dimensions')
    attack_cc = next(entry for entry in midi_map['cc']
                     if entry['controller'] == 73 and entry['parameter'] == 'env.amp.attack.duration')
    require(attack_cc['engines'] == ['sub', 'acid', 'wavetable']
            and attack_cc['active_engines'] == attack_cc['engines'],
            'CC73 is missing an executable engine')
    cc_fixture = deepcopy(definition)
    used_cc = {controller for parameter in cc_fixture['parameters']
               if parameter['owner'] == 'timbre'
               for controller in (*parameter['midi']['cc'], *parameter['midi'].get('cc_pair', ()))}
    acid_only_cc = next(controller for controller in range(MIDI_CC_COUNT)
                        if controller not in used_cc | RESERVED_CC | MIDI_STANDARD_PREFIX_CC)
    acid_only = deepcopy(next(parameter for parameter in cc_fixture['parameters']
                              if parameter['name'] == 'engine.sub.osc.saw_level'))
    acid_only.update(name='fixture.acid_only_cc', namespace='fixture', engines=['acid'], ui=[])
    acid_only['midi'].update(nrpn=False, cc=[acid_only_cc])
    acid_only['modulation'] = dict(source=False, destination=False)
    _disable_persistence(acid_only)
    cc_fixture['parameters'].append(acid_only)
    # An engine-specific binding keeps its controller selectable for CC A-D on the other engines.
    cc_fixture_ledger = validate(cc_fixture, ledger)
    require(acid_only_cc in eligible_modulation_ccs(cc_fixture),
            'an engine-specific CC binding removed the controller from the CC A-D choices')
    cc_fixture_artifacts = render(cc_fixture, cc_fixture_ledger)
    cc_fixture_source = cc_fixture_artifacts[DIRECTORY / 'parameters.cpp'].decode('utf-8')
    cc_fixture_map = json.loads(cc_fixture_artifacts[MIDI_MAP_PATH].decode('utf-8'))
    acid_cc = [entry for entry in cc_fixture_map['cc'] if entry['controller'] == acid_only_cc]
    require(f'case {acid_only_cc}: return true;' in cc_fixture_source
            and len(acid_cc) == 1 and acid_cc[0]['engines'] == ['acid']
            and acid_cc[0]['active_engines'] == ['acid'],
            'Acid CC applicability was omitted from the generated map')
    # Binding a controller on every engine without refreshing midi.source_cc.* choices must fail validation.
    common_fixture = deepcopy(cc_fixture)
    common_only = next(parameter for parameter in common_fixture['parameters']
                       if parameter['name'] == 'fixture.acid_only_cc')
    common_only.update(name='fixture.common_cc', engines=list(ENGINE_NAMES))
    rejected_stale_source_cc = False
    try:
        validate(common_fixture, ledger)
    except ParameterError:
        rejected_stale_source_cc = True
    require(rejected_stale_source_cc, 'validator accepted stale midi.source_cc choices after binding a common CC')
    require(acid_only_cc not in eligible_modulation_ccs(common_fixture),
            'a CC bound on every engine stayed selectable for CC A-D')
    # A single CC with a MIDI 1.0 LSB or velocity-prefix meaning is rejected.
    for prefix_cc in (MIDI_LSB_FIRST_CC + MIDI_LSB_CC_COUNT // 2, MIDI_VELOCITY_PREFIX_CC):
        prefix_fixture = deepcopy(cc_fixture)
        next(parameter for parameter in prefix_fixture['parameters']
             if parameter['name'] == 'fixture.acid_only_cc')['midi']['cc'] = [prefix_cc]
        try:
            validate(prefix_fixture, ledger)
        except ParameterError as error:
            require('LSB or prefix' in str(error), f'CC{prefix_cc} fixture failed for an unrelated reason')
        else:
            raise RuntimeError(f'parameters: CC{prefix_cc} accepted as a single parameter CC')
    # Verify CC0/CC32, protocol CCs and controllers bound on every engine are unreachable from CC A-D.
    eligible_set = set(eligible_modulation_ccs(definition))
    common_ccs = {entry['controller'] for entry in midi_map['cc']
                  if set(entry['engines']) >= set(ENGINE_NAMES)}
    require({1, 2, 11, 16, 17, 18, 19} <= eligible_set
            and not (eligible_set & MODULATION_PROTOCOL_RESERVED_CC)
            and not (eligible_set & common_ccs)
            and {0, 32}.isdisjoint(eligible_set)
            and {0, 32}.isdisjoint({entry['controller'] for entry in midi_map['cc']}),
            'CC0/CC32, protocol or common parameter CCs leaked into eligible modulation CCs or parameter CCs')
    for bad_cc in (0, 32, 64, 74):
        bad_source_cc = deepcopy(definition)
        target = next(p for p in bad_source_cc['parameters'] if p['name'] == 'midi.source_cc.a')
        target['choices'].append({'name': f'CC{bad_cc}', 'label': f'CC{bad_cc}'})
        target['native']['max'] = len(target['choices']) - 1
        target['law']['physical_max'] = len(target['choices']) - 1
        rejected = False
        try:
            validate(bad_source_cc, ledger)
        except ParameterError:
            rejected = True
        require(rejected, f'validator accepted ineligible CC{bad_cc} in midi.source_cc.a')
    checks += 1
    checks += _midi_coverage_checks(definition, allocations, midi_map)
    non_sound = deepcopy(definition)
    for owner in ('system', 'global'):
        added = deepcopy(next(p for p in definition['parameters'] if p['owner'] == owner))
        added.update(name=f'fixture.{owner}', namespace='fixture', ui=[])
        added['midi'].pop('public', None)
        _disable_persistence(added)
        non_sound['parameters'].append(added)
    grown = render(non_sound, validate(non_sound, ledger))
    layout_pattern = re.compile(r'^#define (SLATE_ENGINE_PARAMETER_\w+) (\d+)u$', re.M)
    require(layout_pattern.findall(artifacts[DIRECTORY / 'parameters.h'].decode()) ==
            layout_pattern.findall(grown[DIRECTORY / 'parameters.h'].decode()),
            'non-sound catalog growth changed a sound index or snapshot capacity')
    shuffled = deepcopy(definition)
    shuffled['parameters'].reverse()
    shuffled['contexts'].reverse()
    shuffled['pages'].reverse()
    for parameter in shuffled['parameters']:
        parameter['ui'].reverse()
    require(render(shuffled, validate(shuffled, ledger)) == artifacts,
            'input ordering changed artifacts')
    route_meanings = {entry['parameter']: (entry['address'], entry['span'], entry['target_scope'],
                                          entry['active_engines'], entry['resolution_bits'])
                      for entry in midi_map['nrpn']}
    shuffled_map = json.loads(render(shuffled, validate(shuffled, ledger))[MIDI_MAP_PATH])
    require({entry['parameter']: (entry['address'], entry['span'], entry['target_scope'],
                                  entry['active_engines'], entry['resolution_bits'])
             for entry in shuffled_map['nrpn']} == route_meanings,
            'catalog or UI ordering changed NRPN identity meaning')
    relocated = deepcopy(definition)
    rows = [binding for binding in generated_panel_bindings(relocated)
            if binding['page']['name'] == 'sound.sub.mix' and not binding['read_only']]
    pair = next(((left, right) for left_index, left in enumerate(rows)
                 for right in rows[left_index + 1:]
                 if left['engines'] == right['engines']), None)
    require(pair is not None, 'no compatible same-page values for panel reorder fixture')
    left, right = pair
    for binding in (left, right):
        record = next(parameter for parameter in relocated['parameters']
                      if parameter['name'] == binding['parameter']['name'])
        row = next(row for row in record['ui'] if row['page'] == binding['page']['name']
                   and row['slot'] == binding['slot'])
        if binding is left:
            left_row = row
        else:
            right_row = row
    left_row['slot'], right_row['slot'] = right_row['slot'], left_row['slot']
    same_section_pages = [page for page in relocated['pages']
                          if page['section'] == left['page']['section']]
    require(len(same_section_pages) >= 2, 'no same-section pages for page reorder fixture')
    same_section_pages[0]['order'], same_section_pages[1]['order'] = (
        same_section_pages[1]['order'], same_section_pages[0]['order'])
    relocated_allocations = validate(relocated, ledger)
    relocated_artifacts = render(relocated, relocated_allocations)
    relocated_map = json.loads(relocated_artifacts[MIDI_MAP_PATH].decode('utf-8'))
    require(relocated_map['nrpn'] == midi_map['nrpn']
            and relocated_artifacts[DIRECTORY / 'parameters.cpp'] != artifacts[DIRECTORY / 'parameters.cpp'],
            'moving editable panel values changed NRPN identities or failed to update panel bindings')
    checks += 1
    moved_choices = deepcopy(definition)
    enum_parameter = next(parameter for parameter in moved_choices['parameters']
                          if parameter['name'] == 'engine.sub.osc.register')
    enum_parameter['choices'].reverse()
    moved_map = json.loads(render(moved_choices, validate(moved_choices, ledger))[MIDI_MAP_PATH])
    old_codes = next(entry for entry in midi_map['nrpn']
                     if entry['parameter'] == 'engine.sub.osc.register')['projection']['choices']
    new_codes = next(entry for entry in moved_map['nrpn']
                     if entry['parameter'] == 'engine.sub.osc.register')['projection']['choices']
    require({choice['name']: choice['code'] for choice in old_codes} ==
            {choice['name']: choice['code'] for choice in new_codes},
            'enum reordering changed semantic NRPN choice codes')
    with tempfile.TemporaryDirectory(prefix='slate parameters ') as temporary:
        root = Path(temporary)
        firmware_artifacts = {path: data for path, data in artifacts.items() if path.parent == DIRECTORY}
        parameters.generate(output_root=root)
        parameters.generate(check=True, output_root=root)
        before = {path: (root / path).read_bytes() for path in firmware_artifacts}
        parameters.generate(output_root=root)
        require(before == {path: (root / path).read_bytes() for path in firmware_artifacts},
                'generation nondeterministic')
        for path in firmware_artifacts:
            target = root / path
            original = target.read_bytes()
            for mutation in ('stale', 'missing'):
                if mutation == 'stale': target.write_bytes(original + b' ')
                else: target.unlink()
                try:
                    parameters.generate(check=True, output_root=root)
                except ParameterError:
                    checks += 1
                else:
                    raise RuntimeError('parameters: stale/missing artifact accepted')
                require(not target.exists() if mutation == 'missing' else target.read_bytes() == original + b' ',
                        'freshness check mutated artifacts')
                target.write_bytes(original)
        (root / DIRECTORY / 'extra.h').write_bytes(b'')
        try:
            parameters.generate(check=True, output_root=root)
        except ParameterError:
            checks += 1
        else:
            raise RuntimeError('parameters: unexpected artifact accepted')
        duplicate = root / 'duplicate.json'
        duplicate.write_text('{"schema_version":1,"schema_version":1}', encoding='utf-8')
        try:
            load_json(duplicate)
        except ParameterError:
            checks += 1
        else:
            raise RuntimeError('parameters: duplicate JSON key accepted')
    return checks


def _midi_coverage_checks(definition, allocations, midi_map):
    checks = 0
    panel_rows = generated_panel_bindings(definition)
    required = midi_required_parameters(definition, panel_rows)
    emitted = midi_nrpn_coverage(definition, allocations, panel_rows)
    active_engines = tuple(midi_map['supported_engines'])
    require(set(emitted) == set(required), 'NRPN route set diverged from editable panel capabilities')
    require('engine.selector.engine' in required
            and emitted['engine.selector.engine']['engines'] == active_engines,
            'engine-selection operation is missing its generated route')
    for name, engines in required.items():
        require(emitted[name]['engines'] == tuple(engine for engine in active_engines if engine in engines),
                f'{name}: generated NRPN applicability does not cover its panel binding')
    checks += 1

    missing_cc = deepcopy(definition)
    field = next(p for p in missing_cc['parameters'] if p['name'] == 'accent.filter')
    field['midi']['cc'] = []
    try:
        midi_nrpn_coverage(missing_cc, allocations)
    except ParameterError as error:
        require('has no direct CC route' in str(error), 'missing CC fixture failed for another reason')
        checks += 1
    else:
        raise RuntimeError('parameters: missing editable engine CC route accepted')

    disabled = deepcopy(definition)
    required_name = next(iter(required))
    next(parameter for parameter in disabled['parameters'] if parameter['name'] == required_name)['midi']['nrpn'] = False
    require(midi_required_parameters(disabled) == required,
            'MIDI eligibility flags changed the independently required panel set')
    try:
        midi_nrpn_coverage(disabled, allocations)
    except ParameterError as error:
        require('has no NRPN route' in str(error), 'missing-route fixture failed for another reason')
        checks += 1
    else:
        raise RuntimeError('parameters: missing editable-panel NRPN route accepted')

    grown = deepcopy(definition)
    source = deepcopy(next(parameter for parameter in definition['parameters']
                           if parameter['name'] == 'engine.wt.articulation.portamento_mode'))
    source.update(name='fixture.new_panel_control', namespace='fixture', ui=[])
    source['midi'].update(nrpn=False, cc=[])
    occupied = {binding['slot'] for binding in generated_panel_bindings(definition)
                if binding['page']['name'] == 'sound.wt.fm' and 'wavetable' in binding['engines']}
    source['ui'] = [{'page': 'sound.wt.fm',
                     'slot': next(slot for slot in range(1, 5) if slot not in occupied)}]
    grown['parameters'].append(source)
    grown_required = midi_required_parameters(grown)
    require('fixture.new_panel_control' in grown_required and len(grown_required) == len(required) + 1,
            'new editable panel binding did not expand the required route set')
    try:
        midi_nrpn_coverage(grown, allocations)
    except ParameterError as error:
        require('has no NRPN route' in str(error), 'new-panel fixture failed for another reason')
        checks += 1
    else:
        raise RuntimeError('parameters: newly editable panel control lacked a required route')

    out_of_scope = {'linear.capture_action', 'linear.step_index', 'linear.length', 'transport.command',
                    'midi.receive_channel', 'midi.din.rx', 'midi.usb.rx', 'output.master_gain'}
    require(out_of_scope.isdisjoint(required), 'coverage includes LINEAR, TOOLS or System controls')
    map_names = {entry['parameter'] for entry in midi_map['nrpn']}
    require(out_of_scope.isdisjoint(map_names), 'controller map exposes an out-of-scope parameter')
    performance_capability = midi_required_parameters(
        definition, panel_rows, capability_owners=('timbre', 'performance'))
    require({'linear.mode', 'linear.step_kind'}.issubset(performance_capability)
            and 'linear.length' not in performance_capability
            and 'linear.step_index' not in performance_capability
            and 'transport.internal_tempo' not in performance_capability,
            'owner capability did not include editable engine-less rows and exclude read-only/global fields')
    checks += 1

    unsupported = deepcopy(definition)
    capture_action = next(parameter for parameter in unsupported['parameters']
                          if parameter['name'] == 'linear.capture_action')
    capture_action['midi']['nrpn'] = True
    unsupported_allocations = dict(allocations)
    unsupported_allocations[('nrpn', 'linear.capture_action')] = (NRPN_ALLOCATABLE_ADDRESS_COUNT - 1, True, 1)
    try:
        midi_nrpn_coverage(unsupported, unsupported_allocations)
    except ParameterError as error:
        require('outside supported editable panel capabilities' in str(error),
                'out-of-scope route fixture failed for another reason')
        checks += 1
    else:
        raise RuntimeError('parameters: out-of-scope NRPN route accepted')

    wrong_applicability = deepcopy(definition)
    lfo_rate = next(parameter for parameter in wrong_applicability['parameters']
                     if parameter['name'] == 'mod.lfo.1.rate')
    lfo_rate['ui'][0].update(page='sound.acid.osc', slot=3, engines=['wavetable'])
    try:
        midi_nrpn_coverage(wrong_applicability, allocations)
    except ParameterError as error:
        require('outside supported editable panel capabilities' in str(error),
                'applicability fixture failed for another reason')
        checks += 1
    else:
        raise RuntimeError('parameters: NRPN route outside its editable engine applicability accepted')

    return checks


def _editor_automation_lanes(definition):
    """Each automatable scalar has one DAW lane per owning target; lane IDs are contiguous indices."""
    catalog = json.loads((ROOT / editor_catalog.CATALOG_PATH).read_text(encoding='utf-8'))
    automation = catalog['automation']
    lanes = automation['lanes']
    unit_ids = {unit['id'] for unit in automation['units']}
    require([lane['id'] for lane in lanes] == list(range(len(lanes))), 'editor lanes: IDs are not contiguous')
    require(all(lane['unit'] in unit_ids for lane in lanes) and
            all(unit['parent'] in unit_ids | {automation['root_unit']} for unit in automation['units']),
            'editor lanes: unknown unit')
    count = {}
    for lane in lanes:
        for name in set(lane['parameters'].values()):
            count[lane['target'], name] = count.get((lane['target'], name), 0) + 1
    records = {parameter['name']: parameter for parameter in definition['parameters']}
    expected = {}
    for row in catalog['nrpn_parameters']:
        if row['span'] != 1 or records[row['parameter']].get('operation') == 'engine_selection':
            continue
        targets = (editor_catalog.LANE_OWNER_SCOPES[row['target_scope']],)
        if targets == ('timbre',):
            targets = editor_catalog.TIMBRE_TARGETS
        expected.update({(target, row['parameter']): 1 for target in targets})
    expected.update({('device', row['name']): 1 for row in catalog['device_parameters']
                     if row['scope'] == 'device' and records[row['name']]['midi'].get('automation', False)})
    require(count == expected, 'editor lanes: an automatable scalar is missing or split across lanes')
    print(f'PASS editor automation lanes: {len(lanes)} lanes in {len(unit_ids)} units, one per scalar and target')


def run():
    definition, ledger = parameters.inputs()
    _editor_automation_lanes(definition)
    checks = _choice_catalog_checks() + _fm_algorithm_checks() + _schema_rejections(definition, ledger)
    checks += parameter_surface_checks.check_documentation_output_boundary()
    checks += _cc_route_applicability(definition, ledger)
    checks += _generation_checks(definition, ledger)
    build = ROOT / 'build/parameters'
    build.mkdir(parents=True, exist_ok=True)
    link_rejections = _compile_and_run(ROOT / DIRECTORY, ROOT / 'tests/host/parameters.c', build, 'production')
    _laws(definition, ledger, build)
    _engine_layouts(definition, ledger, build)
    _catalog_growth(definition, ledger, build)
    checks += _nrpn_identity_bounds(definition)
    checks += parameter_surface_checks.check_public_scalar_bands(definition, ledger)
    print(f'PASS parameters: {checks} rejection checks; {link_rejections} ARM link/runtime rejection checks; deterministic/freshness/identity tests; C11/C++17 production, law, external-identity, engine-layout and catalog-growth hosts; full-API ARM links and runtime/ABI/region audits')


def _nrpn_identity_bounds(definition):
    require(NRPN_NULL_SELECTION_ADDRESS == MIDI_FINE_VALUE_COUNT - 1,
            'NRPN null-selection address does not match the 14-bit boundary')
    require(NRPN_ALLOCATABLE_ADDRESS_COUNT == NRPN_NULL_SELECTION_ADDRESS,
            'NRPN allocatable range includes the null-selection address')
    records = {parameter['name']: parameter for parameter in definition['parameters']}
    spans = {name: index_domain_span(dimensions, records)
             for name, dimensions in definition['nrpn_index_domains'].items()}
    pitch_span = spans['acid_pitch_cell']
    pitch_msbs = pitch_span // MIDI_NRPN_ADDRESS_RADIX

    def place(*blocks):
        return nrpn_allocations({'schema_version': 1, 'blocks': list(blocks)}, records, spans)

    names = itertools.count()

    def block(msb, *fields, **extra):
        return {'label': f'fixture_{next(names)}', 'msb': msb, 'fields': list(fields), **extra}

    checks = 0
    require(expand_layout_pattern('a.{01..03}.{x,y}.z') ==
            [f'a.{index:02d}.{leaf}.z' for index in range(1, 4) for leaf in 'xy'],
            'layout expansion lost its leftmost-slowest order')
    for pattern in ('a.{', 'a.{x}', 'a.{3..1}', 'a.{,x}', 'a}{'):
        try:
            expand_layout_pattern(pattern)
        except ParameterError:
            checks += 1
        else:
            raise RuntimeError(f'parameters: malformed layout pattern accepted: {pattern}')

    top = MIDI_NRPN_ADDRESS_RADIX - 1
    exact = place(block(top - pitch_msbs, 'acid.pitch_note'), block(top, 'output.timbre_level'))
    require(exact[('nrpn', 'acid.pitch_note')] == ((top - pitch_msbs) * MIDI_NRPN_ADDRESS_RADIX, True, pitch_span)
            and exact[('nrpn', 'output.timbre_level')][0] == top * MIDI_NRPN_ADDRESS_RADIX,
            'indexed span did not reserve its full address range')
    checks += 1

    fm_operators = ['engine.fm.op{1..4}.{waveform,ratio,fine_tuning,fixed,fixed_frequency,pulse_width,level,'
                    'phase_mode,bank,frame,velocity,key_level,key_rate,key_reference}',
                    'engine.fm.op{1..4}.env.{attack,decay,sustain,release}.{time,level,shape}',
                    'engine.fm.op{1..4}.pitch_env.{amount,time,shape}']
    invalid_layouts = (
        [block(MIDI_NRPN_ADDRESS_RADIX - pitch_msbs, 'acid.pitch_note')],
        [block(5, 'acid.pitch_note'), block(6, 'output.timbre_level')],
        [block(5, 'output.timbre_level'), block(5, 'output.timbre_mute')],
        [block(5, 'output.timbre_level'), block(6, 'output.timbre_level')],
        [block(5, 'fixture.unknown')],
        [block(5, 'output.mode')],
        [block(MIDI_NRPN_ADDRESS_RADIX, 'output.timbre_level')],
        [block(0, *fm_operators, 'mod.route.{01..08}.{source,destination,depth}')],
        [block(5, 'output.timbre_level', repeat={'token': '%n', 'values': [1]})],
        [block(5, 'output.timbre_level', repeat={'token': '%n'})],
        [(named := block(5, 'output.timbre_level')), dict(block(6, 'output.timbre_mute'), label=named['label'])],
        [dict(block(5, 'output.timbre_level'), extra=1)],
    )
    for blocks in invalid_layouts:
        try:
            place(*blocks)
        except ParameterError:
            checks += 1
        else:
            raise RuntimeError(f'parameters: invalid NRPN layout accepted: {blocks}')
    for layout in ({'schema_version': 2, 'blocks': []}, {'schema_version': 1}):
        try:
            nrpn_allocations(layout, records, spans)
        except ParameterError:
            checks += 1
        else:
            raise RuntimeError('parameters: malformed NRPN layout document accepted')
    return checks


def _compile_and_run(directory, source, build, label):
    lock = toolchain.load_lock()
    common = ['-Wall', '-Wextra', '-Werror', '-pedantic-errors', '-I', str(directory),
              '-I', str(ROOT / 'firmware/common')]
    if label == 'production':
        from slate_tools.checks.host_tests import run_target
        run_target('parameters')
    else:
        c_object = build / (label + '.o')
        runtime = build / (label + '-runtime.o')
        executable = build / (label + toolchain.host_executable_suffix())
        toolchain.run([toolchain.tool('SLATE_HOST_CC'), *toolchain.compiler_profile('host')['cFlags'], *common,
                       '-c', source, '-o', c_object])
        toolchain.run([toolchain.tool('SLATE_HOST_CXX'), *toolchain.compiler_profile('host')['cxxFlags'], *common,
                       '-c', directory / 'parameters.cpp', '-o', runtime])
        toolchain.run([toolchain.tool('SLATE_HOST_CXX'), c_object, runtime, '-o', executable])
        toolchain.run([executable])
    arm_object = build / (label + '-arm.o')
    toolchain.run([toolchain.tool('SLATE_ARM_GXX'), *toolchain.compiler_profile('arm')['cxxFlags'],
                        *lock['commonCompileFlags'], *production.image_compile_flags('application', 'cxx'),
                        '-I', directory, '-I', ROOT / 'firmware/common',
                        '-c', directory / 'parameters.cpp', '-o', arm_object])
    production.audit_object(arm_object)
    api = re.findall(r'^(?:bool |const slate_parameter_ui \*)(slate_parameter_\w+)\(',
                     (directory / 'parameters.h').read_text(), re.M)
    require(api and len(api) == len(set(api)), 'missing/duplicate generated parameter API declarations')
    case = build / (label + '-arm-link')
    case.mkdir(exist_ok=True)
    roots = tuple('-Wl,--require-defined=' + name for name in api)
    arm_fixture_support.link_fixture('application', case, arm_object, extra_flags=roots, replace_parameters=True)
    report = production.audit_image('application', case)
    (case / 'inspection.json').write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8')
    symbols = toolchain.run([toolchain.tool('SLATE_ARM_NM'), '--defined-only',
                                  case / 'slate_application.elf'], capture=True)
    defined = {line.split()[-1] for line in symbols.splitlines() if line.split()}
    require(set(api) <= defined, 'ARM link discarded or mangled a generated C API')
    link_rejections = 0
    if label == 'production':
        arm_fixture_support.link_fixture('application', case, arm_object, extra_flags=roots,
                                         replace_parameters=True, libraries=(), rejection='undefined reference')
        link_rejections += 1
        arm_fixture_support.link_fixture('application', case, arm_object, extra_flags=roots,
                                         replace_parameters=True, libraries=('m',))
        production.audit_image('application', case)
        missing = case / 'missing-api.o'
        toolchain.run([toolchain.tool('SLATE_ARM_OBJCOPY'),
                            '--redefine-sym=' + api[0] + '=removed_parameter_api', arm_object, missing])
        arm_fixture_support.link_fixture('application', case, missing, extra_flags=roots,
                                         replace_parameters=True, rejection='required symbol')
        link_rejections += 1
        # Failed links may remove their output; restore the full audited fixture.
        arm_fixture_support.link_fixture('application', case, arm_object, extra_flags=roots, replace_parameters=True)
        production.audit_image('application', case)
        map_path = case / 'slate_application.map'
        original = map_path.read_bytes()
        archive = toolchain.run([toolchain.tool('SLATE_ARM_GXX'), *toolchain.arm_arch_flags(),
                                      '-print-file-name=libm.a'], capture=True).strip()
        for prefix, rule in (("LOAD unapproved.a\n", 'unexpected linked runtime archive'),
                             (archive + '(unreviewed.o)\n', 'unreviewed runtime archive member')):
            try:
                map_path.write_bytes(prefix.encode('utf-8') + original)
                link_rejections += arm_fixture_support.reject(lambda: production.audit_image('application', case), rule)
            finally:
                map_path.write_bytes(original)
    print(f'PASS parameter ARM link {label}: {len(api)} C APIs retained; bounded application, runtime and ABI audited')
    return link_rejections


def _cc_route_applicability(definition, ledger):
    fixture = deepcopy(definition)
    source = next(p for p in fixture['parameters'] if p['name'] == 'midi.receive_channel')
    routes = []
    bound = {controller for parameter in fixture['parameters']
             for controller in (*parameter['midi'].get('cc', ()), *parameter['midi'].get('cc_pair', ()))}
    free = [controller for controller in range(MIDI_CC_COUNT) if controller not in RESERVED_CC | bound]
    for name, cc in (('fixture.route_a', free[0]), ('fixture.route_b', free[1])):
        route = deepcopy(source)
        route.update(name=name, namespace='fixture', ui=[])
        route['midi'].update(nrpn=False, cc=[cc])
        route['midi'].pop('public')
        fixture['parameters'].append(route)
        _disable_persistence(route)
        routes.append(route)

    def reject_duplicate_route(owner):
        try:
            validate(fixture, ledger)
        except ParameterError as error:
            require('duplicate CC route' in str(error), f'{owner} CC fixture failed for an unrelated reason')
            return 1
        raise RuntimeError(f'parameters: duplicate {owner} CC routes accepted')

    validate(fixture, ledger)
    routes[1]['midi']['cc'] = routes[0]['midi']['cc'][:]
    checks = reject_duplicate_route('System')
    # The same CC is valid for independent owners and disjoint engine layouts.
    routes[1].update(owner='timbre', engines=['sub'], morph='snap', defaults={c: 1 for c in fixture['contexts']})
    _sync_source_cc_choices(fixture['parameters'])
    validate(fixture, ledger)
    routes[0].update(owner='timbre', engines=['acid'], morph='snap', defaults={c: 1 for c in fixture['contexts']})
    _sync_source_cc_choices(fixture['parameters'])
    validate(fixture, ledger)
    for route in routes:
        route.pop('morph')
    routes[0].update(owner='global', engines=[], defaults={'startup': 1})
    routes[1].update(owner='global', engines=[], defaults={'startup': 1})
    _sync_source_cc_choices(fixture['parameters'])
    return checks + reject_duplicate_route('global')


def _sync_source_cc_choices(parameters):
    eligible = eligible_modulation_ccs({'parameters': parameters})
    choices = [{'name': f'CC{c}', 'label': f'CC{c}'} for c in eligible]
    tokens = {choice['name'] for choice in choices}
    for parameter in parameters:
        if parameter['name'] in MODULATION_SOURCE_CC_PARAMETERS:
            parameter['choices'] = deepcopy(choices)
            parameter['native']['max'] = len(choices) - 1
            parameter['law']['physical_max'] = len(choices) - 1
            for context, default in parameter['defaults'].items():
                if default not in tokens:
                    parameter['defaults'][context] = choices[0]['name']


def _disable_persistence(parameter):
    parameter['persistence'].update(enabled=False, codec='none', scope='none')


def _nrpn_index_dimensions(definition):
    return {dimension for dimensions in definition['nrpn_index_domains'].values()
            for dimension in dimensions}


def _dynamic_editor_parameter_names(definition):
    """Parameters the panel binds at run time: family members and dynamic-page parameters."""
    prefixes = tuple(DYNAMIC_PAGE_PARAMETER_PREFIXES[page['name']] for page in definition['pages']
                     if page['name'] in DYNAMIC_PAGE_PARAMETER_PREFIXES)
    return {
        field['parameter']['name'].replace('{index}', f'{index:0{family["digits"]}d}')
        for family in definition.get('parameter_families', [])
        for field in family['fields']
        for index in range(1, family['count'] + 1)
    } | {parameter['name'] for parameter in definition['parameters'] if parameter['name'].startswith(prefixes)}


def _dynamic_editor_ledger(definition, ledger):
    names = _dynamic_editor_parameter_names(definition)
    return {
        'schema_version': ledger['schema_version'],
        'events': [event for event in ledger['events'] if event.get('name') in names],
    }


def _disable_external_identities(parameters, *, clear_ui=False, preserve_ui=()):
    preserve_ui = set(preserve_ui)
    for parameter in parameters:
        parameter['midi'].update(nrpn=False, cc=[])
        parameter['midi'].pop('cc_pair', None)
        parameter['midi'].pop('cc_projection', None)
        parameter['midi'].pop('nrpn_requires_fine', None)
        parameter['midi'].pop('nrpn_index_domain', None)
        parameter['midi'].pop('owner_constraint', None)
        parameter['midi'].pop('public', None)
        parameter['midi'].pop('automation', None)
        parameter.pop('bank_kinds', None)
        parameter.pop('bank_parameter', None)
        parameter.pop('bank_kind', None)
        _disable_persistence(parameter)
        if (clear_ui and parameter['owner'] in MIDI_NRPN_CAPABILITY_OWNERS and
                parameter['name'] not in preserve_ui):
            parameter['ui'] = []
    _sync_source_cc_choices(parameters)


def _laws(definition, ledger, build):
    fixture = deepcopy(definition)
    index_dimensions = _nrpn_index_dimensions(definition)
    family_names = _dynamic_editor_parameter_names(definition)
    ledger = _dynamic_editor_ledger(definition, ledger)
    template = deepcopy(next(parameter for parameter in definition['parameters']
                             if parameter.get('envelope_control', {}).get('field') == 'duration'))
    template.pop('envelope_control')
    template.pop('randomize', None)
    for kind in ('linear', 'log', 'table'):
        p = deepcopy(template)
        p.update(name='fixture.' + kind, namespace='fixture', type='continuous', choices=[], ui=[])
        if 'morph' in p:
            p['morph'] = 'native'
        p['native'] = dict(unit='normalized', min=0, max=1, step=0)
        p['defaults'] = {c: 0.5 for c in fixture['contexts']}
        p['law'] = dict(kind=kind, unit='hertz', physical_min=1, physical_max=100, inverse=True)
        if kind == 'table': p['law']['points'] = [[0, 1], [0.5, 10], [1, 100]]
        p['display'] = dict(label='Fixture', kind='number', decimals=1)
        p['persistence']['codec'] = 'float32'
        p['modulation'] = dict(source=False, destination=True, domain='bipolar', law='linear',
                               kind='additive', depth_min=-1, depth_max=1, token='FIXTURE',
                               label='FX' + kind[:2].upper())
        if kind == 'linear': p['modulation']['domain'] = 'unipolar'
        fixture['parameters'].append(p)
    extreme = deepcopy(next(parameter for parameter in fixture['parameters']
                            if parameter['name'] == 'fixture.linear'))
    extreme.update(name='fixture.extreme')
    extreme['modulation']['label'] = 'FXEX'
    extreme['native'] = dict(unit='normalized', min=-(2**100), max=2**100+2**77, step=0)
    extreme['defaults'] = {c: 0 for c in fixture['contexts']}
    fixture['parameters'].append(extreme)
    _disable_external_identities(
        [parameter for parameter in fixture['parameters'] if parameter['name'] not in family_names],
        clear_ui=True, preserve_ui=index_dimensions)
    _sync_source_cc_choices(fixture['parameters'])
    for unit, lo, hi, step in (('normalized', -3e38, 3e38, 0), ('normalized', 0, 1e-50, 0),
                              ('normalized', 1e20, 1e20 + 1, 0)):
        invalid = deepcopy(fixture)
        next(parameter for parameter in invalid['parameters']
             if parameter['name'] == 'fixture.linear')['native'] = dict(unit=unit, min=lo, max=hi, step=step)
        try: _validate_fitted(invalid, ledger)
        except ParameterError: pass
        else: raise RuntimeError('parameters: collapsed/overflowing float32 range accepted')
    def continuous_grid(name, lo, hi, step, default):
        parameter = deepcopy(next(candidate for candidate in fixture['parameters']
                                  if candidate['name'] == 'fixture.linear'))
        parameter.update(name=name, namespace='fixture', type='continuous', choices=[], ui=[])
        parameter['native'] = dict(unit='seconds', min=lo, max=hi, step=step)
        parameter['defaults'] = {context: default for context in fixture['contexts']}
        parameter['law'] = dict(kind='linear', unit='seconds', physical_min=lo, physical_max=hi, inverse=True)
        parameter['modulation'] = dict(source=False, destination=False)
        return parameter
    for parameter in (continuous_grid('fixture.small_step', 1, 2, 1e-7, 1.5),
                      continuous_grid('fixture.unrepresentable_endpoint', 16777216, 16777231, 1.5, 16777216)):
        invalid = deepcopy(fixture)
        invalid['parameters'] = [candidate for candidate in invalid['parameters']
                                 if candidate.get('envelope_control') is not None or
                                 candidate['name'] in index_dimensions or
                                 candidate['name'] in family_names or
                                 candidate['name'] in MODULATION_SOURCE_CC_PARAMETERS] + [parameter]
        try: _validate_fitted(invalid, ledger)
        except ParameterError: pass
        else: raise RuntimeError('parameters: unrepresentable float32 quantization grid accepted')
    valid_grid = deepcopy(fixture)
    valid_grid['parameters'] = [parameter for parameter in valid_grid['parameters']
                                if parameter.get('envelope_control') is not None or
                                parameter['name'] in index_dimensions or
                                parameter['name'] in family_names or
                                parameter['name'] in MODULATION_SOURCE_CC_PARAMETERS] + [
                                    continuous_grid('fixture.float32_spacing', 16777216, 16777232, 2, 16777216),
                                    continuous_grid('fixture.native_grid_limit',
                                                    FLOAT32_MAX_NATIVE_GRID_INTERVALS,
                                                    2 * FLOAT32_MAX_NATIVE_GRID_INTERVALS, 1,
                                                    FLOAT32_MAX_NATIVE_GRID_INTERVALS)]
    _validate_fitted(valid_grid, ledger)
    invalid_native_midpoint = deepcopy(fixture)
    invalid_native_midpoint['parameters'] = [parameter for parameter in invalid_native_midpoint['parameters']
                                             if parameter.get('envelope_control') is not None or
                                             parameter['name'] in index_dimensions or
                                             parameter['name'] in family_names or
                                             parameter['name'] in MODULATION_SOURCE_CC_PARAMETERS] + [
        continuous_grid('fixture.native_grid_midpoint_overflow',
                        -FLOAT32_MAX_NATIVE_GRID_INTERVALS,
                        FLOAT32_MAX_NATIVE_GRID_INTERVALS, 1, 0)]
    try: _validate_fitted(invalid_native_midpoint, ledger)
    except ParameterError: pass
    else: raise RuntimeError('parameters: native grid with inexact midpoint indices accepted')
    below_grid_step = FLOAT32_MIN_GRID_STEP - float32_spacing_toward(FLOAT32_MIN_GRID_STEP, 0)
    native_boundary = continuous_grid('fixture.native_grid_boundary', 0,
                                      4 * FLOAT32_MIN_GRID_STEP, FLOAT32_MIN_GRID_STEP, 0)
    native_below = continuous_grid('fixture.native_grid_below', 0,
                                   below_grid_step, below_grid_step, 0)
    editor_boundary = continuous_grid('fixture.editor_grid_boundary', 0,
                                      4 * FLOAT32_MIN_GRID_STEP, 0, 0)
    editor_boundary['editor'] = dict(step=FLOAT32_MIN_GRID_STEP, fine_step=FLOAT32_MIN_GRID_STEP)
    editor_below = continuous_grid('fixture.editor_grid_below', 0,
                                   below_grid_step, 0, 0)
    editor_below['editor'] = dict(step=below_grid_step, fine_step=below_grid_step)
    for candidate, below_candidate in ((native_boundary, native_below),
                                       (editor_boundary, editor_below)):
        valid_boundary = deepcopy(fixture)
        valid_boundary['parameters'] = [parameter for parameter in valid_boundary['parameters']
                                        if parameter.get('envelope_control') is not None or
                                        parameter['name'] in index_dimensions or
                                        parameter['name'] in family_names or
                                        parameter['name'] in MODULATION_SOURCE_CC_PARAMETERS] + [candidate]
        _validate_fitted(valid_boundary, ledger)
        invalid_boundary = deepcopy(fixture)
        invalid_boundary['parameters'] = [parameter for parameter in invalid_boundary['parameters']
                                          if parameter.get('envelope_control') is not None or
                                          parameter['name'] in index_dimensions or
                                          parameter['name'] in family_names or
                                          parameter['name'] in MODULATION_SOURCE_CC_PARAMETERS] + [below_candidate]
        try: _validate_fitted(invalid_boundary, ledger)
        except ParameterError: pass
        else: raise RuntimeError('parameters: grid below the float32 midpoint limit accepted')
    for value, toward, expected in ((1, 0, 2**-24), (1, 2, 2**-23), (-1, 0, 2**-24), (0, 1, 2**-149)):
        require(float32_spacing_toward(value, toward) == expected, 'float32 neighbor spacing mismatch')
    for fixture_name, mutation in (('fixture.log', lambda p: p['law'].update(physical_min=0)),
                                   ('fixture.log', lambda p: p['law'].update(physical_min=1000, physical_max=1000.0001220703125)),
                                   ('fixture.linear', lambda p: p['defaults'].update({'acid.initial': 2})),
                                   ('fixture.linear', lambda p: p['native'].update(step=0.3))):
        invalid = deepcopy(fixture)
        mutation(next(parameter for parameter in invalid['parameters']
                      if parameter['name'] == fixture_name))
        try: _validate_fitted(invalid, ledger)
        except ParameterError: pass
        else: raise RuntimeError('parameters: invalid continuous law accepted')
    quantized = deepcopy(next(parameter for parameter in fixture['parameters']
                              if parameter['name'] == 'fixture.linear'))
    quantized.update(name='fixture.quantized')
    quantized['native'] = dict(unit='bipolar', min=-1, max=1, step=0.25)
    quantized['law'] = dict(kind='linear', unit='bipolar', physical_min=-1, physical_max=1, inverse=False)
    quantized['modulation'] = dict(source=False, destination=False)
    fixture['parameters'].append(quantized)
    for kind, lo, hi, unit in (('discrete', 16777214, 16777216, 'count'), ('bool', 0, 1, 'boolean')):
        p = deepcopy(quantized)
        p.update(name='fixture.'+kind, type=kind, morph='snap')
        p['native'] = dict(unit=unit, min=lo, max=hi, step=1)
        p['defaults'] = {c: lo for c in fixture['contexts']}
        p['law'] = dict(kind='linear', unit=unit, physical_min=lo, physical_max=hi, inverse=True)
        fixture['parameters'].append(p)
    directory = build / 'law-fixture'
    directory.mkdir(exist_ok=True)
    for path, data in render(fixture, _validate_fitted(fixture, ledger)).items():
        (directory / path.name).write_bytes(data)
    source = directory / 'laws.c'
    source.write_text('''#include "parameters.h"
#include <assert.h>
#include <math.h>
int main(void) {
    const unsigned laws[]={SLATE_PARAMETER_FIXTURE_LINEAR,SLATE_PARAMETER_FIXTURE_LOG,SLATE_PARAMETER_FIXTURE_TABLE};
    for (unsigned law=0; law<3; ++law) {
        const unsigned id=laws[law];
        float x, y, back;
        for (int i=0; i<=1000; ++i) {
            x=i/1000.0f;
            assert(slate_parameter_to_physical(id,x,&y));
            if (law == 1) assert(fabs((double)y - exp(log(100.0) * (double)x)) < 0.000002 * y);
            assert(slate_parameter_from_physical(id,y,&back));
            assert(fabsf(x-back)<0.000002f);
            assert(slate_parameter_to_composition(id,x,&y));
            const float lower=slate_parameters[id].composition_minimum;
            assert(fabsf(y-(lower+x*(1-lower)))<0.000001f);
            assert(slate_parameter_from_composition(id,y,&back));
            assert(fabsf(x-back)<0.000001f);
        }
        assert(slate_parameter_to_physical(id,-1,&y) && y==1);
        assert(slate_parameter_to_physical(id,2,&y) && y==100);
        assert(slate_parameter_from_physical(id,-1,&y) && y==0);
        assert(slate_parameter_from_physical(id,101,&y) && y==1);
        assert(slate_parameter_from_composition(id,-2,&y) && y==0);
        assert(slate_parameter_from_composition(id,2,&y) && y==1);
        slate_parameter_value v; v.continuous=NAN;
        assert(!slate_parameter_validate(id,v));
        v.continuous=0.5f; assert(slate_parameter_validate(id,v));
        y=99; assert(!slate_parameter_to_composition(id,NAN,&y) && y==99);
        assert(!slate_parameter_to_composition(id,INFINITY,&y) && y==99);
        assert(!slate_parameter_from_physical(id,-INFINITY,&y) && y==99);
        assert(!slate_parameter_from_composition(id,NAN,&y) && y==99);
    }
    float y;
    assert(slate_parameter_to_physical(SLATE_PARAMETER_FIXTURE_LINEAR,0.5f,&y) && y==50.5f);
    assert(slate_parameter_to_physical(SLATE_PARAMETER_FIXTURE_LOG,0.5f,&y) && fabsf(y-10)<0.00001f);
    assert(slate_parameter_to_physical(SLATE_PARAMETER_FIXTURE_TABLE,0.5f,&y) && y==10);
    assert(slate_parameter_quantize(SLATE_PARAMETER_FIXTURE_QUANTIZED,0.125f,&y) && y==0.25f);
    assert(slate_parameter_quantize(SLATE_PARAMETER_FIXTURE_QUANTIZED,-0.125f,&y) && y==0);
    y=99; assert(!slate_parameter_from_physical(SLATE_PARAMETER_FIXTURE_QUANTIZED,0,&y) && y==99);
    assert(slate_parameter_display_value(SLATE_PARAMETER_FIXTURE_QUANTIZED,0.25f,&y) && y==0.3f);
    assert(slate_parameter_display_value(SLATE_PARAMETER_FIXTURE_QUANTIZED,-0.25f,&y) && y==-0.3f);
    slate_parameter_value v;
    v.discrete=16777216; assert(slate_parameter_validate(SLATE_PARAMETER_FIXTURE_DISCRETE,v));
    v.discrete=16777217; assert(!slate_parameter_validate(SLATE_PARAMETER_FIXTURE_DISCRETE,v));
    v.discrete=0; assert(slate_parameter_validate(SLATE_PARAMETER_FIXTURE_BOOL,v));
    v.discrete=1; assert(slate_parameter_validate(SLATE_PARAMETER_FIXTURE_BOOL,v));
    v.discrete=2; assert(!slate_parameter_validate(SLATE_PARAMETER_FIXTURE_BOOL,v));
    assert(slate_parameter_from_wire(SLATE_PARAMETER_FIXTURE_EXTREME,16383,14,&y));
    assert(y==slate_parameters[SLATE_PARAMETER_FIXTURE_EXTREME].maximum);
    assert(slate_parameter_from_composition(SLATE_PARAMETER_FIXTURE_EXTREME,1,&y));
    assert(y==slate_parameters[SLATE_PARAMETER_FIXTURE_EXTREME].maximum);
    return 0;
}
''', encoding='utf-8')
    _compile_and_run(directory, source, build, 'laws')


def _external_identity_descriptors(definition, build):
    fixture = deepcopy(definition)
    selected_names = set(EXTERNAL_IDENTITY_FIXTURE_NAMES)
    index_dimensions = _nrpn_index_dimensions(definition)
    family_names = _dynamic_editor_parameter_names(definition)
    shared_modulation_divisions = {
        'mod.lfo.1.division', 'mod.lfo.2.division', 'mod.lfo.3.division',
        'mod.sequence.division',
    }
    require(selected_names.issubset({parameter['name'] for parameter in fixture['parameters']}),
            'external identity fixture parameters are missing')
    fixture['parameters'] = [parameter for parameter in fixture['parameters']
                             if parameter['name'] in selected_names or parameter['name'] in index_dimensions or
                             parameter.get('envelope_control') is not None or
                             parameter['name'] in family_names or
                             parameter['name'] in shared_modulation_divisions or
                             parameter['name'] in MODULATION_SOURCE_CC_PARAMETERS or
                             parameter['name'] == ENGINE_SELECTOR]
    _disable_external_identities(
        [parameter for parameter in fixture['parameters'] if parameter['name'] not in family_names],
        clear_ui=True, preserve_ui=index_dimensions)
    for parameter in fixture['parameters']:
        if parameter['name'] in selected_names:
            source = next(p for p in definition['parameters'] if p['name'] == parameter['name'])
            parameter['ui'] = deepcopy(source['ui'])
            parameter['midi'] = deepcopy(source['midi'])
            parameter['persistence'] = deepcopy(source['persistence'])
    _sync_source_cc_choices(fixture['parameters'])
    first, second = sorted(EXTERNAL_IDENTITY_FIXTURE_NAMES)
    events = [
        {'action': 'allocate', 'space': 'persistence', 'name': first},
        {'action': 'allocate', 'space': 'persistence', 'name': second},
    ]
    records = {parameter['name']: parameter for parameter in fixture['parameters']}
    for name in sorted(family_names):
        parameter = records[name]
        if parameter['persistence']['enabled']:
            events.append({'action': 'allocate', 'space': 'persistence', 'name': name})
    ledger = {'schema_version': IDENTITY_SCHEMA_VERSION, 'events': events}
    allocations = _validate_fitted(fixture, ledger, nrpn_first=(second,))
    require(allocations[('nrpn', first)] == (1, True, 1)
            and allocations[('persistence', first)] == (0, True, 1), 'independent identity allocation failed')
    require(allocations[('nrpn', second)] == (0, True, 1)
            and allocations[('persistence', second)] == (1, True, 1), 'identity allocation order was coupled')

    directory = build / 'external-identity-fixture'
    directory.mkdir(exist_ok=True)
    for path, data in render(fixture, allocations).items():
        (directory / path.name).write_bytes(data)
    source = directory / 'external_identities.c'
    source.write_text('''#include "parameters.h"
#include <assert.h>
int main(void) {
    const uint32_t ids[]={SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_TRANSITION,SLATE_PARAMETER_ENGINE_SUB_OSC_SUB_SHAPE};
    const uint32_t nrpn[]={1u,0u};
    const uint32_t persistence[]={0u,1u};
    for (size_t i=0; i<sizeof(ids)/sizeof(ids[0]); ++i) {
        const slate_parameter_descriptor *p=&slate_parameters[ids[i]];
        assert(p->midi_nrpn && p->nrpn_address==nrpn[i]);
        assert(p->persisted && p->persistence_id==persistence[i]);
    }
    return 0;
}
''', encoding='utf-8')
    _compile_and_run(directory, source, directory, 'external-identity')


def _engine_layouts(definition, ledger, build):
    fixture = deepcopy(definition)
    index_dimensions = _nrpn_index_dimensions(definition)
    family_names = _dynamic_editor_parameter_names(definition)
    ledger = _dynamic_editor_ledger(definition, ledger)
    for name, engines in (('acid_only', ['acid']), ('shared', ['acid', 'sub']), ('sub_only', ['sub'])):
        parameter = deepcopy(next(p for p in definition['parameters']
                                  if p['name'] == 'engine.sub.articulation.transition'))
        parameter.update(name='fixture.' + name, namespace='fixture', type='continuous',
                         choices=[], ui=[], engines=engines, morph='native')
        parameter['native'] = dict(unit='normalized', min=0, max=1, step=0)
        parameter['defaults'] = {context: 0.5 for context in fixture['contexts']}
        parameter['law'] = dict(kind='linear', unit='normalized', physical_min=0, physical_max=1, inverse=True)
        parameter['display'] = dict(label='Fixture', kind='number', decimals=1)
        parameter['persistence']['codec'] = 'float32'
        parameter['modulation'] = dict(source=False, destination=False)
        fixture['parameters'].append(parameter)
    _disable_external_identities(
        [parameter for parameter in fixture['parameters'] if parameter['name'] not in family_names],
        clear_ui=True, preserve_ui=index_dimensions)
    _sync_source_cc_choices(fixture['parameters'])
    rendered = render(fixture, _validate_fitted(fixture, ledger))
    directory = build / 'engine-layout-fixture'
    directory.mkdir(exist_ok=True)
    for path, data in rendered.items():
        (directory / path.name).write_bytes(data)
    source = directory / 'engine_layout.c'
    source.write_text('''#include "parameters.h"
#include <assert.h>
#include <string.h>
int main(void) {
    const slate_engine_parameter_layout *acid =
        &slate_engine_parameter_layouts[SLATE_ENGINE_PARAMETER_ENGINE_ACID];
    const slate_engine_parameter_layout *sub =
        &slate_engine_parameter_layouts[SLATE_ENGINE_PARAMETER_ENGINE_SUB];
    const slate_engine_parameter_layout *wavetable =
        &slate_engine_parameter_layouts[SLATE_ENGINE_PARAMETER_ENGINE_WAVETABLE];
    assert(acid->engine_mask == SLATE_PARAMETER_ENGINE_ACID);
    assert(acid->count == SLATE_ENGINE_PARAMETER_ACID_COUNT);
    assert(acid->parameters[SLATE_ENGINE_PARAMETER_ACID_FIXTURE_ACID_ONLY]
           == &slate_parameters[SLATE_PARAMETER_FIXTURE_ACID_ONLY]);
    assert(acid->parameters[SLATE_ENGINE_PARAMETER_ACID_FIXTURE_SHARED]
           == &slate_parameters[SLATE_PARAMETER_FIXTURE_SHARED]);
    assert(acid->local_indices[SLATE_PARAMETER_FIXTURE_SUB_ONLY]
           == SLATE_ENGINE_PARAMETER_MAX_COUNT);
    assert(strcmp(acid->parameters[SLATE_ENGINE_PARAMETER_ACID_FIXTURE_ACID_ONLY]->name,
                  "fixture.acid_only") == 0);
    assert(strcmp(acid->parameters[SLATE_ENGINE_PARAMETER_ACID_FIXTURE_SHARED]->name,
                  "fixture.shared") == 0);
    assert(sub->engine_mask == SLATE_PARAMETER_ENGINE_SUB);
    assert(sub->count == SLATE_ENGINE_PARAMETER_SUB_COUNT);
    assert(sub->parameters[SLATE_ENGINE_PARAMETER_SUB_FIXTURE_SHARED]
           == &slate_parameters[SLATE_PARAMETER_FIXTURE_SHARED]);
    assert(sub->parameters[SLATE_ENGINE_PARAMETER_SUB_FIXTURE_SUB_ONLY]
           == &slate_parameters[SLATE_PARAMETER_FIXTURE_SUB_ONLY]);
    assert(sub->local_indices[SLATE_PARAMETER_FIXTURE_ACID_ONLY]
           == SLATE_ENGINE_PARAMETER_MAX_COUNT);
    assert(strcmp(sub->parameters[SLATE_ENGINE_PARAMETER_SUB_FIXTURE_SHARED]->name,
                  "fixture.shared") == 0);
    assert(strcmp(sub->parameters[SLATE_ENGINE_PARAMETER_SUB_FIXTURE_SUB_ONLY]->name,
                  "fixture.sub_only") == 0);
    for (uint16_t index = 0; index < acid->count; ++index)
        assert((acid->parameters[index]->engine_mask & acid->engine_mask) != 0);
    for (uint16_t index = 0; index < sub->count; ++index)
        assert((sub->parameters[index]->engine_mask & sub->engine_mask) != 0);
    for (uint8_t engine = 0; engine < SLATE_ENGINE_PARAMETER_ENGINE_COUNT; ++engine) {
        const slate_engine_parameter_layout *layout = &slate_engine_parameter_layouts[engine];
        for (uint16_t index = 0; index < layout->count; ++index) {
            const uint32_t parameter = (uint32_t)(layout->parameters[index] - slate_parameters);
            assert(layout->local_indices[parameter] == index);
        }
    }
    assert(wavetable->engine_mask == SLATE_PARAMETER_ENGINE_WAVETABLE);
    assert(wavetable->count == SLATE_ENGINE_PARAMETER_WAVETABLE_COUNT);
    assert(wavetable->count != 0 && wavetable->parameters != NULL);
    const slate_parameter_descriptor *selector =
        &slate_parameters[SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE];
    assert(selector->operation == SLATE_PARAMETER_OPERATION_ENGINE_SELECTION);
    assert((selector->engine_mask & (SLATE_PARAMETER_ENGINE_ACID | SLATE_PARAMETER_ENGINE_SUB))
           == (SLATE_PARAMETER_ENGINE_ACID | SLATE_PARAMETER_ENGINE_SUB));
    for (uint16_t index = 0; index < acid->count; ++index)
        assert(acid->parameters[index] != selector
               && acid->parameters[index]->operation == SLATE_PARAMETER_OPERATION_VALUE);
    for (uint16_t index = 0; index < sub->count; ++index)
        assert(sub->parameters[index] != selector
               && sub->parameters[index]->operation == SLATE_PARAMETER_OPERATION_VALUE);
    assert(SLATE_MODULATION_SOURCE_COUNT == 20u);
    assert(SLATE_MODULATION_SOURCE_MOD_SEQUENCER == 11u);
    assert(SLATE_MODULATION_SOURCE_MOD_WHEEL == 12u);
    assert(SLATE_MODULATION_SOURCE_ASSIGNED_CC_D == 19u);
    assert(slate_modulation_sources[SLATE_MODULATION_SOURCE_CHANNEL_PRESSURE].domain
           == SLATE_MODULATION_SOURCE_DOMAIN_UNIPOLAR);
    assert(slate_modulation_sources[SLATE_MODULATION_SOURCE_VELOCITY].domain
           == SLATE_MODULATION_SOURCE_DOMAIN_UNIPOLAR);
    assert(slate_modulation_sources[SLATE_MODULATION_SOURCE_KEY_TRACKING].domain
           == SLATE_MODULATION_SOURCE_DOMAIN_BIPOLAR);
    assert(SLATE_ENGINE_PARAMETER_FM_COUNT == 231u && SLATE_ENGINE_PARAMETER_MAX_COUNT == 231u);
    assert(SLATE_MODULATION_DESTINATION_COUNT == 91u);
    assert(slate_modulation_destination_parameters[SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_FM_R31]
           == SLATE_PARAMETER_ENGINE_FM_ROUTE_3_1);
    assert(slate_modulation_destination_parameters[SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_FM_FB]
           == SLATE_PARAMETER_ENGINE_FM_FEEDBACK);
    assert(slate_modulation_destination_parameters[SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_FM_R41]
           == SLATE_PARAMETER_ENGINE_FM_ROUTE_4_1);
    assert(slate_modulation_destination_parameters[SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_WT_FM]
           == SLATE_PARAMETER_ENGINE_WT_FM_DEPTH);
    assert(slate_modulation_destination_parameters[SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_WT_RING]
           == SLATE_PARAMETER_ENGINE_WT_RING_MOD);
    assert(slate_modulation_destination_parameters[SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_WT1_WARP]
           == SLATE_PARAMETER_ENGINE_WT_OSC1_PHASE_WARP);
    assert(slate_modulation_destination_parameters[SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_WT2_WARP]
           == SLATE_PARAMETER_ENGINE_WT_OSC2_PHASE_WARP);
    assert(slate_modulation_destination_parameters[SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_WT_SUB]
           == SLATE_PARAMETER_ENGINE_WT_SUB_LEVEL);
    assert(slate_modulation_destination_parameters[SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_ACNT_LVL]
           == SLATE_PARAMETER_ACCENT_LEVEL);
    assert(slate_modulation_destination_parameters[SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_ACNT_FLT]
           == SLATE_PARAMETER_ACCENT_FILTER);
    const slate_parameter_descriptor *accent =
        &slate_parameters[slate_modulation_destination_parameters[
            SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_ACNT_FLT]];
    assert(accent->modulation_destination);
    assert(accent->modulation_kind == SLATE_MODULATION_DESTINATION_ADDITIVE);
    assert(slate_modulation_route_source_parameters[0] == SLATE_PARAMETER_MOD_ROUTE_01_SOURCE);
    assert(slate_modulation_route_destination_parameters[0] == SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION);
    assert(slate_modulation_route_depth_parameters[0] == SLATE_PARAMETER_MOD_ROUTE_01_DEPTH);
    assert(slate_modulation_sequence_step_parameters[0] == SLATE_PARAMETER_MOD_SEQUENCE_STEP_01);
    assert(slate_modulation_sequence_step_parameters[SLATE_MODULATION_SEQUENCE_STEP_COUNT - 1]
           == SLATE_PARAMETER_MOD_SEQUENCE_STEP_16);
    return 0;
}
''', encoding='utf-8')
    _compile_and_run(directory, source, directory, 'engine-layout')

def _catalog_growth(definition, ledger, build):
    fixture = deepcopy(definition)
    added_parameter = deepcopy(next(p for p in definition['parameters']
                                  if p['name'] == 'mod.lfo.1.shape'))
    added_parameter.update(name='fixture.catalog_growth', namespace='fixture', engines=['acid'], ui=[])
    added_parameter['modulation'] = dict(source=False, destination=False)
    _disable_external_identities([added_parameter])
    fixture['parameters'].append(added_parameter)
    allocations = validate(fixture, ledger)
    rendered = render(fixture, allocations)
    directory = build / 'catalog-growth-fixture'
    directory.mkdir(exist_ok=True)
    for path, data in rendered.items():
        (directory / path.name).write_bytes(data)
    _compile_and_run(directory, ROOT / 'tests/host/parameters.c', directory, 'catalog-growth')
    _external_identity_descriptors(fixture, directory)
