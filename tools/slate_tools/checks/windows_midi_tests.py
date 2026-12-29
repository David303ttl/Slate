# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""WinMM resource ownership and failure cleanup using the real ctypes adapter."""
import ctypes as c
import hashlib
import json
import math
from pathlib import Path
from tempfile import TemporaryDirectory
from types import SimpleNamespace
from unittest.mock import Mock, patch
import wave

from slate_tools.device import windows_midi as midi


class Function:
    def __init__(self, call):
        self.call = call

    def __call__(self, *arguments):
        return self.call(*arguments)


class Driver:
    def __init__(self):
        self.calls = []
        self.failures = {}
        self.names = ['Slate']
        self.complete = True
        self.prepared = set()
        for prefix in ('midiIn', 'midiOut'):
            for suffix in ('GetNumDevs', 'GetDevCapsW', 'Open', 'PrepareHeader', 'UnprepareHeader', 'AddBuffer', 'LongMsg', 'Reset', 'Close', 'Start', 'Stop', 'ShortMsg'):
                name = prefix + suffix
                setattr(self, name, Function(lambda *args, name=name: self.invoke(name, args)))

    def invoke(self, name, args):
        self.calls.append(name)
        failure = self.failures.get(name, 0)
        if isinstance(failure, list):
            failure = failure.pop(0) if failure else 0
        if failure:
            return failure
        if name.endswith('GetNumDevs'):
            return len(self.names)
        if name.endswith('GetDevCapsW'):
            args[1]._obj.name = self.names[args[0]]
        elif name.endswith('Open'):
            args[0]._obj.value = 1
        elif name.endswith('UnprepareHeader'):
            self.prepared.discard(c.addressof(args[1]._obj))
        elif name.endswith('PrepareHeader'):
            self.prepared.add(c.addressof(args[1]._obj))
        elif name.endswith('LongMsg') and self.complete:
            args[1]._obj.flags |= midi.HEADER_DONE
        elif name.endswith('AddBuffer'):
            args[1]._obj.flags = 0
        elif name.endswith('Close'):
            assert not self.prepared
        return 0


def fails(action, kind=RuntimeError):
    try:
        action()
    except kind as error:
        return error
    raise AssertionError('WinMM failure was not reported')


def check_reaper_audio_configuration():
    from slate_tools.device.reaper_capture import AUDIO_ASIO, AUDIO_DUMMY, AUDIO_PROFILE, audio_configuration
    other = {'audioconfig': {'mode': '5', 'wasapi_srate': '44100'}}
    asio = {'audioconfig': {'mode': '3', 'asio_driver_name': '"Studio ASIO"', 'asio_srate': '44100'}}
    for profile in ({}, other, asio):
        settings, driver = audio_configuration(profile, AUDIO_DUMMY)
        assert settings['mode'] == '4' and settings['dummy_srate'] == '48000' and driver == ''
    settings, driver = audio_configuration(other, AUDIO_PROFILE)
    assert settings['mode'] == '5' and settings['wasapi_srate'] == '48000' and driver == ''
    for selection in (AUDIO_PROFILE, AUDIO_ASIO):
        settings, driver = audio_configuration(asio, selection)
        assert settings['asio_srate'] == '48000' and settings['asio_srate_use'] == '1' and driver == 'Studio ASIO'
    for profile, selection in (({}, AUDIO_PROFILE), ({}, AUDIO_ASIO), (other, AUDIO_ASIO)):
        try:
            audio_configuration(profile, selection)
        except RuntimeError as error:
            assert '--audio dummy' in str(error)
        else:
            raise AssertionError('REAPER runners admitted an unavailable audio device')


