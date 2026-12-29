# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Exercise fixed SUB control fixtures through the production MIDI/producer path."""
from contextlib import ExitStack
from datetime import datetime, timezone
import math
import time
import uuid

from slate_tools.common.files import JsonlEvidence
from slate_tools.common.paths import HARDWARE_SESSIONS
from slate_tools.device import commands
from slate_tools.device import diagnostic_protocol as protocol
from slate_tools.device import diagnostic_snapshot as health
from slate_tools.device import profile_snapshot, profile_report
from slate_tools.device.midi_transport import APPLICATION_PORT
from slate_tools.device.parameter_controls import parameter_catalog, scalar_bits, set_value
from slate_tools.generation.parameters import inputs
from slate_tools.device.runtime_campaign import (
    STARTUP_WORKLOAD, Capture, arm_window, profile_acceptance, release_stale_window, wait_profile_state)
from slate_tools.device.midi_transport import MidiPort, TRANSFER_TIMEOUT_SECONDS
from slate_tools.generation.parameter_validation import MIDI_CC_COUNT, float32, validate_editor_scales
from slate_tools.images import artifacts

HEALTH_INTERVAL_SECONDS = 10
POLL_SECONDS = 0.002
CLOCK_POLL_SECONDS = 0.0005
OPTIMIZATION_TARGET_CYCLES = 50000
SETTLE_SECONDS = 0.6
WARMUP_SECONDS = 5
FIXTURE_TIMEOUT_SECONDS = 5
WINDOW_SECONDS = 20
MAXIMUM_SECONDS = 60
ATTRIBUTION_SECONDS = 3
CHANNEL = 0
SEED_NOTE = 60
RETARGET_NOTE = 72
VELOCITY = 64
BURST_INTERVAL_SECONDS = 0.1
CONTROL_INTERVAL_SECONDS = 1
SOUND_CC_INTERVAL_SECONDS = 0.05
SOUND_CC_CASES = {'representative_cc': 'representative', 'maximum_cc': 'maximum'}
SOUND_CC_WIRES = {
    'engine.sub.articulation.transition': (0, MIDI_CC_COUNT - 1),
    'engine.sub.articulation.portamento_mode': (0, MIDI_CC_COUNT - 1),
    'engine.sub.articulation.portamento_time': (1, 5),
    'env.amp.attack.duration': (3, 14),
}
BEND_INTERVAL_SECONDS = 0.5
RESTART_INTERVAL_SECONDS = 4
RELEASE_SECONDS = 0.1
MAXIMUM_TEMPO_BPM = 300
REPRESENTATIVE_TEMPO_BPM = 120
FASTEST_WHOLE_NOTE_DIVISION = 96
REPRESENTATIVE_WHOLE_NOTE_DIVISION = 16
SECONDS_PER_MINUTE = 60
QUARTERS_PER_WHOLE_NOTE = 4
PHRASE_NOTES = (60, 67, 72, 69, 64, 67, 62, 65)
WORKLOAD_NOTES = tuple(sorted({SEED_NOTE, RETARGET_NOTE, *PHRASE_NOTES}))
FIXTURES = ('steady', 'full_open', 'full_low', 'alternate')
CASES = ('quiet', 'first_note', 'steady', 'full_open', 'full_low', 'alternate',
         'note_pairs', 'controls', 'release_retrigger', 'representative', 'maximum', *SOUND_CC_CASES)


