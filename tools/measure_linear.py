# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Compare direct and LINEAR engine mixes on the verified R5 timing image."""
import argparse
from contextlib import ExitStack, contextmanager
from concurrent.futures import ThreadPoolExecutor
from datetime import datetime, timezone
from itertools import product
import json
import math
from pathlib import Path
import re
import sys
import time
import uuid

sys.path.insert(0, str(Path(__file__).resolve().parent))
from slate_tools.device.parameter_controls import set_value
from slate_tools.device.midi_transport import APPLICATION_PORT, add_din_port_argument, require_din_port
from slate_tools.common.files import JsonlEvidence, read_json
from slate_tools.common.paths import HARDWARE_SESSIONS, ROOT
from slate_tools.generation import fm_algorithms
from slate_tools.generation.parameter_validation import ENGINE_NAMES, SINGLE_INSTANCE_ENGINES, compatible_engines
from slate_tools.images import artifacts, wavetable_bank
from slate_tools.device import (commands, diagnostic_protocol as protocol, diagnostic_snapshot,
                                profile_report, profile_snapshot, public_sysex)
from slate_tools.device.midi_automation import (
    AutomationTraffic, CONTROL_CHANGE, PARAMETER_CC, automation_map, automation_map_identity, nrpn_messages,
    bank_cc_messages, nrpn_wire_value,
)
from slate_tools.device.parameter_controls import parameter_catalog, scalar_bits, scalar_value
from slate_tools.device.public_sysex import ACID_PATTERN, WIRE
from slate_tools.device.runtime_campaign import Capture, profile_acceptance
from slate_tools.device.sub_workload_campaign import (
    CLOCK_POLL_SECONDS, MAXIMUM_SECONDS, MAXIMUM_TEMPO_BPM, REPRESENTATIVE_TEMPO_BPM, WINDOW_SECONDS,
    FASTEST_WHOLE_NOTE_DIVISION, REPRESENTATIVE_WHOLE_NOTE_DIVISION, QUARTERS_PER_WHOLE_NOTE,
    SECONDS_PER_MINUTE, VELOCITY, apply_fixture, capture_window, check_identity,
)
from slate_tools.device.sequencer_campaign import (
    DISPOSABLE_BANK, DISPOSABLE_PATTERN_FILE, DISPOSABLE_PATTERN_NAME, DISPOSABLE_PROJECT, DISPOSABLE_PROJECT_FILE,
    DISPOSABLE_SLOT, LINEAR_ROOT,
    NOTE_BURST_EVENTS, OVERLOAD_NOTE_EVENTS, PHRASE_FIXTURE, SCENARIOS, PublicParameterEditor,
    campaign_preflight, counter_delta, event_metrics, generated_preset_bounds, overload_metrics,
    live_launch_collision_pending, live_launch_collision_result, maximize_project_enum_tokens,
    maximum_project_engine_pair, pattern_status,
    scenario_settings, live_timbres, stage_scenario,
)
from slate_tools.device.windows_midi import MidiPort
from slate_tools.generation.parameters import inputs
from slate_tools.generation.parameter_validation import midi_group_mask

NOTE_ON, NOTE_OFF, PITCH_BEND = 0x90, 0x80, 0xe0
CLOCK, START, STOP, SYSTEM_RESET = 0xf8, 0xfa, 0xfc, 0xff
CLOCKS_PER_QUARTER = 24
USB_AUDIO_PACKETS_PER_SECOND = 1000
ROOT_KEY = 60
PHRASE = (ROOT_KEY, 67, 'tie', 'rest', 72, 69, 64, 'tie')
PHRASE_VELOCITIES = (1, 32, None, None, 64, 100, 127, None)
VELOCITY_DEPTHS = ((1, 1), (-1, -1))
VELOCITY_CURVES = (1, -1)
GATE_PERCENT = 50
PERCENT_SCALE = 100
BEND_INTERVAL_SECONDS = 0.5
BEND_MSB = (64, 80, 64, 48)
MIDI_SETTLE_SECONDS = 0.035
RELEASE_SETTLE_SECONDS = 0.5
SEQUENCER_SECONDS = 3
# Two sounding timbres at the 120 source steps/s maximum sum above full scale for FM/SUB at the default level.
SEQUENCER_TIMBRE_LEVEL_DB = -6.0
STORAGE_TIMEOUT_SECONDS = 30
STORAGE_POLL_SECONDS = 0.05
NOTE_VELOCITY = 100
PROJECT_FILE_KIND = 2
MINIMUM_QUALIFIED_RATE_FRACTION = 0.9
MIDI_NOTE_SPAN = 12
STATUS_CAPTURE_MARGIN_SECONDS = 0.05
MAXIMUM_SOURCE_STEPS_PER_SECOND = MAXIMUM_TEMPO_BPM * FASTEST_WHOLE_NOTE_DIVISION / \
                                  (SECONDS_PER_MINUTE * QUARTERS_PER_WHOLE_NOTE)
RATES = {
    'representative': (REPRESENTATIVE_TEMPO_BPM, REPRESENTATIVE_WHOLE_NOTE_DIVISION, WINDOW_SECONDS),
    'maximum': (MAXIMUM_TEMPO_BPM, FASTEST_WHOLE_NOTE_DIVISION, WINDOW_SECONDS),
}
CASES = ('direct-din', 'direct-usb', 'dual-internal', 'dual-din', 'dual-usb',
         'mixed-internal', 'mixed-din', 'mixed-usb', 'mixed-b-internal', 'mixed-b-din', 'mixed-b-usb')
BURST_WRITE_COUNTS = (4, 16, 48)
BURST_CLOCK_READY_TIMEOUT_SECONDS = 1.0
ARTICULATION = 'engine.sub.articulation.transition'
ENGINE_SELECTOR = 'engine.selector.engine'
ACID_WAVEFORM = 'engine.acid.osc.waveform'
PERFORMANCE_ENGINES = ENGINE_NAMES
ENGINE_MIXES = tuple(f'{first}-{second}' for first in PERFORMANCE_ENGINES for second in PERFORMANCE_ENGINES
                     if compatible_engines(first, second) and 'kick' not in (first, second))
KICK_MIXES = tuple(dict.fromkeys(mix for engine in PERFORMANCE_ENGINES
                                for mix in (f'kick-{engine}', f'{engine}-kick')))
ACID_FIXTURE = (
    (ACID_WAVEFORM, 'saw'),
    ('engine.acid.slide.time', 0.066),
    ('accent.filter', 0.75),
    ('filter.synthesis.lowpass.cutoff', 0.7),
    ('filter.synthesis.lowpass.resonance', 1.0),
    ('filter.synthesis.lowpass.track', 0.25),
    ('env.filter.amount', 0.12),
    ('mod.route.01.source', 'L1'),
    ('mod.route.01.destination', 'LP_CUTOFF'),
    ('mod.route.01.depth', 0.2),
    ('output.timbre_level', -12.0),
)
WAVETABLE_BANKS = ('engine.wt.osc1.bank', 'engine.wt.osc2.bank')
WAVETABLE_BANK_PAIR = (0, 3)
BANK_SWITCH_INTERVAL_SECONDS = 0.25
MORPH_AMOUNT = 'morph.amount'
MORPH_PROGRAM_BANK = DISPOSABLE_BANK
MORPH_SWEEP_INTERVAL_SECONDS = 0.02
MORPH_DESTINATION = 'MORPH'
MORPH_ROUTED_AMOUNT = 0.5
# Route rows 1, 4 and 7 carry L1, M1 and VEL.
MORPH_ROUTE_DEPTHS = {1: 0.3, 4: -0.25, 7: 0.4}
MORPH_A_CUTOFF_OFFSET = -0.15
MIDI_DATA_MAX = 127
MORPH_STATE_ACTIVE = WIRE['codes']['morph_state']['active']
WAVETABLE_FIXTURE = (
    *((name, WAVETABLE_BANK_PAIR[0]) for name in WAVETABLE_BANKS),
    ('engine.wt.osc1.position', 0.37),
    ('engine.wt.osc2.position', 0.64),
    ('engine.wt.osc2.level', 0.72),
    ('engine.wt.osc1.level', 0.85),
    ('engine.wt.osc2.tuning', 7),
    ('engine.wt.osc1.fine_tuning', -9),
    ('engine.wt.osc2.fine_tuning', 12),
    ('filter.utility.width', 0.8),
    ('filter.utility.base', 0.2),
    ('filter.synthesis.lowpass.cutoff', 0.71),
    ('filter.synthesis.lowpass.resonance', 0.55),
    ('env.filter.amount', 0.16),
    ('mod.route.01.source', 'L1'),
    ('mod.route.01.destination', 'WT1_POS'),
    ('mod.lfo.1.rate', 2.2),
    ('mod.route.01.depth', 0.18),
    ('output.timbre_level', -12.0),
)
FM_CATALOG = fm_algorithms.load()
FM_ALGORITHMS = tuple(algorithm['name'] for algorithm in FM_CATALOG)
FM_EDGES = fm_algorithms.routes(FM_CATALOG)
FM_DEFAULT_ALGORITHM = 'full_loop'
FM_OPERATORS = ('op1', 'op2', 'op3', 'op4')
def _choice_names(name):
    entry = next(row for row in automation_map()['nrpn'] if row['parameter'] == name)
    return tuple(choice['name'] for choice in entry['projection']['choices'])


FM_WAVEFORMS = _choice_names('engine.fm.op1.waveform')
FM_FIXTURE_MODES = (
    'default', 'all_sine', 'all_wt', 'row_fade', 'pruned_head', 'pruned_middle', 'pruned_tail', 'one_survivor',
)
FM_PRUNE_MODES = {
    'pruned_head': ('op1',),
    'pruned_middle': ('op2',),
    'pruned_tail': ('op4',),
    'one_survivor': ('op1', 'op3', 'op4'),
}
FM_ROW_FADE_SEMITONES = 24.0
FM_ROW_FADE_SECONDS = 0.08
FM_NEGATIVE_ROUTES = {(1, 3), (2, 3), (3, 4), (3, 2), (4, 2)}
# Every operator audible, every route at full depth, feedback, the ACID shape and WT frame paths.
FM_FIXTURE = (
    ('engine.fm.algorithm', FM_DEFAULT_ALGORITHM),
    ('engine.fm.feedback', 12.0),
    ('engine.fm.feedback_operator', 'op4'),
    ('engine.fm.op1.waveform', 'acid'),
    ('engine.fm.op2.waveform', 'wt'),
    ('engine.fm.op3.waveform', 'acid'),
    ('engine.fm.op4.waveform', 'wt'),
    ('engine.fm.op1.ratio', 'ratio_2_1'),
    ('engine.fm.op2.ratio', 'ratio_3_1'),
    ('engine.fm.op3.ratio', 'ratio_1_2'),
    ('engine.fm.op4.ratio', 'ratio_1_1'),
    *((fm_algorithms.route_parameter(*edge), -12.0 if edge in FM_NEGATIVE_ROUTES else 12.0)
      for edge in FM_EDGES),
    *((f'engine.fm.op{op}.level', 0.4) for op in range(1, 5)),
    *((f'engine.fm.op{op}.phase_mode', 'retrigger') for op in range(1, 5)),
    *((f'engine.fm.op{op}.pitch_env.amount', 0.0) for op in range(1, 5)),
    *((f'engine.fm.op{op}.pitch_env.time', 0.1) for op in range(1, 5)),
    *((f'engine.fm.op{op}.pitch_env.shape', 'lin') for op in range(1, 5)),
    *((f'engine.fm.op{op}.env.{segment}.level', level) for op in range(1, 5)
      for segment, level in (('attack', 1.0), ('decay', 0.75), ('sustain', 0.2), ('release', 0.0))),
    *((f'engine.fm.op{op}.env.{segment}.shape', 'bounce') for op in range(1, 5)
      for segment in ('attack', 'decay', 'sustain', 'release')),
    ('filter.utility.width', 0.8),
    ('filter.utility.base', 0.2),
    ('filter.synthesis.lowpass.cutoff', 0.71),
    ('filter.synthesis.lowpass.resonance', 0.55),
    ('env.filter.amount', 0.16),
    ('mod.route.01.source', 'L1'),
    ('mod.route.01.destination', 'FM_R12'),
    ('mod.lfo.1.rate', 2.2),
    ('mod.route.01.depth', 0.18),
    ('output.timbre_level', -12.0),
)
FILTER_DRIVE = 'filter.synthesis.lowpass.drive'
FILTER_DRIVE_TYPE = 'filter.synthesis.lowpass.drive_type'
DRIVE_TYPES = _choice_names(FILTER_DRIVE_TYPE)
KICK_FIXTURE = (
    ('engine.kick.click.beater', 'METL'), ('engine.kick.click.balance', 0.5),
    ('engine.kick.click.fall', 3.0), ('engine.kick.click.decay', 0.2),
    ('engine.kick.click.hp', 120.0), ('engine.kick.click.level', 0.65),
    ('engine.kick.body.direct', 'ON'), ('engine.kick.body.harmonics', 0.8),
    ('engine.kick.punch.shape', 0.8), ('filter.utility.base', 0.1),
    ('filter.utility.width', 0.8), ('filter.synthesis.lowpass.type', 'DIODE18'),
    (FILTER_DRIVE, 0.8), ('output.timbre_level', -12.0),
)
ENGINE_FIXTURES = {'acid': ACID_FIXTURE, 'wavetable': WAVETABLE_FIXTURE, 'fm': FM_FIXTURE, 'kick': KICK_FIXTURE}

