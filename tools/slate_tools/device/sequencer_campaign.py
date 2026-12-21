# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Configure and verify bounded performance-sequencer workloads."""

import re
import struct
import time

from slate_tools.common import preset_files
from slate_tools.common.paths import ROOT
from slate_tools.device import public_sysex
from slate_tools.device.public_sysex import ACID_PATTERN
from slate_tools.generation.parameter_validation import ENGINE_NAMES, compatible_engines

NOTE_BURST_EVENTS = 16
OVERLOAD_NOTE_EVENTS = 1024
MINIMUM_OVERLOAD_QUEUE_FRACTION = 0.9
LOSSLESS_STRESS_QUEUE_MULTIPLIER = 32
_LIMITS = preset_files.local_limits()
# Device runs save only into the last bank number and the last Project, which hold no factory content.
DISPOSABLE_BANK = _LIMITS['bank_count'] - 1
DISPOSABLE_SLOT = _LIMITS['slot_max']
# Pattern libraries follow the active project, which is P000 on the qualification key. The Project record is saved
# to the last project, addressed by its one-based number.
DISPOSABLE_PATTERN_FILE = f"SLATE/{preset_files.file_name(preset_files.ACID_PATTERN, 0, DISPOSABLE_BANK)}"
DISPOSABLE_PROJECT = _LIMITS['project_count']
DISPOSABLE_PROJECT_FILE = f"SLATE/{preset_files.file_name(preset_files.PROJECT, DISPOSABLE_PROJECT - 1)}"
SEQUENCER_COUNTER_MASK = (1 << 32) - 1
DISPOSABLE_PATTERN_NAME = 'CAMPAIGN'
MAXIMUM_SOURCE_STEPS_PER_SECOND = 120
MIDI_EVENT_CAPACITY_SOURCE = ROOT / 'firmware/application/midi_service.h'
EUCLIDEAN_FIXTURE = (16, 7, 3)
ACID_PATTERN_LENGTH = 16
LINEAR_ROOT = 60
ACID_ROOT = 48
GATE_PERCENT = 50
PHRASE_FIXTURE = (60, 67, 'tie', 'rest', 72, 69, 64, 'tie')

LINEAR_PARAMETERS = (
    'linear.mode', 'sequencer.trigger', 'linear.division', 'linear.gate_percent',
    'linear.latch', 'linear.record_root', 'linear.playback_root',
    'linear.step_kind', 'linear.step_offset', 'linear.step_velocity',
)
EUCLIDEAN_PARAMETERS = (
    'euclidean.steps', 'euclidean.pulses', 'euclidean.rotation', 'euclidean.density_lock',
    'euclidean.reference_steps', 'euclidean.reference_pulses', 'euclidean.source_division',
)
ACID_PARAMETERS = (
    'acid.root', 'acid.pitch_note', 'acid.pitch_octave',
    'acid.pitch_accent', 'acid.pitch_slide', 'acid.time_kind', 'acid.length',
    'acid.meter', 'acid.grid',
)
SCENARIOS = {
    'direct_linear_clock': ('linear', 'clock'),
    'linear_note': ('linear', 'note'),
    'euclidean_direct': ('euclidean_direct', 'clock'),
    'euclidean_linear_driver': ('linear', 'euclidean'),
    'acid_clock': ('acid', 'clock'),
    'acid_euclidean': ('acid', 'euclidean'),
    'mixed_linear_acid': ('mixed', 'clock'),
    'mixed_euclidean_acid': ('mixed', 'euclidean'),
    'live_structure_and_launch': ('mixed', 'clock+euclidean'),
    'note_burst': ('linear+acid', 'note+clock'),
    'note_burst_overload': ('linear+acid', 'overload'),
    'pattern_library': ('acid', 'catalog'),
    'maximum_current_format_round_trip': ('acid+linear', 'save+export+recall'),
    'usb_audio': ('direct+linear', 'clock'),
}


