# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Run a small automatic DWT, MIDI-load and recovery campaign on booted firmware."""
from contextlib import ExitStack
from datetime import datetime, timezone
import os
import time
import uuid

from slate_tools.common.files import JsonlEvidence
from slate_tools.common.paths import HARDWARE_SESSIONS
from slate_tools.device import diagnostic_protocol as protocol
from slate_tools.device import diagnostic_snapshot as snapshot
from slate_tools.device import profile_snapshot, profile_report
from slate_tools.device.midi_transport import MidiPort, POLL_SECONDS, TRANSFER_TIMEOUT_SECONDS
from slate_tools.generation import parameters
from slate_tools.generation.shared_contracts import midi_wire_definition
from slate_tools.images import artifacts

SETTLE_SECONDS = 0.5
NOMINAL_SECONDS = 3
LOAD_SECONDS = 5
DIAGNOSTIC_LOAD_SECONDS = 5
DIAGNOSTIC_POLL_INTERVAL_SECONDS = 0.1
MIDI_PAIR_INTERVAL_SECONDS = 0.004
OVERFLOW_SECONDS = 1
MIDI_RECOVERY_SECONDS = 2.2
AUDIO_RECOVERY_SECONDS = 0.3
NOTE_ON, NOTE_OFF = 0x90, 0x80
CONTROL_CHANGE, PITCH_BEND = 0xb0, 0xe0
SUSTAIN_CONTROLLER = midi_wire_definition()['protocol_controllers']['sustain']
SUSTAIN_HELD_VALUE = 127
BEND_CENTER_MSB = 64
BEND_TEST_MSB_VALUES = (0, BEND_CENTER_MSB, 127)
TEST_NOTE, TEST_VELOCITY = 60, 64
TEST_TIMBRE_NOTE_INTERVAL = 7
TEST_RETRIGGER_NOTE_INTERVAL = 12
DUPLEX_REPLIES = 4
TRANSACTION_LIMIT = 1 << (protocol.DATA_BITS * protocol.INTEGER_BYTES)
PROFILE_WARMUP_SECONDS = 5
PROFILE_REPETITIONS = 3
PROFILE_SECONDS = 3
STACK_SCAN_SETTLE_SECONDS = 0.3
REJECTION_WAIT_SECONDS = 0.05


class Capture:
    def __init__(self, incoming, outgoing, on_observation=None):
        self.incoming, self.outgoing = incoming, outgoing
        self.on_observation = on_observation
        self.transaction = 0
        self.next_pause_transaction = None

    def require_rejection(self, request):
        self.incoming.receive()
        self.outgoing.sysex(request)
        deadline = time.monotonic() + REJECTION_WAIT_SECONDS
        while time.monotonic() < deadline:
            if self.incoming.receive():
                raise RuntimeError('invalid profile request received a response')
            time.sleep(POLL_SECONDS)

    def read(self, operation=protocol.READ_SNAPSHOT, *, on_wait=None, **profile_arguments):
        if operation in protocol.PAUSE_OPERATIONS and self.next_pause_transaction is None:
            self.read()  # A snapshot supplies the replay token.
        self.transaction += 1
        if self.transaction >= TRANSACTION_LIMIT:
            raise RuntimeError("diagnostic transaction limit reached")
        transaction = self.transaction
        if operation in protocol.PAUSE_OPERATIONS:
            if self.next_pause_transaction >= TRANSACTION_LIMIT:
                raise RuntimeError("pause transactions exhausted; reconnect USB")
            transaction = self.next_pause_transaction
        self.incoming.receive()
        self.outgoing.sysex(protocol.request(transaction, operation, **profile_arguments))
        deadline = time.monotonic() + TRANSFER_TIMEOUT_SECONDS
        wire = bytearray()
        while time.monotonic() < deadline:
            if on_wait is not None:
                on_wait()
            for chunk in self.incoming.receive():
                for byte in chunk:
                    if byte == protocol.START:
                        wire.clear()
                    wire.append(byte)
                    if len(wire) > protocol.MAX_WIRE_BYTES:
                        raise RuntimeError("diagnostic frame exceeded bound")
                    if byte == protocol.END:
                        result = protocol.reply(bytes(wire), transaction)
                        if "next_pause_transaction" in result:
                            self.next_pause_transaction = result["next_pause_transaction"]
                        elif operation in protocol.PAUSE_OPERATIONS:
                            self.next_pause_transaction = transaction + 1
                        if self.on_observation is not None:
                            self.on_observation(dict(kind="diagnostic-reply", operation=operation,
                                                     transaction=transaction, value=result))
                        return result
            time.sleep(POLL_SECONDS)
        raise TimeoutError("STM32 diagnostic snapshot was not received")