MODULATION_ROUTE_SOURCES = ('L1', 'L2', 'L3', 'M1', 'M2', 'SEQ', 'VEL', 'KEY')
assert set(MODULATION_ROUTE_SOURCES) <= set(_choice_names('mod.route.01.source'))
MODULATION_STEPS = (-.6, .1, .7, -.25, .4, -.1, .6, -.35, .5, -.5, .2, .75, -.4, .3, -.7, .25)
MODULATION_OSCILLATORS = {
    'sub': ('engine.sub.osc.pulse_width', 'engine.sub.osc.saw_level',
            'engine.sub.osc.noise_level', 'engine.sub.osc.pulse_level'),
    'wavetable': ('engine.wt.osc1.position', 'engine.wt.osc2.position',
                  'engine.wt.osc1.level', 'engine.wt.osc2.level'),
    'fm': ('engine.fm.route_1_2', 'engine.fm.route_3_4', 'engine.fm.op2.level', 'engine.fm.op4.level'),
}


USB_AUDIO_COVERAGE_FAILURE = 'USB Audio activity or packet coverage differed from the workload'


def check_setup_health(report, before, after):
    """Include control staging, publication and teardown between measured windows."""
    counters = ('foreground_overruns', 'underrun_frames', 'producer_deadline_misses', 'audio_faults')
    changes = {name: counter_delta(after[name], before[name]) for name in counters}
    report['setup_and_playback'] = dict(changes=changes, lifetime_foreground_peak=after['foreground_maximum_cycles'])
    for name, count in changes.items():
        if count:
            report['check']['failures'].append(f'{name} advanced by {count} during setup or playback')


def check_midi_out(report, before, after):
    report['midi_out'] = {f'{port}_{name}': after[f'midi_tx_{port}_{name}']
                          for port in ('din', 'usb') for name in ('generated_rejected', 'max_generated_late_us')}
    for port in ('din', 'usb'):
        name = f'midi_tx_{port}_generated_rejected'
        rejected = counter_delta(after[name], before[name])
        if rejected:
            report['check']['failures'].append(f'{port} generated MIDI rejected {rejected} messages')


def check_usb_audio(report, mode, before, after, seconds):
    streaming = mode == 'streaming'
    packets = counter_delta(after['usb_audio_packets'], before['usb_audio_packets'])
    # The two counter reads bracket the entire timed window.
    minimum = max(1, int(seconds * USB_AUDIO_PACKETS_PER_SECOND)) if streaming else 0
    report['usb_audio'] = dict(mode=mode, before=before, after=after, packets=packets,
                               minimum_packets=minimum)
    if (before['usb_audio_active'] != streaming or after['usb_audio_active'] != streaming or
            (packets < minimum if streaming else packets != 0)):
        report['check']['failures'].append(USB_AUDIO_COVERAGE_FAILURE)
    faults = ('usb_audio_missed_packets', 'usb_audio_silence_frames', 'usb_audio_dropped_frames', 'usb_audio_faults')
    if any(after[field] != before[field] for field in faults):
        report['check']['failures'].append('USB Audio discontinuity or endpoint fault during the workload')


def modulation_workload(controls, engine, timbre, *, fm_routes=()):
    cutoff, resonance, track = ('filter.synthesis.lowpass.' + field for field in ('cutoff', 'resonance', 'track'))
    oscillator = MODULATION_OSCILLATORS.get(engine, (cutoff, resonance, track, 'accent.filter'))
    # Acid has no Utility window; its two routes target the cutoff-related dynamics instead.
    window = (('filter.synthesis.lowpass.track', 'accent.filter') if engine == 'acid' else
              ('filter.utility.base', 'filter.utility.width'))
    transition = {'kick': 'engine.kick.sweep.depth', 'acid': 'engine.acid.slide.time',
                  'sub': 'engine.sub.articulation.portamento_time',
                  'wavetable': 'engine.wt.articulation.portamento_time',
                  'fm': 'engine.fm.articulation.portamento_time'}[engine]
    pitch, vca = (next(name for name, (_, parameter) in controls.catalog.items()
                       if parameter['modulation'].get('token') == token) for token in ('PITCH', 'VCA_GAIN'))
    amplitude = 'engine.fm.feedback' if engine == 'fm' else 'env.amp.attack.duration'
    routes = (
        cutoff, window[0], window[1], oscillator[0], fm_routes[-1] if fm_routes else oscillator[1], pitch,
        amplitude, transition,
    )
    if engine == 'kick':
        routes = (cutoff, window[0], window[1], 'engine.kick.punch.shape', 'engine.kick.body.harmonics',
                  'engine.kick.click.decay', 'engine.kick.click.tone', transition)
    settings = {
        'mod.lfo.1.shape': 'triangle',
        'mod.lfo.1.timebase': 'hz',
        'mod.lfo.1.run_mode': 'free',
        'mod.lfo.1.rate': 9.5,
        'mod.lfo.2.shape': 'sine',
        'mod.lfo.2.timebase': 'sync',
        'mod.lfo.2.division': 'fraction_1_32',
        'mod.lfo.2.run_mode': 'retrigger',
        'mod.lfo.3.shape': 'smooth_random',
        'mod.lfo.3.timebase': 'hz',
        'mod.lfo.3.run_mode': 'free',
        'mod.lfo.3.rate': 13.0,
        'env.mod1.attack.duration': 0.002,
        'env.mod1.decay.duration': 0.027,
        'env.mod1.sustain_ramp.target': 0.29,
        'env.mod1.release.duration': 0.07,
        'env.mod2.attack.duration': 0.006,
        'env.mod2.decay.duration': 0.034,
        'env.mod2.sustain_ramp.target': 0.52,
        'env.mod2.release.duration': 0.09,
        'mod.sequence.length': 5 + 2 * timbre,
        'mod.sequence.division': 'fraction_1_32',
        'mod.sequence.playback': 'loop',
        'mod.sequence.transition': 'hold' if timbre == 0 else 'glide',
    }
    for index, value in enumerate(MODULATION_STEPS, 1):
        settings[f'mod.sequence.step.{index:02}'] = value if timbre == 0 else -value
    if engine not in ('fm', 'kick'):
        settings['env.amp.attack.duration'] = 0.002
    for name, value in settings.items():
        controls.set(name, value, timbre)
    for index, parameter in enumerate(routes, 1):
        prefix = f'mod.route.{index:02}'
        source = MODULATION_ROUTE_SOURCES[index - 1]
        destination = controls.catalog[parameter][1]['modulation']['token']
        if parameter.endswith('.duration') or parameter == transition:
            depth = 0.0003
        else:
            depth = 0.025 if index % 2 == 0 else -0.035
        controls.set(f'{prefix}.depth', 0.0, timbre)
        for field, value in (('source', source), ('destination', destination), ('depth', depth)):
            name = f'{prefix}.{field}'
            controls.set(name, value, timbre)
            settings[name] = value
    return settings


def unmute_modulation_timbres(editor, port, channels):
    name = 'output.timbre_mute'
    route = editor.routes[name]
    code = next(row['code'] for row in route['projection']['values'] if row['name'] == 'false')
    for timbre, channel in enumerate(channels):
        if editor.read(name, timbre):
            for message in nrpn_messages(route, channel - 1, code):
                port.short(*message)
            time.sleep(MIDI_SETTLE_SECONDS)
            if editor.read(name, timbre):
                raise RuntimeError(f'{name} did not clear on timbre {timbre}')


def kick_pattern(timbre, reverse, phrase, velocities):
    """Exchange the sustained pattern and the roll together with their Kick Programs."""
    if timbre == int(reverse):
        return phrase, velocities
    return (ROOT_KEY,) * len(phrase), tuple(v or VELOCITY for v in velocities) if velocities else None


def engine_pair(mix):
    """Return the two engine names selected by one CLI mix."""
    return tuple(mix.split('-'))


def maximum_project_engine_mix(engine_mixes, preset_limits):
    """Return the CLI engine-mix name that reaches the generated Performance bound."""
    engine_pairs = tuple(engine_pair(mix) for mix in engine_mixes)
    return '-'.join(maximum_project_engine_pair(engine_pairs, preset_limits))


def fm_edit_routes(algorithm):
    row = FM_CATALOG[FM_ALGORITHMS.index(algorithm)]
    return tuple(fm_algorithms.route_parameter(*FM_EDGES[i]) for i in fm_algorithms.algorithm_routes(row, FM_EDGES))


def fixture_drive(engine, override):
    """Drive amount for one timbre. Always written, so a run never inherits the previous amount."""
    return dict(ENGINE_FIXTURES.get(engine, ())).get(FILTER_DRIVE, 0.0) if override is None else override


def build_fm_fixture(arguments):
    """Build deterministic FM fixture overrides from fixture, algorithm, waveform, row-fade and pruning flags."""
    values = dict(FM_FIXTURE)
    mode = getattr(arguments, 'fm_fixture', 'default')
    if mode == 'all_sine':
        for op_name in FM_OPERATORS:
            values[f'engine.fm.{op_name}.waveform'] = 'sine'
    elif mode in ('all_wt', 'row_fade'):
        for op_name in FM_OPERATORS:
            values[f'engine.fm.{op_name}.waveform'] = 'wt'
    values['engine.fm.algorithm'] = getattr(arguments, 'fm_algorithm', FM_DEFAULT_ALGORITHM)
    for op_name, waveform in zip(FM_OPERATORS, getattr(arguments, 'fm_waveforms', None) or ()):
        values[f'engine.fm.{op_name}.waveform'] = waveform
    if mode == 'row_fade' or getattr(arguments, 'fm_row_fade', False):
        for op_name in FM_OPERATORS:
            values[f'engine.fm.{op_name}.phase_mode'] = 'free'
            values[f'engine.fm.{op_name}.pitch_env.amount'] = FM_ROW_FADE_SEMITONES
            values[f'engine.fm.{op_name}.pitch_env.time'] = FM_ROW_FADE_SECONDS
            values[f'engine.fm.{op_name}.pitch_env.shape'] = 'lin'
    silent_ops = (*FM_PRUNE_MODES.get(mode, ()), *(getattr(arguments, 'fm_silent_ops', None) or ()))
    for op_name in dict.fromkeys(silent_ops):
        values[f'engine.fm.{op_name}.level'] = 0.0
        for segment in ('attack', 'decay', 'sustain', 'release'):
            values[f'engine.fm.{op_name}.env.{segment}.level'] = 0.0
    bank_names = {f'engine.fm.{op}.bank' for op in FM_OPERATORS if values[f'engine.fm.{op}.waveform'] == 'wt'}
    banks = {record['name']: record['defaults']['fm.neutral'] for record in inputs()[0]['parameters']
             if record['name'] in bank_names}
    return {**banks, **values}