def generated_preset_bounds():
    """Generated preset limits with each record kind's local and portable maxima under `<kind>_..._max_bytes`."""
    limits = dict(preset_files.local_limits())
    for kind in limits['pattern_kinds']:
        limits[kind['key'] + '_local_max_bytes'] = kind['local_max_bytes']
        limits[kind['key'] + '_portable_max_bytes'] = kind['portable_max_bytes']
    for engine, size in limits['engine_payload_max_bytes'].items():
        limits[engine + '_payload_max_bytes'] = size
    return limits


def midi_event_capacity():
    source = MIDI_EVENT_CAPACITY_SOURCE.read_text(encoding='utf-8')
    match = re.search(r'#define SLATE_MIDI_EVENTS_PER_PORT UINT32_C\((\d+)\)', source)
    if match is None:
        raise ValueError('MIDI event queue capacity is unavailable')
    return int(match.group(1))


def _record_bounds(preset_limits):
    return {
        'program_local_max_bytes': preset_limits['program_local_max_bytes'],
        'program_portable_max_bytes': preset_limits['program_portable_max_bytes'],
        'project_local_max_bytes': preset_limits['project_local_max_bytes'],
        'acid_pattern_local_max_bytes': preset_limits['acid_pattern_local_max_bytes'],
        'acid_pattern_portable_max_bytes': preset_limits['acid_pattern_portable_max_bytes'],
        'candidate_budget_bytes': preset_limits['candidate_budget_bytes'],
    }


def _route_map(midi_map):
    return {route['parameter']: route for route in midi_map.get('nrpn', ())}


def _choice_names(parameters, name):
    parameter = parameters.get(name)
    return {choice['name'] for choice in parameter.get('choices', ())} if parameter else set()


def _missing_routes(required, routes):
    missing = []
    for name in required:
        route = routes.get(name)
        if route is None:
            missing.append(f'public NRPN route: {name}')
        elif route.get('span', 0) < 1:
            missing.append(f'public NRPN index domain: {name}')
    return missing


def _required_span(name, parameters):
    acid_slots = parameters['acid.playing_slot']['native']['max'] - \
                 parameters['acid.playing_slot']['native']['min'] + 1
    acid_positions = parameters['acid.pitch_index']['native']['max'] - \
                     parameters['acid.pitch_index']['native']['min'] + 1
    if name.startswith('acid.pitch_') or name == 'acid.time_kind':
        return acid_slots * acid_positions
    if name in ('acid.length', 'acid.meter', 'acid.grid'):
        return acid_slots
    if name.startswith('linear.step_'):
        return parameters['linear.length']['native']['max']
    return 1


def _route_dependencies(names, routes, parameters):
    missing = _missing_routes(names, routes)
    for name in names:
        route = routes.get(name)
        expected = _required_span(name, parameters)
        if route is not None and route.get('span', 0) < expected:
            missing.append(f'public NRPN index span: {name} needs {expected}')
        expected_domain = None
        if name.startswith('linear.step_'):
            expected_domain = 'linear_cell'
        elif name.startswith('acid.pitch_'):
            expected_domain = 'acid_pitch_cell'
        elif name == 'acid.time_kind':
            expected_domain = 'acid_time_cell'
        elif name in ('acid.length', 'acid.meter', 'acid.grid'):
            expected_domain = 'acid_slot'
        if route is not None and expected_domain and route.get('index_domain') != expected_domain:
            missing.append(f'public NRPN index domain: {name} needs {expected_domain}')
    return missing