def check_sequencer_reaper():
    from contextlib import nullcontext
    from qualify_sequencer_reaper import (
        AUDIO_SCENARIOS, CAPTURE_MODULE, CAPTURE_PREROLL_SECONDS, CAPTURE_TAIL_SECONDS,
        ENGINE_MIXES, EXPECTED_DEFAULT_TAKES, MIDI_CLOCK_PACING_RECOVERY_SECONDS,
        PLAYBACK_SECONDS, ReaperCapture,
        SEMANTIC_CASES, START, STOP, NOTE_ON, host_capture_dropout, playback_events, score_audio,
        score_existing, semantic_take_plan, timed_semantic_playback,
    )
    from measure_linear import USB_AUDIO_COVERAGE_FAILURE
    from slate_tools.common.paths import MIDI_MAP, ROOT
    from slate_tools.device.sequencer_audio import (
        CHANNEL_COUNT, SAMPLE_RATE_HZ,
        IDENTITY_PITCH_SHAPE,
        MIDI_CLOCKS_PER_QUARTER,
        MIDI_CLOCK_STATUS,
        SECONDS_PER_MINUTE,
        _clock_probe,
        expected_timeline,
        score_pitch_shape,
    )
    assert host_capture_dropout({"timing_checks": {"failures": [USB_AUDIO_COVERAGE_FAILURE]}})
    assert not host_capture_dropout({"timing_checks": {"failures": []}})
    assert not host_capture_dropout({"timing_checks": {"failures": [
        USB_AUDIO_COVERAGE_FAILURE, "USB Audio discontinuity or endpoint fault during the workload"]}})

    class Process:
        pid = 123

        def poll(self):
            return 0

    with TemporaryDirectory(prefix='slate-sequencer-reaper-test-') as temporary:
        root = Path(temporary)
        output = root / 'take'
        output.mkdir()
        executable = root / 'reaper.exe'
        executable.write_bytes(b'external REAPER executable')
        configuration = root / 'reaper.ini'
        configuration.write_text(
            '[reaper]\nlastversion=7.26\nvstpath64=C:/VST3\n[audioconfig]\nmode=3\nasio_driver_name="Studio ASIO"\n',
            encoding='utf-8')
        for name in ('reaper-reginfo2.ini', 'reaper-vstplugins64.ini', 'reaper-vstshells64.ini'):
            configuration.with_name(name).write_bytes(b'Other.vst3=1\r\nSlate_Capture.vst3=2\r\n')
        project = root / 'project.rpp'
        project.write_text('Slate project fixture', encoding='utf-8')
        bundle = root / 'distribution' / 'Slate Capture.vst3'
        module = bundle / CAPTURE_MODULE
        module.parent.mkdir(parents=True)
        module.write_bytes(b'published Slate Capture')
        arguments = SimpleNamespace(output=output, reaper=executable, reaper_config=configuration,
                                    project=project, audio='asio')
        with (patch('slate_tools.device.reaper_capture.CAPTURE_BUNDLE', bundle),
              patch('slate_tools.device.reaper_capture.powershell_output', return_value=['452']) as orphans,
              patch('slate_tools.device.reaper_capture.subprocess.Popen', return_value=Process()) as launch):
            reaper = ReaperCapture(arguments)
        assert 'slate-sequencer-reaper-' in orphans.call_args.args[0] and 'Stop-Process' in orphans.call_args.args[0]
        command = launch.call_args.args[0]
        preferences = Path(command[command.index('-cfgfile') + 1])
        settings = preferences.read_text(encoding='utf-8')
        assert launch.call_args.kwargs['env']['SLATE_REAPER_DEVICE'] == 'Studio ASIO'
        assert 'audiocloseinactive=0' in settings and 'mode=3' in settings and 'asio_srate=48000' in settings
        check_reaper_audio_configuration()
        assert '[reaper]\n' in settings and 'midiouts=0' in settings and f'vstpath64=C:/VST3;{bundle.parent}' in settings
        assert (preferences.parent / 'reaper-vstplugins64.ini').read_bytes() == b'Other.vst3=1\r\n'
        reaper.wait = lambda _seconds: 'ready 7.26/x64'
        with patch('slate_tools.device.reaper_capture.loaded_capture_module', return_value=configuration):
            try:
                reaper.start()
            except RuntimeError as error:
                assert 'different Slate Capture binary' in str(error)
            else:
                raise AssertionError('REAPER admitted a different Slate Capture binary')
        with patch('slate_tools.device.reaper_capture.loaded_capture_module', return_value=module):
            assert reaper.start()['executable']['version'] == '7.26/x64'
        assert reaper.identity['capture_plugin']['path'] == str(module)
        assert reaper.identity['capture_plugin']['loaded_path'] == str(module)
        reaper.close()
        assert not preferences.parent.exists()
        assert (output / 'audio').is_dir() and not list(output.rglob('*.rpp'))

        seconds = CAPTURE_PREROLL_SECONDS + PLAYBACK_SECONDS + CAPTURE_TAIL_SECONDS
        frames = round(seconds * SAMPLE_RATE_HZ)
        path = root / 'capture.wav'
        samples = bytearray()
        for frame in range(frames):
            elapsed = frame / SAMPLE_RATE_HZ
            active = CAPTURE_PREROLL_SECONDS <= elapsed < CAPTURE_PREROLL_SECONDS + PLAYBACK_SECONDS
            value = round(0.2 * 32767 * math.sin(math.tau * 220 * elapsed)) if active else 0
            samples.extend(value.to_bytes(2, 'little', signed=True) * CHANNEL_COUNT)
        with wave.open(str(path), 'wb') as stream:
            stream.setnchannels(CHANNEL_COUNT)
            stream.setsampwidth(2)
            stream.setframerate(SAMPLE_RATE_HZ)
            stream.writeframes(samples)
        assert score_audio(path)['passed']
        capture = path.read_bytes()
        path.write_bytes(capture[:44] + bytes(len(capture) - 44))
        with wave.open(str(path), 'rb') as stream:
            assert stream.getnframes() == frames
        assert not score_audio(path)['passed']

        def rescore(name, source_report):
            source, offline = root / f'{name}.json', root / f'{name}-offline'
            source.write_text(json.dumps(source_report), encoding='utf-8')
            result = score_existing(SimpleNamespace(score_existing=source, output=offline))
            rescored = json.loads((offline / 'sequencer-reaper.json').read_text(encoding='utf-8'))
            assert rescored['passed'] == (result == 0)
            return rescored

        def workload(digest):
            return dict(mode='modulation', cases=[dict(label='capture', audio=dict(path=str(path), sha256=digest))])

        assert not rescore('silent', workload(hashlib.sha256(path.read_bytes()).hexdigest()))['passed']
        path.write_bytes(capture)
        assert rescore('audible', workload(hashlib.sha256(capture).hexdigest()))['passed']
        assert 'differs from the recorded capture' in rescore('replaced', workload('0' * 64))['error']
        pitched = ROOT / 'tests/fixtures/sequencer_audio/valid_reference.wav'
        shaped = score_pitch_shape(pitched, pitched, IDENTITY_PITCH_SHAPE, 0.0, PLAYBACK_SECONDS)
        assert rescore('pitch', dict(mode='direct-pitch-shape', cases=[dict(label='held', **shaped)]))['passed']

    for scenario in AUDIO_SCENARIOS:
        events = playback_events(scenario)
        assert events[0][1] == START and events[-1][1] == STOP
        assert all(left[0] <= right[0] for left, right in zip(events, events[1:]))
        assert any(event[1] == NOTE_ON for event in events) == (scenario == 'linear_note')
    assert len(AUDIO_SCENARIOS) * len(ENGINE_MIXES) == 96
    assert len(semantic_take_plan()) == EXPECTED_DEFAULT_TAKES
    assert all(semantic_take_plan(name) for name in SEMANTIC_CASES)

    take = next(row for row in semantic_take_plan()
                if row["label"] == "combined_sub_300_straight")
    timeline = expected_timeline(take)

    class Clock:
        def __init__(self):
            self.now = 0.0
            self.injected = False

        def perf_counter(self):
            self.now += 0.00005
            return self.now

        def sleep(self, seconds):
            self.now += seconds
            if not self.injected:
                self.now += 0.0048
                self.injected = True

    class MidiSink:
        def short(self, *_message):
            pass

    clock = Clock()
    with patch("qualify_sequencer_reaper.time.perf_counter", clock.perf_counter), \
            patch("qualify_sequencer_reaper.time.sleep", clock.sleep), \
            patch("qualify_sequencer_reaper.midi_clock_priority", return_value=nullcontext()):
        trace = timed_semantic_playback(MidiSink(), None, take)

    pulses = [row for row in trace if row["status"] == MIDI_CLOCK_STATUS]
    interval = SECONDS_PER_MINUTE / (take["tempo_bpm"] * MIDI_CLOCKS_PER_QUARTER)
    sent_intervals = [second["sent_seconds"] - first["sent_seconds"]
                      for first, second in zip(pulses, pulses[1:])]
    assert clock.injected and pulses
    assert abs(pulses[1]["sent_seconds"] - pulses[1]["due_seconds"] - 0.0018) < 0.0002
    assert min(sent_intervals) >= interval - MIDI_CLOCK_PACING_RECOVERY_SECONDS - 0.0001
    assert any(abs(row["sent_seconds"] - row["due_seconds"]) < 0.0001
               for row in pulses[-4:])
    assert trace[-1]["status"] == STOP
    assert pulses[-1]["sent_seconds"] < trace[-1]["sent_seconds"] < timeline["playback_seconds"]
    assert _clock_probe(take, timeline, trace)["passed"]

    take = next(row for row in semantic_take_plan() if row["label"] == "tie_wrap_sub")
    clock = Clock()
    controls, midi_sink = Mock(), Mock()
    with patch("qualify_sequencer_reaper.time.perf_counter", clock.perf_counter), \
            patch("qualify_sequencer_reaper.time.sleep", clock.sleep), \
            patch("qualify_sequencer_reaper.midi_clock_priority", return_value=nullcontext()):
        trace = timed_semantic_playback(midi_sink, controls, take)
    assert [call.args for call in controls.command.call_args_list] == [
        ("transport.command", "start"), ("transport.command", "stop"),
    ]
    midi_sink.short.assert_not_called()
    assert _clock_probe(take, expected_timeline(take), trace)["passed"]
    print('PASS Sequencer REAPER: isolated resources, audio scoring, fixed integration matrix and bounded semantic schedules')


