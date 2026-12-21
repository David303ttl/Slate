# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Verify fixture acknowledgement and bounded musical traffic schedules."""
from argparse import Namespace
import struct
from unittest.mock import Mock, call, patch

from slate_tools.device import diagnostic_protocol as protocol
from slate_tools.device import diagnostic_snapshot as snapshot
from slate_tools.device import public_sysex
from slate_tools.device import sub_workload_campaign as campaign
from slate_tools.device import sequencer_campaign
from slate_tools.device.midi_automation import automation_map, bank_cc_messages, nrpn_messages, nrpn_wire_value
from slate_tools.generation.parameters import inputs
from slate_tools.generation.shared_contracts import midi_wire_definition
from slate_tools.images import official_banks, wavetable_bank


def _check_engine_midi_routes(mapping):
    import collections
    import qualify_engine_midi as runner

    records = {record['name']: record for record in inputs()[0]['parameters']}
    banks = {number: dict(kind=runner.WAVETABLE_FORMAT[('single', 'morph')[number % 2]]['kind'], frame_count=8 + number)
             for number in range(runner.BOUNDARY_BANK_IDS[-1] + 1)}

    class Device:
        mix = ('sub', 'acid')

        def __init__(self):
            self.checks, self.selected, self.missing, self.frames = collections.Counter(), [], [], set()
            self.controls = self
            self.banks = banks

        def check(self, role, field, timbre, messages, expected, *, offset=0):
            self.checks[records[field]['owner']] += 1
            if field.endswith('.frame'):
                self.frames.add((field, expected))

        def select_bank(self, role, field, timbre, messages, number):
            self.selected.append((role, field, timbre, number))

        def check_missing_bank(self, role, route, pair, timbre):
            self.missing.append((role, route['parameter'], timbre, bool(pair)))

        def select_mix(self, mix):
            self.mix = mix

        def published(self, *_):
            pass

        def shared_channel_checks(self):
            pass

        def record_phrase(self, timbre):
            pass

        def set(self, *_):
            pass

    device = Device()
    assert runner.exercise(device, mapping, records) == len(runner.Coverage(mapping).required)
    assert device.checks['timbre'] and device.checks['performance'] and device.checks['global']
    selectors = [row['parameter'] for row in mapping['cc_pairs']]
    for field in selectors:
        assert {number for _, name, _, number in device.selected if name == field} >= set(runner.BOUNDARY_BANK_IDS)
        assert {pair for _, name, _, pair in device.missing if name == field} == {True}
        single = runner.WAVETABLE_FORMAT['single']['kind']
        longest = max(row['frame_count'] for row in banks.values() if row['kind'] == single)
        assert (field.replace('.bank', '.frame'), longest) in device.frames


def _kick_workloads():
    from measure_linear import KICK_FIXTURE, KICK_MIXES, PHRASE, PHRASE_VELOCITIES, engine_pair, kick_pattern, modulation_workload
    from slate_tools.device.parameter_controls import parameter_catalog, scalar_bits

    engines = {"sub", "acid", "fm", "wavetable", "kick"}
    assert {engine_pair(mix) for mix in KICK_MIXES} == {
        pair for engine in engines for pair in ((engine, "kick"), ("kick", engine))}
    patterns = [kick_pattern(t, False, PHRASE, PHRASE_VELOCITIES) for t in range(2)]
    assert patterns[0] != patterns[1]
    assert patterns[::-1] == [kick_pattern(t, True, PHRASE, PHRASE_VELOCITIES) for t in range(2)]
    controls = Mock(catalog=parameter_catalog(engines=("kick",)))
    for timbre in range(2):
        settings = modulation_workload(controls, "kick", timbre)
        assert len({settings[f"mod.route.{i:02}.destination"] for i in range(1, 9)}) == 8
        for name, value in (*KICK_FIXTURE, *settings.items()):
            scalar_bits(controls.catalog[name][1], value)