def _scenario_requirements():
    linear = (*LINEAR_PARAMETERS, 'linear.length', 'linear.position', 'engine.selector.engine')
    euclidean = (*EUCLIDEAN_PARAMETERS, 'engine.selector.engine')
    acid = (*ACID_PARAMETERS, 'engine.selector.engine', 'linear.mode', 'sequencer.trigger')
    transport = ('transport.internal_tempo', 'transport.clock_source', 'transport.command')
    scenarios = {
        'direct_linear_clock': (*linear, 'live_status'),
        'linear_note': (*linear, 'live_status'),
        'euclidean_direct': (*euclidean, 'linear.mode', 'linear.latch', 'live_status'),
        'euclidean_linear_driver': (*linear, *euclidean, 'live_status'),
        'acid_clock': (*acid, *linear[:3], 'pattern_status', 'live_status'),
        'acid_euclidean': (*acid, *linear[:3], *euclidean, 'pattern_status', 'live_status'),
        'mixed_linear_acid': (*linear, *acid, 'pattern_status', 'live_status'),
        'mixed_euclidean_acid': (*linear, *acid, *euclidean, 'pattern_status', 'live_status'),
        'live_structure_and_launch': (*linear, *acid, *euclidean, 'pattern_status', 'library_action',
                                      'live_status', 'sequencer_action'),
        'note_burst': (*linear, *acid, 'pattern_status', 'live_status'),
        'note_burst_overload': (*linear, *acid, 'pattern_status', 'live_status'),
        'pattern_library': (*acid, 'pattern_status', 'library_action', 'live_status'),
        'maximum_current_format_round_trip': (*acid, 'pattern_status', 'library_action',
                                              'live_status'),
        'usb_audio': (*linear, 'live_status'),
    }
    return {name: (*transport, *required) for name, required in scenarios.items()}


def _scenario_dependencies(name, parameters, routes, public_wire, preset_limits):
    missing = []
    public_commands = set(public_wire['commands'])
    requirements = _scenario_requirements()
    names = requirements[name]
    sysex = {'parameter_read', 'parameter_write', 'pattern_status', 'library_action', 'live_status'}
    if name == 'live_structure_and_launch':
        sysex.add('sequencer_action')
    if name == 'pattern_library':
        required_pattern_actions = {'save_as'}
    elif name == 'live_structure_and_launch':
        required_pattern_actions = {'queue'}
    else:
        required_pattern_actions = set()
    if name == 'maximum_current_format_round_trip':
        sysex |= {'export_begin', 'export_chunk', 'import_begin', 'import_chunk', 'import_commit'}
    for command in sorted(sysex):
        if command not in public_commands:
            missing.append(f'public SysEx command: {command}')
    actions = set(public_wire['library_families']['pattern']['actions'])
    missing.extend(f'public Pattern action: {action}' for action in sorted(required_pattern_actions - actions))

    feature_names = {'live_status', 'pattern_status', 'library_action', 'sequencer_action'}
    parameter_names = [value for value in names if value not in feature_names]
    missing.extend(f'generated parameter: {value}' for value in parameter_names if value not in parameters)
    route_names = [value for value in parameter_names if value in parameters and
                   parameters[value]['midi'].get('nrpn', False)]
    missing.extend(_route_dependencies(route_names, routes, parameters))
    if 'pattern_status' in names and 'pattern' not in public_wire['targets']:
        missing.append('public Pattern transfer target')
    if 'sequencer_action' in names:
        if public_wire.get('sequencer_action_parameter') != 'linear.structure_action':
            missing.append('generated Sequencer structural action parameter')
        actions = {choice['name'] for choice in parameters.get('linear.structure_action', {}).get('choices', ())}
        if not {'insert_before', 'delete'} <= actions:
            missing.append('LINEAR structural action choices')
    if name == 'maximum_current_format_round_trip':
        for key in ('project_local_max_bytes', 'acid_pattern_portable_max_bytes'):
            if key not in preset_limits or preset_limits[key] <= 0:
                missing.append(f'generated current format bound: {key}')
    if name in ('pattern_library', 'maximum_current_format_round_trip') and             preset_limits.get('slot_max', 0) < DISPOSABLE_SLOT:
        missing.append('generated slot bound does not include the disposable slot')

    needed_choices = {
        'linear.mode': {'linear', 'euclidean_direct', 'acid'},
        'sequencer.trigger': {'clock', 'euclidean', 'note'},
        'linear.division': {'fraction_1_96'},
        'euclidean.source_division': {'fraction_1_96'},
        'acid.grid': {'straight', 'triplet'},
        'acid.time_kind': {'note', 'rest', 'tie'},
        'acid.pitch_octave': {'base'},
    }
    for parameter, choices in needed_choices.items():
        if parameter in names:
            missing.extend(f'{parameter} choice: {choice}' for choice in
                           sorted(choices - _choice_names(parameters, parameter)))
    return sorted(set(missing))