def require_fm_media(capture, values):
    banks = sorted({values[f'engine.fm.{op}.bank'] for op in FM_OPERATORS
                    if values[f'engine.fm.{op}.waveform'] == 'wt'})
    if not banks:
        return
    status = capture.read(protocol.MSC_STATUS)
    codes = _fat_codes()
    if status['fat_state'] != codes['ready']:
        state = next((name for name, code in codes.items() if code == status['fat_state']), status['fat_state'])
        required = ', '.join(f'W{bank:03d}' for bank in banks)
        raise RuntimeError(f'FM fixture requires mounted SINGLE banks {required}, FAT status {state}')


def verify_fm_wt_banks(client, timbre, values):
    """Check each active operator against its requested SINGLE bank."""
    expected = {index: values[f'engine.fm.{op}.bank'] for index, op in enumerate(FM_OPERATORS)
                if values[f'engine.fm.{op}.waveform'] == 'wt'}

    def resolved(status):
        selections = status['timbre'][timbre]['wavetable_selections']
        return (not status['header']['asset_pending'] and
                all(selections[index]['bank_number'] == number and
                    selections[index]['kind'] == wavetable_bank.SINGLE and selections[index]['frame_count'] > 0
                    for index, number in expected.items()))

    if expected:
        status = client.wait_status(
            resolved, f'Timbre {timbre} FM WT bank selection did not resolve', public_sysex.TRANSACTION_SECONDS)
    else:
        status = client.live_status()
    return status['timbre'][timbre]['wavetable_selections'][:len(FM_OPERATORS)]


class PerformanceControls:
    def __init__(self, capture):
        self.capture = capture
        self.catalog = parameter_catalog(include_system=True, engines=PERFORMANCE_ENGINES)
        self.editor = None

    def ensure_client(self):
        if self.editor is None:
            client = public_sysex.Client(self.capture.incoming, self.capture.outgoing)
            client.verify_identity()
            self.editor = PublicParameterEditor(client, automation_map(), inputs()[0])
        return self.editor.client

    def set(self, name, value, timbre=0):
        record = self.catalog[name][1]
        # Only the application editor can resolve a bank outside the resident set.
        if (name == ENGINE_SELECTOR or 'bank_kinds' in record or record.get('bank_kind') == 'single'
                or (name.startswith('engine.fm.') and name.endswith('.waveform'))):
            self.ensure_client()
            self.editor.set(name, value, timbre, accept_confirm=name == ENGINE_SELECTOR)
            self.expect(name, value, timbre)
            return
        set_value(self.capture, self.catalog, name, value, timbre=timbre)

    def command(self, name, value, timbre=0):
        parameter, record = self.catalog[name]
        reply = self.capture.read(protocol.PARAMETER_WRITE, timbre=timbre, parameter=parameter,
                                  value_bits=scalar_bits(record, value))
        if reply['result']:
            raise RuntimeError(f'{name} rejected {value} for timbre {timbre}')

    def read(self, name, timbre=0, *, on_wait=None):
        parameter, _ = self.catalog[name]
        reply = self.capture.read(
            protocol.PARAMETER_READ, timbre=timbre, parameter=parameter, on_wait=on_wait)
        if reply['result']:
            raise RuntimeError(f'{name} read failed for timbre {timbre}')
        return reply['value_bits']

    def value(self, name, timbre=0):
        return scalar_value(self.catalog[name][1], self.read(name, timbre))

    def expect(self, name, value, timbre=0):
        if self.read(name, timbre) != scalar_bits(self.catalog[name][1], value):
            raise RuntimeError(f'{name} differs from {value} for timbre {timbre}')

    def select_mix(self, engines):
        self.command('transport.command', 'stop')
        changes = [(timbre, engine) for timbre, engine in enumerate(engines)
                   if self.value(ENGINE_SELECTOR, timbre) != engine]
        # Release single-instance engines that move before any timbre claims them.
        for timbre, _ in changes:
            if self.value(ENGINE_SELECTOR, timbre) in SINGLE_INSTANCE_ENGINES:
                self.set(ENGINE_SELECTOR, 'sub', timbre)
        for timbre, engine in sorted(changes, key=lambda pair: pair[1] in SINGLE_INSTANCE_ENGINES):
            if self.value(ENGINE_SELECTOR, timbre) != engine:
                self.set(ENGINE_SELECTOR, engine, timbre)

    def record(self, port, timbre, phrase, root=ROOT_KEY, *, velocities=None):
        self.set('linear.mode', 'linear', timbre)
        self.set('linear.record_root', root, timbre)
        self.command('linear.capture_action', 'arm', timbre)
        try:
            for index, step in enumerate(phrase):
                if isinstance(step, str):
                    self.command('linear.capture_action', step, timbre)
                else:
                    port.short(NOTE_ON | timbre, step, velocities[index] if velocities else VELOCITY)
                    time.sleep(MIDI_SETTLE_SECONDS)
                    port.short(NOTE_OFF | timbre, step)
            self.command('linear.capture_action', 'finish', timbre)
        except (OSError, RuntimeError, TimeoutError):
            self.command('linear.capture_action', 'cancel', timbre)
            raise
        self.expect('linear.length', len(phrase), timbre)
        self.expect('linear.playback_root', root, timbre)


def direct_events(step_seconds, velocities=None, *, connected=False):
    """Use the same NOTE, REST, TIE and wrap as the recorded fixture."""
    events = []
    for index, note in enumerate(PHRASE):
        if isinstance(note, str):
            continue
        after = index + 1
        while PHRASE[after % len(PHRASE)] == 'tie':
            after += 1
        events.append((index * step_seconds, NOTE_ON, note, velocities[index] if velocities else VELOCITY))
        overlap = connected and after == index + 1 and isinstance(PHRASE[after % len(PHRASE)], int)
        release = (after - 1 + overlap + GATE_PERCENT / PERCENT_SCALE) * step_seconds
        events.append((release, NOTE_OFF, note, 0))
    return sorted(events)


class BankSwitches:
    def __init__(self, mapping, route, channel, selectors, opposed):
        self.route = route
        self.selectors = selectors
        self.messages = {}
        for index, bank in enumerate(WAVETABLE_BANK_PAIR):
            messages = []
            for parameter in selectors:
                target = WAVETABLE_BANK_PAIR[1 - index] if opposed and parameter == WAVETABLE_BANKS[1] else bank
                messages.extend(bank_cc_messages(mapping, parameter, channel, target))
            self.messages[bank] = messages
        self.requests = []

    def next(self, elapsed):
        if elapsed < (len(self.requests) + 1) * BANK_SWITCH_INTERVAL_SECONDS:
            return ()
        bank = WAVETABLE_BANK_PAIR[(len(self.requests) + 1) % len(WAVETABLE_BANK_PAIR)]
        messages = self.messages[bank]
        self.requests.append(dict(elapsed_seconds=elapsed, bank=bank, messages=messages))
        return messages


class MorphSweep:
    """Triangle sweep of the morph amount CC on each sequenced timbre channel."""

    def __init__(self, mapping, channels):
        self.controller = morph_controller(mapping)
        self.channels = channels
        self.sent = 0

    def next(self, elapsed):
        if elapsed < self.sent * MORPH_SWEEP_INTERVAL_SECONDS:
            return ()
        phase = self.sent % (2 * MIDI_DATA_MAX)
        value = phase if phase <= MIDI_DATA_MAX else 2 * MIDI_DATA_MAX - phase
        self.sent += 1
        return tuple((CONTROL_CHANGE | (channel - 1), self.controller, value) for channel in self.channels)


def stage_morph_b(client, timbres):
    """Save each timbre's working sound to a scratch Program and load it as that timbre's morph B."""
    staged = {}
    for timbre in timbres:
        target, slot = 'ab'[timbre], DISPOSABLE_SLOT - timbre
        for action, name in (('save', f'MORPH {target.upper()}'), ('morph_load_b', None)):
            status, reply = client.confirm_all(
                target, *client.library_program(target, action, slot, bank=MORPH_PROGRAM_BANK, name=name))
            if status not in ('ok', 'staged'):
                raise RuntimeError(f'morph {action} {MORPH_PROGRAM_BANK:03}/{slot:03} returned {status}: {reply}')
        staged[target] = dict(bank=MORPH_PROGRAM_BANK, slot=slot)
    return staged


def morph_controller(mapping):
    return next(route['controller'] for route in mapping['cc'] if route['parameter'] == MORPH_AMOUNT)


def offset_morph_a(controls, timbres):
    """Move A's cutoff so it differs from the staged B."""
    cutoff = 'filter.synthesis.lowpass.cutoff'
    for timbre in timbres:
        controls.set(cutoff, max(0.0, controls.value(cutoff, timbre) + MORPH_A_CUTOFF_OFFSET), timbre)


def route_morph_rows(controls, timbres):
    """Route the L1, M1 and VEL rows to MORPH; staging B afterwards keeps A and B routes identical."""
    for timbre in timbres:
        for index, depth in MORPH_ROUTE_DEPTHS.items():
            prefix = f'mod.route.{index:02}'
            controls.set(f'{prefix}.depth', 0.0, timbre)
            controls.set(f'{prefix}.destination', MORPH_DESTINATION, timbre)
            controls.set(f'{prefix}.depth', depth, timbre)
    return list(MORPH_ROUTE_DEPTHS)


def set_morph_amount(port, mapping, channels, amount):
    controller = morph_controller(mapping)
    for channel in channels:
        port.short(CONTROL_CHANGE | (channel - 1), controller, round(amount * MIDI_DATA_MAX))
    time.sleep(MIDI_SETTLE_SECONDS)


def check_morph(report, client, staged, sweep):
    timbres = client.live_status()['timbre']
    states = {target: timbres['ab'.index(target)]['morph_state'] for target in staged}
    sent = sweep.sent * len(sweep.channels) if sweep is not None else 0
    report['morph'] = dict(staged=staged, states=states, sweep_messages=sent)
    if any(state != MORPH_STATE_ACTIVE for state in states.values()):
        report['check']['failures'].append('morph B is not active on every staged timbre')
    if sweep is not None and not sweep.sent:
        report['check']['failures'].append('morph sweep sent no amount edits')
    for target, entry in staged.items():
        client.library_program(target, 'morph_clear_b', entry['slot'], bank=entry['bank'], guard=(0, 0))


class Traffic:
    def __init__(self, ports, clock, direct, tempo, division, velocities=None, *,
                 connected=False, shared_channel=False, send_bend=True, automation=None, banks=None, sustain=False,
                 morph=None):
        self.ports, self.clock, self.direct = ports, clock, direct
        self.automation = automation
        self.banks = banks
        self.morph = morph
        self.pulse_seconds = SECONDS_PER_MINUTE / (tempo * CLOCKS_PER_QUARTER)
        self.step_seconds = SECONDS_PER_MINUTE * QUARTERS_PER_WHOLE_NOTE / (tempo * division)
        self.sustain = sustain
        self.events = ([(0, NOTE_ON, ROOT_KEY, VELOCITY)] if sustain else
                       direct_events(self.step_seconds, velocities, connected=connected))
        self.shared_channel = shared_channel
        self.pulses = self.event = 0
        self.bend = 0 if send_bend else None
        self.direct_ready_seconds = 0
        self.last_pulse = None
        self.interval_min = math.inf
        self.interval_max = self.interval_total = 0

    def __call__(self, elapsed):
        counts = {'usb': 0, 'din': 0}

        def send(route, status, *data):
            self.ports[route].short(status, *data)
            counts[route] += 1

        if (self.clock != 'internal' and elapsed >= self.pulses * self.pulse_seconds and
                (self.last_pulse is None or
                 time.monotonic() - self.last_pulse >= self.pulse_seconds - CLOCK_POLL_SECONDS)):
            if not self.pulses:
                send(self.clock, START)
            before = time.monotonic()
            if self.last_pulse is not None:
                interval = before - self.last_pulse
                self.interval_min = min(self.interval_min, interval)
                self.interval_max = max(self.interval_max, interval)
                self.interval_total += interval
            self.last_pulse = before
            send(self.clock, CLOCK)
            self.pulses += 1
        if self.direct is not None and not (self.sustain and self.event) and elapsed >= self.direct_ready_seconds:
            route, channel = self.direct
            loop, cursor = divmod(self.event, len(self.events))
            due, status, note, velocity = self.events[cursor]
            if elapsed >= loop * len(PHRASE) * self.step_seconds + due:
                send(route, status | channel, note, velocity)
                self.event += 1
                # A late host wake must not turn regular steps into a burst in one render block.
                self.direct_ready_seconds = elapsed + self.step_seconds * GATE_PERCENT / PERCENT_SCALE
        if self.bend is not None and elapsed >= self.bend * BEND_INTERVAL_SECONDS:
            bend = BEND_MSB[self.bend % len(BEND_MSB)]
            if self.shared_channel:
                route, channel = self.direct
                send(route, PITCH_BEND | channel, 0, bend)
            else:
                route, channel = self.direct or ('usb', 1)
                send('usb', PITCH_BEND | (1 - channel), 0, bend)
                send(route, PITCH_BEND | channel, 0, bend)
            self.bend += 1
        if self.automation is not None:
            for source, count in self.automation.tick(elapsed).items():
                counts[source] += count
        if self.banks is not None:
            for message in self.banks.next(elapsed):
                send(self.banks.route, *message)
        if self.morph is not None:
            for message in self.morph.next(elapsed):
                send('usb', *message)
        return counts

    def fence_parameter_selection(self):
        if self.automation is not None:
            self.automation.last_address.clear()

    def clock_observation(self):
        if self.pulses < 2:
            return None
        return dict(pulses=self.pulses, nominal_seconds=self.pulse_seconds,
                    host_interval_min_seconds=self.interval_min, host_interval_max_seconds=self.interval_max,
                    host_interval_mean_seconds=self.interval_total / (self.pulses - 1))