def sound_cc_probes():
    catalog = parameter_catalog()
    definition, _ = inputs()
    scales = validate_editor_scales(definition['editor_scales'])
    limit = MIDI_CC_COUNT - 1
    result = []
    for name, wires in SOUND_CC_WIRES.items():
        parameter, record = catalog[name]
        mode = record['midi'].get('cc_projection', {})
        controller = mode.get('controller', record['midi']['cc'][0])
        codes = []
        for wire in wires:
            if mode.get('kind') == 'switch':
                value = mode['off' if wire < MIDI_CC_COUNT // 2 else 'on']
            elif mode.get('kind') == 'editor_scale':
                positions = scales[record['law']['editor_scale']]
                value = positions[(wire * (len(positions) - 1) + limit // 2) // limit]
            else:
                low, high = (record['native'][bound] for bound in ('min', 'max'))
                value = float32(low + float32(wire / limit) * (high - low))
            codes.append(dict(controller=controller, wire=wire, parameter=parameter,
                              expected_bits=scalar_bits(record, value), expected_value=value))
        result.append(tuple(codes))
    return tuple(result)


def check_identity(status, expected):
    for key in ('source_identity_sha256', 'image_digest_sha256'):
        if status['metadata'][key] != expected[key]:
            raise RuntimeError('running workload image differs from verified image: ' + key)


def capture_window(capture, expected, workload, seconds, groups, memory, tick, *, clock_paced=False,
                   observe=None, paced_observer=None):
    """Keep one full-duration frozen window; score health in bounded intervals.

    tick(elapsed_seconds) sends the next bounded batch and returns parsed-message
    expectations by physical port. It does not synthesize or inject kernel actions.
    """
    if not math.isfinite(seconds) or not 0 < seconds <= MAXIMUM_SECONDS:
        raise ValueError('capture duration must be finite and within the maximum workload duration')
    status = release_stale_window(capture)
    check_identity(status, expected)
    phase_before = capture.read(protocol.PHASE_SNAPSHOT)
    before = capture.read()
    observations = [before]
    epoch = arm_window(capture, status, groups)
    sent = {'usb': 0, 'din': 0}
    started = time.monotonic()
    next_health = started + HEALTH_INTERVAL_SECONDS

    def pump():
        elapsed = time.monotonic() - started
        if elapsed >= seconds:
            return
        for port, count in tick(elapsed).items():
            sent[port] += count

    while time.monotonic() - started < seconds:
        pump()
        if observe is not None:
            observe(time.monotonic() - started)
        if paced_observer is not None:
            paced_observer(time.monotonic() - started, pump)
        if time.monotonic() >= next_health:
            observations.append(capture.read(on_wait=pump if clock_paced else None))
            next_health = time.monotonic() + HEALTH_INTERVAL_SECONDS
        time.sleep(CLOCK_POLL_SECONDS if clock_paced else POLL_SECONDS)
    capture.read(protocol.PROFILE_STOP, epoch=epoch)
    wait_profile_state(capture, epoch, profile_snapshot.FROZEN)
    # End the health interval before page transfer, which is outside the window.
    observations.append(capture.read())
    phase_after = capture.read(protocol.PHASE_SNAPSHOT)
    pages = [capture.read(protocol.PROFILE_PAGE, epoch=epoch, page=index)
             for index in range(profile_snapshot.CONSTANTS['page_count'])]
    if capture.read(protocol.PROFILE_PAGE, epoch=epoch, page=0) != pages[0]:
        raise RuntimeError('frozen profile page changed on repeated read')
    report = profile_report.make(profile_snapshot.assemble(pages), workload,
                                before, observations[-1], memory)
    stack = health.stack_window(phase_before, phase_after)
    output_safety = health.output_safety_window(phase_before, phase_after)
    failures = [*stack['failures'], *output_safety['failures']]
    for index, (left, right) in enumerate(zip(observations, observations[1:])):
        failures.extend(f'health interval {index}: {failure}'
                        for failure in health.nominal_window(left, right)['failures'])
    parsed = {port: observations[-1][port + '_accepted'] - before[port + '_accepted']
              for port in sent}
    for port in sent:
        if parsed[port] != sent[port]:
            failures.append(port + ' parsed message count differs from submitted count')
    report.update(pages=pages, health_observations=observations, sent_messages=sent,
                  parsed_messages=parsed, check=dict(passed=not failures, failures=failures),
                  phase_snapshots=dict(before=phase_before, after=phase_after),
                  stack=stack, output_safety=output_safety,
                  optimization_target=dict(cycles=OPTIMIZATION_TARGET_CYCLES,
                      achieved=report['producer']['average_cycles'] <= OPTIMIZATION_TARGET_CYCLES))
    return report


def operation(name):
    return protocol.FORMAT['operations']['workload_' + name]


def apply_fixture(capture, name, timbre_mask=3):
    capture.read(operation(name))
    deadline = time.monotonic() + FIXTURE_TIMEOUT_SECONDS
    while time.monotonic() < deadline:
        status = capture.read(operation('status'))
        if fixture_applied(status, name, timbre_mask):
            return status
        time.sleep(POLL_SECONDS)
    raise RuntimeError('target fixture did not become active: ' + name)


def fixture_applied(status, name, timbre_mask=3):
    # The target compares all active generated values, not merely a staged ID.
    if status['failure_code']:
        raise RuntimeError('target fixture failed: ' + str(status))
    return (status['requested_selector'] == operation(name) and
            status['staged_timbre_mask'] == timbre_mask and
            status['exact_active_values_match_mask'] == timbre_mask and
            status['receive_channel_match_mask'] & timbre_mask == timbre_mask)


def select_direct_note_path(capture):
    """Route MIDI notes directly to both timbres regardless of the device's prior sequencer state."""
    catalog = parameter_catalog(include_system=True)
    for timbre in range(len(STARTUP_WORKLOAD['routing'])):
        set_value(capture, catalog, 'linear.mode', 'off', timbre=timbre)


def release_workload_notes(port):
    from slate_tools.generation.shared_contracts import midi_wire_definition
    port.short(0xb0 | CHANNEL, midi_wire_definition()['protocol_controllers']['sustain'], 0)
    for note in WORKLOAD_NOTES:
        port.short(0x80 | CHANNEL, note)
    port.short(0xe0 | CHANNEL, 0, 64)


def quiet(capture, ports):
    fields = [source + '_accepted' for source, _ in ports]
    try:
        before = capture.read()
    finally:
        failures = []
        for source, port in ports:
            try:
                release_workload_notes(port)
            except (OSError, RuntimeError) as error:
                failures.append(f'{source} note cleanup failed: {error}')
        if failures:
            raise RuntimeError(', '.join(failures))
    messages_per_port = len(WORKLOAD_NOTES) + 2  # Pedal up, note offs, centered bend.
    time.sleep(SETTLE_SECONDS)
    deadline = time.monotonic() + TRANSFER_TIMEOUT_SECONDS
    while time.monotonic() < deadline:
        status = capture.read()
        if (all(status[field] - before[field] >= messages_per_port for field in fields) and
                all(health.timbre_held_count(status, timbre) == 0 for timbre in ('a', 'b'))):
            return status
        time.sleep(POLL_SECONDS)
    raise RuntimeError('SUB workload cleanup did not confirm MIDI delivery and zero held notes')


class Traffic:
    """Host MIDI schedule; target timestamps and admitted offsets remain evidence."""
    def __init__(self, port, capture, case, source):
        self.port, self.capture, self.case, self.source = port, capture, case, source
        self.phrase_case = SOUND_CC_CASES.get(case, case)
        self.sound_cc = sound_cc_probes() if case in SOUND_CC_CASES else ()
        self.sent_cc = {}
        self.next_burst = self.next_control = self.next_bend = 0
        self.next_release = 0 if case == 'release_retrigger' else RESTART_INTERVAL_SECONDS
        self.restart = None
        self.control_index = self.bend_index = 0
        self.readbacks = []
        self.started = False
        self.phrase_index = 0
        self.note = SEED_NOTE
        tempo, division = ((MAXIMUM_TEMPO_BPM, FASTEST_WHOLE_NOTE_DIVISION)
                           if self.phrase_case == 'maximum' else
                           (REPRESENTATIVE_TEMPO_BPM, REPRESENTATIVE_WHOLE_NOTE_DIVISION))
        self.step_seconds = SECONDS_PER_MINUTE * QUARTERS_PER_WHOLE_NOTE / (tempo * division)
        self.next_step = self.step_seconds

    def __call__(self, elapsed):
        sent = 0
        if self.case == 'first_note' and not self.started:
            self.port.short(0x90 | CHANNEL, SEED_NOTE, VELOCITY)
            self.started = True
            sent += 1
        if self.case == 'note_pairs' and elapsed >= self.next_burst:
            self.port.short(0x90 | CHANNEL, RETARGET_NOTE, VELOCITY)
            self.port.short(0x80 | CHANNEL, RETARGET_NOTE)
            sent += 2
            self.next_burst = elapsed + BURST_INTERVAL_SECONDS
        if self.phrase_case in ('representative', 'maximum') and elapsed >= self.next_step:
            # Replace the sounding note at the boundary. Alternate the order
            # to exercise both release/re-entry and held-note replacement.
            next_note = PHRASE_NOTES[(self.phrase_index + 1) % len(PHRASE_NOTES)]
            if self.phrase_index % 2 == 0:
                self.port.short(0x80 | CHANNEL, self.note)
                self.port.short(0x90 | CHANNEL, next_note, VELOCITY)
            else:
                self.port.short(0x90 | CHANNEL, next_note, VELOCITY)
                self.port.short(0x80 | CHANNEL, self.note)
            self.note = next_note
            self.phrase_index += 1
            self.next_step += self.step_seconds
            sent += 2
        if self.sound_cc and elapsed >= self.next_control:
            choices = self.sound_cc[self.control_index % len(self.sound_cc)]
            edit = choices[self.control_index // len(self.sound_cc) % len(choices)]
            self.port.short(0xb0 | CHANNEL, edit['controller'], edit['wire'])
            self.sent_cc[edit['parameter']] = edit
            self.control_index += 1
            self.next_control = elapsed + SOUND_CC_INTERVAL_SECONDS
            sent += 1
        elif self.case in ('controls', 'maximum') and elapsed >= self.next_control:
            name = ('full_low', 'alternate', 'full_open')[self.control_index % 3]
            self.readbacks.append(dict(elapsed_seconds=elapsed, fixture=name,
                                       status=apply_fixture(self.capture, name)))
            self.control_index += 1
            self.next_control = elapsed + CONTROL_INTERVAL_SECONDS
        if self.phrase_case in ('representative', 'maximum') and elapsed >= self.next_bend:
            value = (0, 127, 64, 64)[self.bend_index % 4]
            self.port.short(0xe0 | CHANNEL, 0, value)
            self.bend_index += 1
            sent += 1
            self.next_bend = elapsed + BEND_INTERVAL_SECONDS
        if self.case == 'release_retrigger':
            if elapsed >= self.next_release:
                self.port.short(0x80 | CHANNEL, SEED_NOTE)
                self.restart = elapsed + RELEASE_SECONDS
                self.next_release = elapsed + RESTART_INTERVAL_SECONDS
                sent += 1
            if self.restart is not None and elapsed >= self.restart:
                self.port.short(0x90 | CHANNEL, SEED_NOTE, VELOCITY)
                self.restart = None
                sent += 1
        return {self.source: sent}

    def sound_cc_readback(self, report):
        if not self.sound_cc:
            return
        failures = report['check']['failures']
        if len(self.sent_cc) != len(self.sound_cc):
            failures.append('sound CC schedule did not exercise every generated binding')
        report['sound_cc'] = dict(sent=self.control_index, final_readbacks=[])
        for parameter, edit in self.sent_cc.items():
            for timbre in (0, 1):
                reply = self.capture.read(protocol.PARAMETER_READ, timbre=timbre, parameter=parameter)
                report['sound_cc']['final_readbacks'].append(dict(edit, timbre=timbre, readback=reply))
                if reply['result'] or reply['value_bits'] != edit['expected_bits']:
                    failures.append(f'sound CC {edit["controller"]} did not publish to timbre {timbre}')


def run(midi_port=APPLICATION_PORT, din_port=None, seconds=None, cases=None, *, hot_path=None):
    commands.require_verification(profile='timing')
    directory = HARDWARE_SESSIONS / (datetime.now(timezone.utc).strftime('%Y%m%dT%H%M%SZ')
                                           + '-sub-' + uuid.uuid4().hex)
    directory.mkdir(parents=True)
    expected = artifacts.inspection('application', timing=True)['developer_image']
    memory = profile_report.resources()
    result = dict(reports=[], passed=False, verification=commands.verification_receipt(profile='timing'),
                  qualification=False, limitations=[
                      'Host USB scheduling does not guarantee sample offsets; retained witnesses are authoritative.',
                      'Independent A/B routing, legato/glide and panel edits require operator observation.',
                      'No automated physical panel or analog audio observation.',
                      'Normal-image functional qualification is separate.'])
    selected = cases or CASES
    if any(case not in CASES for case in selected):
        raise ValueError('unsupported SUB workload case')
    profile_groups = profile_snapshot.PROFILE['groups']
    baseline = profile_groups['baseline']
    detailed = (baseline, profile_snapshot.ATTRIBUTION_GROUPS)
    if hot_path:
        detailed += (profile_snapshot.ATTRIBUTION_GROUPS | profile_groups[f'{hot_path}_detail'],)
    evidence = JsonlEvidence(directory, 'sub-workloads', dict(
        campaign='sub-workloads', verification=result['verification'], expected_image=expected,
        midi_port=midi_port, din_port=din_port, seconds=seconds, selected_cases=selected,
        hot_path=hot_path, groups=detailed,
        defaults=dict(warmup_seconds=WARMUP_SECONDS, settle_seconds=SETTLE_SECONDS,
                      window_seconds=WINDOW_SECONDS, maximum_seconds=MAXIMUM_SECONDS,
                      attribution_seconds=ATTRIBUTION_SECONDS, representative_tempo_bpm=REPRESENTATIVE_TEMPO_BPM,
                      maximum_tempo_bpm=MAXIMUM_TEMPO_BPM,
                      representative_division=REPRESENTATIVE_WHOLE_NOTE_DIVISION,
                      maximum_division=FASTEST_WHOLE_NOTE_DIVISION)))
    try:
        with ExitStack() as stack:
            incoming = stack.enter_context(MidiPort(midi_port, incoming=True))
            usb = stack.enter_context(MidiPort(midi_port))
            ports = [('usb', usb)]
            if din_port:
                ports.append(('din', stack.enter_context(MidiPort(din_port))))
            capture = Capture(incoming, usb)
            check_identity(capture.read(protocol.PROFILE_STATUS), expected)
            select_direct_note_path(capture)
            try:
                for source, port in ports:
                    for case in selected:
                        phrase_case = SOUND_CC_CASES.get(case, case)
                        long_run = seconds is None and phrase_case in ('representative', 'maximum')
                        for groups in ((baseline,) if long_run else detailed):
                            setup_before = quiet(capture, ports)
                            fixture = 'alternate' if case in SOUND_CC_CASES else (case if case in FIXTURES else 'full_open')
                            if case == 'quiet' and hot_path == 'runtime':
                                fixture = 'neutral'
                            readback = apply_fixture(capture, fixture)
                            if case not in ('quiet', 'first_note'):
                                port.short(0x90 | CHANNEL, SEED_NOTE, VELOCITY)
                            time.sleep(WARMUP_SECONDS)
                            setup_after = capture.read()
                            duration = seconds if seconds is not None else {
                                'maximum': WINDOW_SECONDS,
                                'representative': WINDOW_SECONDS}.get(phrase_case, ATTRIBUTION_SECONDS)
                            workload = dict(case=case, fixture=fixture, source=source,
                                seconds=duration, warmup_seconds=WARMUP_SECONDS,
                                settings_verified=True, receive_channels=[1, 1],
                                seed_note=SEED_NOTE, retarget_note=RETARGET_NOTE, velocity=VELOCITY,
                                tempo_bpm={'representative': REPRESENTATIVE_TEMPO_BPM,
                                           'maximum': MAXIMUM_TEMPO_BPM}.get(phrase_case),
                                whole_note_division={'representative': REPRESENTATIVE_WHOLE_NOTE_DIVISION,
                                                     'maximum': FASTEST_WHOLE_NOTE_DIVISION}.get(phrase_case),
                                phrase=PHRASE_NOTES if phrase_case in ('representative', 'maximum') else None,
                                control_interval_seconds=(SOUND_CC_INTERVAL_SECONDS if case in SOUND_CC_CASES
                                                          else CONTROL_INTERVAL_SECONDS),
                                intermediate=not long_run)
                            traffic = Traffic(port, capture, case, source)
                            report = capture_window(capture, expected, workload, duration, groups, memory, traffic)
                            traffic.sound_cc_readback(report)
                            report.update(fixture_readback=readback, control_readbacks=traffic.readbacks,
                                setup_health=dict(before=setup_before, after=setup_after,
                                    check=health.nominal_window(setup_before, setup_after)))
                            profile_acceptance(report, () if case == 'quiet' else (0, 1))
                            result['reports'].append(report)
                            evidence.append(dict(kind='workload', report=report))
                            (directory / f'{source}-{case}-{groups}.txt').write_text(
                                profile_report.text(report), encoding='utf-8')
                            print(source, case, groups, report['producer'], report['check'], flush=True)
            finally:
                try:
                    try:
                        quiet(capture, ports)
                    finally:
                        state = capture.read(protocol.PROFILE_STATUS)
                        if state['state'] == profile_snapshot.PROFILE['states'].index('active'):
                            capture.read(protocol.PROFILE_STOP, epoch=state['epoch'])
                        apply_fixture(capture, 'neutral')
                except (OSError, RuntimeError, ValueError, TimeoutError) as error:
                    result['cleanup_error'] = str(error)
        result['passed'] = all(row['check']['passed'] and row['setup_health']['check']['passed']
                               for row in result['reports']) and 'cleanup_error' not in result
    except (OSError, RuntimeError, ValueError, TimeoutError) as error:
        result['error'] = str(error)
    finally:
        result['optimization_target_achieved'] = bool(result['reports']) and all(
            report['optimization_target']['achieved'] for report in result['reports']
            if report['groups'] == baseline)
        evidence.finish(dict(campaign='sub-workloads', metadata=evidence.metadata_path.name,
            observations=evidence.observations_path.name, observation_count=len(result['reports']),
            passed=result['passed'], optimization_target_achieved=result['optimization_target_achieved'],
            error=result.get('error'), cleanup_error=result.get('cleanup_error')))
    print('SUB target workload evidence:', evidence.summary_path, flush=True)
    return 0 if result['passed'] else 1