def _legal_engine_pairs():
    return tuple((left, right) for left in ENGINE_NAMES for right in ENGINE_NAMES if compatible_engines(left, right))


def maximum_project_engine_pair(engine_mixes, preset_limits):
    """Select the legal engine pair that reaches the generated Performance size bound."""
    if not engine_mixes:
        raise ValueError('maximum Performance sizing needs at least one legal engine pair')
    sizes = {engine: preset_limits.get(engine + '_payload_max_bytes', 0)
             for engine in ENGINE_NAMES}
    if any(size <= 0 for size in sizes.values()):
        raise ValueError('generated engine sound sizes are incomplete')
    return max(engine_mixes, key=lambda pair: sizes[pair[0]] + sizes[pair[1]])


def scenario_settings(name, grid='straight'):
    """Return the exact per-timbre sequencer settings the runner stages."""
    if name not in SCENARIOS:
        raise ValueError(f'unknown sequencer scenario: {name}')
    if grid not in ('straight', 'triplet'):
        raise ValueError(f'unknown ACID grid: {grid}')
    modes = [('off', 'clock'), ('off', 'clock')]
    if name == 'direct_linear_clock':
        modes[0] = ('linear', 'clock')
    elif name == 'linear_note':
        modes[0] = ('linear', 'note')
    elif name == 'euclidean_direct':
        modes[0] = ('euclidean_direct', 'clock')
    elif name == 'euclidean_linear_driver':
        modes[0] = ('linear', 'euclidean')
    elif name == 'acid_clock':
        modes[0] = ('acid', 'clock')
    elif name == 'acid_euclidean':
        modes[0] = ('acid', 'euclidean')
    elif name == 'mixed_linear_acid':
        modes = [('linear', 'clock'), ('acid', 'clock')]
    elif name == 'mixed_euclidean_acid':
        modes = [('linear', 'euclidean'), ('acid', 'euclidean')]
    elif name == 'live_structure_and_launch':
        modes = [('linear', 'clock'), ('acid', 'euclidean')]
    elif name in ('note_burst', 'note_burst_overload'):
        modes = [('linear', 'note'), ('acid', 'clock')]
    elif name == 'usb_audio':
        modes[0] = ('linear', 'clock')
    elif name == 'pattern_library':
        modes = [('acid', 'clock'), ('off', 'clock')]
    elif name == 'maximum_current_format_round_trip':
        modes = [('linear', 'clock'), ('linear', 'clock')]
    return tuple({'linear.mode': mode, 'sequencer.trigger': trigger,
                  'linear.division': 'fraction_1_96', 'linear.gate_percent': GATE_PERCENT,
                  'linear.latch': int(name == 'euclidean_direct'), 'linear.record_root': LINEAR_ROOT,
                  'linear.playback_root': LINEAR_ROOT, 'acid.root': ACID_ROOT,
                  'acid.length': ACID_PATTERN_LENGTH, 'acid.meter': 'four_four', 'acid.grid': grid,
                  'euclidean.steps': EUCLIDEAN_FIXTURE[0], 'euclidean.pulses': EUCLIDEAN_FIXTURE[1],
                  'euclidean.rotation': EUCLIDEAN_FIXTURE[2],
                  'euclidean.density_lock': 0, 'euclidean.reference_steps': EUCLIDEAN_FIXTURE[0],
                  'euclidean.reference_pulses': EUCLIDEAN_FIXTURE[1],
                  'euclidean.source_division': 'fraction_1_96'} for mode, trigger in modes)