def prime_burst_clock(ports, controls):
    clock = Traffic(ports, 'usb', None, REPRESENTATIVE_TEMPO_BPM,
                    REPRESENTATIVE_WHOLE_NOTE_DIVISION, send_bend=False)
    playing = scalar_bits(controls.catalog['transport.status'][1], 'playing')
    started = time.monotonic()

    def pump_clock():
        elapsed = time.monotonic() - started
        if elapsed < BURST_CLOCK_READY_TIMEOUT_SECONDS:
            clock(elapsed)

    while time.monotonic() - started < BURST_CLOCK_READY_TIMEOUT_SECONDS:
        pump_clock()
        if controls.read('transport.status', on_wait=pump_clock) == playing:
            return clock.clock_observation()
    raise RuntimeError('USB clock did not reach playing before the burst')


def automation_bursts(capture, ports, controls, mapping, parameter, values, report, save, engines):
    """Exercise bounded concurrent bursts with release, clock and STOP traffic."""
    route = next(row for row in mapping['nrpn'] if row['parameter'] == parameter)
    wire = tuple(nrpn_wire_value(route, value) for value in values)
    prefix = 'midi_performance_edit_' if route['target_scope'] == 'performance' else 'midi_edit_'
    targets = [timbre for timbre, engine in enumerate(engines)
               if not route['active_engines'] or engine in route['active_engines']]
    for timbre in (0, 1):
        controls.set('linear.mode', 'off', timbre)
        controls.set('midi.receive_channel', 1, timbre)
    controls.set('transport.clock_source', 'usb')

    def send(source, messages):
        for message in messages:
            ports[source].short(*message)

    with ThreadPoolExecutor(max_workers=len(ports)) as workers:
        for count in BURST_WRITE_COUNTS:
            clock_priming = prime_burst_clock(ports, controls)
            before = capture.read(protocol.MIDI_EDIT_STATUS)
            health_before = capture.read()
            phrase = {}
            for source, note in (('din', PHRASE[0]), ('usb', PHRASE[1])):
                messages = [(NOTE_ON, note, VELOCITY), *nrpn_messages(route, 0, wire[0])]
                for index in range(count - 1):
                    messages.extend(nrpn_messages(route, 0, wire[(index + 1) % len(wire)], reusing=True))
                messages.append((NOTE_OFF, note, 0))
                if source == 'usb':
                    messages.extend(((CLOCK,), (STOP,)))
                phrase[source] = messages
            runs = [workers.submit(send, source, messages) for source, messages in phrase.items()]
            for future in runs:
                future.result()
            time.sleep(RELEASE_SETTLE_SECONDS)
            after = capture.read(protocol.MIDI_EDIT_STATUS)
            health_after = capture.read()
            controls.expect('transport.status', 'stopped')
            for timbre in ('a', 'b'):
                if diagnostic_snapshot.timbre_held_count(health_after, timbre) != 0:
                    raise RuntimeError(f'{timbre} still holds notes after automation burst')
            # A source reset must retire its selector. A fresh absolute selection must work.
            for source in ports:
                ports[source].short(SYSTEM_RESET)
                time.sleep(MIDI_SETTLE_SECONDS)
                cleared = capture.read(protocol.MIDI_EDIT_STATUS)
                ports[source].short(CONTROL_CHANGE, PARAMETER_CC['data_entry_msb'], wire[-1])
                time.sleep(MIDI_SETTLE_SECONDS)
                field = prefix + source + '_completed'
                if capture.read(protocol.MIDI_EDIT_STATUS)[field] != cleared[field]:
                    raise RuntimeError(source + ' retained an NRPN selection after reset')
                send(source, nrpn_messages(route, 0, wire[-1]))
                time.sleep(MIDI_SETTLE_SECONDS)
                for timbre in targets:
                    controls.expect(parameter, values[-1], timbre)
                if capture.read(protocol.MIDI_EDIT_STATUS)[field] != cleared[field] + len(targets):
                    raise RuntimeError(source + ' did not admit the applicable targets after a fresh selection')
            parsed = {source: health_after[source + '_accepted'] - health_before[source + '_accepted']
                      for source in ports}
            dropped = after[prefix + 'overflow'] - before[prefix + 'overflow']
            completed = sum(after[prefix + source + '_completed'] - before[prefix + source + '_completed']
                            for source in ports)
            passed = (parsed == {source: len(messages) for source, messages in phrase.items()} and
                      completed + len(targets) * dropped == len(targets) * len(ports) * count and
                      all(health_before[field] == health_after[field] for field in diagnostic_snapshot.NOMINAL_ERRORS))
            report.append(dict(parameter=parameter, requests_per_port=count, messages=phrase, parsed=parsed, completed=completed,
                               before=before, after=after, health_before=health_before, health_after=health_after,
                               rejected_edits=dropped, fresh_selection_passed=True,
                               clock_priming=clock_priming, passed=passed))
            save()


@contextmanager
def preserve_evidence(result, save, finish):
    try:
        yield
    except BaseException as error:
        result['error'] = f'{type(error).__name__}: {error}'
        result['passed'] = False
        try:
            save()
            finish()
        except BaseException:
            pass
        raise
    else:
        save()


class SequencerTraffic:
    """Send one bounded MIDI clock stream and optional NOTE triggers in a profile window."""
    def __init__(self, ports, clock_route, note_timbre, *, burst=0):
        self.ports = ports
        self.clock_route = clock_route
        self.note_timbre = note_timbre
        self.burst = burst
        self.burst_sent = False
        self.burst_clock_floor = None
        self.note_number = 0
        self.next_note_seconds = 0.0
        self.note_interval_seconds = 1 / MAXIMUM_SOURCE_STEPS_PER_SECOND
        self.clock_offset_seconds = 0.0
        self.clock = (Traffic(ports, clock_route, None, MAXIMUM_TEMPO_BPM,
                              FASTEST_WHOLE_NOTE_DIVISION, send_bend=False)
                      if clock_route in ('din', 'usb') else None)

    def __call__(self, elapsed):
        if self.burst and self.clock is not None and self.burst_clock_floor is None:
            self.burst_clock_floor = self.clock.pulses + 2
        counts = ({'usb': 0, 'din': 0} if self.clock is None else
                  self.clock(elapsed + self.clock_offset_seconds))
        if self.note_timbre is None:
            return counts
        if self.burst:
            if (self.burst_sent or
                    self.burst_clock_floor is not None and self.clock.pulses < self.burst_clock_floor):
                return counts
            note_count = self.burst
            self.burst_sent = True
        else:
            if elapsed < self.next_note_seconds:
                return counts
            self.next_note_seconds = elapsed + self.note_interval_seconds
            note_count = 1
        port = self.ports['usb']
        channel = self.note_timbre
        for _ in range(note_count):
            note = LINEAR_ROOT + 1 + self.note_number % MIDI_NOTE_SPAN
            self.note_number += 1
            port.short(NOTE_ON | channel, note, NOTE_VELOCITY)
            port.short(NOTE_OFF | channel, note)
            counts['usb'] += 2
        return counts

    def prime(self, controls):
        if self.clock is None:
            return
        playing = scalar_bits(controls.catalog['transport.status'][1], 'playing')
        started = time.monotonic()
        initial_pulses = self.clock.pulses

        def pump():
            self.clock(time.monotonic() - started + self.clock_offset_seconds)

        while time.monotonic() - started < BURST_CLOCK_READY_TIMEOUT_SECONDS:
            pump()
            if (self.clock.pulses > initial_pulses and
                    controls.read('transport.status', on_wait=pump) == playing):
                self.clock_offset_seconds += time.monotonic() - started
                return
        raise RuntimeError(f'{self.clock_route} clock did not reach playing before the Sequencer window')


def _fat_codes():
    source = (ROOT / 'firmware/application/storage_status.h').read_text(encoding='utf-8')
    match = re.search(r'enum class FatStatus\s*:\s*uint8_t\s*\{([^}]+)\}', source)
    if match is None:
        raise ValueError('current FAT status codes are unavailable')
    names = [part.strip().split('=')[0].strip() for part in match.group(1).split(',')]
    if not names or len(set(names)) != len(names):
        raise ValueError('current FAT status codes are malformed')
    return {name: value for value, name in enumerate(names)}


def _fat_job(capture, operation, kind, slot, expected, *, project=None):
    selection = dict(kind=kind, slot=slot)
    if project is not None:
        selection['project'] = project
    reply = capture.read(operation, **selection)
    codes = _fat_codes()
    pending = codes['pending']
    if reply['fat_admission'] not in (pending, codes[expected]):
        raise RuntimeError(f'FAT operation was not admitted: {reply}')
    if reply['fat_result'] == codes[expected]:
        return reply
    handle = reply['fat_epoch'], reply['fat_request']
    deadline = time.monotonic() + STORAGE_TIMEOUT_SECONDS
    while not handle[1] and time.monotonic() < deadline:
        reply = capture.read(protocol.MSC_STATUS)
        if reply['fat_result'] != pending:
            if reply['fat_result'] == codes[expected]:
                return reply
            raise RuntimeError(f'FAT operation returned {reply}')
        handle = reply['fat_epoch'], reply['fat_request']
        if not handle[1]:
            time.sleep(STORAGE_POLL_SECONDS)
    if handle[0] != reply['epoch'] or not handle[1]:
        raise RuntimeError('FAT operation did not receive a current request handle')
    while time.monotonic() < deadline:
        reply = capture.read(protocol.MSC_STATUS)
        if (reply['epoch'], reply['fat_epoch'], reply['fat_request']) != (handle[0], handle[0], handle[1]):
            raise RuntimeError('FAT request or attachment changed during the campaign')
        if reply['fat_result'] == pending:
            time.sleep(STORAGE_POLL_SECONDS)
            continue
        if reply['fat_result'] != codes[expected]:
            raise RuntimeError(f'FAT operation returned {reply}')
        return reply
    raise TimeoutError(f'FAT {expected} operation exceeded its bounded deadline')


def _pattern_action(client, action, timbre, identity, *, catalog_bank=0, catalog_slot=None, name=None,
                    confirm_existing=False):
    header = client.live_status()['header']
    status, body = client.library_pattern(
        action, ACID_PATTERN, timbre, identity['slot'], identity['incarnation'], identity['revision'],
        catalog_bank=catalog_bank, catalog_slot=catalog_slot, name=name,
        expected_project=header['active_project'], expected_media_epoch=header['media_epoch'],
        timeout=STORAGE_TIMEOUT_SECONDS)
    if status == 'confirm' and confirm_existing:
        status, body = client.confirm_decision(
            'pattern', body['confirm_token'], True, timeout=STORAGE_TIMEOUT_SECONDS)
    if status not in ('ok', 'staged'):
        raise RuntimeError(f'Pattern {action} returned {status}')
    return status, body, pattern_status(client, timbre, identity['slot'])