def _write_key_bar_wav(path, bar_keys, seconds):
    """Write stereo 48 kHz PCM with equal-length sine notes cycling through each bar's keys."""
    from array import array
    from math import pi, sin
    from slate_tools.device.sequencer_audio import SAMPLE_RATE_HZ
    from qualify_sequencer_reaper import CAPTURE_PREROLL_SECONDS, KEY_EDIT_BAR_SECONDS

    note_seconds = 0.25
    samples = [0] * round((CAPTURE_PREROLL_SECONDS + seconds + 0.5) * SAMPLE_RATE_HZ)
    for bar, keys in enumerate(bar_keys):
        start = CAPTURE_PREROLL_SECONDS + bar * KEY_EDIT_BAR_SECONDS
        for step in range(round(KEY_EDIT_BAR_SECONDS / note_seconds)):
            frequency = 440.0 * 2 ** ((keys[step % len(keys)] - 69) / 12)
            first = round((start + step * note_seconds) * SAMPLE_RATE_HZ)
            for index in range(first, first + round(0.9 * note_seconds * SAMPLE_RATE_HZ)):
                samples[index] = round(12000 * sin(2 * pi * frequency * index / SAMPLE_RATE_HZ))
    frames = array('h')
    for sample in samples:
        frames.extend((sample, sample))
    with wave.open(str(path), 'wb') as stream:
        stream.setnchannels(2)
        stream.setsampwidth(2)
        stream.setframerate(SAMPLE_RATE_HZ)
        stream.writeframes(frames.tobytes())