def stage_scenario(controls, name, grid='straight'):
    """Write and read back each active sequencer setting through the supplied public editor."""
    writes = scenario_settings(name, grid)
    observed = []
    for timbre, settings in enumerate(writes):
        acid_enabled = settings['linear.mode'] == 'acid' or (
            name in ('pattern_library', 'maximum_current_format_round_trip') and timbre == 0)
        staged_first = set()
        if settings['linear.mode'] == 'acid' and controls.read('sequencer.trigger', timbre) == 'note':
            trigger = settings['sequencer.trigger']
            controls.set('sequencer.trigger', trigger, timbre)
            observed_trigger = controls.read('sequencer.trigger', timbre)
            if observed_trigger != trigger:
                raise RuntimeError(
                    f'sequencer.trigger readback differs on timbre {timbre}: {observed_trigger!r}')
            observed.append({'timbre': timbre, 'parameter': 'sequencer.trigger',
                             'value': observed_trigger})
            staged_first.add('sequencer.trigger')
        for parameter, value in settings.items():
            if parameter in staged_first:
                continue
            if parameter in ('euclidean.reference_steps', 'euclidean.reference_pulses'):
                continue
            if parameter.startswith('acid.') and not acid_enabled:
                continue
            if parameter.startswith('euclidean.') and name not in {
                    'euclidean_direct', 'euclidean_linear_driver', 'acid_euclidean',
                    'mixed_euclidean_acid', 'live_structure_and_launch'}:
                continue
            if parameter.startswith('linear.') or parameter == 'sequencer.trigger' or \
                    parameter.startswith('acid.') or parameter.startswith('euclidean.'):
                current = controls.read(parameter, timbre)
                if current != value:
                    controls.set(parameter, value, timbre)
                observed_value = controls.read(parameter, timbre)
                if observed_value != value:
                    raise RuntimeError(f'{parameter} readback differs on timbre {timbre}: {observed_value!r}')
                observed.append({'timbre': timbre, 'parameter': parameter, 'value': observed_value})
        if acid_enabled:
            for position in range(_LIMITS['acid_working_slot_count']):
                time_kind = ('note', 'note', 'tie', 'rest')[position % 4]
                cell_values = (
                    ('acid.pitch_note', (position * 3) % 12),
                    ('acid.pitch_octave', 'base'),
                    ('acid.pitch_accent', int(position % 4 == 0)),
                    ('acid.pitch_slide', int(position % 4 == 2)),
                    ('acid.time_kind', time_kind),
                )
                for parameter, value in cell_values:
                    current = controls.read(parameter, timbre, index=position)
                    if current != value:
                        controls.set(parameter, value, timbre, index=position)
                    observed_value = controls.read(parameter, timbre, index=position)
                    if observed_value != value:
                        raise RuntimeError(
                            f'{parameter}[{position}] readback differs on timbre {timbre}: {observed_value!r}')
                    observed.append({'timbre': timbre, 'parameter': parameter,
                                     'index': position, 'value': observed_value})
    return observed


class PublicParameterEditor:
    """Use generated NRPN addresses with the current public Sysex parameter commands."""

    def __init__(self, client, midi_map, parameter_definition):
        self.client = client
        self.routes = _route_map(midi_map)
        self.parameters = {row['name']: row for row in parameter_definition['parameters']}

    def _address(self, name, index):
        route = self.routes.get(name)
        if route is None or type(index) is not int or not 0 <= index < route['span']:
            raise ValueError(f'public parameter index is unavailable: {name}[{index}]')
        return route['address'] + index

    def _target(self, name, timbre):
        owner = self.parameters[name]['owner']
        return 'shared' if owner in ('system', 'global') else ('a', 'b')[timbre]

    def _encode(self, name, value):
        kind = self.parameters[name]['type']
        codecs = _LIMITS['scalar_codecs']
        if kind == 'continuous':
            return codecs['float32'], struct.pack('<f', value)
        if kind in ('discrete', 'bool'):
            return codecs['int32'], struct.pack('<i', int(value))
        if kind == 'enum':
            data = value.encode('ascii') if isinstance(value, str) else str(value).encode('ascii')
            return codecs['enum_token'], data
        raise ValueError(f'public editor does not support {kind}: {name}')

    def _decode(self, name, reply):
        codec, length, data = reply['codec'], reply['length'], reply['value']
        if len(data) != length:
            raise ValueError(f'public scalar reply is malformed: {name}')
        expected = self.parameters[name]['type']
        codecs = _LIMITS['scalar_codecs']
        if (expected, codec) == ('continuous', codecs['float32']) and length == 4:
            return struct.unpack('<f', data)[0]
        if (expected in ('discrete', 'bool') and codec == codecs['int32']) and length == 4:
            return struct.unpack('<i', data)[0]
        if (expected, codec) == ('enum', codecs['enum_token']):
            return data.decode('ascii')
        raise ValueError(f'public scalar codec differs: {name}')

    def read(self, name, timbre=0, index=0):
        address = self._address(name, index)
        return self._decode(name, self.client.parameter_read(self._target(name, timbre), address))

    def set(self, name, value, timbre=0, index=0, *, guard=(0, 0), timeout=3.0, accept_confirm=False):
        address = self._address(name, index)
        codec, data = self._encode(name, value)
        expected = struct.unpack('<f', data)[0] if codec == 1 else value
        session = getattr(self.client, 'session_generation', None)
        if not session:
            raise ValueError('public session generation is unknown; identify the device first')
        body = public_sysex.pack('parameter_write_request', session_generation=session, address=address,
                                 guard_a=guard[0], guard_b=guard[1], codec=codec, length=len(data), value=data)
        target = self._target(name, timbre)
        transaction = self.client.next_id()
        deadline = time.monotonic() + timeout
        while True:
            status, reply = self.client.request('parameter_write', target, transaction, body=body)
            if status in ('ok', 'staged'):
                observed = self._decode(name, public_sysex.unpack('parameter_write_reply', reply))
                if observed != expected:
                    raise RuntimeError(f'{name} write acknowledgement differs: {observed!r} != {expected!r}')
                return status
            if status == 'confirm' and accept_confirm:
                token = public_sysex.unpack('confirm', reply)['confirm_token']
                status, _ = self.client.confirm_decision(target, token, True)
                if status in ('ok', 'staged'):
                    return status
            if status != 'busy' or time.monotonic() >= deadline:
                raise RuntimeError(f'{name} public write failed: {status}')
            time.sleep(0.01)