def _disposable_project_present(capture):
    reply = _fat_job(capture, protocol.FAT_BROWSE, PROJECT_FILE_KIND, DISPOSABLE_PROJECT, 'page')
    return bool(reply['fat_occupied'] & 1)


def _select_public_mix(controls, editor, engines):
    controls.select_mix(engines)
    selected = []
    for timbre, engine in enumerate(engines):
        observed = editor.read(ENGINE_SELECTOR, timbre)
        if observed != engine:
            raise RuntimeError(f'public engine selection differs on timbre {timbre}')
        controls.expect(ENGINE_SELECTOR, engine, timbre)
        selected.append(observed)
    return tuple(selected)


def _stage_channels(controls):
    for timbre in range(2):
        controls.set('midi.receive_channel', timbre + 1, timbre)
        controls.expect('midi.receive_channel', timbre + 1, timbre)


def _record_fixture(controls, ports, settings, *, maximum_capacity=None):
    phrase = PHRASE_FIXTURE if maximum_capacity is None else tuple(
        PHRASE_FIXTURE[index % len(PHRASE_FIXTURE)] for index in range(maximum_capacity))
    velocities = None if maximum_capacity is None else tuple(
        PHRASE_VELOCITIES[index % len(PHRASE_VELOCITIES)] for index in range(maximum_capacity))
    recorded = []
    for timbre, item in enumerate(settings):
        if item['linear.mode'] != 'linear':
            continue
        controls.record(ports['usb'], timbre, phrase, root=LINEAR_ROOT, velocities=velocities)
        recorded.append(timbre)
    return recorded, phrase, velocities


def _linear_readbacks(editor, timbres, phrase, velocities):
    result = []
    for timbre in timbres:
        for index, step in enumerate(phrase):
            kind = 'note' if isinstance(step, int) else step
            observed_kind = editor.read('linear.step_kind', timbre, index)
            if observed_kind != kind:
                raise RuntimeError(f'LINEAR step kind differs on {"ab"[timbre]}:{index}')
            row = dict(timbre='ab'[timbre], index=index, kind=observed_kind)
            if isinstance(step, int):
                expected_offset = step - LINEAR_ROOT
                offset = editor.read('linear.step_offset', timbre, index)
                expected_velocity = velocities[index] if velocities is not None else VELOCITY
                velocity = editor.read('linear.step_velocity', timbre, index)
                if offset != expected_offset or velocity != expected_velocity:
                    raise RuntimeError(f'LINEAR note fields differ on {"ab"[timbre]}:{index}')
                row.update(offset=offset, velocity=velocity)
            result.append(row)
    return result


def _seed_note_roots(ports, settings):
    roots = []
    for timbre, item in enumerate(settings):
        if item['linear.mode'] != 'off' and item['sequencer.trigger'] == 'note':
            ports['usb'].short(NOTE_ON | timbre, LINEAR_ROOT, NOTE_VELOCITY)
            roots.append(timbre)
    time.sleep(MIDI_SETTLE_SECONDS)
    return roots


def _release_notes(ports, timbres, note_count):
    for timbre in timbres:
        channel = timbre
        for note in range(LINEAR_ROOT, LINEAR_ROOT + MIDI_NOTE_SPAN + 1):
            ports['usb'].short(NOTE_OFF | channel, note)
        for index in range(note_count):
            note = LINEAR_ROOT + 1 + index % MIDI_NOTE_SPAN
            ports['usb'].short(NOTE_OFF | channel, note)


def _maximum_storage_round_trip(capture, client, editor, ports, result, engines):
    bounds = generated_preset_bounds()
    acid_slots = editor.routes['acid.length']['span']
    maximum_length = editor.parameters['acid.length']['native']['max']
    acid_lengths = []
    for timbre in range(2):
        for slot in range(acid_slots):
            current = editor.read('acid.length', timbre, index=slot)
            if current != maximum_length:
                editor.set('acid.length', maximum_length, timbre, index=slot)
            acid_lengths.append(editor.read('acid.length', timbre, index=slot))
    if any(length != maximum_length for length in acid_lengths):
        raise RuntimeError('ACID working slots did not reach the generated length bound')
    # Every admitted Pattern kind exports one portable record, imports it back and exports identical bytes.
    kind_mask = client.verify_identity()
    result['pattern_round_trip'] = {}
    for key, record_kind in public_sysex.PATTERN_KINDS.items():
        if not kind_mask >> record_kind & 1:
            continue
        before = client.pattern_status(key, 0, 1)['working'][1]
        exported = client.export_pattern(key, 0, 1, before['incarnation'], before['revision'])
        limit = bounds[f'{key}_portable_max_bytes']
        if not bounds['portable_header_bytes'] < len(exported) <= limit or exported[:4] != b'SLPO':
            raise RuntimeError(f'{key} export was {len(exported)} bytes; generated bound is {limit}')
        client.import_pattern(key, 0, 1, before['incarnation'], before['revision'], exported)
        after = client.pattern_status(key, 0, 1)['working'][1]
        if client.export_pattern(key, 0, 1, after['incarnation'], after['revision']) != exported:
            raise RuntimeError(f'{key} import did not restore the exported content')
        result['pattern_round_trip'][key] = dict(bytes=len(exported), generated_transfer_bytes=limit,
                                                 exported_identity=before)

    enum_tokens = maximize_project_enum_tokens(editor, engines)
    result['maximum_project_enum_tokens'] = enum_tokens
    saved = _fat_job(capture, protocol.PRESET_CAPTURE_A, PROJECT_FILE_KIND, DISPOSABLE_PROJECT, 'saved')

    enum_mutations = []
    for token in enum_tokens:
        choices = editor.parameters[token['parameter']]['choices']
        alternatives = [choice['name'] for choice in choices if choice['name'] != token['value']]
        if not alternatives:
            raise RuntimeError(f"{token['parameter']} has no alternate value for recall verification")
        changed = min(alternatives, key=lambda value: (len(value), value))
        timbre = ord(token['timbre']) - ord('a')
        editor.set(token['parameter'], changed, timbre)
        if editor.read(token['parameter'], timbre) != changed:
            raise RuntimeError(f"{token['parameter']} mutation readback differs on timbre {timbre}")
        enum_mutations.append(dict(timbre=token['timbre'], parameter=token['parameter'], value=changed))
    recalled = _fat_job(capture, protocol.PRESET_RECALL, PROJECT_FILE_KIND, DISPOSABLE_PROJECT, 'loaded')
    local_size = generated_preset_bounds()['project_local_max_bytes']
    if (not saved['fat_bytes'] or saved['fat_bytes'] > local_size or
            recalled['fat_bytes'] != saved['fat_bytes'] or
            saved['fat_digest'] != recalled['fat_digest']):
        raise RuntimeError('maximum Project media round trip differs from the generated record bound')
    _fat_job(capture, protocol.PRESET_LOAD_A, PROJECT_FILE_KIND, DISPOSABLE_PROJECT, 'loaded')
    restored = [editor.read('linear.division', timbre) for timbre in range(2)]
    lengths = [row['working_length'] for row in live_timbres(client)]
    phrase_capacity = editor.routes['linear.step_kind']['span']
    expected_divisions = [next(token['value'] for token in enum_tokens
                               if token['timbre'] == 'ab'[timbre] and token['parameter'] == 'linear.division')
                          for timbre in range(2)]
    if restored != expected_divisions or lengths != [phrase_capacity, phrase_capacity]:
        raise RuntimeError('maximum Project recall did not restore both maximum LINEAR fixtures')
    for token in enum_tokens:
        timbre = ord(token['timbre']) - ord('a')
        if editor.read(token['parameter'], timbre) != token['value']:
            raise RuntimeError(f"Project recall did not restore {token['parameter']} on timbre {timbre}")
    result['project_enum_mutations'] = enum_mutations
    result['project_round_trip'] = dict(local_bytes=saved['fat_bytes'], generated_local_maximum=local_size,
                                           local_digest=saved['fat_digest'],
                                           project=DISPOSABLE_PROJECT, divisions=restored,
                                           working_lengths=lengths, acid_slot_lengths=acid_lengths,
                                           enum_fields_restored=len(enum_tokens))