def run():
    _kick_workloads()
    class BoundaryReplies:
        def __init__(self, replies):
            self.replies = iter(replies)
            self.reads = 0

        def read(self, *_arguments, **_keywords):
            self.reads += 1
            return next(self.replies)

    boundary = BoundaryReplies(({'epoch': 5, 'state': 1}, {'epoch': 5, 'state': 2}))
    campaign.wait_profile_state(boundary, 5, 2)
    assert boundary.reads == 2
    try:
        campaign.wait_profile_state(BoundaryReplies(({'epoch': 6, 'state': 2},)), 5, 2)
    except RuntimeError:
        pass
    else:
        raise AssertionError('stale profile boundary accepted')
    class StaleWindow:
        def __init__(self, state, drift=False):
            self.state, self.drift, self.stops, self.reads = state, drift, 0, 0

        def read(self, operation, **_keywords):
            self.reads += 1
            value = {'epoch': 5 + (self.reads if self.drift else 0), 'state': self.state}
            if operation == protocol.PROFILE_STOP:
                self.stops += 1
                self.state = 3
            elif self.state == 1:
                self.state = 2
            return value

    for state in (1, 2):
        stale = StaleWindow(state)
        assert (campaign.release_stale_window(stale)['state'], stale.stops) == (3, 1), 'stale window not frozen'
    for state in (0, 3):
        settled = StaleWindow(state)
        campaign.release_stale_window(settled)
        assert (settled.reads, settled.stops) == (1, 0), 'settled window disturbed'
    try:
        campaign.release_stale_window(StaleWindow(2, drift=True))
    except RuntimeError:
        pass
    else:
        raise AssertionError('stale window release accepted another epoch')
    fields = snapshot.WORKLOAD_FIELDS
    values = dict.fromkeys(fields, 0)
    values.update(version=snapshot.SNAPSHOT_VERSION,
                  requested_selector=campaign.operation('full_open'),
                  staged_timbre_mask=3, exact_active_values_match_mask=3,
                  receive_channel_match_mask=3, generation_a_low=2, generation_b_low=2)
    decoded = snapshot.decode(struct.pack('<' + 'I' * len(fields), *(values[field] for field in fields)))
    assert decoded == values and campaign.fixture_applied(decoded, 'full_open')
    packed_held = 3 << snapshot.HELD_SHIFT
    assert snapshot.timbre_held_count({'timbre_a_state_word': packed_held}, 'a') == 3
    assert not campaign.fixture_applied(decoded, 'full_low')
    for field in ('staged_timbre_mask', 'exact_active_values_match_mask', 'receive_channel_match_mask'):
        for mask in (0, 1, 2):
            assert not campaign.fixture_applied(dict(decoded, **{field: mask}), 'full_open')
    try:
        campaign.fixture_applied(dict(decoded, failure_code=1), 'full_open')
    except RuntimeError:
        pass
    else:
        raise AssertionError('failed fixture labelled as applied')

    class Port:
        def __init__(self):
            self.messages = []

        def short(self, *message):
            self.messages.append(message)

    port = Port()
    traffic = campaign.Traffic(port, None, 'note_pairs', 'usb')
    assert traffic(0) == {'usb': 2}
    assert len(port.messages) == 2
    assert traffic(campaign.BURST_INTERVAL_SECONDS / 2) == {'usb': 0}
    for on, off in zip(port.messages[::2], port.messages[1::2]):
        assert on == (0x90, campaign.RETARGET_NOTE, campaign.VELOCITY)
        assert off == (0x80, campaign.RETARGET_NOTE)
    port = Port()
    traffic = campaign.Traffic(port, None, 'release_retrigger', 'din')
    assert traffic(0) == {'din': 1}
    assert port.messages[-1][0] == 0x80
    assert traffic(campaign.RELEASE_SECONDS) == {'din': 1}
    assert port.messages[-1][0] == 0x90
    port = Port()
    traffic = campaign.Traffic(port, None, 'maximum', 'usb')
    traffic.capture = object()
    traffic.next_control = traffic.next_bend = float('inf')
    assert traffic.step_seconds == 1 / 120
    assert traffic(0) == {'usb': 0}
    assert traffic(traffic.step_seconds) == {'usb': 2}
    assert traffic(traffic.step_seconds * 2) == {'usb': 2}
    assert port.messages == [(0x80, 60), (0x90, 67, campaign.VELOCITY),
                             (0x90, 72, campaign.VELOCITY), (0x80, 67)]

    port = Port()
    traffic = campaign.Traffic(port, None, 'maximum', 'usb')
    traffic.next_control = traffic.next_bend = float('inf')
    # Polling jitter must not accumulate into a slower musical tempo.
    for tick in range(501):
        elapsed = tick * campaign.POLL_SECONDS
        if 0.2 <= elapsed < 0.21:
            continue
        assert traffic(elapsed)['usb'] <= 2
    assert len(port.messages) == 240

    port = Port()
    traffic = campaign.Traffic(port, None, 'maximum_cc', 'usb')
    assert traffic.step_seconds == 1 / 120
    for index in range(len(traffic.sound_cc) * 2):
        traffic(index * (campaign.SOUND_CC_INTERVAL_SECONDS + campaign.POLL_SECONDS))
    expected_cc = [(0xb0, edit['controller'], edit['wire'])
                   for group in zip(*traffic.sound_cc) for edit in group]
    assert [message for message in port.messages if message[0] == 0xb0] == expected_cc
    final_replies = [{'result': 0, 'value_bits': edit['expected_bits']}
                     for edit in traffic.sent_cc.values() for _ in range(2)]
    traffic.capture = BoundaryReplies(final_replies)
    cc_report = dict(check=dict(failures=[]))
    traffic.sound_cc_readback(cc_report)
    assert not cc_report['check']['failures']
    assert len(cc_report['sound_cc']['final_readbacks']) == len(final_replies)

    usb, din = Port(), Port()
    held = dict(usb_accepted=11, din_accepted=17, timbre_a_state_word=1 << snapshot.HELD_SHIFT,
                timbre_b_state_word=1 << snapshot.HELD_SHIFT)
    delivered = dict(held, usb_accepted=20, din_accepted=26)
    released = dict(delivered, timbre_a_state_word=0, timbre_b_state_word=0)
    capture = BoundaryReplies((held, released | {'din_accepted': 17}, delivered, released))
    with patch.object(campaign.time, 'sleep'):
        assert campaign.quiet(capture, [('usb', usb), ('din', din)]) == released
    assert capture.reads == 4
    assert usb.messages == din.messages
    sequence_wire = midi_wire_definition()
    sustain_cc = sequence_wire['protocol_controllers']['sustain']
    assert usb.messages[0] == (0xb0, sustain_cc, 0) and usb.messages[-1] == (0xe0, 0, 64)
    assert set(usb.messages[1:-1]) == {(0x80, note) for note in (60, 62, 64, 65, 67, 69, 72)}
    safety = dict.fromkeys(snapshot.OUTPUT_SAFETY_FIELDS, 0)
    assert snapshot.output_safety_window(safety, safety)['passed']
    clipped = snapshot.output_safety_window(safety, dict(safety, clipped_samples=2))
    assert not clipped['passed'] and clipped['counts']['clipped_samples']['delta'] == 2
    assert set(campaign.CASES) == {'quiet', 'first_note', 'steady', 'full_open', 'full_low', 'alternate',
                                    'note_pairs', 'controls', 'release_retrigger',
                                    'representative', 'maximum', 'representative_cc', 'maximum_cc'}
    # Producer acceptance depends on measured execution, not a fixed MIDI prefix.
    report = dict(check=dict(failures=[]), conversion_fault=False,
                  audio=dict(core_clock_hz=168000000),
                  health=dict(after=dict(foreground_maximum_cycles=26824)),
                  producer=dict(reference_ceilings=dict(dual_sub=dict(observed_margin_cycles=1))),
                  groups=0, scopes=[dict(name='foreground', maximum_cycles=4765)], admission=dict(events=0))
    campaign.profile_acceptance(report, (0, 1))
    assert report['check']['passed']
    foreground = report['scopes'][0]
    foreground['maximum_cycles'] = snapshot.service_cycle_ceiling(report['audio']['core_clock_hz'])
    campaign.profile_acceptance(report, (0, 1))
    assert report['check']['passed']
    foreground['maximum_cycles'] += 1
    campaign.profile_acceptance(report, (0, 1))
    assert not report['check']['passed']
    report['check']['failures'].clear()
    foreground['maximum_cycles'] = 4765
    report['producer']['reference_ceilings']['dual_sub']['observed_margin_cycles'] = -1
    campaign.profile_acceptance(report, (0, 1))
    assert not report['check']['passed']

    from measure_linear import (BankSwitches, ENGINE_MIXES, RATES, WAVETABLE_BANKS, check_usb_audio, engine_pair,
                                maximum_project_engine_mix, unmute_modulation_timbres)

    usb_before = dict(usb_audio_active=True, usb_audio_packets=2000, usb_audio_missed_packets=0,
                      usb_audio_silence_frames=0, usb_audio_dropped_frames=0, usb_audio_faults=0)
    for packets, passed in ((50259, False), (60258, True)):
        usb_report = {'check': {'failures': []}}
        check_usb_audio(usb_report, 'streaming', usb_before,
                        {**usb_before, 'usb_audio_packets': usb_before['usb_audio_packets'] + packets}, 60)
        assert usb_report['usb_audio']['minimum_packets'] == 60000
        assert (not usb_report['check']['failures']) == passed

    definition, _ = inputs()
    sequence_midi_map = automation_map()
    _check_engine_midi_routes(sequence_midi_map)
    pairs = {row['parameter']: (row['high_cc'], row['low_cc']) for row in sequence_midi_map['cc_pairs']}
    data_msb = sequence_wire['parameter_controllers']['data_entry_msb']
    data_lsb = sequence_wire['parameter_controllers']['data_entry_lsb']
    first_high, first_low = pairs[WAVETABLE_BANKS[0]]
    second_high, second_low = pairs[WAVETABLE_BANKS[1]]
    for bank, high, low in ((0, 0, 0), (127, 0, 127), (128, 1, 0), (255, 1, 127)):
        assert bank_cc_messages(sequence_midi_map, WAVETABLE_BANKS[0], 1, bank) == [
            (0xb1, first_high, high), (0xb1, first_low, low)]
        for route in sequence_midi_map['nrpn']:
            if route['projection']['kind'] == 'absolute_bank_number':
                assert nrpn_messages(route, 1, nrpn_wire_value(route, bank))[-2:] == [
                    (0xb1, data_msb, high), (0xb1, data_lsb, low)]
    switches = BankSwitches(sequence_midi_map, 'usb', 0, WAVETABLE_BANKS, True)
    assert switches.next(0.25) == [(0xb0, first_high, 0), (0xb0, first_low, 3),
                                   (0xb0, second_high, 0), (0xb0, second_low, 0)]
    mute_name = 'output.timbre_mute'
    mute_route = next(row for row in sequence_midi_map['nrpn'] if row['parameter'] == mute_name)
    editor = Mock(routes={mute_name: mute_route})
    editor.read.side_effect = (0, 1, 0, 0, 0)
    port = Mock()
    with patch('measure_linear.time.sleep'):
        unmute_modulation_timbres(editor, port, (1, 2))
        unmute_modulation_timbres(editor, port, (1, 2))
    assert port.short.call_args_list == [call(*message) for message in nrpn_messages(mute_route, 1, 0)]
    editor.set.assert_not_called()

    sequence_limits = sequencer_campaign.generated_preset_bounds()
    sequence_report = sequencer_campaign.campaign_preflight(
        parameter_definition=definition,
        midi_map=sequence_midi_map,
        wire_definition=sequence_wire,
        preset_limits=sequence_limits,
        engine_mixes=ENGINE_MIXES,
        rates=RATES,
    )
    assert sequence_report['hardware_executed'] is False
    assert sequence_report['runner'] == 'tools/measure_linear.py --sequencer-cases'
    assert sequence_report['rate_qualification']['clocked_steps_per_second_per_timbre'] == 120
    assert sequence_report['rate_qualification']['required_clocked_steps_per_second_per_timbre'] == 120
    assert sequence_report['rate_qualification']['note_burst_events'] == 16
    assert sequence_report['event_queue_capacity_per_port'] > 0
    assert sequence_report['rate_qualification']['note_burst_is_separate_from_clock_rate'] is True
    generated_bounds = sequencer_campaign.generated_preset_bounds()
    assert public_sysex.WIRE['transfer_max_bytes']['pattern'] == generated_bounds['pattern_portable_max_bytes']
    assert sequence_report['record_bounds'] == {
        key: generated_bounds[key] for key in (
            'program_local_max_bytes', 'program_portable_max_bytes',
            'project_local_max_bytes',
            'acid_pattern_local_max_bytes', 'acid_pattern_portable_max_bytes', 'candidate_budget_bytes')}
    scenarios = {scenario['name']: scenario for scenario in sequence_report['scenarios']}
    assert set(scenarios) == set(sequencer_campaign.SCENARIOS)
    assert all(scenario['runner'] == 'run_sequencer_campaign' for scenario in scenarios.values())
    assert all(scenario['observes'] for scenario in scenarios.values())
    required_metrics = {'accepted_messages', 'consumed_events', 'event_queue_high_water', 'deferred_event_age'}
    assert all(required_metrics <= set(scenario['observes']) for scenario in scenarios.values())
    assert sequence_report['usb_audio_states']['states'] == ('idle', 'streaming')
    assert all(scenario['ready'] == (not scenario['missing_dependencies']) for scenario in scenarios.values())
    assert sequence_report['passed'] == all(scenario['ready'] for scenario in scenarios.values())
    missing_clock_map = dict(sequence_midi_map)
    missing_clock_map['nrpn'] = [route for route in sequence_midi_map['nrpn']
                                 if route['parameter'] != 'linear.mode']
    missing_clock_report = sequencer_campaign.campaign_preflight(
        parameter_definition=definition, midi_map=missing_clock_map, wire_definition=sequence_wire,
        preset_limits=sequence_limits, engine_mixes=ENGINE_MIXES, rates=RATES)
    assert all('public NRPN route: linear.mode' in scenario['missing_dependencies']
               for scenario in missing_clock_report['scenarios'])
    parameters_without_clock = dict(definition)
    parameters_without_clock['parameters'] = [parameter for parameter in definition['parameters']
                                              if parameter['name'] != 'transport.clock_source']
    missing_parameter_report = sequencer_campaign.campaign_preflight(
        parameter_definition=parameters_without_clock, midi_map=sequence_midi_map,
        wire_definition=sequence_wire, preset_limits=sequence_limits,
        engine_mixes=ENGINE_MIXES, rates=RATES)
    assert all('generated parameter: transport.clock_source' in scenario['missing_dependencies']
               for scenario in missing_parameter_report['scenarios'])
    wire_without_live_status = dict(sequence_wire)
    wire_without_live_status['public_sysex'] = dict(sequence_wire['public_sysex'])
    wire_without_live_status['public_sysex']['commands'] = dict(
        sequence_wire['public_sysex']['commands'])
    del wire_without_live_status['public_sysex']['commands']['live_status']
    missing_live_status_report = sequencer_campaign.campaign_preflight(
        parameter_definition=definition, midi_map=sequence_midi_map,
        wire_definition=wire_without_live_status, preset_limits=sequence_limits,
        engine_mixes=ENGINE_MIXES, rates=RATES)
    pattern_scenario = next(scenario for scenario in missing_live_status_report['scenarios']
                            if scenario['name'] == 'pattern_library')
    assert 'public SysEx command: live_status' in pattern_scenario['missing_dependencies']
    assert scenarios['direct_linear_clock']['ready']
    assert scenarios['euclidean_linear_driver']['ready']
    assert scenarios['acid_clock']['ready']
    assert scenarios['acid_euclidean']['ready']
    assert scenarios['live_structure_and_launch']['ready']
    assert scenarios['maximum_current_format_round_trip']['ready']
    assert sequence_report['disposable_targets']['project'] == {
        'file': 'SLATE/PROJ/P127/PROJECT.SLT', 'project': sequencer_campaign.DISPOSABLE_PROJECT}
    assert sequence_report['disposable_targets']['pattern'] == {
        'file': 'SLATE/PROJ/P000/G07/B127/ACID.SLT', 'bank': sequencer_campaign.DISPOSABLE_BANK,
        'slot': sequencer_campaign.DISPOSABLE_SLOT, 'name': 'CAMPAIGN'}
    scratch = f'B{sequencer_campaign.DISPOSABLE_BANK:03}'
    assert not any(scratch in path.parts for path in official_banks.record_paths(official_banks.catalog())), \
        'device runs would overwrite factory records'
    assert sequence_report['engine_pairs'] == tuple(tuple(pair.split('-')) for pair in ENGINE_MIXES)
    assert engine_pair('sub-acid') == ('sub', 'acid')
    assert ('wavetable', 'wavetable') not in sequence_report['legal_engine_pairs']
    expected_maximum_mix = sequencer_campaign.maximum_project_engine_pair(
        sequence_report['engine_pairs'], generated_bounds)
    assert sequence_report['maximum_project_engine_mix'] == expected_maximum_mix
    assert maximum_project_engine_mix(ENGINE_MIXES, generated_bounds) == '-'.join(expected_maximum_mix)

    mode_coverage = {
        'direct_linear_clock': ('linear', 'clock'),
        'linear_note': ('linear', 'note'),
        'euclidean_direct': ('euclidean_direct', 'clock'),
        'euclidean_linear_driver': ('linear', 'euclidean'),
        'acid_clock': ('acid', 'clock'),
        'acid_euclidean': ('acid', 'euclidean'),
    }
    for scenario, expected in mode_coverage.items():
        configured = sequencer_campaign.scenario_settings(scenario)[0]
        assert (configured['linear.mode'], configured['sequencer.trigger']) == expected
    maximum_settings = sequencer_campaign.scenario_settings('maximum_current_format_round_trip')
    assert [(row['linear.mode'], row['sequencer.trigger']) for row in maximum_settings] == [
        ('linear', 'clock'), ('linear', 'clock')]

    class EnumTokenSettings:
        def __init__(self):
            self.parameters = {row['name']: row for row in definition['parameters']}
            self.routes = {row['parameter']: row for row in automation_map()['nrpn']}
            self.values = {}

        def read(self, name, timbre, index=0):
            return self.values.get((name, timbre, index))

        def set(self, name, value, timbre, index=0, *, timeout=3.0):
            self.values[name, timbre, index] = value

    enum_settings = EnumTokenSettings()
    staged_tokens = sequencer_campaign.maximize_project_enum_tokens(
        enum_settings, sequence_report['maximum_project_engine_mix'])
    expected_tokens = {
        (timbre, name)
        for timbre, engine in enumerate(sequence_report['maximum_project_engine_mix'])
        for name, parameter in enum_settings.parameters.items()
        if (name != 'engine.selector.engine' and parameter['type'] == 'enum' and
            parameter['persistence'].get('enabled') and
            parameter['persistence'].get('codec') == 'enum_token' and
            parameter['persistence'].get('scope') in ('timbre_sound', 'project') and
            (not parameter.get('engines') or engine in parameter['engines']))
    }
    assert {(ord(row['timbre']) - ord('a'), row['parameter']) for row in staged_tokens} == expected_tokens
    assert all(row['value'] == max((choice['name'] for choice in
                                   enum_settings.parameters[row['parameter']]['choices']), key=len)
               for row in staged_tokens)

    class StagedSettings:
        def __init__(self):
            self.values = {}

        def set(self, name, value, timbre, index=0):
            self.values[name, timbre, index] = value

        def read(self, name, timbre, index=0):
            return self.values.get((name, timbre, index), 'unset')

    settings = StagedSettings()
    for scenario in sequencer_campaign.SCENARIOS:
        acid_scenario = any(item['linear.mode'] == 'acid'
                            for item in sequencer_campaign.scenario_settings(scenario))
        grids = ('straight', 'triplet') if acid_scenario else ('straight',)
        for grid in grids:
            settings.values.clear()
            observed = sequencer_campaign.stage_scenario(settings, scenario, grid)
            assert observed
            assert len(observed) == len(settings.values)
            assert not any(name.startswith('euclidean.reference_')
                           for name, _, _ in settings.values)
            assert all(item['value'] == settings.values[
                item['parameter'], item['timbre'], item.get('index', 0)] for item in observed)
    mixed = sequencer_campaign.scenario_settings('mixed_linear_acid', 'triplet')
    assert (mixed[0]['linear.mode'], mixed[1]['linear.mode']) == ('linear', 'acid')
    assert mixed[1]['acid.grid'] == 'triplet'

    class OrderedSettings(StagedSettings):
        def __init__(self):
            super().__init__()
            self.values['linear.mode', 0, 0] = 'linear'
            self.values['sequencer.trigger', 0, 0] = 'note'
            self.writes = []

        def set(self, name, value, timbre, index=0):
            if (name, value, timbre) == ('linear.mode', 'acid', 0):
                assert self.values['sequencer.trigger', 0, 0] == 'clock'
            self.writes.append((name, value, timbre, index))
            super().set(name, value, timbre, index)

    ordered = OrderedSettings()
    sequencer_campaign.stage_scenario(ordered, 'pattern_library')
    assert ordered.writes[0] == ('sequencer.trigger', 'clock', 0, 0)

    assert sequencer_campaign.euclidean_pulse_counts(16, 16, 7, 3) == (7,)
    assert sequencer_campaign.euclidean_pulse_counts(17, 16, 7, 3) == (7, 8)
    assert sequencer_campaign.counter_delta(2, 0xFFFFFFFE) == 4
    status_before = [dict(source_steps=0, consumed_events=0),
                     dict(source_steps=0, consumed_events=0)]
    status_after = [dict(source_steps=16, consumed_events=7),
                    dict(source_steps=0, consumed_events=0)]
    euclidean_settings = sequencer_campaign.scenario_settings('euclidean_direct')
    workload = dict(settings=euclidean_settings, active_timbres=(0,),
                    euclidean=tuple((row['euclidean.steps'], row['euclidean.pulses'],
                                     row['euclidean.rotation']) for row in euclidean_settings),
                    parsed_messages={'usb': 24, 'din': 0})
    observations = [dict(usb_event_high_water=7, din_event_high_water=0)]
    profile = dict(event_execution=dict(maximum_deferred_event_age_us=12))
    metrics = sequencer_campaign.event_metrics(status_before, status_after, workload, observations, profile)
    assert metrics['consumed_events'][0]['passed']
    assert metrics['consumed_events'][1]['passed']
    assert metrics['consumed_events'][0]['expected_consumed_events'] == (7,)
    assert metrics['accepted_messages'] == {'usb': 24, 'din': 0}
    assert metrics['backlog']['observed'] == 7
    assert metrics['backlog']['scope'].startswith('firmware lifetime high-water')
    assert metrics['lateness']['maximum_deferred_event_age_us'] == 12
    overload_capacity = sequence_report['event_queue_capacity_per_port']
    fresh_pressure = sequencer_campaign.overload_metrics(
        sent_messages=192, accepted_messages=192, event_loss=0, high_water_before=0,
        high_water_after=overload_capacity, capacity=overload_capacity)
    assert fresh_pressure['passed'] and fresh_pressure['queue_high_water_growth'] == overload_capacity
    stale_pressure = sequencer_campaign.overload_metrics(
        sent_messages=192, accepted_messages=192, event_loss=0, high_water_before=overload_capacity,
        high_water_after=overload_capacity, capacity=overload_capacity)
    assert not stale_pressure['passed']
    counted_loss = sequencer_campaign.overload_metrics(
        sent_messages=192, accepted_messages=180, event_loss=12, high_water_before=overload_capacity,
        high_water_after=overload_capacity, capacity=overload_capacity)
    assert counted_loss['passed'] and counted_loss['drops_accounted']
    lossless_stress = sequencer_campaign.overload_metrics(
        sent_messages=overload_capacity * sequencer_campaign.LOSSLESS_STRESS_QUEUE_MULTIPLIER,
        accepted_messages=overload_capacity * sequencer_campaign.LOSSLESS_STRESS_QUEUE_MULTIPLIER,
        event_loss=0, high_water_before=0, high_water_after=3, capacity=overload_capacity)
    assert lossless_stress['passed'] and lossless_stress['lossless_stress']
    uncounted_loss = sequencer_campaign.overload_metrics(
        sent_messages=192, accepted_messages=180, event_loss=11, high_water_before=overload_capacity,
        high_water_after=overload_capacity, capacity=overload_capacity)
    assert not uncounted_loss['passed'] and not uncounted_loss['drops_accounted']
    try:
        sequencer_campaign.event_metrics(status_before, status_after, workload, observations, {})
    except ValueError:
        pass
    else:
        raise AssertionError('missing Timing lateness metric accepted')
    zero_metrics = sequencer_campaign.event_metrics(status_before, status_before, workload,
                                                     observations, profile)
    assert not zero_metrics['consumed_events'][0]['passed']
    assert zero_metrics['consumed_events'][1]['passed']

    old_playing = dict(slot=1, incarnation=3, revision=4)
    old_edit = dict(slot=1, incarnation=3, revision=5)
    target_identity = dict(slot=2, incarnation=3, revision=0)
    collision_pending = dict(playing=old_playing, pending='structural', staged=old_edit,
                             queued=target_identity,
                             working={1: dict(incarnation=3, revision=5),
                                      2: dict(incarnation=3, revision=0)})
    assert sequencer_campaign.live_launch_collision_pending(
        1, old_playing, target_identity, collision_pending)
    collision_result = dict(playing=target_identity, pending='none', staged=None, queued=None,
                            working=collision_pending['working'])
    assert sequencer_campaign.live_launch_collision_result(
        1, old_edit, target_identity, collision_result, 15, 15)['passed']
    old_edit_lost = dict(collision_result, playing=old_playing)
    assert not sequencer_campaign.live_launch_collision_result(
        1, old_edit, target_identity, old_edit_lost, 15, 15)['passed']
    missing_pending_edit = dict(collision_pending, staged=None)
    assert not sequencer_campaign.live_launch_collision_pending(
        1, old_playing, target_identity, missing_pending_edit)

    class PublicExchange:
        def __init__(self):
            self.transaction = 0
            self.session_generation = 0x10203040
            self.writes = []
            self.values = {}

        def next_id(self):
            self.transaction += 1
            return self.transaction

        def request(self, command, target, transaction=None, sequence=0, body=b'', timeout=0.7):
            from slate_tools.device import public_sysex
            if command == 'parameter_write':
                parsed = public_sysex.unpack('parameter_write_request', body)
                assert parsed['session_generation'] == self.session_generation
                assert (parsed['guard_a'], parsed['guard_b']) == (0, 0)
                assert len(parsed['value']) == parsed['length']
                address = parsed['address']
                self.values[target, address] = {key: parsed[key] for key in ('codec', 'length', 'value')}
                self.writes.append((target, address, body))
                return 'ok', public_sysex.pack(
                    'parameter_write_reply', flags=0, codec=parsed['codec'], length=parsed['length'],
                    value=parsed['value'])
            raise AssertionError(command)

        def parameter_read(self, target, address):
            return self.values[target, address]

    public_exchange = PublicExchange()
    editor = sequencer_campaign.PublicParameterEditor(public_exchange, automation_map(), definition)
    editor.set('linear.mode', 'acid', 1)
    assert editor.read('linear.mode', 1) == 'acid'
    acid_route = next(row for row in automation_map()['nrpn'] if row['parameter'] == 'acid.pitch_note')
    editor.set('acid.pitch_note', 7, 1, index=15)
    assert editor.read('acid.pitch_note', 1, index=15) == 7
    assert public_exchange.writes[-1][:2] == ('b', acid_route['address'] + 15)

    from measure_linear import (FM_FIXTURE_MODES, FM_PRUNE_MODES, Traffic, build_fm_fixture, check_setup_health,
                                fixture_drive, fm_edit_routes, require_fm_media,
                                verify_fm_wt_banks)
    from slate_tools.device.midi_automation import AutomationTraffic

    health = dict(foreground_overruns=2, underrun_frames=0, producer_deadline_misses=0, audio_faults=0,
                  foreground_maximum_cycles=17000)
    report = {'check': {'failures': []}}
    check_setup_health(report, health, health)
    assert not report['check']['failures']
    check_setup_health(report, health, dict(health, foreground_overruns=3))
    assert report['setup_and_playback']['changes']['foreground_overruns'] == 1 and report['check']['failures']
    assert [fixture_drive(engine, None) for engine in ('sub', 'fm', 'kick')] == [0.0, 0.0, 0.8]
    assert fixture_drive('kick', 0.0) == 0.0 and fixture_drive('fm', 1.0) == 1.0
    routes = fm_edit_routes('trio_drive')
    assert len(routes) == 6 and routes[-1] == 'engine.fm.route_3_1'
    port = Mock()
    traffic = Traffic({'usb': port}, 'internal', ('usb', 0), 120, 16, send_bend=False, sustain=True)
    assert traffic(0)['usb'] == 1 and traffic(1)['usb'] == 0
    sweep = AutomationTraffic({'usb': port}, 'usb', False, automation_map(), engines=('sub', 'fm'),
                              fm_routes=routes)
    for index in range(2 * len(routes)):
        sweep.tick(index * sweep.interval_seconds)
    assert [edit['parameter'] for edit in sweep.edits] == [name for name in routes for _ in range(2)]
    assert all(edit['channel'] == 2 for edit in sweep.edits)
    assert sweep.edits[-2]['wire_value'] == 0 < sweep.edits[-1]['wire_value']

    default_fm = build_fm_fixture(Namespace())
    for source, depths in enumerate(((0, 12, -12, 12), (12, 0, -12, 12),
                                     (12, -12, 0, -12), (12, -12, 12, 0)), 1):
        for destination, depth in enumerate(depths, 1):
            if source != destination:
                assert default_fm[f'engine.fm.route_{source}_{destination}'] == depth
    assert default_fm['engine.fm.algorithm'] == 'full_loop'
    assert [default_fm[f'engine.fm.op{op}.waveform'] for op in range(1, 5)] == ['acid', 'wt', 'acid', 'wt']
    assert set(FM_FIXTURE_MODES) >= {'default', 'all_sine', 'all_wt', 'row_fade', *FM_PRUNE_MODES}
    sine_fm = build_fm_fixture(Namespace(fm_fixture='all_sine', fm_algorithm='dual_mutual'))
    assert sine_fm['engine.fm.algorithm'] == 'dual_mutual'
    assert [sine_fm[f'engine.fm.op{op}.waveform'] for op in range(1, 5)] == ['sine'] * 4
    row_fade_fm = build_fm_fixture(Namespace(fm_fixture='row_fade'))
    assert all(row_fade_fm[f'engine.fm.op{op}.waveform'] == 'wt' for op in range(1, 5))
    assert all(row_fade_fm[f'engine.fm.op{op}.phase_mode'] == 'free' for op in range(1, 5))
    assert all(row_fade_fm[f'engine.fm.op{op}.pitch_env.amount'] > 0 for op in range(1, 5))
    for mode, silent in FM_PRUNE_MODES.items():
        pruned = build_fm_fixture(Namespace(fm_fixture=mode))
        for op in range(1, 5):
            name = f'op{op}'
            expected = 0.0 if name in silent else 0.4
            assert pruned[f'engine.fm.{name}.level'] == expected
            if name in silent:
                assert all(pruned[f'engine.fm.{name}.env.{seg}.level'] == 0.0
                           for seg in ('attack', 'decay', 'sustain', 'release'))
    custom_fm = build_fm_fixture(Namespace(
        fm_waveforms=('sine', 'noise', 'pulse', 'wt'), fm_row_fade=True, fm_silent_ops=('op2', 'op3')))
    assert [custom_fm[f'engine.fm.op{op}.waveform'] for op in range(1, 5)] == ['sine', 'noise', 'pulse', 'wt']
    assert custom_fm['engine.fm.op2.level'] == 0.0 and custom_fm['engine.fm.op3.level'] == 0.0
    assert custom_fm['engine.fm.op1.level'] == 0.4 and custom_fm['engine.fm.op4.pitch_env.amount'] > 0

    bank = default_fm['engine.fm.op2.bank']
    assert bank == default_fm['engine.fm.op4.bank']
    assert list(default_fm).index('engine.fm.op2.bank') < list(default_fm).index('engine.fm.op2.waveform')
    assert not any(name.endswith('.bank') for name in sine_fm)
    capture = Mock()
    require_fm_media(capture, sine_fm)
    capture.read.assert_not_called()
    capture.read.return_value = dict(fat_state=15)
    try:
        require_fm_media(capture, default_fm)
    except RuntimeError as error:
        assert 'FAT status io' in str(error) and f'W{bank:03d}' in str(error)
    else:
        raise AssertionError('FM WT fixture accepted a failed mount')

    wt_client = public_sysex.Client(None, None)
    resolved_rows = [dict(bank_number=bank, kind=wavetable_bank.SINGLE, frame_count=32, effective_frame=0)
                     for _ in range(4)]
    wt_client.live_status = lambda: dict(header=dict(asset_pending=False), timbre=[dict(wavetable_selections=resolved_rows)])
    assert verify_fm_wt_banks(wt_client, 0, default_fm) == resolved_rows
    for invalid in (dict(kind=0, frame_count=0), dict(kind=wavetable_bank.MORPH), dict(bank_number=bank + 1)):
        rows = resolved_rows.copy()
        rows[1] = {**rows[1], **invalid}
        wt_client.live_status = lambda: dict(header=dict(asset_pending=False), timbre=[dict(wavetable_selections=rows)])
        try:
            with patch('time.monotonic', side_effect=(0.0, 0.1, 10.0)), patch('time.sleep'):
                verify_fm_wt_banks(wt_client, 0, default_fm)
        except TimeoutError:
            pass
        else:
            raise AssertionError(f'invalid FM WT bank was accepted: {invalid}')
    assert len(verify_fm_wt_banks(wt_client, 0, sine_fm)) == 4

    print('PASS direct/LINEAR workload and executable sequencer campaign preflight; R5 NOT RUN')