def maximize_project_enum_tokens(editor, engines):
    """Stage the longest public token for each persisted Performance enum field."""
    if tuple(engines) not in _legal_engine_pairs():
        raise ValueError('maximum Performance enum staging needs a legal engine pair')
    staged = []
    for timbre, engine in enumerate(engines):
        for name, parameter in editor.parameters.items():
            persistence = parameter.get('persistence', {})
            if (name == 'engine.selector.engine' or parameter['type'] != 'enum' or
                    not persistence.get('enabled') or persistence.get('codec') != 'enum_token' or
                    persistence.get('scope') not in ('timbre_sound', 'project') or
                    (parameter.get('engines') and engine not in parameter['engines'])):
                continue
            route = editor.routes.get(name)
            choices = parameter.get('choices', ())
            if route is None or not choices:
                raise ValueError(f'persisted enum is not publicly editable: {name}')
            value = max((choice['name'] for choice in choices), key=len)
            if editor.read(name, timbre) != value:
                editor.set(name, value, timbre)
            observed = editor.read(name, timbre)
            if observed != value:
                raise RuntimeError(f'{name} maximum token readback differs on timbre {timbre}')
            staged.append(dict(timbre='ab'[timbre], parameter=name, value=observed))
    return staged


def pattern_status(client, timbre, slot=1):
    return client.pattern_status(ACID_PATTERN, timbre, slot)


def live_timbres(client):
    """Per-timbre rows of the device live status."""
    return client.live_status()['timbre']


def counter_delta(after, before):
    """Return an unsigned generated counter delta across one wrap."""
    return (after - before) & SEQUENCER_COUNTER_MASK


def live_launch_collision_pending(old_slot, old_playing, target_identity, status):
    """Check that an old-slot structural edit and distinct launch are both pending."""
    old_edit = dict(slot=old_slot, **status['working'][old_slot])
    return (old_playing is not None and old_playing['slot'] == old_slot and
            target_identity['slot'] != old_slot and status['playing'] == old_playing and
            status['pending'] == 'structural' and status['staged'] == old_edit and
            status['queued'] == target_identity)


