# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Score normal-image SUB playback through DIN and USB MIDI with REAPER USB audio capture."""
import argparse
from array import array
from contextlib import ExitStack
from datetime import datetime, timezone
from functools import lru_cache
import math
from pathlib import Path
import re
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
from slate_tools.common.files import JsonlEvidence, read_json, sha256_file
from slate_tools.common.paths import ROOT
from slate_tools.device.midi_automation import (
    DATA_BITS, automation_map, automation_map_identity, nrpn_messages, wire_for_position,
)
from slate_tools.device.parameter_controls import parameter_catalog
from slate_tools.device.midi_transport import APPLICATION_PORT, add_din_port_argument, require_din_port
from slate_tools.device.reaper_capture import ReaperCapture, add_reaper_arguments, record_take, stereo_pcm
from slate_tools.device.sequencer_audio import SAMPLE_RATE_HZ
from slate_tools.device import usb_audio_setting
from slate_tools.device.windows_midi import MidiPort
from slate_tools.generation.parameter_validation import MIDI_CC_COUNT
from slate_tools.generation.shared_contracts import midi_wire_definition
from slate_tools.images.artifacts import programming_path

NOTE_ON, NOTE_OFF, CONTROL = 0x90, 0x80, 0xb0
_PROTOCOL_CC = midi_wire_definition()['protocol_controllers']
SUSTAIN, ALL_SOUND_OFF = _PROTOCOL_CC['sustain'], _PROTOCOL_CC['all_sound_off']
VELOCITY = 96
CHANNEL_NOTES = (60, 74)
LEGATO_INTERVAL = 6
REQUESTED_GLIDE_SECONDS = 0.4
REQUESTED_ATTACK_SECONDS = 0.4
# The level and release-tail limits assume these envelope times outside articulation.
PLAIN_ATTACK_SECONDS = 0.005
REQUESTED_RELEASE_SECONDS = 0.08
CC_SETTLE_SECONDS = 0.025
PITCH_REFERENCE_KEY, PITCH_REFERENCE_HZ, SEMITONES_PER_OCTAVE = 69, 440, 12
CENTS_PER_OCTAVE = 100 * SEMITONES_PER_OCTAVE
TIMBRE_LABELS = ('A', 'B')
NRPN_LEVEL = 'output.timbre_level'
FIXTURE_LEVEL_DB = 0
FINAL_NRPN_LEVEL_DB = -12
NRPN_LEVEL_TOLERANCE_DB = 1
ONSET_BELOW_PEAK_DB = 40
MAXIMUM_CAPTURE_LATENCY_SECONDS = 0.15
SCORE_LIMITS = dict(minimum_held_dbfs=-65, minimum_signal_to_quiet_db=24,
                    maximum_isolation_db=-26, maximum_overlap_change_db=2,
                    maximum_quiet_change_db=12, maximum_capture_peak=0.98,
                    maximum_glide_error_fraction=0.12,
                    maximum_tuning_error_cents=20, maximum_legato_dip_db=3,
                    minimum_attack_rise_db=7, audible_release_db=(-9, -0.5), minimum_release_step_db=4)


def note_hz(key):
    return PITCH_REFERENCE_HZ * 2 ** ((key - PITCH_REFERENCE_KEY) / SEMITONES_PER_OCTAVE)


def db(amplitude):
    return 20 * math.log10(max(amplitude, 1e-15))