def _run_sequencer_windows(arguments, capture, client, editor, controls, ports, identity, memory, result, save):
    selected_cases = tuple(arguments.sequencer_cases) or tuple(SCENARIOS)
    engine_mixes = tuple(getattr(arguments, 'sequencer_engine_mixes', None) or (arguments.engines,))
    clock_routes = tuple(getattr(arguments, 'sequencer_clocks', None) or ('internal', 'din', 'usb'))
    rows = []
    expected_usb_audio = getattr(arguments, 'usb_audio', None)
    if 'usb_audio' in selected_cases and expected_usb_audio is None:
        raise ValueError('the usb_audio case requires --usb-audio idle or streaming')
    if any(name not in SCENARIOS for name in selected_cases):
        raise ValueError('unknown Sequencer case')
    if not clock_routes:
        raise ValueError('at least one clock route is required')
    if any(mix not in ENGINE_MIXES for mix in engine_mixes):
        raise ValueError('unknown engine mix')
    if len(set(selected_cases)) != len(selected_cases) or not engine_mixes or len(set(engine_mixes)) != len(engine_mixes):
        raise ValueError('Sequencer cases and engine mixes must be unique and nonempty')
    if 'maximum_current_format_round_trip' in selected_cases:
        maximum_mix = maximum_project_engine_mix(ENGINE_MIXES, generated_preset_bounds())
        if maximum_mix not in engine_mixes:
            raise ValueError('include the generated maximum Project engine pair: ' + '-'.join(maximum_mix))
        storage_mix = maximum_mix
    else:
        storage_mix = engine_mixes[0]
    if 'maximum_current_format_round_trip' in selected_cases:
        result['sequencer_campaign']['project_slot_preexisting'] = _disposable_project_present(capture)
    result['sequencer_campaign']['storage_mix'] = storage_mix

    for engine_mix in engine_mixes:
        engines = engine_pair(engine_mix)
        is_storage_mix = engine_mix == storage_mix
        result['sequencer_campaign']['engine_mixes'].append(engine_mix)
        selected = _select_public_mix(controls, editor, engines)
        _stage_channels(controls)
        for timbre in range(2):
            controls.set('output.timbre_level', SEQUENCER_TIMBRE_LEVEL_DB, timbre)
        for name in selected_cases:
            grids = ('straight', 'triplet') if name in ('acid_clock', 'acid_euclidean',
                                                        'mixed_linear_acid', 'mixed_euclidean_acid',
                                                        'live_structure_and_launch') else ('straight',)
            for grid in grids:
                settings = scenario_settings(name, grid)
                staged = stage_scenario(editor, name, grid)
                record_maximum = name == 'maximum_current_format_round_trip'
                phrase_capacity = editor.routes['linear.step_kind']['span'] if record_maximum else None
                recorded, recorded_phrase, recorded_velocities = _record_fixture(
                    controls, ports, settings, maximum_capacity=phrase_capacity)
                sequence_readbacks = _linear_readbacks(
                    editor, recorded, recorded_phrase, recorded_velocities)
                configured_status = live_timbres(client)
                if any(configured_status[timbre]['working_length'] != len(recorded_phrase)
                       for timbre in recorded):
                    raise RuntimeError('public Sequencer status differs from the retained LINEAR fixture')
                _stage_channels(controls)
                active = tuple(index for index, item in enumerate(settings)
                               if item['linear.mode'] in ('linear', 'acid', 'euclidean_direct'))
                clocked = tuple(index for index in active if settings[index]['sequencer.trigger'] != 'note')
                note_timbre = next((index for index in active if settings[index]['sequencer.trigger'] == 'note'), None)
                needs_timebase = bool(active)
                case_clocks = clock_routes if needs_timebase and name != 'note_burst_overload' else (clock_routes[0],)
                if not needs_timebase:
                    case_clocks = ('internal',)
                if name in ('pattern_library', 'maximum_current_format_round_trip'):
                    case_clocks = ('internal',)
                for clock_route in case_clocks:
                    if clocked and clock_route not in ('internal', 'usb', 'din'):
                        continue
                    clock_source = 'internal_master' if clock_route == 'internal' else clock_route
                    controls.set('transport.clock_source', clock_source)
                    controls.expect('transport.clock_source', clock_source)
                    editor.set('transport.internal_tempo', MAXIMUM_TEMPO_BPM)
                    if editor.read('transport.internal_tempo') != MAXIMUM_TEMPO_BPM:
                        raise RuntimeError('maximum tempo public readback differs')
                    burst = NOTE_BURST_EVENTS if name == 'note_burst' else (
                        OVERLOAD_NOTE_EVENTS if name == 'note_burst_overload' else 0)
                    traffic = SequencerTraffic(ports, clock_route if needs_timebase else None,
                                              note_timbre, burst=burst)
                    if note_timbre is not None:
                        if clock_route == 'internal':
                            controls.command('transport.command', 'start')
                        else:
                            traffic.prime(controls)
                        controls.expect('transport.status', 'playing')
                    roots = _seed_note_roots(ports, settings)
                    if note_timbre is None and clocked and clock_route == 'internal':
                        controls.command('transport.command', 'start')
                    pattern_before = {timbre: pattern_status(client, timbre, 1)
                                      for timbre, item in enumerate(settings)
                                      if item['linear.mode'] == 'acid'}
                    usb_before = capture.read(protocol.USB_TIMING) if name == 'usb_audio' else None
                    public_before = live_timbres(client)
                    if note_timbre is not None and clock_route != 'internal':
                        traffic.prime(controls)
                    duration = getattr(arguments, 'sequencer_seconds', None) or SEQUENCER_SECONDS
                    groups = profile_snapshot.ATTRIBUTION_GROUPS
                    workload = dict(case=name, grid=grid, engines=selected,
                                    clock=clock_route, tempo_bpm=MAXIMUM_TEMPO_BPM,
                                    whole_note_division=FASTEST_WHOLE_NOTE_DIVISION,
                                    source_steps_per_second=MAXIMUM_SOURCE_STEPS_PER_SECOND,
                                    settings=settings, active_timbres=active,
                                    euclidean=tuple((item['euclidean.steps'], item['euclidean.pulses'],
                                                    item['euclidean.rotation']) for item in settings),
                                    retained_phrase=PHRASE_FIXTURE, recorded_timbres=recorded,
                                    note_burst_events=burst, root_seeded_timbres=roots)

                    def run_tick(elapsed):
                        return traffic(elapsed)

                    live_actions = {'linear_done': False, 'acid_done': False,
                                    'missed_deadline': False}
                    window_status = {'value': None}

                    def observe_live(elapsed, pump):
                        if name == 'live_structure_and_launch' and elapsed >= duration / 2:
                            deadline = duration - STATUS_CAPTURE_MARGIN_SECONDS
                            if not live_actions['acid_done'] and elapsed < deadline:
                                acid_timbre = next(index for index, item in enumerate(settings)
                                                   if item['linear.mode'] == 'acid')
                                status = pattern_status(client, acid_timbre, 1)
                                playing = status['playing']
                                current_working = (None if playing is None else
                                                   dict(slot=playing['slot'],
                                                        **status['working'][playing['slot']]))
                                if (playing is not None and current_working == playing and
                                        status['staged'] is None and status['pending'] == 'none'):
                                    action_started = time.monotonic()
                                    old_slot = playing['slot']
                                    old_length = editor.read('acid.length', acid_timbre, old_slot - 1)
                                    edited_length = old_length - 1 if old_length > 1 else old_length + 1
                                    editor.set('acid.length', edited_length, acid_timbre, old_slot - 1)
                                    target_slot = 2 if old_slot == 1 else 1
                                    target_identity = dict(slot=target_slot,
                                                           **status['working'][target_slot])
                                    pattern_action, _, queued_status = _pattern_action(
                                        client, 'queue', acid_timbre, target_identity)
                                    old_edit = dict(slot=old_slot,
                                                    **queued_status['working'][old_slot])
                                    collision_pending = live_launch_collision_pending(
                                        old_slot, playing, target_identity, queued_status)
                                    live_actions.update(acid_done=True, acid_timbre=acid_timbre,
                                                        old_slot=old_slot, old_playing=playing,
                                                        old_length=old_length, edited_length=edited_length,
                                                        old_edit=old_edit, target_identity=target_identity,
                                                        pattern_action=pattern_action,
                                                        collision_pending=collision_pending,
                                                        queued_status=queued_status,
                                                        missed_deadline=(elapsed + time.monotonic() -
                                                                         action_started >= deadline))
                            if not live_actions['linear_done']:
                                status = live_timbres(client)
                                linear_timbre = 0
                                identity_before = status[linear_timbre]['phrase_identity']
                                action_status, next_identity = client.sequencer_action(
                                    'insert_before', linear_timbre, 1, identity_before)
                                if action_status not in ('ok', 'staged') or next_identity is None:
                                    raise RuntimeError(f'live LINEAR structural edit returned {action_status}')
                                stale_status, stale_identity = client.sequencer_action(
                                    'delete', linear_timbre, 1, identity_before)
                                if stale_status not in ('rejected', 'invalid') or stale_identity is not None:
                                    raise RuntimeError('stale structural edit was not rejected')
                                live_actions.update(linear_done=True, structural_status=action_status,
                                                    stale_status=stale_status,
                                                    phrase_identity_before=identity_before,
                                                    phrase_identity_after=next_identity)
                            if not live_actions['acid_done'] and elapsed >= deadline:
                                live_actions['missed_deadline'] = True
                        if window_status['value'] is None and elapsed >= duration - STATUS_CAPTURE_MARGIN_SECONDS:
                            pump()
                            window_status['value'] = live_timbres(client)
                            pump()

                    report = capture_window(capture, identity, workload, duration, groups, memory, run_tick,
                                            clock_paced=True, paced_observer=observe_live)
                    workload['parsed_messages'] = report['parsed_messages']
                    public_after = live_timbres(client)
                    if window_status['value'] is None:
                        raise RuntimeError('Sequencer status was not captured at the profile window boundary')
                    metrics = event_metrics(public_before, window_status['value'], workload,
                                            report['health_observations'], report)
                    if any(not row['passed'] for row in metrics['consumed_events']):
                        report['check']['failures'].append('consumed Sequencer counters differ from source events')
                    if name == 'maximum_current_format_round_trip':
                        elapsed_seconds = report['window']['audio_seconds']
                        for row in metrics['consumed_events']:
                            if row['active'] and row['source_steps'] / elapsed_seconds < \
                                    MAXIMUM_SOURCE_STEPS_PER_SECOND * MINIMUM_QUALIFIED_RATE_FRACTION:
                                report['check']['failures'].append(
                                    f"{row['timbre']} did not sustain 120 source steps/s")
                    if name == 'live_structure_and_launch' and (
                            not live_actions['acid_done'] or not live_actions['linear_done'] or
                            live_actions['missed_deadline']):
                        report['check']['failures'].append(
                            'live structural edit and launch did not complete before the window boundary')
                    if name == 'note_burst_overload':
                        loss_before = report['health']['before']['usb_event_loss']
                        loss_after = report['health']['after']['usb_event_loss']
                        loss = counter_delta(loss_after, loss_before)
                        overload = overload_metrics(
                            sent_messages=report['sent_messages']['usb'],
                            accepted_messages=report['parsed_messages']['usb'],
                            event_loss=loss,
                            high_water_before=metrics['backlog']['lifetime_high_water_before']['usb'],
                            high_water_after=metrics['backlog']['queue_high_water']['usb'],
                            capacity=metrics['backlog']['capacity_per_port'])
                        report['overload'] = overload
                        if overload['drops_accounted']:
                            report['check']['failures'] = [failure for failure in report['check']['failures']
                                if 'usb_event_loss changed' not in failure and
                                failure != 'usb parsed message count differs from submitted count']
                        if not overload['passed']:
                            report['check']['failures'].append(
                                'overload did not reach the bounded MIDI queue or queue loss was unexplained')
                    if name == 'usb_audio':
                        usb_after = capture.read(protocol.USB_TIMING)
                        check_usb_audio(report, expected_usb_audio, usb_before, usb_after, duration)
                    report['event_metrics'] = metrics
                    report['live_status'] = dict(before=public_before,
                                                      window_end=window_status['value'], after=public_after)
                    pattern_after = {timbre: pattern_status(client, timbre, 1) for timbre in pattern_before}
                    report['pattern_status'] = dict(before=pattern_before, after=pattern_after)
                    if live_actions['acid_done']:
                        final_pattern = pattern_after[live_actions['acid_timbre']]
                        old_length = editor.read('acid.length', live_actions['acid_timbre'],
                                                 live_actions['old_slot'] - 1)
                        collision = live_launch_collision_result(
                            live_actions['old_slot'], live_actions['old_edit'],
                            live_actions['target_identity'], final_pattern,
                            live_actions['edited_length'], old_length)
                        collision['collision_observed'] = live_actions['collision_pending']
                        collision['passed'] &= live_actions['collision_pending'] and not live_actions['missed_deadline']
                        live_actions['collision_result'] = collision
                        if not collision['passed']:
                            report['check']['failures'].append(
                                'ACID launch did not win over the pending old-slot structural edit')
                    if name == 'live_structure_and_launch':
                        report['live_actions'] = live_actions
                    profile_acceptance(report, active, engines=selected)
                    controls.command('transport.command', 'stop')
                    _release_notes(ports, roots + ([note_timbre] if note_timbre is not None else []), burst)
                    row = dict(case=name, grid=grid, engines=selected, clock=clock_route,
                               report=report, staged_readbacks=staged,
                               linear_sequence_readbacks=sequence_readbacks)
                    rows.append(row)
                    result['sequencer_campaign']['cases'].append(row)
                    save()
                    if name == 'pattern_library' and is_storage_mix:
                        pattern_id = pattern_before[0]['working'][1]
                        action_status, _, catalog = _pattern_action(
                            client, 'save_as', 0, dict(slot=1, **pattern_id),
                            catalog_bank=DISPOSABLE_BANK,
                            catalog_slot=DISPOSABLE_SLOT,
                            name=DISPOSABLE_PATTERN_NAME,
                            confirm_existing=True)
                        if catalog['job'] != 'ok':
                            raise RuntimeError('Pattern catalog save did not complete')
                        result['sequencer_campaign']['pattern_library'] = dict(
                            action=action_status, name=DISPOSABLE_PATTERN_NAME,
                            bank=DISPOSABLE_BANK, slot=DISPOSABLE_SLOT, status=catalog)
                        save()
                    if record_maximum and is_storage_mix:
                        _maximum_storage_round_trip(capture, client, editor, ports,
                                                    result['sequencer_campaign'], selected)
                        save()
                    if name == 'usb_audio':
                        print('USB Audio sequencer state', expected_usb_audio, report['usb_audio'], flush=True)
                    else:
                        print(name, selected, grid, clock_route, report['event_metrics'],
                              report['check'], flush=True)
    result['sequencer_campaign']['passed'] = all(
        row['report']['check']['passed'] for row in rows)
    missing_cases = [name for name in selected_cases if not any(row['case'] == name for row in rows)]
    if missing_cases:
        raise RuntimeError('selected Sequencer cases did not produce windows: ' + ', '.join(missing_cases))
    if 'pattern_library' in selected_cases and 'pattern_library' not in result['sequencer_campaign']:
        raise RuntimeError('selected Pattern library case skipped its catalog operation')
    if 'maximum_current_format_round_trip' in selected_cases and \
            'project_round_trip' not in result['sequencer_campaign']:
        raise RuntimeError('selected maximum format case skipped its storage round trip')
    return 0 if result['sequencer_campaign']['passed'] else 1