def check_key_edits():
    from tempfile import TemporaryDirectory
    from qualify_sequencer_reaper import (
        ALT_PITCH_SHAPE, KEY_EDIT_CASES, KeyEditTraffic, key_edit_bars, key_edit_schedule,
        key_edit_shape_keys, score_key_bars,
    )
    from slate_tools.common.files import read_json
    from slate_tools.common.paths import MIDI_MAP, ROOT
    from slate_tools.device.midi_automation import CONTROL_CHANGE, nrpn_messages, nrpn_wire_value
    from slate_tools.device.sequencer_audio import IDENTITY_PITCH_SHAPE, PITCH_SHAPE

    assert KEY_EDIT_CASES == ('steady', 'edit-bar', 'edit-burst', 'edit-burst-b')
    assert key_edit_shape_keys(IDENTITY_PITCH_SHAPE) == (60, 64, 67)
    assert key_edit_shape_keys(PITCH_SHAPE) == (50, 53, 57)
    assert key_edit_shape_keys(ALT_PITCH_SHAPE) == (48, 52, 55)
    assert key_edit_schedule('steady', 10.0) == ()
    bar_edits = key_edit_schedule('edit-bar', 10.0)
    assert [(due, value) for due, _, value in bar_edits] == [(2.0, 0), (4.0, 2), (6.0, 0), (8.0, 2)]
    burst = key_edit_schedule('edit-burst', 10.0)
    assert len(burst) == 200 and burst[-1][0] < 10.0
    state = dict(IDENTITY_PITCH_SHAPE)
    for _, field, value in burst:
        assert state[field] != value, 'every burst edit must change its field'
        state[field] = value

    mapping = read_json(MIDI_MAP)
    routes = {row['parameter']: row for row in mapping['nrpn']}
    assert nrpn_wire_value(routes['pitch.transpose_semitone'], 2) == 75
    assert nrpn_wire_value(routes['pitch.transpose_semitone'], 0) == 64
    assert nrpn_wire_value(routes['pitch.transpose_octave'], -1) == 42
    assert nrpn_wire_value(routes['pitch.scale_root'], 'd') == 2
    assert nrpn_wire_value(routes['pitch.scale'], 'dorian') == 5

    sent = []

    class Outgoing:
        def short(self, *message):
            sent.append(message)

    traffic = KeyEditTraffic(Outgoing(), routes, bar_edits)
    assert traffic(1.9) == {'usb': 0, 'din': 0}
    assert traffic(2.01) == {'usb': 3, 'din': 0} and traffic.sent_seconds == [2.01]
    expected = nrpn_messages(routes['pitch.transpose_semitone'], 0, nrpn_wire_value(routes['pitch.transpose_semitone'], 0))
    assert sent == expected and sent[0][0] == CONTROL_CHANGE
    sent.clear()
    KeyEditTraffic(Outgoing(), routes, bar_edits, 1)(2.01)
    assert {message[0] for message in sent} == {CONTROL_CHANGE | 1}, 'timbre B edits must use channel 2'
    assert key_edit_schedule('edit-burst-b', 10.0) == key_edit_schedule('edit-burst', 10.0)
    assert key_edit_bars('edit-burst-b', 10.0) == key_edit_bars('steady', 10.0)

    bars = key_edit_bars('edit-bar', 10.0)
    assert len(bars) == 5 and bars[1] == (ALT_PITCH_SHAPE, PITCH_SHAPE) and key_edit_bars('edit-burst', 10.0) is None
    with TemporaryDirectory(prefix='slate-key-edits-test-') as temporary:
        root = Path(temporary)
        passing = root / 'bars-pass.wav'
        _write_key_bar_wav(passing, [key_edit_shape_keys(shape) for shape, _ in bars], 10.0)
        result = score_key_bars(passing, bars)
        assert result['passed'] and all(row['passed'] for row in result['bars']), result
        failing = root / 'bars-fail.wav'
        wrong = [key_edit_shape_keys(shape) for shape, _ in bars]
        wrong[1] = key_edit_shape_keys(PITCH_SHAPE)
        _write_key_bar_wav(failing, wrong, 10.0)
        result = score_key_bars(failing, bars)
        assert not result['passed'] and [row['passed'] for row in result['bars']] == [True, False, True, True, True], result
    print('PASS KEY edits: schedules, NRPN wire values, USB traffic and per-bar pitch scoring')