def send_pair(port):
    for timbre, channel in enumerate(STARTUP_WORKLOAD['routing'].values()):
        note = TEST_NOTE + timbre * TEST_TIMBRE_NOTE_INTERVAL
        port.short(NOTE_ON | (channel - 1), note, TEST_VELOCITY)
        port.short(NOTE_OFF | (channel - 1), note)
    return len(STARTUP_WORKLOAD['routing']) * 2


def reset_campaign_notes(port, channels):
    for channel in channels:
        port.short(CONTROL_CHANGE | channel, SUSTAIN_CONTROLLER, 0)
    for timbre, channel in enumerate(channels):
        seeded_note = TEST_NOTE + timbre * TEST_TIMBRE_NOTE_INTERVAL
        burst_note = seeded_note + TEST_RETRIGGER_NOTE_INTERVAL
        for note in (seeded_note, burst_note):
            port.short(NOTE_OFF | channel, note)
    for channel in channels:
        port.short(PITCH_BEND | channel, 0, BEND_CENTER_MSB)


def delivery_window(before, after, counts):
    check = snapshot.nominal_window(before, after)
    for source, count in counts.items():
        if after[source + "_accepted"] - before[source + "_accepted"] != count:
            check["failures"].append(source + " parsed count differs from sent traffic")
    check["passed"] = not check["failures"]
    return check


def traffic(ports, seconds):
    counts = [0] * len(ports)
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        for index, port in enumerate(ports):
            counts[index] += send_pair(port)
        time.sleep(MIDI_PAIR_INTERVAL_SECONDS)
    return counts


def startup_workload():
    definition, *_ = parameters.inputs()
    defaults = {row['name']: row['defaults']['sub.neutral'] for row in definition['parameters']
                if 'sub.neutral' in row['defaults']}
    receive = next(row['defaults'] for row in definition['parameters'] if row['name'] == 'midi.receive_channel')
    master = next(row['defaults']['startup'] for row in definition['parameters'] if row['name'] == 'output.master_gain')
    return dict(context='sub.neutral', controls=defaults, routing={name: receive[name] for name in ('a', 'b')},
                master_gain_decibels=master,
                verification='Verified running image. A fresh boot supplies the generated defaults. '
                    'Live sound readback is unavailable for this startup campaign. Keep the panel sound controls at their startup values.')


STARTUP_WORKLOAD = startup_workload()


def profile_acceptance(report, active, *, engines=('sub', 'sub')):
    failures = report['check']['failures']
    if report['conversion_fault']:
        failures.append('output conversion recorded a nonfinite or saturation failure')
    foreground_limit = snapshot.service_cycle_ceiling(report['audio']['core_clock_hz'])
    foreground = next(row for row in report['scopes'] if row['name'] == 'foreground')
    if foreground['maximum_cycles'] > foreground_limit:
        failures.append('foreground service exhausted its cycle limit')
    ceiling = 'dual_sub' if all(engine == 'sub' for engine in engines) else 'full_instrument'
    if report['producer']['reference_ceilings'][ceiling]['observed_margin_cycles'] < 0:
        failures.append(f'producer exceeds the {ceiling} ceiling')
    for timbre in range(len(STARTUP_WORKLOAD['routing'])):
        name = 'ab'[timbre]
        if report['groups'] & profile_snapshot.PROFILE['groups']['dsp']:
            for operation in ('pitch_span', 'source', 'utility', 'lowpass', 'envelope_vca'):
                scope = next(row for row in report['scopes'] if row['name'] == name + '_' + operation)
                applicable = engines[timbre] != 'acid' or operation != 'utility'
                if timbre in active and applicable and not scope['processed_frames']:
                    failures.append(name + ' active DSP scope not observed: ' + operation)
                if timbre not in active and scope['processed_frames']:
                    failures.append(name + ' inactive DSP scope still rendering: ' + operation)
    report['check']['passed'] = not failures