def run(arguments, window_runner=capture_window):
    commands.require_verification(profile='timing')
    identity = artifacts.inspection('application', timing=True)['developer_image']
    memory = profile_report.resources()
    directory = HARDWARE_SESSIONS / (datetime.now(timezone.utc).strftime('%Y%m%dT%H%M%SZ')
                                           + '-linear-' + uuid.uuid4().hex)
    directory.mkdir(parents=True)
    sequencer_run = getattr(arguments, 'sequencer_cases', None) is not None
    campaign = 'sequencer-campaign' if sequencer_run else 'linear-workloads'
    engines = tuple(arguments.engines.split('-'))
    has_acid = 'acid' in engines
    wt_timbre = engines.index('wavetable') if 'wavetable' in engines else None
    sub_mask = sum(1 << timbre for timbre, engine in enumerate(engines) if engine == 'sub')
    fixture_names = dict(sub='alternate', acid='acid-contour', wavetable='dual-oscillator', fm='four-operator', kick='three-layer')
    fixture_by_timbre = {timbre: fixture_names[engine]
                         for timbre, engine in zip('ab', engines)}
    bank_edits = getattr(arguments, 'bank_edits', 'single')
    opposed_banks = bank_edits == 'opposed'
    modulation = getattr(arguments, 'modulation', False)
    velocities = PHRASE_VELOCITIES if arguments.velocity or has_acid or modulation else None
    result = dict(verification=commands.verification_receipt(profile='timing'), engines=engines, reports=[], passed=False)
    if getattr(arguments, 'sequencer_cases', None) is not None:
        result['sequencer_campaign'] = dict(cases=[], engine_mixes=[], passed=False,
            disposable_targets={'project': {'file': DISPOSABLE_PROJECT_FILE, 'project': DISPOSABLE_PROJECT},
                                'pattern': {'file': DISPOSABLE_PATTERN_FILE, 'bank': DISPOSABLE_BANK,
                                            'slot': DISPOSABLE_SLOT,
                                            'name': DISPOSABLE_PATTERN_NAME}})
    mapping = None
    if arguments.automation or arguments.automation_burst or arguments.morph or wt_timbre is not None:
        mapping = automation_map()
        result['midi_map'] = automation_map_identity()
    if arguments.automation_burst:
        result['automation_bursts'] = []
    evidence = JsonlEvidence(directory, campaign, dict(
        campaign=campaign, verification=result['verification'], expected_image=identity,
        arguments=vars(arguments), midi_map=result.get('midi_map')))
    phrase, sequence_velocities = PHRASE, velocities
    sustain = getattr(arguments, 'fm_sustain', False)
    edit_routes = fm_edit_routes(arguments.fm_algorithm) if sustain and arguments.automation else ()
    if sustain:
        phrase = (ROOT_KEY,) + ('tie',) * (len(PHRASE) - 1)
        sequence_velocities = None
    elif arguments.automation:
        capacity = next(route['span'] for route in mapping['nrpn'] if route['parameter'] == 'linear.step_kind')
        phrase = tuple(PHRASE[index % len(PHRASE)] for index in range(capacity - 1)) + (ROOT_KEY,)
        if velocities:
            sequence_velocities = tuple(velocities[index % len(PHRASE)] for index in range(capacity - 1)) + (VELOCITY,)

    progress = dict(reports=0, automation_bursts=0, sequencer_cases=0, engine_mixes=0,
                    startup=False, sequencer_updates=set())

    def save():
        while progress['reports'] < len(result['reports']):
            evidence.append(dict(kind='linear-workload', report=result['reports'][progress['reports']]))
            progress['reports'] += 1
        bursts = result.get('automation_bursts', [])
        while progress['automation_bursts'] < len(bursts):
            evidence.append(dict(kind='automation-burst', report=bursts[progress['automation_bursts']]))
            progress['automation_bursts'] += 1
        sequencer = result.get('sequencer_campaign')
        if sequencer is not None:
            while progress['sequencer_cases'] < len(sequencer['cases']):
                evidence.append(dict(kind='sequencer-case', report=sequencer['cases'][progress['sequencer_cases']]))
                progress['sequencer_cases'] += 1
            while progress['engine_mixes'] < len(sequencer['engine_mixes']):
                evidence.append(dict(kind='engine-mix', value=sequencer['engine_mixes'][progress['engine_mixes']]))
                progress['engine_mixes'] += 1
            for name in ('pattern_library', 'pattern_round_trip', 'project_round_trip'):
                if name in sequencer and name not in progress['sequencer_updates']:
                    evidence.append(dict(kind=name, value=sequencer[name]))
                    progress['sequencer_updates'].add(name)
        for name in ('project_enum_mutations',):
            if name in result and name not in progress['sequencer_updates']:
                evidence.append(dict(kind=name, value=result[name]))
                progress['sequencer_updates'].add(name)
        if 'startup' in result and not progress['startup']:
            evidence.append(dict(kind='startup', value=result['startup']))
            progress['startup'] = True

    finished = False

    def finish():
        nonlocal finished
        if finished:
            return
        sequencer = result.get('sequencer_campaign')
        summary = dict(campaign=campaign, metadata=evidence.metadata_path.name,
            observations=evidence.observations_path.name, observation_count=evidence.record_count,
            passed=result['passed'], report_count=len(result['reports']),
            automation_burst_count=len(result.get('automation_bursts', [])),
            error=result.get('error'))
        if sequencer is not None:
            summary['sequencer'] = dict(passed=sequencer['passed'], case_count=len(sequencer['cases']),
                engine_mixes=sequencer['engine_mixes'], storage_mix=sequencer.get('storage_mix'),
                pattern_library='pattern_library' in sequencer,
                project_round_trip='project_round_trip' in sequencer)
        evidence.finish(summary)
        finished = True

    path = evidence.summary_path
    with preserve_evidence(result, save, finish), ExitStack() as stack:
        incoming = stack.enter_context(MidiPort(arguments.midi_port, incoming=True))
        ports = {key: stack.enter_context(MidiPort(name))
                 for key, name in (('usb', arguments.midi_port), ('din', require_din_port(arguments.din_port)))}
        capture = Capture(incoming, ports['usb'])
        check_identity(capture.read(protocol.PROFILE_STATUS), identity)
        health_start = capture.read()
        midi_out_start = capture.read(protocol.MIDI_EDIT_STATUS)
        if wt_timbre is not None:
            result['startup'] = capture.read(protocol.USB_TIMING)
        controls = PerformanceControls(capture)
        try:
            if getattr(arguments, 'sequencer_cases', None) is not None:
                definition, _ = inputs()
                client = public_sysex.Client(incoming, ports['usb'])
                editor = PublicParameterEditor(client, automation_map(), definition)
                code = _run_sequencer_windows(arguments, capture, client, editor, controls, ports,
                                              identity, memory, result, save)
                result['passed'] = result['sequencer_campaign']['passed']
                save()
                finish()
                print('Sequencer campaign evidence', path, flush=True)
                return code
            if 'fm' in engines:
                fm_values = build_fm_fixture(arguments)
                require_fm_media(capture, fm_values)
            controls.select_mix(engines)
            if modulation:
                definition, _ = inputs()
                modulation_client = controls.ensure_client()
                editor = controls.editor
                controls.set('midi.usb.rx', 1)
                controls.set('midi.usb.rx.groups', midi_group_mask(definition['midi_groups']))
                controls.set('output.mode', 'mix')
            for rate in arguments.rates:
                tempo, division, duration = RATES[rate]
                seconds = arguments.seconds or duration
                for case, automation_mode in product(arguments.cases, arguments.automation or ['baseline']):
                    mode, route = case.rsplit('-', 1)
                    clock = 'internal' if mode == 'direct' else route
                    direct = None
                    if mode == 'direct':
                        direct = (route, 0)
                    elif mode.startswith('mixed'):
                        direct = ('usb' if route == 'din' else 'din', 0 if mode == 'mixed-b' else 1)
                    controls.command('transport.command', 'stop')
                    fixture = {'sub': apply_fixture(capture, 'alternate', sub_mask)} if sub_mask else {}
                    for timbre, (engine, (vca, vcf)) in enumerate(zip(engines, VELOCITY_DEPTHS)):
                        if engine in ENGINE_FIXTURES:
                            values = fm_values.copy() if engine == 'fm' else dict(ENGINE_FIXTURES[engine])
                            if engine == 'kick':
                                values['engine.kick.body.hp_mode'] = arguments.body_hp
                            for name, value in values.items():
                                controls.set(name, value, timbre)
                            fixture['ab'[timbre]] = values
                            if engine == 'wavetable' and opposed_banks:
                                controls.set(WAVETABLE_BANKS[1], WAVETABLE_BANK_PAIR[1], timbre)
                                fixture['ab'[timbre]][WAVETABLE_BANKS[1]] = WAVETABLE_BANK_PAIR[1]
                        elif velocities:
                            controls.set('engine.sub.velocity.vca_depth', vca, timbre)
                            controls.set('engine.sub.velocity.vcf_depth', vcf, timbre)
                        if arguments.velocity:
                            controls.set('engine.sub.velocity.curve', VELOCITY_CURVES[timbre], timbre)
                        drive = fixture_drive(engine, getattr(arguments, 'drive', None))
                        controls.set(FILTER_DRIVE, drive, timbre)
                        drive_type = getattr(arguments, 'drive_type', DRIVE_TYPES[0])
                        controls.set(FILTER_DRIVE_TYPE, drive_type, timbre)
                        fixture.setdefault('drive', {})['ab'[timbre]] = dict(amount=drive, type=drive_type)
                        if modulation:
                            fixture.setdefault('modulation', {})['ab'[timbre]] = modulation_workload(
                                controls, engine, timbre, fm_routes=edit_routes if engine == 'fm' else ())
                    controls.set('transport.clock_source', 'internal_master' if clock == 'internal' else clock)
                    controls.set('transport.internal_tempo', tempo)
                    sequenced_channels = tuple(timbre for timbre in range(len(engines)) if
                        mode == 'dual' or (mode.startswith('mixed') and timbre != direct[1]))
                    receive_channels = tuple(1 if mode == 'direct' else timbre + 1 for timbre in range(len(engines)))
                    for timbre, channel in enumerate(receive_channels):
                        sequenced = timbre in sequenced_channels
                        controls.set('midi.receive_channel', channel, timbre)
                        controls.set('midi.out_channel', timbre + 1 if arguments.midi_out else 0, timbre)
                        if sequenced:
                            controls.set('linear.division', f'fraction_1_{division}', timbre)
                            controls.set('linear.gate_percent', GATE_PERCENT, timbre)
                            notes, accents = phrase, sequence_velocities
                            if arguments.engines == 'kick-kick':
                                notes, accents = kick_pattern(timbre, getattr(arguments, 'kick_reverse', False),
                                                             phrase, sequence_velocities)
                                fixture.setdefault('patterns', {})['ab'[timbre]] = dict(notes=notes, velocities=accents)
                            controls.record(ports['usb'], timbre, notes, velocities=accents)
                        else:
                            controls.set('linear.mode', 'off', timbre)
                    if modulation:
                        unmute_modulation_timbres(editor, ports['usb'], receive_channels)
                    morph_staged = morph = None
                    if arguments.morph:
                        if arguments.morph_routes:
                            fixture['morph_routes'] = route_morph_rows(controls, range(len(engines)))
                        morph_staged = stage_morph_b(controls.ensure_client(), range(len(engines)))
                        fixture['morph'] = morph_staged
                        offset_morph_a(controls, range(len(engines)))
                        if arguments.morph_routes:
                            set_morph_amount(ports['usb'], mapping, receive_channels, MORPH_ROUTED_AMOUNT)
                        else:
                            morph = MorphSweep(mapping, receive_channels)
                    time.sleep(RELEASE_SETTLE_SECONDS)
                    if mode != 'direct' and clock == 'internal':
                        controls.command('transport.command', 'start')
                    connected = has_acid if mode == 'direct' else direct is not None and engines[direct[1]] == 'acid'
                    automation = (AutomationTraffic(ports, automation_mode, mode == 'direct', mapping,
                                                    sequenced_channels=sequenced_channels, engines=engines,
                                                    fm_routes=edit_routes)
                                  if arguments.automation else None)
                    selectors = WAVETABLE_BANKS[:1] if bank_edits == 'single' else WAVETABLE_BANKS
                    banks = None if wt_timbre is None or bank_edits == 'steady' else BankSwitches(
                        mapping, route if route != 'internal' else 'usb', 0 if mode == 'direct' else wt_timbre, selectors, opposed_banks)
                    traffic = Traffic(ports, clock, direct, tempo, division, velocities,
                                      connected=connected, shared_channel=mode == 'direct', automation=automation,
                                      banks=banks, sustain=sustain, morph=morph)

                    workload = dict(case=case, engines=engines, fixture=fixture,
                                    fixture_by_timbre=fixture_by_timbre, tempo_bpm=tempo, rate=rate,
                                    whole_note_division=division, phrase=phrase if mode != 'direct' else (ROOT_KEY,) if sustain else PHRASE,
                                    gate_percent=GATE_PERCENT,
                                    direct=direct, clock=clock, seconds=seconds, settings_verified=True,
                                    note_velocities=sequence_velocities if mode != 'direct' else (VELOCITY,) if sustain else velocities,
                                    velocity_depths=tuple(depth if engine == 'sub' else None
                                                          for engine, depth in zip(engines, VELOCITY_DEPTHS))
                                    if velocities else None,
                                    velocity_curves=VELOCITY_CURVES if arguments.velocity else None)
                    groups = profile_snapshot.PROFILE['groups']
                    usb_audio = getattr(arguments, 'usb_audio', None)
                    usb_before = capture.read(protocol.USB_TIMING) if usb_audio or banks else None
                    before_edits = capture.read(protocol.MIDI_EDIT_STATUS) if automation is not None else None
                    hot_path = getattr(arguments, 'hot_path', None)
                    selected_groups = profile_snapshot.ATTRIBUTION_GROUPS if arguments.detail or hot_path else groups['baseline']
                    if hot_path:
                        selected_groups |= groups[f'{hot_path}_detail']
                    if banks or getattr(arguments, 'foreground', False):
                        selected_groups |= groups['foreground']
                    fm_selections = (
                        {'ab'[timbre]: verify_fm_wt_banks(controls.ensure_client(), timbre, fixture['ab'[timbre]])
                         for timbre, engine in enumerate(engines) if engine == 'fm'}
                        if 'fm' in engines else None)
                    steps_before = live_timbres(modulation_client) if modulation and sequenced_channels else None
                    report = window_runner(capture, identity, workload, seconds, selected_groups,
                                            memory, traffic, clock_paced=True)
                    if fm_selections is not None:
                        report['fm_wavetable_selections'] = fm_selections
                    usb_after = capture.read(protocol.USB_TIMING) if usb_before is not None else None
                    if steps_before is not None:
                        steps_after = live_timbres(modulation_client)
                        steps = [counter_delta(steps_after[timbre]['source_steps'],
                                               steps_before[timbre]['source_steps'])
                                 for timbre in sequenced_channels]
                        report['modulation_workload_note_steps'] = steps
                        if not all(steps):
                            report['check']['failures'].append('A sequenced timbre did not advance its note pattern')
                    if morph_staged is not None:
                        check_morph(report, controls.ensure_client(), morph_staged, morph)
                        if morph is not None and automation is not None:
                            automation.expected_completions['usb'] += morph.sent * len(morph.channels)
                            automation.unpublished_completions['usb'] += morph.sent * len(morph.channels)
                    if banks:
                        fades = usb_after['wavetable_fade_blocks']
                        last_bank = banks.requests[-1]['bank'] if banks.requests else WAVETABLE_BANK_PAIR[0]
                        second_bank = (WAVETABLE_BANK_PAIR[1 - WAVETABLE_BANK_PAIR.index(last_bank)] if opposed_banks else
                                       last_bank if WAVETABLE_BANKS[1] in selectors else WAVETABLE_BANK_PAIR[0])
                        applied = all(controls.read(name, wt_timbre) == bank
                                      for name, bank in zip(WAVETABLE_BANKS, (last_bank, second_bank)))
                        report['usb_timing'] = dict(before=usb_before, after=usb_after)
                        report['bank_switches'] = dict(route=banks.route, selectors=selectors, requests=banks.requests, applied=applied,
                                                       accompanied_fades=fades)
                        if not applied or not 0 < fades <= min(len(banks.requests) * len(selectors), report['window']['blocks']):
                            report['check']['failures'].append('bank edits did not produce an accompanied fade in the window')
                    if automation is not None:
                        if banks:
                            automation.expected_completions[banks.route] += len(banks.requests) * len(selectors)
                        automation.check(report, before_edits, capture.read(protocol.MIDI_EDIT_STATUS), seconds)
                    if usb_audio:
                        check_usb_audio(report, usb_audio, usb_before, usb_after, seconds)
                    if mode != 'direct':
                        # External traffic ends with the measured window, so its clock may already be lost.
                        if clock == 'internal':
                            controls.expect('transport.status', 'playing')
                        else:
                            ports[clock].short(STOP)
                    controls.command('transport.command', 'stop')
                    if direct is not None:
                        for key in {step for step in PHRASE if isinstance(step, int)}:
                            ports[direct[0]].short(NOTE_OFF | direct[1], key)
                    health_end = capture.read()
                    midi_out_end = capture.read(protocol.MIDI_EDIT_STATUS)
                    check_midi_out(report, midi_out_start, midi_out_end)
                    midi_out_start = midi_out_end
                    check_setup_health(report, health_start, health_end)
                    health_start = health_end
                    profile_acceptance(report, tuple(range(len(engines))), engines=engines)
                    report.update(fixture_readback=fixture, clock_observation=traffic.clock_observation())
                    result['reports'].append(report)
                    save()
                    print(case, rate, automation_mode, f"average {report['producer']['average_cycles']:.0f}",
                          f"peak {report['producer']['maximum_cycles']}", report['midi_out'], report['check'], flush=True)
            if arguments.automation_burst:
                sound = []
                if 'sub' in engines:
                    sound.append((ARTICULATION, ('RETRIGGER', 'LEGATO')))
                if has_acid:
                    sound.append((ACID_WAVEFORM, ('saw', 'square')))
                for parameter, values in (*sound,
                                          ('linear.gate_percent', (GATE_PERCENT, GATE_PERCENT + 1))):
                    automation_bursts(capture, ports, controls, mapping, parameter, values,
                                      result['automation_bursts'], save, engines)
        finally:
            controls.command('transport.command', 'stop')
    print('LINEAR workload evidence', path, flush=True)
    passed = (all(row['check']['passed'] for row in result['reports']) and
              all(row['passed'] for row in result.get('automation_bursts', [])))
    result['passed'] = passed
    save()
    finish()
    return 0 if passed else 1