def _write_launch_wav(path, old_keys, new_keys, new_start, seconds):
    """Write one note per grid step 1 of each wrap: old keys until `new_start`, new keys from it."""
    from array import array
    from math import pi, sin
    from slate_tools.device.sequencer_audio import SAMPLE_RATE_HZ
    from qualify_sequencer_reaper import (
        CAPTURE_PREROLL_SECONDS, LAUNCH_STEP_SECONDS, LAUNCH_WRAP_SECONDS)

    samples = [0] * round((CAPTURE_PREROLL_SECONDS + seconds + 0.5) * SAMPLE_RATE_HZ)
    wrap = 0
    while wrap * LAUNCH_WRAP_SECONDS < seconds - LAUNCH_WRAP_SECONDS:
        boundary = wrap * LAUNCH_WRAP_SECONDS
        keys = new_keys if boundary >= new_start else old_keys
        for note, key in enumerate(keys):
            frequency = 440.0 * 2 ** ((key - 69) / 12)
            first = round((CAPTURE_PREROLL_SECONDS + boundary + (1 + 2 * note) * LAUNCH_STEP_SECONDS) *
                          SAMPLE_RATE_HZ)
            for index in range(first, first + round(0.1 * SAMPLE_RATE_HZ)):
                samples[index] = round(12000 * sin(2 * pi * frequency * index / SAMPLE_RATE_HZ))
        wrap += 1
    frames = array('h')
    for sample in samples:
        frames.extend((sample, sample))
    with wave.open(str(path), 'wb') as stream:
        stream.setnchannels(2)
        stream.setsampwidth(2)
        stream.setframerate(SAMPLE_RATE_HZ)
        stream.writeframes(frames.tobytes())