def wait_profile_state(capture, epoch, state, on_wait=None):
    deadline = time.monotonic() + TRANSFER_TIMEOUT_SECONDS
    while time.monotonic() < deadline:
        value = capture.read(protocol.PROFILE_STATUS, epoch=epoch, on_wait=on_wait)
        if value['epoch'] != epoch:
            raise RuntimeError('profile epoch changed during workload capture')
        if value['state'] == state:
            return
        time.sleep(POLL_SECONDS)
    raise TimeoutError('profile block boundary did not reach the requested state')


def release_stale_window(capture):
    """Read the profile status, first freezing a window an interrupted run left armed or active."""
    states = profile_snapshot.PROFILE['states']
    status = capture.read(protocol.PROFILE_STATUS)
    if status['state'] in (states.index('idle'), profile_snapshot.FROZEN):
        return status
    print('stopping profile window', status['epoch'], 'left armed or active by an interrupted run', flush=True)
    wait_profile_state(capture, status['epoch'], states.index('active'))
    capture.read(protocol.PROFILE_STOP, epoch=status['epoch'])
    wait_profile_state(capture, status['epoch'], profile_snapshot.FROZEN)
    return capture.read(protocol.PROFILE_STATUS)


def arm_window(capture, status, groups, on_wait=None):
    """Arm a fresh window after `status`, wait until it is active and return its epoch."""
    armed = capture.read(protocol.PROFILE_ARM, epoch=status['epoch'], groups=groups)
    if armed['epoch'] != status['epoch'] + 1 or armed['state'] != profile_snapshot.PROFILE['states'].index('armed'):
        raise RuntimeError('profile did not acknowledge a fresh armed epoch')
    wait_profile_state(capture, armed['epoch'], profile_snapshot.PROFILE['states'].index('active'), on_wait)
    return armed['epoch']


def profile_action(capture, action):
    """Run `action` inside an engine and foreground window. Return its result, the pages and peak cycles by scope."""
    groups = profile_snapshot.PROFILE['groups']
    epoch = arm_window(capture, release_stale_window(capture), groups['engine'] | groups['foreground'])
    try:
        result = action()
    finally:
        capture.read(protocol.PROFILE_STOP, epoch=epoch)
        wait_profile_state(capture, epoch, profile_snapshot.FROZEN)
    pages = [capture.read(protocol.PROFILE_PAGE, epoch=epoch, page=page)
             for page in range(profile_snapshot.CONSTANTS['page_count'])]
    peaks = {scope['name']: row['maximum_cycles']
             for scope, row in zip(profile_snapshot.SCOPES, profile_snapshot.assemble(pages)['statistics'])}
    return result, pages, peaks