def workload_parser():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--midi-port', default=APPLICATION_PORT)
    add_din_port_argument(parser)
    parser.add_argument('--engines', choices=ENGINE_MIXES + KICK_MIXES, default=ENGINE_MIXES[0])
    parser.add_argument('--rates', choices=RATES, nargs='+', default=list(RATES))
    parser.add_argument('--cases', choices=CASES, nargs='+', default=CASES)
    parser.add_argument('--seconds', type=float)
    parser.add_argument('--fm-sustain', action='store_true',
                        help='Hold direct notes and tie sequencer steps. Automation sweeps active FM depths by NRPN.')
    parser.add_argument('--fm-fixture', choices=FM_FIXTURE_MODES, default='default',
                        help='Deterministic FM workload fixture preset')
    parser.add_argument('--fm-algorithm', choices=FM_ALGORITHMS, default=FM_DEFAULT_ALGORITHM,
                        help='FM fixture algorithm for FM engine mixes')
    parser.add_argument('--fm-waveforms', nargs=4, choices=FM_WAVEFORMS, metavar=('OP1', 'OP2', 'OP3', 'OP4'),
                        help='FM fixture waveform choice names for operators 1-4 (default: acid wt acid wt)')
    parser.add_argument('--fm-row-fade', action='store_true',
                        help='Sweep operator pitch envelopes across wavetable row thresholds')
    parser.add_argument('--fm-silent-ops', nargs='+', choices=FM_OPERATORS,
                        help='Force selected FM operators silent (level and envelope levels zero) for pruning load')
    parser.add_argument('--foreground', action='store_true',
                        help='Include foreground timing in the scoring window for any engine mix')
    parser.add_argument('--detail', action='store_true')
    parser.add_argument('--midi-out', action='store_true',
                        help='Send generated notes on channel A=1, B=2 with Clock and transport on DIN and USB')
    parser.add_argument('--hot-path', choices=('dsp', 'runtime'),
                        help='Add the selected Timing-only probes to the detailed diagnostic window')
    parser.add_argument('--velocity', action='store_true',
                        help='Use alternating velocities, activate both SUB velocity depths and set Velocity Curve +100%% on A, -100%% on B')
    parser.add_argument('--bank-edits', choices=('steady', 'single', 'both', 'opposed'), default='single',
                        help='Hold both Wavetable banks or switch one or both oscillators during playback')
    parser.add_argument('--body-hp', choices=('OFF', 'FIXED', 'TRACK'), default='TRACK',
                        help='Kick Body high-pass mode for both timbres')
    parser.add_argument('--drive', type=float,
                        help='Filter Drive amount on both timbres, 0 to 1 (default: each engine fixture)')
    parser.add_argument('--drive-type', choices=DRIVE_TYPES, default=DRIVE_TYPES[0],
                        help='Filter Drive type on both timbres')
    parser.add_argument('--modulation', action='store_true',
                        help='Stage and verify every route row and modulation source per timbre')
    parser.add_argument('--morph', action='store_true',
                        help='Load each working sound as its morph B, offset A cutoff and sweep the morph amount CC during playback')
    parser.add_argument('--morph-routes', action='store_true',
                        help='With --morph and --modulation: route L1, M1 and VEL rows of A to MORPH instead of sweeping the CC')
    parser.add_argument('--automation', choices=AutomationTraffic.modes, nargs='+',
                        help='Compare the baseline with paced public NRPN and CC traffic')
    parser.add_argument('--automation-burst', action='store_true',
                        help='Observe concurrent bursts, protected events and fresh selection after reset')
    parser.add_argument('--usb-audio', choices=('idle', 'streaming'), help='Score the selected USB capture activity')
    parser.add_argument('--preflight-sequencer-campaign', action='store_true',
                        help='Check sequencer campaign routes and runner coverage without connecting to R5')
    parser.add_argument('--sequencer-cases', choices=tuple(SCENARIOS), nargs='*',
                        help='Run the selected bounded Sequencer hardware campaign cases')
    parser.add_argument('--sequencer-engine-mixes', choices=ENGINE_MIXES, nargs='+', default=ENGINE_MIXES,
                        help='Run sequencer cases for each selected legal engine pair')
    parser.add_argument('--sequencer-clocks', choices=('internal', 'din', 'usb'), nargs='+',
                        default=('internal', 'din', 'usb'),
                        help='Clock sources covered by clocked sequencer cases')
    parser.add_argument('--sequencer-seconds', type=float, default=SEQUENCER_SECONDS,
                        help='Bound each sequencer profile window in seconds')
    return parser


if __name__ == '__main__':
    if not sys.flags.isolated or not sys.flags.no_site:
        raise SystemExit('Run with the pinned Python using -I -S')
    parser = workload_parser()
    args = parser.parse_args()
    if args.fm_sustain and ('fm' not in args.engines.split('-') or not fm_edit_routes(args.fm_algorithm)):
        parser.error('--fm-sustain requires an FM pair with active routes')
    if args.preflight_sequencer_campaign:
        from slate_tools.generation.shared_contracts import midi_wire_definition
        definition, _ = inputs()
        report = campaign_preflight(
            parameter_definition=definition,
            midi_map=automation_map(),
            wire_definition=midi_wire_definition(),
            preset_limits=generated_preset_bounds(),
            engine_mixes=ENGINE_MIXES,
            rates=RATES,
        )
        print(json.dumps(report, indent=2), flush=True)
        raise SystemExit(0 if report['passed'] else 1)
    if args.morph_routes and not (args.morph and args.modulation):
        parser.error('--morph-routes requires --morph and --modulation')
    if args.drive is not None and not 0 <= args.drive <= 1:
        parser.error('--drive must be between 0 and 1')
    if args.seconds is not None and (not math.isfinite(args.seconds) or not 0 < args.seconds <= MAXIMUM_SECONDS):
        parser.error('--seconds must be positive, finite and within the maximum workload duration')
    if not math.isfinite(args.sequencer_seconds) or not 0 < args.sequencer_seconds <= MAXIMUM_SECONDS:
        parser.error('--sequencer-seconds must be positive, finite and within the maximum workload duration')
    if args.sequencer_cases and 'usb_audio' in args.sequencer_cases and args.usb_audio is None:
        parser.error('usb_audio requires --usb-audio idle or streaming; run once for each attached USB Audio state')
    raise SystemExit(run(args))