def check_launch_timing():
    import struct
    import zlib
    from tempfile import TemporaryDirectory
    from qualify_sequencer_reaper import (
        LAUNCH_BAR_SECONDS, LAUNCH_NEW_KEYS, LAUNCH_OLD_KEYS, LAUNCH_STEP_SECONDS, LAUNCH_WINDOW_SECONDS,
        LAUNCH_WRAP_SECONDS, ExternalClockTraffic, launch_expectation, octave_up_record, score_launch,
    )

    assert LAUNCH_OLD_KEYS == (60, 64, 67) and LAUNCH_NEW_KEYS == (72, 76, 79)
    assert (LAUNCH_STEP_SECONDS, LAUNCH_WRAP_SECONDS, LAUNCH_BAR_SECONDS) == (0.125, 1.0, 2.0)
    assert launch_expectation('next_wrap', 2.6)[0] < 3.0 < launch_expectation('next_wrap', 2.6)[1]
    assert launch_expectation('next_bar', 2.6)[0] < 4.0 < launch_expectation('next_bar', 2.6)[1]
    assert launch_expectation('now', 2.6)[0] < 2.6 < launch_expectation('now', 2.6)[1]

    payload = bytearray(range(131))
    for position in range(64):
        payload[position] = (payload[position] & 0xCF) | (position % 4) << 4
    prefix = struct.pack('<4sHBBI', b'SLPO', 1, 4, 0, len(payload))
    record = prefix + struct.pack('<I', zlib.crc32(prefix + payload)) + bytes(payload)
    shifted = octave_up_record(record)
    body = shifted[16:]
    assert all((body[position] >> 4 & 3) == min(3, position % 4 + 1) for position in range(64))
    assert body[64:] == bytes(payload[64:]) and zlib.crc32(shifted[:12] + body) == struct.unpack('<I', shifted[12:16])[0]
    try:
        octave_up_record(record[:-1])
    except ValueError:
        pass
    else:
        raise AssertionError('an inconsistent portable record must be rejected')

    with TemporaryDirectory(prefix='slate-launch-timing-test-') as temporary:
        root = Path(temporary)
        for mode, commit, boundary in (('now', 2.9, 3.0), ('next_wrap', 2.6, 3.0), ('next_bar', 2.6, 4.0)):
            path = root / (mode + '.wav')
            _write_launch_wav(path, LAUNCH_OLD_KEYS, LAUNCH_NEW_KEYS, boundary, LAUNCH_WINDOW_SECONDS)
            result = score_launch(path, mode, commit)
            assert result['passed'] and abs(result['onset_offset_seconds'] - boundary) < 0.03, (mode, result)
        early = root / 'early.wav'
        _write_launch_wav(early, LAUNCH_OLD_KEYS, LAUNCH_NEW_KEYS, 3.0, LAUNCH_WINDOW_SECONDS)
        assert not score_launch(early, 'next_bar', 2.6)['passed'], 'a bar launch at the wrap must fail'
        late = root / 'late.wav'
        _write_launch_wav(late, LAUNCH_OLD_KEYS, LAUNCH_NEW_KEYS, 4.0, LAUNCH_WINDOW_SECONDS)
        assert not score_launch(late, 'next_wrap', 2.6)['passed'], 'a wrap launch at the bar must fail'
        assert not score_launch(early, 'next_wrap', 2.95)['conclusive'], 'a commit at the boundary is inconclusive'
    sent = []

    class Port:
        def short(self, status, data1=0, data2=0):
            sent.append((status, data1, data2))

    traffic = ExternalClockTraffic(Port(), None, None, None, 99.0)
    traffic(0.0)
    assert sent[:3] == [(0xFA, 0, 0), (0xF2, 16, 0), (0xF8, 0, 0)], 'external launch starts, positions, then clocks'
    assert traffic.commit_seconds is None
    print('PASS Launch timing: portable record shift, expected boundaries, onset placement and external clock start')