def live_launch_collision_result(old_slot, old_edit, target_identity, status,
                                 edited_length, observed_length):
    """Check that the queued snapshot won and the old edit stayed in working state."""
    working_matches = status['working'][old_slot] == {
        'incarnation': old_edit['incarnation'], 'revision': old_edit['revision']}
    passed = (status['playing'] == target_identity and status['queued'] is None and
              status['staged'] is None and status['pending'] == 'none' and working_matches and
              observed_length == edited_length)
    return dict(passed=passed, launch_won=status['playing'] == target_identity,
                queue_cleared=status['queued'] is None, staged_cleared=status['staged'] is None,
                old_working_revision_retained=working_matches,
                old_working_length=observed_length, expected_old_working_length=edited_length,
                old_edit_identity=old_edit, target_identity=target_identity)


def euclidean_pulse_counts(step_count, steps, pulses, rotation):
    """Return exact mask counts for each possible starting phase."""
    mask = 0
    for position in range(steps):
        if (position * pulses) % steps < pulses:
            mask |= 1 << ((position + rotation) % steps)
    return tuple(sorted({sum((mask >> (position % steps)) & 1
                             for position in range(start, start + step_count))
                         for start in range(steps)}))


def event_metrics(before, after, workload, health_observations, profile):
    """Reconcile accepted MIDI, consumed sequencer events, queue depth and Timing lateness."""
    settings = workload['settings']
    active = workload['active_timbres']
    euclidean = workload['euclidean']
    rows = []
    for timbre, (start, finish) in enumerate(zip(before, after)):
        source_steps = counter_delta(finish['source_steps'], start['source_steps'])
        consumed_events = counter_delta(finish['consumed_events'], start['consumed_events'])
        mode, trigger = settings[timbre]['linear.mode'], settings[timbre]['sequencer.trigger']
        if timbre not in active:
            expected = (0,)
            passed = source_steps == 0 and consumed_events == 0
        elif trigger == 'note':
            expected = (source_steps,)
            passed = source_steps > 0 and consumed_events in expected
        elif mode == 'euclidean_direct' or trigger == 'euclidean':
            shape = euclidean[timbre]
            expected = euclidean_pulse_counts(source_steps, *shape)
            passed = source_steps > 0 and consumed_events in expected
        else:
            expected = (source_steps,)
            passed = source_steps > 0 and consumed_events in expected
        rows.append(dict(timbre='ab'[timbre], active=timbre in active,
                         source_steps=source_steps, consumed_events=consumed_events,
                         expected_consumed_events=expected,
                         passed=passed))

    max_age = profile.get('event_execution', {}).get('maximum_deferred_event_age_us')
    if type(max_age) is not int:
        raise ValueError('Timing profile did not report deferred event age')
    capacity = midi_event_capacity()
    high_water = {
        route: max(observation[route + '_event_high_water'] for observation in health_observations)
        for route in ('usb', 'din')
    }
    high_water_before = {route: health_observations[0][route + '_event_high_water']
                         for route in ('usb', 'din')}
    high_water_growth = {route: max(0, high_water[route] - high_water_before[route])
                         for route in ('usb', 'din')}
    if any(value > capacity for value in high_water.values()):
        raise ValueError('MIDI queue high-water exceeds the generated capacity')
    accepted = {route: workload['parsed_messages'].get(route, 0) for route in ('usb', 'din')}
    return dict(accepted_messages=accepted, consumed_events=rows,
                backlog=dict(queue_high_water=high_water, capacity_per_port=capacity,
                             scope='firmware lifetime high-water; growth is measured across this window',
                             lifetime_high_water_before=high_water_before,
                             window_high_water_growth=high_water_growth,
                             observed=max(high_water.values())),
                lateness=dict(maximum_deferred_event_age_us=max_age,
                              source='Timing profile event_execution'))