def fixture_controls(transition='LEGATO', portamento='ON', glide_seconds=REQUESTED_GLIDE_SECONDS,
                     attack_seconds=REQUESTED_ATTACK_SECONDS):
    catalog = parameter_catalog()
    mapping = automation_map()
    # The first route of a parameter is its direct controller.
    routes = {row['parameter']: row for row in reversed(mapping['cc'])}
    requested = {
        'engine.sub.articulation.transition': transition,
        'engine.sub.articulation.portamento_mode': portamento,
        'engine.sub.articulation.portamento_time': glide_seconds,
        'env.amp.attack.duration': attack_seconds,
        'env.amp.release.duration': REQUESTED_RELEASE_SECONDS,
    }
    maximum_wire = MIDI_CC_COUNT - 1
    result = {}
    for name, value in requested.items():
        projection, controller = routes[name]['projection'], routes[name]['controller']
        if projection['kind'] == 'switch':
            wire = {projection['off']: 0, projection['on']: maximum_wire}[value]
            published = value
        elif projection['kind'] == 'editor_scale':
            positions = mapping['editor_scales'][projection['scale']]
            projected = [positions[(wire * (len(positions) - 1) + maximum_wire // 2) // maximum_wire]
                         for wire in range(MIDI_CC_COUNT)]
            wire = min(range(MIDI_CC_COUNT), key=lambda code: abs(projected[code] - value))
            published = projected[wire]
        else:
            low, high = (catalog[name][1]['native'][bound] for bound in ('min', 'max'))
            wire = round(maximum_wire * (value - low) / (high - low))
            published = low + (high - low) * wire / maximum_wire
        result[name] = dict(controller=controller, wire=wire, expected_value=published)
    return result


def stage_fixture(ports, routing, fixture):
    for channel, source in enumerate(routing):
        for edit in fixture.values():
            ports[source].short(CONTROL | channel, edit['controller'], edit['wire'])
            time.sleep(CC_SETTLE_SECONDS)


def dfu_identity(directory, profile='normal'):
    if profile not in ('normal', 'timing'):
        raise ValueError('application profile must be normal or timing')
    artifact_path = programming_path('application', timing=profile == 'timing')
    exit_record = read_json(directory / 'execution.json')
    flash_name = exit_record.get('flash_session')
    if (not isinstance(flash_name, str) or re.fullmatch(r'[0-9]{8}T[0-9]{6}Z-[0-9a-f]{32}', flash_name) is None):
        raise ValueError('the supplied DFU exit does not name a valid flash session')
    flash_directory = directory.parent / flash_name
    flash_record = read_json(flash_directory / 'execution.json')
    verification = flash_record['verification']
    application_verification = verification.get(profile)
    bootloader_verification = verification.get('bootloader')
    artifact = artifact_path.relative_to(ROOT).as_posix()
    result = exit_record.get('result', {})
    flash_result = flash_record.get('result', {})
    app_hash = result.get('application_sha256')
    receipt_artifact = (application_verification or {}).get('artifacts', {}).get(artifact, {})
    source_identity = (application_verification or {}).get('source_identity_sha256')
    if (not exit_record.get('success') or exit_record.get('exit_code') != 0
            or exit_record.get('task') != 'exit-rom-dfu'
            or not flash_record['success'] or flash_record['task'] != 'flash-application'
            or app_hash != flash_result.get('readback_sha256')
            or app_hash != flash_record['plan'].get('sha256')
            or result.get('owner_sha256') != flash_result.get('untouched_owner_sha256')
            or receipt_artifact.get('sha256') != app_hash
            or not isinstance(application_verification, dict)
            or application_verification.get('profile') != profile
            or not isinstance(bootloader_verification, dict)
            or bootloader_verification.get('profile') != 'bootloader'
            or flash_record['source_identity_sha256'] != source_identity):
        raise ValueError(f'the supplied DFU exit and flash evidence must match a verified {profile} application')
    return dict(application_sha256=app_hash, flash_session=flash_directory.name,
                exit_session=directory.name, source_revision=flash_record['source_revision'],
                source_identity_sha256=source_identity,
                build_identity_sha256=flash_record['plan']['admission']['build_identity_sha256'])


def phrase(articulation):
    a, b = CHANNEL_NOTES
    events = [
        (0.40, 'a_on', 0, NOTE_ON, a, VELOCITY),
        (1.55, 'b_on', 1, NOTE_ON, b, VELOCITY),
        (2.65, 'a_off', 0, NOTE_OFF, a, 0),
        (3.35, 'b_off', 1, NOTE_OFF, b, 0),
    ]
    if not articulation:
        return events
    for channel, root in enumerate(CHANNEL_NOTES):
        start = 4.30 + channel * 5.20
        high = root + LEGATO_INTERVAL
        prefix = TIMBRE_LABELS[channel].lower()
        events.extend((start + delay, f'{prefix}_{label}', channel, status, key, value)
                      for delay, label, status, key, value in (
                          (0, 'root', NOTE_ON, root, VELOCITY),
                          (0.85, 'foreign_off', NOTE_OFF, root, 0),
                          (1.28, 'up', NOTE_ON, high, VELOCITY),
                          (2.10, 'fallback', NOTE_OFF, high, 0),
                          (2.92, 'up_again', NOTE_ON, high, VELOCITY),
                          (3.58, 'old_off', NOTE_OFF, root, 0),
                          (3.99, 'pedal_down', CONTROL, SUSTAIN, 127),
                          (4.03, 'deferred_off', NOTE_OFF, high, 0),
                          (4.45, 'pedal_up', CONTROL, SUSTAIN, 0),
                      ))
    return events


def play_events(stream, ports, routing, phrase_events, *, tail_seconds=0.57):
    events = []
    origin = time.monotonic()
    for seconds, label, channel, status, data1, data2 in phrase_events:
        remaining = origin + seconds - time.monotonic()
        if remaining > 0:
            time.sleep(remaining)
        source = routing[1 - channel if label.endswith('_foreign_off') else channel]
        sent_at = stream.time
        ports[source].short(status | channel, data1, data2)
        events.append(dict(label=label, port=source, channel=channel + 1, status=status,
                           data1=data1, data2=data2, scheduled_seconds=seconds,
                           clock_seconds=sent_at, send_seconds=stream.time - sent_at))
    time.sleep(tail_seconds)
    return events


def play(stream, ports, routing, articulation):
    return play_events(stream, ports, routing, phrase(articulation))


def nrpn_level_fixture():
    route = next(row for row in automation_map()['nrpn'] if row['parameter'] == NRPN_LEVEL)
    _, parameter = parameter_catalog()[NRPN_LEVEL]
    minimum = parameter['native']['min']
    step = parameter['editor']['fine_step']
    count = route['projection']['position_count']
    initial, final = (wire_for_position(round((value - minimum) / step), count, route['resolution_bits'])
                      for value in (FIXTURE_LEVEL_DB, FINAL_NRPN_LEVEL_DB))
    return route, minimum, initial, final


def play_level_edits(stream, ports, routing, fixture):
    route, _, initial, final = fixture
    events = [(0.35 + channel * 0.20, f'{label}_on', channel, NOTE_ON, CHANNEL_NOTES[channel], VELOCITY)
              for channel, label in enumerate('ab')]
    for channel, label in enumerate('ab'):
        for message in nrpn_messages(route, channel, initial):
            ports[routing[channel]].short(*message)
        for seconds, name, messages in (
            (1.15 + channel * 1.1, 'coarse', nrpn_messages(route, channel, 0, bits=DATA_BITS)),
            (1.70 + channel * 1.1, 'fine', nrpn_messages(route, channel, final, reusing=True)),
        ):
            for index, (status, control, value) in enumerate(messages):
                events.append((seconds, f'{label}_{name}_{index}', channel, status, control, value))
        events.append((3.35 + channel * 0.1, f'{label}_off', channel, NOTE_OFF, CHANNEL_NOTES[channel], 0))
    return play_events(stream, ports, routing, sorted(events))


def score_level_edits(recording, fixture):
    _, minimum, _, _ = fixture
    checks = {}
    for label, other, key in zip('ab', 'ba', CHANNEL_NOTES):
        frequency = note_hz(key)
        held = recording.tone(f'{label}_on', 0.50, 0.60, frequency)
        checks[f'{label}_held_dbfs'] = dict(values=held,
            passed=all(level >= SCORE_LIMITS['minimum_held_dbfs'] for level in held))
        for name, expected in (('coarse', minimum), ('fine', FINAL_NRPN_LEVEL_DB)):
            actual = recording.tone(f'{label}_{name}_0', 0.25, 0.45, frequency)
            change = [end - beginning for beginning, end in zip(held, actual)]
            checks[f'{label}_{name}_gain_change_db'] = dict(values=change, expected=expected,
                passed=all(abs(value - expected) <= NRPN_LEVEL_TOLERANCE_DB for value in change))
        companion = recording.tone(f'{other}_fine_0', 0.25, 0.45, frequency)
        expected = 0 if label == 'b' else FINAL_NRPN_LEVEL_DB
        checks[f'{label}_companion_edit_db'] = dict(values=companion, expected_change=expected,
            passed=all(abs(end - beginning - expected) <= NRPN_LEVEL_TOLERANCE_DB
                       for beginning, end in zip(held, companion)))
    return checks


@lru_cache(maxsize=12)
def hann(size):
    return tuple(0.5 - 0.5 * math.cos(math.tau * index / size) for index in range(size))


def tone_amplitude(window, frequency):
    # Goertzel power at an arbitrary frequency, normalized to peak amplitude.
    coefficient = 2 * math.cos(math.tau * frequency / SAMPLE_RATE_HZ)
    previous = older = 0
    for sample in window:
        newer = sample + coefficient * previous - older
        older, previous = previous, newer
    power = max(0, previous * previous + older * older - coefficient * previous * older)
    return 4 * math.sqrt(power) / len(window)


class Recording:
    """One REAPER USB take with event times relative to its recording origin."""

    def __init__(self, take):
        origin, events, path = take
        values, scale, _, frames, _ = stereo_pcm(path)
        samples = array('f', (value / scale for value in values))
        self.channels = (samples[::2], samples[1::2])
        self.events = {event['label']: event['clock_seconds'] - origin for event in events}
        rms = math.sqrt(math.fsum(sample * sample for sample in samples) / len(samples))
        self.audio = dict(path=str(path), sha256=sha256_file(path), frames=frames, rms_dbfs=db(rms),
                          peak=max(abs(sample) for sample in samples))

    def align(self):
        """Shift event times by the capture latency measured at the first note's onset."""
        origin = min(self.events.values())
        first, end = (round((origin + offset) * SAMPLE_RATE_HZ) for offset in (0, MAXIMUM_CAPTURE_LATENCY_SECONDS))
        threshold = self.audio['peak'] * 10 ** (-ONSET_BELOW_PEAK_DB / 20)
        onset = next((frame for frame in range(first, end)
                      if max(abs(channel[frame]) for channel in self.channels) >= threshold), None)
        if onset in (None, first):
            raise ValueError('USB capture has no first-note onset')
        latency = onset / SAMPLE_RATE_HZ - origin
        self.audio['latency_seconds'] = latency
        self.events = {label: time + latency for label, time in self.events.items()}

    def windows(self, event, start, stop):
        origin = self.events[event]
        first = round((origin + start) * SAMPLE_RATE_HZ)
        end = round((origin + stop) * SAMPLE_RATE_HZ)
        if not 0 <= first < end <= len(self.channels[0]):
            raise ValueError(f'USB capture does not cover the scoring window for {event}')
        return tuple(channel[first:end] for channel in self.channels)

    def rms(self, event, start, stop):
        return [db(math.sqrt(math.fsum(sample * sample for sample in window) / len(window)))
                for window in self.windows(event, start, stop)]

    def spectrum_inputs(self, event, start, stop):
        windows = self.windows(event, start, stop)
        weights = hann(len(windows[0]))
        return tuple(tuple(sample * weight for sample, weight in zip(window, weights))
                     for window in windows)

    def tone(self, event, start, stop, frequency):
        return [db(tone_amplitude(window, frequency))
                for window in self.spectrum_inputs(event, start, stop)]

    def pitch(self, event, center, low, high):
        half_window_seconds = 0.021
        probe_step_hz = 2
        windows = self.spectrum_inputs(event, center - half_window_seconds, center + half_window_seconds)
        def power(frequency):
            return sum(tone_amplitude(window, frequency) ** 2 for window in windows)
        frequencies = range(math.floor(low * 0.95), math.ceil(high * 1.05), probe_step_hz)
        frequency = max(frequencies, key=power)
        left, middle, right = (power(frequency + delta) for delta in (-probe_step_hz, 0, probe_step_hz))
        curvature = 2 * (left - 2 * middle + right)
        offset = 0 if curvature >= 0 else (left - right) / curvature
        return frequency + max(-1, min(1, offset)) * probe_step_hz


def score(recording, articulation, glide_seconds):
    limits = SCORE_LIMITS
    checks = {}

    def check(label, values, rule):
        checks[label] = dict(values=values, passed=all(rule(value) for value in values))

    def change(label, values, reference, rule):
        check(label, [actual - baseline for actual, baseline in zip(values, reference)], rule)

    def preserved(label, values, reference):
        change(label, values, reference, lambda value: abs(value) <= limits['maximum_overlap_change_db'])

    def isolated(label, values, reference):
        change(label, values, reference, lambda value: value <= limits['maximum_isolation_db'])

    def release_tail(prefix, event, frequency, held):
        early, middle = (recording.tone(event, start, stop, frequency)
                         for start, stop in ((0.005, 0.035), (0.045, 0.075)))
        lower, upper = limits['audible_release_db']
        change(f'{prefix}_audible_release_tail_db', early, held, lambda value: lower <= value <= upper)
        change(f'{prefix}_release_decay_db', early, middle, lambda value: value >= limits['minimum_release_step_db'])

    quiet = recording.rms('a_on', -0.28, -0.10)
    a_hz, b_hz = map(note_hz, CHANNEL_NOTES)
    a_held = recording.tone('a_on', 0.72, 0.88, a_hz)
    b_held = recording.tone('b_on', 0.73, 0.86, b_hz)
    for label, held in (('a', a_held), ('b', b_held)):
        check(f'{label}_held_tone_dbfs', held, lambda value: value >= limits['minimum_held_dbfs'])
        change(f'{label}_signal_above_quiet_db', held, quiet,
               lambda value: value >= limits['minimum_signal_to_quiet_db'])
    isolated('b_absent_during_a_db', recording.tone('a_on', 0.72, 0.88, b_hz), b_held)
    preserved('a_during_overlap_db', recording.tone('b_on', 0.73, 0.86, a_hz), a_held)
    isolated('a_after_release_db', recording.tone('a_off', 0.35, 0.55, a_hz), a_held)
    preserved('b_after_a_release_db', recording.tone('a_off', 0.35, 0.55, b_hz), b_held)
    release_tail('a_note_off', 'a_off', a_hz, a_held)
    release_tail('b_note_off', 'b_off', b_hz, b_held)
    isolated('b_after_release_db', recording.tone('b_off', 0.30, 0.43, b_hz), b_held)
    change('quiet_after_b_release_db', recording.rms('b_off', 0.30, 0.43), quiet,
           lambda value: value <= limits['maximum_quiet_change_db'])

    if not articulation:
        return checks
    for channel, key in enumerate(CHANNEL_NOTES):
        prefix = TIMBRE_LABELS[channel].lower()
        root, high = note_hz(key), note_hz(key + LEGATO_INTERVAL)
        root_event = f'{prefix}_root'
        held = recording.rms(root_event, 0.65, 0.77)
        change(f'{prefix}_attack_rise_db', held, recording.rms(root_event, 0.045, 0.070),
               lambda value: value >= limits['minimum_attack_rise_db'])
        preserved(f'{prefix}_unmatched_note_off_db',
                  recording.rms(f'{prefix}_foreign_off', 0.10, 0.24), held)
        for transition, source, target in (('up', root, high), ('fallback', high, root), ('up_again', root, high)):
            event = f'{prefix}_{transition}'
            low, upper = sorted((source, target))
            fractions = (0.19, 0.34, 0.50, 0.66, 0.81)
            expected = [source + fraction * (target - source) for fraction in fractions]
            observed = [recording.pitch(event, fraction * glide_seconds, low, upper) for fraction in fractions]
            errors = [abs(actual - nominal) / (upper - low) for actual, nominal in zip(observed, expected)]
            check(f'{event}_glide_error_fraction', errors, lambda value: value <= limits['maximum_glide_error_fraction'])
            checks[f'{event}_glide_error_fraction'].update(expected_hz=expected, observed_hz=observed)
            start, end = (observed, observed[1:]) if target > source else (observed[1:], observed)
            check(f'{event}_ordered_pitch_steps_hz', [right - left for left, right in zip(start, end)],
                  lambda value: value > 0)
            settled = recording.pitch(event, glide_seconds + 0.12, target, target)
            check(f'{event}_settled_error_cents', [CENTS_PER_OCTAVE * math.log2(settled / target)],
                  lambda value: abs(value) <= limits['maximum_tuning_error_cents'])
            before = recording.rms(event, -0.12, -0.03)
            for position in (0.033, 0.065, 0.105):
                change(f'{event}_legato_level_at_{position * 1000:.0f}_ms_db',
                       recording.rms(event, position - 0.012, position + 0.012), before,
                       lambda value: value >= -limits['maximum_legato_dip_db'])
        high_held = recording.tone(f'{prefix}_up_again', 0.46, 0.58, high)
        preserved(f'{prefix}_after_old_note_off_db', recording.tone(f'{prefix}_old_off', 0.12, 0.25, high), high_held)
        preserved(f'{prefix}_pedal_held_db', recording.tone(f'{prefix}_deferred_off', 0.12, 0.25, high), high_held)
        release = f'{prefix}_pedal_up'
        release_tail(f'{prefix}_pedal_up', release, high, high_held)
        settled = recording.tone(release, 0.32, 0.49, high)
        isolated(f'{prefix}_released_note_db', settled, high_held)
        change(f'{prefix}_quiet_after_pedal_up_db', recording.rms(release, 0.32, 0.49), quiet,
               lambda value: value <= limits['maximum_quiet_change_db'])
    return checks


def cleanup(ports):
    failures = []
    for port in ports.values():
        for channel in range(len(TIMBRE_LABELS)):
            for controller in (SUSTAIN, ALL_SOUND_OFF):
                try:
                    port.short(CONTROL | channel, controller, 0)
                except RuntimeError as error:
                    failures.append(str(error))
    if failures:
        raise RuntimeError('MIDI cleanup failed: ' + ', '.join(failures))


def run(arguments):
    identity = dfu_identity(arguments.dfu_exit.resolve())
    arguments.output.mkdir(parents=True, exist_ok=False)
    midi_ports = dict(din=require_din_port(arguments.din_port), usb=arguments.usb_port)
    metadata = dict(captured_utc=datetime.now(timezone.utc).isoformat(), image=identity,
                    identity_basis='guarded application readback and bootloader-directed exit',
                    capture_rate_hz=SAMPLE_RATE_HZ, midi_ports=midi_ports,
                    mode=arguments.mode, score_limits=SCORE_LIMITS)
    articulation = arguments.mode == 'articulation'
    level_fixture = nrpn_level_fixture() if arguments.mode == 'nrpn' else None
    if level_fixture is not None:
        route, coarse_db, initial_wire, fine_wire = level_fixture
        metadata['midi_map'] = automation_map_identity()
        metadata['level_fixture'] = dict(parameter=NRPN_LEVEL, address=route['address'],
            initial_db=FIXTURE_LEVEL_DB, initial_wire=initial_wire, coarse_db=coarse_db,
            fine_db=FINAL_NRPN_LEVEL_DB, fine_wire=fine_wire, tolerance_db=NRPN_LEVEL_TOLERANCE_DB)
    fixture = fixture_controls() if articulation else fixture_controls(
        'RETRIGGER', 'OFF', attack_seconds=PLAIN_ATTACK_SECONDS)
    metadata['fixture'] = fixture
    glide_seconds = fixture['engine.sub.articulation.portamento_time']['expected_value'] if articulation else 0
    evidence = JsonlEvidence(arguments.output, 'playback', metadata)
    all_takes_passed = [True]
    failure = None
    completed = False
    passed = False
    expected_take_count = 2
    try:
        # Switching re-enumerates USB, so it happens before any port is open.
        usb_audio_setting.select(arguments.usb_port, True)
        with ExitStack() as stack:
            ports = {source: stack.enter_context(MidiPort(name)) for source, name in midi_ports.items()}
            reaper = stack.enter_context(ReaperCapture(arguments))
            try:
                for routing in (('din', 'usb'), ('usb', 'din')):
                    cleanup(ports)
                    stage_fixture(ports, routing, fixture)
                    time.sleep(0.25)
                    def perform(stream):
                        if level_fixture is not None:
                            return play_level_edits(stream, ports, routing, level_fixture)
                        return play(stream, ports, routing, articulation)

                    filename = f'{routing[0]}-a-{routing[1]}-b'
                    recording = Recording(record_take(reaper, filename, perform))
                    recording.align()
                    take = dict(file=filename, routing=dict(zip(TIMBRE_LABELS, routing)),
                                events=recording.events, audio=recording.audio, reaper=reaper.identity,
                                passed=False)
                    take['checks'] = (score_level_edits(recording, level_fixture) if level_fixture is not None
                                      else score(recording, articulation, glide_seconds))
                    take['passed'] = (recording.audio['peak'] < SCORE_LIMITS['maximum_capture_peak']
                                      and all(check['passed'] for check in take['checks'].values()))
                    failures = [name for name, check in take['checks'].items() if not check['passed']]
                    print(f"{filename}: {'PASS' if take['passed'] else 'FAIL'} {', '.join(failures)}", flush=True)
                    evidence.append(take)
                    all_takes_passed[0] = all_takes_passed[0] and take['passed']
            finally:
                cleanup(ports)
    except (OSError, RuntimeError, ValueError) as error:
        failure = str(error)
        raise
    else:
        completed = evidence.record_count == expected_take_count
        passed = completed and all_takes_passed[0]
    finally:
        evidence.finish(dict(completed=completed, take_count=evidence.record_count,
                             expected_take_count=expected_take_count, passed=passed, error=failure))
    return 0 if passed else 1


def add_hardware_arguments(parser, *, require_dfu_exit=True):
    parser.add_argument('--dfu-exit', type=Path, required=require_dfu_exit,
                        help='guarded exit session directory under build/hardware')
    parser.add_argument('--output', type=Path, required=True)
    add_din_port_argument(parser)
    parser.add_argument('--usb-port', default=APPLICATION_PORT)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--mode', choices=('routing', 'articulation', 'nrpn'), default='articulation')
    add_hardware_arguments(parser)
    add_reaper_arguments(parser)
    raise SystemExit(run(parser.parse_args()))