def profile_windows(capture, ports, expected_image, result, on_report=None):
    """Exercise verified A/B audio and MIDI with independent profile groups."""
    memory = profile_report.resources()
    startup = STARTUP_WORKLOAD
    channels = [startup['routing'][name] - 1 for name in ('a', 'b')]
    usb = ports[0]
    reports = result['reports']
    selection = profile_snapshot.PROFILE['groups']
    detailed = profile_snapshot.ATTRIBUTION_GROUPS
    cases = [('quiet', ()), ('sustained_a', (0,)), ('sustained_b', (1,)),
             ('sustained_ab', (0, 1)), ('release_a', (1,)), ('release_b', (0,)),
             ('sustain', (0, 1)), ('note_pairs', (0, 1)), ('pitch_bend', (0, 1))]
    schedules = [(name, active, detailed) for name, active in cases]
    schedules += [('note_pairs', (0, 1), group)
                  for _ in range(PROFILE_REPETITIONS)
                  for group in (selection['baseline'], selection['engine'] | selection['foreground'], detailed)]
    try:
        for name, active_timbres, group in schedules:
            reset_campaign_notes(usb, channels)
            time.sleep(PROFILE_WARMUP_SECONDS)
            seeded = (0, 1) if name.startswith('release_') else active_timbres
            for timbre in seeded:
                usb.short(NOTE_ON | channels[timbre], TEST_NOTE + timbre * TEST_TIMBRE_NOTE_INTERVAL, TEST_VELOCITY)
            if name.startswith('release_'):
                time.sleep(SETTLE_SECONDS)
                released = 0 if name == 'release_a' else 1
                usb.short(NOTE_OFF | channels[released], TEST_NOTE + released * TEST_TIMBRE_NOTE_INTERVAL)
            time.sleep(SETTLE_SECONDS)
            if name == 'sustain':
                for timbre, channel in enumerate(channels):
                    usb.short(CONTROL_CHANGE | channel, SUSTAIN_CONTROLLER, SUSTAIN_HELD_VALUE)
                    usb.short(NOTE_OFF | channel, TEST_NOTE + timbre * TEST_TIMBRE_NOTE_INTERVAL)
                time.sleep(SETTLE_SECONDS)
            workload = dict(case=name, seconds=PROFILE_SECONDS, warmup_seconds=PROFILE_WARMUP_SECONDS,
                sources=['usb'], startup=startup, active_timbres=list(active_timbres),
                settings_verified=True,
                midi=dict(note=TEST_NOTE, velocity=TEST_VELOCITY, timbre_note_interval=TEST_TIMBRE_NOTE_INTERVAL,
                    pair_interval_seconds=MIDI_PAIR_INTERVAL_SECONDS,
                    messages_per_tick=(len(channels) * 2 if name == 'note_pairs' else 0),
                    diagnostic_poll_interval_seconds=DIAGNOSTIC_POLL_INTERVAL_SECONDS))
            count, tick = 0, 0
            next_pair = time.monotonic()

            def pump():
                nonlocal next_pair, count, tick
                if time.monotonic() < next_pair:
                    return
                if name == 'note_pairs':
                    for timbre, channel in enumerate(channels):
                        note = TEST_NOTE + timbre * TEST_TIMBRE_NOTE_INTERVAL + TEST_RETRIGGER_NOTE_INTERVAL
                        usb.short(NOTE_ON | channel, note, TEST_VELOCITY)
                        usb.short(NOTE_OFF | channel, note)
                        count += 2
                elif name == 'pitch_bend':
                    for channel in channels:
                        usb.short(PITCH_BEND | channel, 0, BEND_TEST_MSB_VALUES[tick % len(BEND_TEST_MSB_VALUES)])
                        count += 1
                tick += 1
                next_pair = time.monotonic() + MIDI_PAIR_INTERVAL_SECONDS

            def observe(seconds):
                readings = []
                deadline = time.monotonic() + seconds
                next_read = time.monotonic()
                while time.monotonic() < deadline:
                    pump()
                    if time.monotonic() >= next_read:
                        readings.append(capture.read(on_wait=pump))
                        next_read = time.monotonic() + DIAGNOSTIC_POLL_INTERVAL_SECONDS
                    time.sleep(POLL_SECONDS)
                return readings

            previous = release_stale_window(capture)
            for key in ('source_identity_sha256', 'image_digest_sha256'):
                if previous['metadata'][key] != expected_image[key]:
                    raise RuntimeError('running profile image differs from the verified timing image: ' + key)
            inactive = observe(SETTLE_SECONDS)
            time.sleep(SETTLE_SECONDS)
            before = capture.read()
            sent_before = count
            started = datetime.now(timezone.utc).isoformat()
            epoch = arm_window(capture, previous, group, pump)
            active = observe(PROFILE_SECONDS)
            capture.read(protocol.PROFILE_STOP, epoch=epoch, on_wait=pump)
            wait_profile_state(capture, epoch, profile_snapshot.FROZEN, pump)
            sent = dict(usb=count - sent_before)
            time.sleep(SETTLE_SECONDS)
            after = capture.read()
            pages = [capture.read(protocol.PROFILE_PAGE, epoch=epoch, page=page)
                     for page in range(profile_snapshot.CONSTANTS['page_count'])]
            if capture.read(protocol.PROFILE_PAGE, epoch=epoch, page=0) != pages[0]:
                raise RuntimeError('frozen profile page changed on repeated read')
            report = profile_report.make(profile_snapshot.assemble(pages), workload, before, after, memory)
            report.update(captured_utc=started, sent_messages=sent, pages=pages,
                samples=dict(inactive_producer_current_cycles=[row['producer_current_cycles'] for row in inactive],
                             active_producer_current_cycles=[row['producer_current_cycles'] for row in active]),
                check=delivery_window(before, after, sent))
            profile_acceptance(report, active_timbres)
            reports.append(report)
            if on_report is not None:
                on_report(dict(kind="profile-window", report=report))
    finally:
        reset_campaign_notes(usb, channels)
    epoch = reports[-1]['epoch']
    bad_crc = bytearray(protocol.request(0, protocol.PROFILE_STATUS))
    bad_crc[-protocol.TRAILER_BYTES] ^= 1
    for request in (bad_crc,
        protocol.request(0, protocol.PROFILE_PAGE, epoch=epoch - 1),
        protocol.request(0, protocol.PROFILE_PAGE, epoch=epoch, page=profile_snapshot.CONSTANTS['page_count']),
        protocol.request(0, protocol.PROFILE_ARM, epoch=epoch, groups=sum(selection.values()) + 1)):
        capture.require_rejection(request)
    if capture.read(protocol.PROFILE_PAGE, epoch=epoch, page=0) != reports[-1]['pages'][0]:
        raise RuntimeError('invalid request changed the frozen window')
    observer_reports = [row for row in reports if row['workload']['case'] == 'note_pairs']
    result.update(observer_cost=profile_report.observer_cost(observer_reports), malformed_requests_rejected=4,
                  passed=all(row['check']['passed'] for row in reports))