def run():
    check_sequencer_reaper()
    check_key_edits()
    check_launch_timing()
    for incoming in (False, True):
        driver = Driver()
        with patch.object(midi.c, 'WinDLL', return_value=driver, create=True):
            with midi.MidiPort('Slate', incoming=incoming) as port:
                if incoming:
                    header, buffer = port.buffers[0]
                    buffer[:3] = b'abc'; header.recorded = 3; header.flags = midi.HEADER_DONE
                    assert port.receive() == [b'abc'] and port.receive() == []
                    header.recorded = midi.BUFFER_BYTES + 1; header.flags = midi.HEADER_DONE
                    fails(port.receive)
                else:
                    port.short(0x90, 60, 64)
                    port.sysex(b'\xf0\x7d\xf7')
                    assert not port.buffers
            assert not port.handle and not driver.prepared
            before = len(driver.calls); port.close(); assert len(driver.calls) == before
    for operation in ('midiInOpen', 'midiInPrepareHeader', 'midiInAddBuffer', 'midiInStart'):
        driver = Driver(); driver.failures[operation] = 5
        with patch.object(midi.c, 'WinDLL', return_value=driver, create=True):
            fails(lambda: midi.MidiPort('Slate', incoming=True))
        assert not driver.prepared
        assert ('midiInClose' in driver.calls) == (operation != 'midiInOpen')
    for names in ([], ['Slate', 'Slate']):
        driver = Driver(); driver.names = names
        with patch.object(midi.c, 'WinDLL', return_value=driver, create=True):
            fails(lambda: midi.MidiPort('Slate'))
        assert 'midiOutOpen' not in driver.calls
    for operation in ('midiInPrepareHeader', 'midiInAddBuffer'):
        for successful in (1, midi.INPUT_BUFFERS - 1):
            driver = Driver(); driver.failures[operation] = [0] * successful + [5]
            with patch.object(midi.c, 'WinDLL', return_value=driver, create=True):
                fails(lambda: midi.MidiPort('Slate', incoming=True))
            assert not driver.prepared and driver.calls[-1] == 'midiInClose'
    for operation in ('midiOutLongMsg', 'timeout'):
        driver = Driver()
        driver.complete = operation != 'timeout'
        if operation != 'timeout': driver.failures[operation] = 7
        with patch.object(midi.c, 'WinDLL', return_value=driver, create=True), \
                patch.object(midi.time, 'monotonic', side_effect=[0, midi.TRANSFER_TIMEOUT_SECONDS + 1]):
            port = midi.MidiPort('Slate')
            fails(lambda: port.sysex(b'\xf0\xf7'), TimeoutError if operation == 'timeout' else RuntimeError)
        assert not driver.prepared and not port.handle and 'midiOutReset' in driver.calls
    driver = Driver()
    with patch.object(midi.c, 'WinDLL', return_value=driver, create=True):
        port = midi.MidiPort('Slate')
        driver.failures['midiOutUnprepareHeader'] = [5, 0]
        fails(lambda: port.sysex(b'\xf0\xf7'))
        assert not port.handle and not port.buffers and not driver.prepared
        with midi.MidiPort('Slate') as port:
            driver.failures['midiOutPrepareHeader'] = 5
            fails(lambda: port.sysex(b'\xf0\xf7'))
            assert not port.buffers and not driver.prepared
            driver.failures.clear()
        port = midi.MidiPort('Slate', incoming=True)
        driver.failures['midiInAddBuffer'] = 5
        header, _ = port.buffers[0]
        header.flags = midi.HEADER_DONE
        fails(port.receive)
        port.close()
        assert not driver.prepared
    driver = Driver()
    with patch.object(midi.c, 'WinDLL', return_value=driver, create=True):
        port = midi.MidiPort('Slate', incoming=True)
        driver.failures.update(midiInReset=5, midiInUnprepareHeader=5, midiInClose=5)
        original = RuntimeError('measurement failure')
        port.__exit__(RuntimeError, original, None)
        assert port.handle and len(port.buffers) == midi.INPUT_BUFFERS and port in midi._unclosed_ports
        assert original.__notes__ and 'midiInClose' in original.__notes__[0]
        assert driver.calls[-1] == 'midiInClose'
        fails(lambda: midi.MidiPort('Slate'))
        assert driver.calls[-1] == 'midiInClose'
        driver.failures.clear()
        with midi.MidiPort('Slate'):
            assert not port.handle and port not in midi._unclosed_ports
        assert not port.handle and port not in midi._unclosed_ports and not driver.prepared
    print('PASS WinMM: selection, partial open, input bounds/requeue, output timeout and bounded cleanup retry')