def overload_metrics(*, sent_messages, accepted_messages, event_loss, high_water_before,
                     high_water_after, capacity):
    """Reconcile one overload burst with queue loss and its own high-water growth."""
    if (min(sent_messages, accepted_messages, event_loss, high_water_before, high_water_after) < 0 or
            capacity <= 0 or accepted_messages > sent_messages or high_water_before > capacity or
            high_water_after > capacity):
        raise ValueError('overload metrics are outside the bounded MIDI queue')
    dropped_messages = sent_messages - accepted_messages
    accounted_drops = dropped_messages == event_loss
    threshold = capacity * MINIMUM_OVERLOAD_QUEUE_FRACTION
    crossed_during_window = high_water_before < threshold <= high_water_after
    pressure_observed = event_loss > 0 or crossed_during_window
    lossless_stress = (sent_messages >= capacity * LOSSLESS_STRESS_QUEUE_MULTIPLIER and
                       accepted_messages == sent_messages and event_loss == 0)
    return dict(sent_messages=sent_messages, accepted_messages=accepted_messages,
                dropped_messages=dropped_messages, usb_event_loss=event_loss,
                drops_accounted=accounted_drops, queue_high_water_before=high_water_before,
                queue_high_water_after=high_water_after,
                queue_high_water_growth=max(0, high_water_after - high_water_before),
                capacity=capacity, pressure_threshold=threshold,
                pressure_observed=pressure_observed,
                lossless_stress=lossless_stress,
                passed=accounted_drops and (pressure_observed or lossless_stress))


def campaign_preflight(*, parameter_definition, midi_map, wire_definition, preset_limits,
                       engine_mixes, rates):
    """Check that generated routes and wire schemas support the executable campaign cases."""
    parameters = {parameter['name']: parameter for parameter in parameter_definition['parameters']}
    routes = _route_map(midi_map)
    wire = wire_definition['public_sysex']
    scenarios = []
    for name, (mode, trigger) in SCENARIOS.items():
        missing = _scenario_dependencies(name, parameters, routes, wire, preset_limits)
        scenarios.append({
            'name': name,
            'mode': mode,
            'trigger': trigger,
            'runner': 'run_sequencer_campaign',
            'observes': (
                ('profile', 'transport', 'parameter_readback', 'health', 'stack',
                 'live_status', 'accepted_messages', 'consumed_events',
                 'event_queue_high_water', 'deferred_event_age') +
                (('pattern_status',) if 'pattern_status' in _scenario_requirements()[name] else ()) +
                (('usb_audio',) if name == 'usb_audio' else ())),
            'missing_dependencies': missing,
            'ready': not missing,
        })

    legal_pairs = _legal_engine_pairs()
    requested_pairs = tuple(tuple(pair.split('-')) for pair in engine_mixes)
    maximum_mix = maximum_project_engine_pair(requested_pairs, preset_limits)
    tempo_bpm, whole_note_division, _ = rates['maximum']
    source_steps = tempo_bpm * whole_note_division / (60 * 4)
    record_bounds = _record_bounds(preset_limits)
    return {
        'hardware_executed': False,
        'runner': 'tools/measure_linear.py --sequencer-cases',
        'scenario_count': len(scenarios),
        'scenarios': scenarios,
        'engine_pairs': requested_pairs,
        'legal_engine_pairs': legal_pairs,
        'maximum_project_engine_mix': maximum_mix,
        'record_bounds': record_bounds,
        'disposable_targets': {
            'media': 'attached FAT32 volume; existing records are checked before writes',
            'project': {'file': DISPOSABLE_PROJECT_FILE, 'project': DISPOSABLE_PROJECT},
            'pattern': {'file': DISPOSABLE_PATTERN_FILE, 'bank': DISPOSABLE_BANK, 'slot': DISPOSABLE_SLOT,
                        'name': DISPOSABLE_PATTERN_NAME},
        },
        'rate_qualification': {
            'maximum_tempo_bpm': tempo_bpm,
            'fastest_whole_note_division': whole_note_division,
            'clocked_steps_per_second_per_timbre': source_steps,
            'required_clocked_steps_per_second_per_timbre': MAXIMUM_SOURCE_STEPS_PER_SECOND,
            'note_burst_events': NOTE_BURST_EVENTS,
            'note_burst_is_separate_from_clock_rate': True,
        },
        'usb_audio_states': {
            'states': ('idle', 'streaming'),
            'runner_argument': '--usb-audio',
            'procedure': 'Run the usb_audio case once per state with the matching host endpoint state.',
        },
        'event_queue_capacity_per_port': midi_event_capacity(),
        'passed': all(scenario['ready'] for scenario in scenarios),
    }