def run(midi_port, din_port):
    if os.name != "nt":
        raise RuntimeError("runtime MIDI capture currently requires Windows WinMM")
    from slate_tools.device import commands
    commands.require_verification(profile='timing')
    directory = HARDWARE_SESSIONS / (datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%SZ") + "-" + uuid.uuid4().hex)
    directory.mkdir(parents=True, exist_ok=False)
    result = dict(usb_port=midi_port, din_port=din_port, snapshots={}, phase_snapshots={}, checks={}, passed=False,
                  expected_image_verification=commands.verification_receipt(profile='timing'))
    expected_image = artifacts.inspection('application', timing=True)['developer_image']
    evidence = JsonlEvidence(directory, 'runtime-campaign', dict(
        campaign='runtime', verification=result['expected_image_verification'], expected_image=expected_image,
        midi_port=midi_port, din_port=din_port, startup_workload=STARTUP_WORKLOAD,
        timing=dict(settle_seconds=SETTLE_SECONDS, nominal_seconds=NOMINAL_SECONDS, load_seconds=LOAD_SECONDS,
                    diagnostic_load_seconds=DIAGNOSTIC_LOAD_SECONDS, profile_seconds=PROFILE_SECONDS,
                    profile_repetitions=PROFILE_REPETITIONS, overflow_seconds=OVERFLOW_SECONDS,
                    audio_recovery_seconds=AUDIO_RECOVERY_SECONDS,
                    midi_recovery_seconds=MIDI_RECOVERY_SECONDS)))
    try:
        with ExitStack() as resources:
            incoming = resources.enter_context(MidiPort(midi_port, incoming=True))
            usb = resources.enter_context(MidiPort(midi_port))
            din = resources.enter_context(MidiPort(din_port)) if din_port is not None else None
            din_incoming = resources.enter_context(MidiPort(din_port, incoming=True)) if din is not None else None
            capture = Capture(incoming, usb, on_observation=evidence.append)
            channels = [STARTUP_WORKLOAD['routing'][name] - 1 for name in ('a', 'b')]
            reset_campaign_notes(usb, channels)
            time.sleep(SETTLE_SECONDS)

            def read(name, operation=protocol.READ_SNAPSHOT):
                value = capture.read(operation)
                destination = result["phase_snapshots"] if operation == protocol.PHASE_SNAPSHOT else result["snapshots"]
                destination[name] = value
                return value

            usb_timing = result['usb_timing'] = {'start': capture.read(protocol.USB_TIMING)}
            before = read("nominal_start")
            result['checks']['startup'] = snapshot.pristine_snapshot(before)
            if not result['checks']['startup']['passed']:
                raise RuntimeError('startup contains unintended faults or losses')
            stack_start = read("phase_start", protocol.PHASE_SNAPSHOT)
            time.sleep(NOMINAL_SECONDS)
            after = read("nominal_end")
            result["checks"]["nominal"] = snapshot.nominal_window(before, after)
            ports = [usb] + ([din] if din else [])
            result["load_messages_sent"] = traffic(ports, LOAD_SECONDS)
            loaded = read("load_end")
            result["checks"]["concurrent_midi"] = delivery_window(
                after, loaded, dict(zip(("usb", "din"), result["load_messages_sent"])))

            # Repeated snapshot transfers exercise USB interrupt bursts and the
            # diagnostic encoder while normal audio and panel work continue.
            polled = result["diagnostic_polling_snapshots"] = [loaded]
            deadline = time.monotonic() + DIAGNOSTIC_LOAD_SECONDS
            while time.monotonic() < deadline:
                time.sleep(DIAGNOSTIC_POLL_INTERVAL_SECONDS)
                polled.append(capture.read())
            result["checks"]["diagnostic_polling"] = snapshot.nominal_window(loaded, polled[-1])

            # Read complete CRC-checked replies on each physical return cable
            # while both inputs continue carrying channel messages.
            result["duplex"] = {}
            captures = [("usb", capture)]
            if din is not None:
                captures.append(("din", Capture(din_incoming, din)))
            for destination, response in captures:
                start = capture.read()
                counts = dict.fromkeys(("usb", "din") if din is not None else ("usb",), 0)
                next_pair = time.monotonic()

                def pump():
                    nonlocal next_pair
                    if time.monotonic() < next_pair:
                        return
                    for source, port in zip(counts, ports):
                        counts[source] += send_pair(port)
                    next_pair = time.monotonic() + MIDI_PAIR_INTERVAL_SECONDS

                replies = [response.read(on_wait=pump) for _ in range(DUPLEX_REPLIES)]
                time.sleep(SETTLE_SECONDS)
                end = capture.read()
                result["duplex"][destination] = dict(start=start, replies=replies, end=end, messages_sent=counts)
                result["checks"][destination + "_duplex"] = delivery_window(start, end, counts)

            usb_timing['loaded'] = capture.read(protocol.USB_TIMING)
            usb_before, usb_after = usb_timing['start'], usb_timing['loaded']
            result['checks']['usb_timing'] = dict(passed=(
                usb_after['usb_irq_samples'] > usb_before['usb_irq_samples'] and
                0 < usb_after['usb_irq_current_cycles'] <= usb_after['usb_irq_maximum_cycles'] and
                usb_after['usb_irq_maximum_cycles'] >= usb_before['usb_irq_maximum_cycles'] and
                usb_after['audio_ring_minimum_frames'] <= usb_before['audio_ring_minimum_frames']))

            result['profiles'] = dict(reports=[], passed=False)
            profile_windows(capture, ports, expected_image, result['profiles'], on_report=evidence.append)
            result['checks']['profiles'] = dict(passed=result['profiles']['passed'])
            for report in result['profiles']['reports']:
                (directory / f"profile-{report['epoch']}.txt").write_text(profile_report.text(report), encoding='utf-8')

            paused = read("audio_pause_start", protocol.PAUSE_AUDIO)
            time.sleep(AUDIO_RECOVERY_SECONDS)
            recovered = read("audio_pause_end")
            result["checks"]["audio_starvation"] = dict(passed=(
                recovered["underrun_frames"] > paused["underrun_frames"] and
                recovered["underrun_episodes"] == paused["underrun_episodes"] + 1 and
                recovered["audio_faults"] == paused["audio_faults"] and
                snapshot.observations_advanced(paused, recovered, "producer")))
            time.sleep(NOMINAL_SECONDS)
            stable = read("audio_recovered")
            result["checks"]["audio_recovery"] = snapshot.nominal_window(recovered, stable)

            for source, port in (("usb", usb), ("din", din)):
                if port is None:
                    continue
                start = read(source + "_overflow_start", protocol.PAUSE_MIDI)
                traffic([port], OVERFLOW_SECONDS)
                time.sleep(MIDI_RECOVERY_SECONDS)
                overflow = read(source + "_overflow_end")
                other = "din" if source == "usb" else "usb"
                result["checks"][source + "_overflow"] = dict(passed=(
                    overflow[source + "_raw_loss"] > start[source + "_raw_loss"] and
                    overflow[source + "_generation"] > start[source + "_generation"] and
                    overflow[other + "_raw_loss"] == start[other + "_raw_loss"] and
                    overflow["underrun_frames"] == start["underrun_frames"] and
                    overflow["audio_faults"] == start["audio_faults"]))
                sent = traffic([port], SETTLE_SECONDS)[0]
                end = read(source + "_recovered")
                result["checks"][source + "_recovery"] = delivery_window(overflow, end, {source: sent})
            read('stack_stop_requested', protocol.STOP_AUDIO)
            try:
                time.sleep(SETTLE_SECONDS)
                stopped = read('stack_stopped_start')
                time.sleep(STACK_SCAN_SETTLE_SECONDS)
                stack_end = read("phase_end", protocol.PHASE_SNAPSHOT)
                stopped_end = read('stack_stopped_end')
                result['checks']['stack_audio_stopped'] = dict(passed=(
                    all(stopped[field] == stopped_end[field] for field in
                        ('dac_samples', 'producer_samples', 'audio_faults', 'underrun_frames'))))
            finally:
                read('stack_resume_requested', protocol.RESUME_AUDIO)
            time.sleep(SETTLE_SECONDS)
            resumed = read('stack_audio_resumed')
            foreground_limit = snapshot.service_cycle_ceiling(
                result['profiles']['reports'][-1]['audio']['core_clock_hz'])
            result['checks']['foreground_service'] = dict(
                passed=resumed['foreground_maximum_cycles'] <= foreground_limit,
                observed_cycles=resumed['foreground_maximum_cycles'], ceiling_cycles=foreground_limit)
            result['checks']['stack_audio_resumed'] = dict(passed=(
                snapshot.observations_advanced(stopped_end, resumed, 'producer') and
                snapshot.observations_advanced(stopped_end, resumed, 'dac') and
                all(stopped_end[field] == resumed[field] for field in snapshot.NOMINAL_ERRORS)))
            result["checks"]["stack_high_water"] = snapshot.stack_window(stack_start, stack_end)
            result["passed"] = all(check["passed"] for check in result["checks"].values())
            result["limitations"] = ["No automated analog audio or physical panel actuation measurement.",
                "Cycle maxima are worst observed since boot; deltas describe each observation window.",
                "Stack usage is an observed watermark bound for this timing-image workload; unexercised paths are not qualified."]
            if din is None:
                result["limitations"].append("DIN not tested: no DIN input/output port selected.")
    except (OSError, ValueError, RuntimeError) as error:
        result["error"] = str(error)
    finally:
        evidence.finish(dict(campaign='runtime', metadata=evidence.metadata_path.name,
            observations=evidence.observations_path.name, observation_count=evidence.record_count,
            passed=result['passed'], checks={name: check['passed'] for name, check in result['checks'].items()},
            profile_window_count=len(result.get('profiles', {}).get('reports', [])),
            observer_cost=result.get('profiles', {}).get('observer_cost'),
            malformed_requests_rejected=result.get('profiles', {}).get('malformed_requests_rejected'),
            limitations=result.get('limitations', []), error=result.get('error')))
    print(f"{'PASS' if result['passed'] else 'FAIL'} runtime campaign: {evidence.summary_path}", flush=True)
    return 0 if result["passed"] else 1
