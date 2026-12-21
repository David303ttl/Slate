# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Score panel navigation, audio load, capture, preset and Config workflows on R5."""
import argparse
from contextlib import ExitStack, contextmanager, suppress
from pathlib import Path
import math
import re
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
from slate_tools.device import rom_entry
from measure_linear import (DISPOSABLE_SLOT, ENGINE_FIXTURES, MORPH_PROGRAM_BANK, MORPH_STATE_ACTIVE,
                           PERFORMANCE_ENGINES, PerformanceControls, modulation_workload, offset_morph_a,
                           stage_morph_b)
from qualify_sub_playback import (NOTE_OFF, NOTE_ON, VELOCITY, Recording, SCORE_LIMITS,
                                  add_hardware_arguments, dfu_identity, note_hz)
from slate_tools.common.preset_files import PROJECT
from slate_tools.build.production import image_source_identity
from slate_tools.common import preset_files
from slate_tools.common.files import read_json, write_json
from slate_tools.common.paths import ROOT
from slate_tools.generation import fm_algorithms
from slate_tools.generation import parameters
from slate_tools.images import artifacts
from slate_tools.device import commands, diagnostic_protocol as protocol, diagnostic_snapshot as health, public_sysex
from slate_tools.device import usb_audio_setting
from slate_tools.device.foreground_capture import foreground_window
from slate_tools.device.parameter_controls import scalar_bits
from slate_tools.device.reaper_capture import ReaperCapture, add_reaper_arguments, record_take
from slate_tools.device.runtime_campaign import Capture
from slate_tools.device.sequencer_campaign import PublicParameterEditor
from slate_tools.device.sub_workload_campaign import check_identity
from slate_tools.device.windows_midi import MidiPort
from slate_tools.generation.parameter_validation import midi_group_mask

# Storage result codes reported by the FAT diagnostics.
READY, PENDING, PAGE = 10, 11, 12
SUBMISSION_TIMEOUT = 11
POLL_SECONDS = 0.05
OBSERVATION_SECONDS = 0.30

BUTTONS = public_sysex.panel_controls()
COLUMNS = protocol.DISPLAY['columns']
LEVEL = 'output.timbre_level'
ROOTS = (63, 67)
SLOT_LEVELS = (-7, -15)
PC = 'midi.program_receive'
THRU = ('midi.din.tx.thru_source', 'midi.usb.tx.thru_source')
STARTUP = 'preset.startup_project'
TOOLS_NAVIGATION_LIMIT = 10
TOOL_STATUS, TOOL_PROGRAM, TOOL_PROJECTS, TOOL_LOOP, TOOL_SETUP = 'Status', 'Program', 'Projects', 'Loop', 'Setup'
SETUP_GENERAL, SETUP_MIDI = 'General', 'MIDI'
LIST_LENGTH_LIMIT = 8
SETUP_HEADINGS = ('SETUP', 'SETUP              *')
SETUP_GENERAL_HEADINGS = ('GENERAL        START', 'GENERAL*       START')
SCRATCH_PROJECTS = 4  # P124-P127.
STATUS_REFRESH_WAIT_SECONDS = 0.30
NAVIGATION_ENGINES = {'A': 'fm', 'B': 'sub'}


def page_index(section, engine, name):
    """Return the one-based position and page count of a generated page for an engine."""
    pages = sorted((page for page in parameters.inputs()[0]['pages']
                    if page['section'] == section and (not page['engines'] or engine in page['engines'])),
                   key=lambda page: (page['order'], page['name']))
    names = [page['name'] for page in pages]
    return names.index(name) + 1, len(names)


def page_position(section, engine, name):
    """Return the LCD `n/total` page counter of a generated page for an engine."""
    return '{}/{}'.format(*page_index(section, engine, name))


RANDOM_PAGE, RANDOM_GROUPS_PAGE = 'RANDOM', 'RND GRP'
RANDOM_MODES = ('MUT', 'FULL', 'UNDO')
RANDOM_ROLLS = 8
RANDOM_PROBE = 'filter.synthesis.lowpass.cutoff'
RANDOM_UNDO_HELP = 'PUSH:ROLL  UNDO:E1'
MORPH_PAGE = 'MORPH'
MORPH_BLEND_DETENTS = 127  # Any amount above zero blends; 0.001 per coarse detent.
MORPH_SOURCE_NAME = 'MORPH PANEL'
MORPH_RESULT_SLOT = DISPOSABLE_SLOT - 3
GRAPH_CURVE_DETENTS = 40
ENCODER_EVENT_LIMIT = 127  # One public panel event carries a signed 8-bit delta.


class Panel:
    def __init__(self, client, trace, capture=None):
        self.client, self.trace, self.capture = client, trace, capture

    def event(self, kind, control, value):
        arguments = (BUTTONS[kind], control, value)
        cells = self.client.panel_event(*arguments)
        self.trace.append(dict(event=arguments, cells=cells))

    def press(self, button):
        self.event('button_edge', BUTTONS[button], BUTTONS['pressed'])
        if button == 'perf':
            self.event('button_edge', BUTTONS[button], BUTTONS['released'])

    def turn(self, encoder, delta):
        """Turn by delta detents, split into signed 8-bit panel events."""
        while delta:
            step = max(-ENCODER_EVENT_LIMIT, min(ENCODER_EVENT_LIMIT, delta))
            self.event('encoder_delta', encoder - 1, step)
            delta -= step

    def cells(self):
        cells = self.client.panel_frame()
        if not self.trace or self.trace[-1].get('cells') != cells:
            self.trace.append(dict(cells=cells))
        return cells

    def open(self, tool):
        self.press('sound')
        for _ in range(TOOLS_NAVIGATION_LIMIT):
            self.press('menu')
            if self.cells()[:COLUMNS].rstrip() == 'TOOLS':
                break
        else:
            raise ValueError('MENU did not reach TOOLS')
        self.choose(tool)

    def open_setup(self, section):
        self.open(TOOL_SETUP)
        self.wait(0, *SETUP_HEADINGS)
        self.turn(1, -LIST_LENGTH_LIMIT)
        self.wait(1, SETUP_GENERAL)
        self.choose(section)

    def choose(self, label):
        for _ in range(LIST_LENGTH_LIMIT):
            shown = self.row(1)
            if shown == label:
                self.press('push')
                return
            self.turn(1, 1)
            self.changed(1, shown)
        raise ValueError(f'list has no entry {label!r}')

    def row(self, row):
        return self.cells()[row * COLUMNS:(row + 1) * COLUMNS].rstrip()

    def changed(self, row, previous):
        deadline = time.monotonic() + SUBMISSION_TIMEOUT
        while self.row(row) == previous:
            if time.monotonic() >= deadline:
                raise ValueError(f'LCD row {row + 1} stayed {previous!r}')
            time.sleep(POLL_SECONDS)

    def select_program(self, address):
        """Select a bank and slot in the open Program browser from the address it shows."""
        label = program_label(self.client, address)
        row = self.cells()[COLUMNS:2 * COLUMNS]
        for encoder, wanted, shown in zip((1, 2), address, (row[6:9], row[11:14])):
            self.turn(encoder, wanted - int(shown))
        self.wait(1, label, *(f'{label} {code}' for code in preset_files.local_limits()['program_categories']))

    def select_page(self, button, heading):
        self.press(button)
        cells = self.cells()
        count = self.page_count(cells)
        for page in range(count):
            row = cells[:COLUMNS].rstrip()
            if heading in row:
                return row
            if page + 1 < count:
                self.press(button)
                cells = self.cells()
        raise ValueError(f'{button.upper()} did not reach {heading!r}: {row!r}')

    def frame(self):
        cells = self.cells()
        return tuple(cells[start:start + COLUMNS] for start in range(0, len(cells), COLUMNS))

    def rows(self):
        return [row.rstrip() for row in self.frame()]

    @staticmethod
    def page_count(cells):
        row = cells[:COLUMNS].rstrip()
        position = row.split()[-1].split('/') if row else ()
        if len(position) != 2:
            raise ValueError(f'panel heading has no page count: {row!r}')
        try:
            current, count = (int(value) for value in position)
        except ValueError as error:
            raise ValueError(f'panel heading has an invalid page count: {row!r}') from error
        if not 1 <= current <= count:
            raise ValueError(f'panel heading has an invalid page position: {row!r}')
        return count

    def transport(self):
        self.press('sound')
        self.select_page('seq', 'SEQ TRANSP')

    def wait(self, row, *expected):
        deadline = time.monotonic() + SUBMISSION_TIMEOUT
        while time.monotonic() < deadline:
            actual = self.row(row)
            if actual in expected:
                return actual
            time.sleep(POLL_SECONDS)
        raise ValueError(f'LCD row {row + 1}: expected {expected}, got {actual!r}')

    def submit(self, result, confirmation):
        self.press('push')
        if self.wait(3, result, confirmation) == confirmation:
            self.press('push')
            self.wait(3, result)


def project_vacant(capture, report, number):
    """True when the one-based Project number has no record."""
    selection = dict(kind=PROJECT, slot=number)
    reply = capture.read(protocol.FAT_BROWSE, **selection)
    deadline = time.monotonic() + SUBMISSION_TIMEOUT
    while reply['fat_result'] == PENDING and time.monotonic() < deadline:
        time.sleep(POLL_SECONDS)
        reply = capture.read(protocol.MSC_STATUS)
    report['storage'].append(dict(selection=selection, reply=reply))
    if reply['fat_result'] != PAGE:
        raise ValueError(f'FAT32 browse failed for {selection}: {reply}')
    return not reply['fat_occupied'] & 1


def vacant_project(capture, report):
    """The first one-based number of a reserved scratch Project without a record."""
    last = preset_files.PROJECT_COUNT
    number = next((number for number in range(last - SCRATCH_PROJECTS + 1, last + 1)
                   if project_vacant(capture, report, number)), None)
    if number is None:
        raise ValueError('every scratch Project on the fitted key is occupied')
    return number


def program_label(client, address):
    bank, slot = address
    folder = preset_files.project_folder(client.live_status()['header']['active_project']).rsplit('/', 1)[-1]
    return f'{folder} B{bank:03} S{slot:03}'


def project_slot_label(slot):
    folder = preset_files.project_folder(slot - 1).rsplit('/', 1)[-1]
    return f'Project {folder}'


@contextmanager
def connect(port, image, trace):
    deadline = time.monotonic() + SUBMISSION_TIMEOUT
    while True:
        with ExitStack() as ports:
            try:
                incoming = ports.enter_context(MidiPort(port, incoming=True))
                outgoing = ports.enter_context(MidiPort(port))
                capture = Capture(incoming, outgoing)
                if image is not None:
                    check_identity(capture.read(protocol.PROFILE_STATUS), image)
                capture.read()
                while capture.read(protocol.MSC_STATUS)['startup_result'] == PENDING:
                    if time.monotonic() >= deadline:
                        raise TimeoutError('startup did not finish')
                    time.sleep(POLL_SECONDS)
            except (OSError, RuntimeError):
                if time.monotonic() >= deadline:
                    raise
                with suppress(RuntimeError):
                    ports.close()
            else:
                client = public_sysex.Client(incoming, outgoing)
                client.verify_identity()
                yield outgoing, Panel(client, trace, capture), PerformanceControls(capture)
                return
        time.sleep(POLL_SECONDS)


def score_start(reaper, panel, controls, report):
    def start(stream):
        time.sleep(OBSERVATION_SECONDS)
        at = stream.time
        panel.press('push')
        time.sleep(OBSERVATION_SECONDS)
        controls.command('transport.command', 'stop')
        return [dict(label='start', clock_seconds=at)]

    recording = Recording(record_take(reaper, 'startup', start))
    report['audio'] = dict(audio=recording.audio, reaper=reaper.identity, roots=[])
    for root in ROOTS:
        before = recording.tone('start', -.22, -.08, note_hz(root))
        after = recording.tone('start', .08, .22, note_hz(root))
        report['audio']['roots'].append(dict(root=root, before_dbfs=before, after_dbfs=after))
        if (min(after) < SCORE_LIMITS['minimum_held_dbfs'] or
            any(played - silent < SCORE_LIMITS['minimum_signal_to_quiet_db'] for silent, played in zip(before, after))):
            raise ValueError(f'START did not play root {root}')
    if recording.audio['peak'] >= SCORE_LIMITS['maximum_capture_peak']:
        raise ValueError('START capture clipping')


def restart(args, built, report):
    rom_entry.reboot(args.usb_port)
    with connect(args.usb_port, built, report['panel']):
        pass


def verify_output_recall(args, report):
    mode = 'output.mode'
    mute = 'output.timbre_mute'
    levels = (-3.0, -9.0)
    midi_map = read_json(ROOT / 'firmware/generated/parameters/midi_map.json')
    definition = parameters.inputs()[0]

    def editor_for(panel):
        return PublicParameterEditor(panel.client, midi_map, definition)

    with connect(args.usb_port, None, report['panel']) as (_, panel, controls):
        image = panel.capture.read(protocol.PROFILE_STATUS)['metadata']
        if image['source_identity_sha256'] != image_source_identity('application', timing=True).hex():
            raise RuntimeError('running Timing firmware differs from current source')
        report['image'] = image
        slot = vacant_project(panel.capture, report)
        startup = controls.read(STARTUP)
        original_mode = next(choice for choice in ('mix', 'split')
                             if controls.read(mode) == scalar_bits(controls.catalog[mode][1], choice))
        report['selection'] = dict(performance=slot, prior_startup=startup, prior_mode=original_mode)
        editor = editor_for(panel)
        for timbre, level in enumerate(levels):
            controls.set(LEVEL, level, timbre)
            editor.set(mute, timbre, timbre)
            if editor.read(mute, timbre) != timbre:
                raise RuntimeError('Timbre Mute did not publish')
        panel.open(TOOL_PROJECTS)
        panel.turn(2, slot - 1)
        panel.turn(3, 1)
        panel.wait(1, project_slot_label(slot))
        panel.wait(2, 'Empty slot')
        panel.press('push')
        panel.wait(3, 'Saved')
        controls.set(STARTUP, slot)
        controls.set(mode, 'split')
        panel.open_setup(SETUP_GENERAL)
        panel.submit('Saved', 'PUSH Overwrite')
        before_us = panel.capture.read()['captured_us']
    rom_entry.reboot(args.usb_port)
    with connect(args.usb_port, image, report['panel']) as (_, panel, controls):
        try:
            after_us = panel.capture.read()['captured_us']
            if after_us >= before_us:
                raise RuntimeError('Timing did not restart')
            controls.expect(STARTUP, slot)
            controls.expect(mode, 'split')
            editor = editor_for(panel)
            for timbre, level in enumerate(levels):
                controls.expect(LEVEL, level, timbre)
                if editor.read(mute, timbre) != timbre:
                    raise RuntimeError('Timbre Mute did not recall')
        finally:
            controls.set(STARTUP, startup)
            controls.set(mode, original_mode)
            panel.open_setup(SETUP_GENERAL)
            panel.submit('Saved', 'PUSH Overwrite')
    rom_entry.reboot(args.usb_port)
    report['readback'] = dict(mode='split', levels_db=levels, mute=[False, True],
                              before_us=before_us, after_us=after_us)


def restore_startup_settings(panel, controls):
    """Return the startup Project, Program receive and thru settings to their saved defaults on the key."""
    controls.set(STARTUP, 0)
    controls.set(PC, 1, 1)
    for source in THRU:
        controls.set(source, 'off')
    panel.open_setup(SETUP_MIDI)
    panel.press('push')
    panel.press('push')
    panel.turn(3, 1)
    panel.open_setup(SETUP_GENERAL)
    panel.submit('Saved', 'PUSH Overwrite')


def prepare_navigation(panel, controls):
    controls.command('transport.command', 'stop')
    controls.set('transport.clock_source', 'internal_master')
    controls.set('transport.internal_tempo', 120)
    for timbre in range(len(ROOTS)):
        controls.set('midi.receive_channel', timbre + 1, timbre)
        controls.set('linear.mode', 'off', timbre)
        controls.set(LEVEL, -12, timbre)
    controls.set('output.mode', 'mix')
    engine = 'engine.selector.engine'
    controls.set(engine, 'sub')

    panel.select_page('perf', 'OUTPUT')
    panel.turn(4, 3)
    panel.wait(3, 'PUSH APPLY MENU BACK')
    if not panel.frame()[2].endswith('FM'):
        raise ValueError('PERF did not highlight FM')
    panel.press('push')
    panel.wait(3, '')
    controls.expect(engine, 'fm')


def verify_navigation(reaper, panel, controls, usb, report):
    def require(condition, message):
        if not condition:
            raise ValueError(message)

    def page(pattern):
        heading = panel.frame()[0]
        require(re.fullmatch(pattern, heading.rstrip()) is not None, f'Unexpected LCD heading: {heading!r}')
        return heading

    def shortcut(button):
        panel.event('button_edge', BUTTONS['perf'], BUTTONS['pressed'])
        try:
            panel.press(button)
        finally:
            panel.event('button_edge', BUTTONS['perf'], BUTTONS['released'])

    def key(timbre, note):
        usb.short(NOTE_ON | timbre, note, VELOCITY)
        time.sleep(0.06)
        usb.short(NOTE_OFF | timbre, note)

    def draft_length(expected):
        deadline = time.monotonic() + SUBMISSION_TIMEOUT
        while time.monotonic() < deadline:
            heading, _, values, _ = panel.frame()
            require(re.fullmatch(r'B SEQ RECORD\s+\d+/\d+', heading.rstrip()) is not None,
                    f'Expected B RECORD, found {heading!r}')
            value = values[5:10].strip()
            if value == str(expected):
                return
            time.sleep(POLL_SECONDS)
        raise ValueError(f'Expected B draft length {expected}, found {value!r}')

    def record(name, perform):
        recording = Recording(record_take(reaper, name, perform))
        report[name] = dict(audio=recording.audio, events=recording.events)
        require(recording.audio['peak'] < SCORE_LIMITS['maximum_capture_peak'], f'{name}: USB capture clipping')
        return recording

    capture = panel.capture
    report['health_before'] = capture.read()
    panel.press('perf')
    page(rf'PERF MORPH\s+A {page_position("perf", NAVIGATION_ENGINES["A"], "perf.morph")}')
    morph, count = page_index('perf', NAVIGATION_ENGINES['A'], 'perf.morph')
    for _ in range(count - morph + 1):
        panel.press('perf')
    page(rf'PERF DYNAMICS\s+A {page_position("perf", NAVIGATION_ENGINES["A"], "perf.dynamics")}')
    panel.press('perf')
    output_a = page(rf'PERF OUTPUT\s+A {page_position("perf", NAVIGATION_ENGINES["A"], "perf.output")}')
    require(panel.frame()[1].split() == ['LEVL', 'MUTE', 'VCRV', 'ENG'], 'PERF OUTPUT fields differ')
    shortcut('sound')
    low_pass = page(rf'A FM\s+.+\s+{page_position("sound", NAVIGATION_ENGINES["A"], "sound.synth_filter")}')
    require(panel.frame()[1].split() == ['CUT', 'RES', 'TRK%', 'ENV%'], 'Low-pass shortcut fields differ')
    panel.press('sound')
    filter_a = page(rf'A FM\s+FILTER\s+{page_position("sound", NAVIGATION_ENGINES["A"], "sound.filter")}')
    require(panel.frame()[1].split() == ['TYPE', 'DRIV', 'BASS', 'DTYP'], 'SOUND FILTER fields differ')
    panel.press('menu')
    require(panel.frame()[0] == low_pass, 'BACK did not restore the Low-pass page')
    panel.press('sound')
    panel.press('perf')
    require(panel.frame()[0] == output_a, 'PERF did not recall OUTPUT')
    panel.press('timbre')
    dynamics_b = page(rf'PERF DYNAMICS\s+B {page_position("perf", NAVIGATION_ENGINES["B"], "perf.dynamics")}')
    require(panel.frame()[1].split() == ['VCA%', 'VCF%', 'ALVL', 'AFLT'], 'PERF DYNAMICS fields differ')
    panel.press('sound')
    sound_b = page(r'B \S+\s+.+\s+1/\d+')
    panel.press('timbre')
    require(panel.frame()[0] == filter_a, 'A did not recall SOUND FILTER')
    shortcut('env')
    page(r'A FM\s+FILT ENV\s+\d+/\d+')
    panel.press('sound')
    require(panel.frame()[0] == filter_a, 'SOUND did not recall FILTER after ENV')

    def hold(stream):
        time.sleep(0.25)
        usb.short(NOTE_ON, ROOTS[0], VELOCITY)
        try:
            time.sleep(0.65)
            events = []
            for label, expected in (('select_b', sound_b), ('select_a', filter_a)):
                events.append(dict(label=label, clock_seconds=stream.time))
                panel.press('timbre')
                require(panel.frame()[0] == expected, 'A/B did not recall the held-note SOUND page')
                require(health.timbre_held_count(capture.read(), 'a') == 1, 'A/B released the held MIDI note')
                time.sleep(0.23)
            panel.press('perf')
            require(panel.frame()[0] == output_a, 'A did not recall PERF OUTPUT')
            panel.press('timbre')
            require(panel.frame()[0] == dynamics_b, 'B did not recall PERF DYNAMICS')
            panel.press('timbre')
        finally:
            usb.short(NOTE_OFF, ROOTS[0])
        time.sleep(0.30)
        return events

    held = record('held-note', hold)
    for label in held.events:
        reference = held.rms(label, -0.10, -0.02)
        minimum = [min(levels) for levels in zip(*(held.rms(label, index / 200, (index + 2) / 200)
                                                   for index in range(-4, 20)))]
        dip = [before - during for before, during in zip(reference, minimum)]
        report['held-note'].setdefault('switches', {})[label] = dict(
            reference_dbfs=reference, minimum_dbfs=minimum, dip_db=dip)
        require(min(minimum) >= SCORE_LIMITS['minimum_held_dbfs']
                and max(dip) <= SCORE_LIMITS['maximum_legato_dip_db'], f'{label} interrupted held audio')

    panel.select_page('sound', 'OP')
    op_position = page_position('sound', NAVIGATION_ENGINES['A'], 'sound.fm.op')
    before = page(rf'A FM\s+OP[1-4]\s+{op_position}')
    panel.press('push')
    after = page(rf'A FM\s+OP[1-4]\s+{op_position}')
    operator = int(re.search(r'OP([1-4])', after).group(1))
    require(operator == int(re.search(r'OP([1-4])', before).group(1)) % 4 + 1, 'PUSH did not advance FM OP')
    panel.select_page('env', 'A/D')
    page(rf'A FM\s+OP{operator} A/D\s+\d+/\d+')
    report['fm_operator'] = operator
    panel.select_page('sound', 'ALGO')
    page(rf'A FM\s+ALGO\s+{page_position("sound", NAVIGATION_ENGINES["A"], "sound.fm.algo")}')
    require(re.fullmatch(r'1[CMB-] 2[CMB-] 3[CMB-] 4[CMB-] PUSH MAP', panel.frame()[3].rstrip()) is not None,
            'FM ALGO help row lacks the role strip and PUSH MAP')
    panel.press('push')
    heading, *drawing = panel.frame()
    match = re.fullmatch(r'A (.{1,11}?) +FB:[1-4]', heading.rstrip())
    titles = {algorithm['title']: algorithm for algorithm in fm_algorithms.load()}
    require(match is not None and match.group(1) in titles, f'Unexpected FM MAP heading: {heading!r}')
    expected = titles[match.group(1)]['map']
    require([row.rstrip() for row in drawing] == [row.rstrip() for row in expected], 'FM MAP differs from the catalog')
    panel.press('push')
    page(rf'A FM\s+ALGO\s+{page_position("sound", NAVIGATION_ENGINES["A"], "sound.fm.algo")}')
    report['fm_map'] = heading.rstrip()
    panel.select_page('mod', 'LFO1')
    for delta, base, speed in ((0, 'HZ', 'RATE'), (1, 'SYNC', 'DIV'), (-1, 'HZ', 'RATE')):
        panel.turn(1, delta)
        _, labels, values, _ = panel.frame()
        require(labels[:10].split() == ['BASE', speed] and values[:5].strip() == base,
                f'LFO {base} did not expose {speed}: {labels!r}, {values!r}')
    report['lfo_speed_fields'] = ['HZ/RATE', 'SYNC/DIV']

    controls.set('linear.mode', 'acid', 0)
    controls.set('linear.mode', 'linear', 1)
    controls.set('sequencer.trigger', 'clock', 1)
    controls.set('linear.record_root', ROOTS[0], 1)
    controls.set('linear.division', 'fraction_1_4', 1)
    controls.set('linear.gate_percent', 85, 1)
    panel.press('timbre')
    panel.select_page('seq', 'RECORD')
    panel.press('push')
    key(1, ROOTS[0])
    draft_length(1)
    panel.press('timbre')
    panel.select_page('seq', 'PLAY')
    page(r'A SEQ PLAY\s+\d+/\d+')
    require(panel.frame()[2].endswith('STOP'), 'ACID PLAY did not show stopped status')
    panel.press('push')
    controls.expect('transport.status', 'stopped')
    panel.press('timbre')
    draft_length(1)
    panel.press('timbre')
    panel.select_page('seq', 'TRANSP')
    panel.turn(1, -3)
    require(panel.frame()[2].startswith('START'), 'TRANSP did not select START')
    panel.press('push')
    panel.wait(3, 'DROP B? PUSH/BACK')
    panel.press('menu')
    require(panel.frame()[3].rstrip() != 'DROP B? PUSH/BACK', 'BACK did not cancel discard confirmation')
    controls.expect('transport.status', 'stopped')
    panel.press('timbre')
    draft_length(1)
    key(1, ROOTS[1])
    draft_length(2)
    panel.turn(4, 2)
    require(panel.frame()[2][15:].strip() == 'FIN', 'LINEAR RECORD did not select FIN')
    panel.press('push')
    controls.expect('linear.length', 2, 1)
    controls.expect('linear.playback_root', ROOTS[0], 1)
    panel.select_page('seq', 'TRANSP')
    panel.turn(1, -3)

    def play(stream):
        time.sleep(0.35)
        start = stream.time
        panel.press('push')
        try:
            time.sleep(1.18)
        finally:
            controls.command('transport.command', 'stop')
        time.sleep(0.30)
        return [dict(label='start', clock_seconds=start)]

    # ACID would play the loaded Project's Pattern over B.
    controls.set('linear.mode', 'off', 0)
    phrase = record('linear-phrase', play)
    quiet = phrase.rms('start', -0.25, -0.10)
    report['linear-phrase']['quiet_dbfs'] = quiet
    report['linear-phrase']['notes'] = []
    for center, note in zip((0.23, 0.73), ROOTS):
        frequency = note_hz(note)
        pitch = phrase.pitch('start', center, note_hz(ROOTS[0]), note_hz(ROOTS[1]))
        cents = 1200 * math.log2(pitch / frequency)
        level = phrase.tone('start', center - 0.06, center + 0.06, frequency)
        report['linear-phrase']['notes'].append(dict(note=note, pitch_hz=pitch, cents=cents, level_dbfs=level))
        require(abs(cents) <= SCORE_LIMITS['maximum_tuning_error_cents']
                and min(level) >= SCORE_LIMITS['minimum_held_dbfs']
                and min(played - noise for played, noise in zip(level, quiet))
                >= SCORE_LIMITS['minimum_signal_to_quiet_db'], f'TRANSP did not play MIDI note {note}')
    verify_graphs(panel, controls, report)
    report['health_after'] = capture.read()
    for counter in ('underrun_frames', 'audio_faults', 'producer_deadline_misses', 'foreground_overruns'):
        require(report['health_before'][counter] == report['health_after'][counter],
                f'Panel navigation increased {counter}')


GRAPH_ROWS = 3
GRAPH_CELL_LEVELS = 8
GRAPH_CONNECTOR = '|'


def graph_pixels(frame):
    """Line pixel per column from the bottom of LCD rows 2-4, or None for a blank column."""
    rows = frame[1:1 + GRAPH_ROWS][::-1]
    pixels = []
    for column in range(COLUMNS):
        lines = [(row, ord(cells[column])) for row, cells in enumerate(rows) if 1 <= ord(cells[column]) <= GRAPH_CELL_LEVELS]
        foreign = [cells[column] for cells in rows if not (1 <= ord(cells[column]) <= GRAPH_CELL_LEVELS)
                   and cells[column] not in (' ', GRAPH_CONNECTOR)]
        if len(lines) > 1 or foreign:
            raise ValueError(f'graph column {column} is not a line: {[cells[column] for cells in rows]!r}')
        pixels.append(lines[0][0] * GRAPH_CELL_LEVELS + lines[0][1] - 1 if lines else None)
    if pixels[0] is None:
        raise ValueError('graph is empty')
    return pixels


def verify_graphs(panel, controls, report):
    def require(condition, message):
        if not condition:
            raise ValueError(message)

    def open_graph(heading):
        panel.select_page('env', heading)
        require(panel.frame()[3].rstrip().endswith('PUSH GRAPH'), f'{heading} lacks PUSH GRAPH')
        panel.press('push')
        require(panel.frame()[0].startswith(f'A {heading}'), f'{heading} graph heading differs: {panel.frame()[0]!r}')
        return graph_pixels(panel.frame())

    def turned(encoder, delta, label):
        panel.turn(encoder, delta)
        heading = panel.frame()[0]
        require(label in heading, f'graph heading lacks {label}: {heading!r}')
        return graph_pixels(panel.frame())

    panel.press('env')
    if panel.frame()[0].startswith('B'):
        panel.press('timbre')
    report['graphs'] = {'FILT ENV': open_graph('FILT ENV')}
    panel.press('push')
    engine = 'engine.selector.engine'
    controls.set(engine, 'kick', 0)
    open_graph('BODY EG')
    held = turned(4, -GRAPH_CURVE_DETENTS, 'CURV')
    fast = turned(4, 2 * GRAPH_CURVE_DETENTS, 'CURV')
    middle = COLUMNS // 2 - 1
    require(held[middle] > fast[middle], 'BODY EG line does not follow Decay Curve')
    report['graphs']['BODY EG'] = dict(held=held, fast=fast)
    panel.press('push')
    report['graphs']['SWEEP'] = open_graph('SWEEP')
    panel.press('push')
    punch = open_graph('PUNCH EG')
    sweep = turned(4, 1, 'SWP')
    require(sweep[-1] == 0 and sweep != punch, 'PUNCH EG SWP did not draw the sweep')
    report['graphs']['PUNCH EG'] = dict(decay=punch, sweep=sweep)
    panel.press('push')


def foreground_failure(profile, before, after):
    peak = next(row['maximum_cycles'] for row in profile['scopes'] if row['name'] == 'foreground')
    ceiling = health.service_cycle_ceiling(profile['audio']['core_clock_hz'])
    return (peak > ceiling or profile['conversion_fault'] or
            any(after[key] != before[key] for key in
                ('underrun_frames', 'audio_faults', 'producer_deadline_misses', 'foreground_overruns')))


@contextmanager
def held_engine_mix(controls, usb, engine):
    """Engine on A and SUB on B with their fixtures, every route active and a note held on each."""
    engines = (engine, 'sub')
    controls.select_mix(engines)
    for timbre, selected in enumerate(engines):
        for name, value in ENGINE_FIXTURES.get(selected, ()):
            controls.set(name, value, timbre)
        modulation_workload(controls, selected, timbre)
        controls.set(LEVEL, -12, timbre)
        usb.short(NOTE_ON | timbre, ROOTS[timbre], VELOCITY)
    try:
        yield
    finally:
        for timbre, note in enumerate(ROOTS):
            usb.short(NOTE_OFF | timbre, note)


def receive_timbre_channels(controls):
    controls.set('midi.receive_channel', 1, 0)
    controls.set('midi.receive_channel', 2, 1)


def verify_edits(panel, controls, usb, report):
    """Turn every SOUND, ENV and MOD field of each engine on A with all routes active and a note held on A and B."""
    report['foreground'] = []
    failures = []
    receive_timbre_channels(controls)
    for engine in PERFORMANCE_ENGINES:
        with held_engine_mix(controls, usb, engine):
            for button in ('sound', 'env', 'mod'):
                panel.press(button)
                if not panel.frame()[0].startswith('A '):
                    panel.press('timbre')
                    panel.press(button)
                for _ in range(panel.page_count(panel.cells())):
                    heading = ' '.join(panel.rows()[0].split())
                    before = panel.capture.read()
                    with foreground_window(panel.capture, heading, report['foreground']):
                        for encoder in range(1, 5):
                            panel.turn(encoder, 1)
                            panel.turn(encoder, -1)
                        time.sleep(POLL_SECONDS)
                    if foreground_failure(report['foreground'][-1], before, panel.capture.read()):
                        failures.append(heading)
                    panel.press(button)
    if failures:
        raise ValueError('foreground or audio limits exceeded on ' + ', '.join(failures))


def roll_random(panel, controls):
    """RANDOM_ROLLS FULL rolls on A; returns the probe value after each."""
    rolled = []
    for _ in range(RANDOM_ROLLS):
        panel.press('push')
        time.sleep(OBSERVATION_SECONDS)
        panel.wait(3, RANDOM_UNDO_HELP)
        if '!' in panel.rows()[0]:
            raise ValueError(f'roll was rejected: {panel.rows()[0]!r}')
        rolled.append(controls.read(RANDOM_PROBE, 0))
    return rolled


def verify_random(panel, controls, usb, report):
    """FULL rolls with every group on, UNDO, and rolls while Morph blends, per engine on A with routes and notes."""
    report['foreground'] = []
    report['random'] = {}
    failures = []
    receive_timbre_channels(controls)
    for engine in PERFORMANCE_ENGINES:
        with held_engine_mix(controls, usb, engine):
            panel.press('sound')
            if not panel.frame()[0].startswith('A '):
                panel.press('timbre')
            panel.select_page('perf', RANDOM_PAGE)
            panel.turn(1, -len(RANDOM_MODES))
            panel.turn(1, RANDOM_MODES.index('FULL'))
            panel.turn(4, 1)
            panel.select_page('perf', RANDOM_GROUPS_PAGE)
            for encoder in range(1, 5):
                panel.turn(encoder, 1)
            panel.select_page('perf', RANDOM_PAGE)
            values = panel.rows()[2].split()
            if values[0] != 'FULL' or values[-1] != 'ON':
                raise ValueError(f'RANDOM page did not select FULL with every group: {panel.rows()}')
            original = controls.read(RANDOM_PROBE, 0)
            before = panel.capture.read()
            with foreground_window(panel.capture, f'random {engine}', report['foreground']):
                rolled = roll_random(panel, controls)
                panel.turn(1, 1)
                panel.wait(3, 'PUSH:UNDO')
                panel.press('push')
                time.sleep(OBSERVATION_SECONDS)
                panel.wait(3, 'PUSH:ROLL')
            restored = controls.read(RANDOM_PROBE, 0)
            if foreground_failure(report['foreground'][-1], before, panel.capture.read()):
                failures.append(engine)
            staged = stage_morph_b(panel.client, (0,))
            try:
                panel.select_page('perf', MORPH_PAGE)
                panel.turn(1, MORPH_BLEND_DETENTS)
                if panel.client.live_status()['timbre'][0]['morph_state'] != MORPH_STATE_ACTIVE:
                    raise ValueError(f'{engine} Morph B is not active')
                panel.select_page('perf', RANDOM_PAGE)
                before = panel.capture.read()
                with foreground_window(panel.capture, f'random {engine} morph', report['foreground']):
                    blended = roll_random(panel, controls)
                    time.sleep(OBSERVATION_SECONDS)
                if foreground_failure(report['foreground'][-1], before, panel.capture.read()):
                    failures.append(f'{engine} morph')
            finally:
                panel.select_page('perf', MORPH_PAGE)
                panel.turn(1, -MORPH_BLEND_DETENTS * TOOLS_NAVIGATION_LIMIT)
                panel.client.library_program('a', 'morph_clear_b', staged['a']['slot'], bank=staged['a']['bank'],
                                             guard=(0, 0))
            report['random'][engine] = dict(original=original, rolled=rolled, restored=restored, blended=blended)
            if all(value == original for value in rolled) or restored != original:
                raise ValueError(f'{engine} rolls did not change {RANDOM_PROBE} or UNDO did not restore it')
    if failures:
        raise ValueError('foreground or audio limits exceeded while rolling ' + ', '.join(failures))


def wait_heading(panel, prefix):
    deadline = time.monotonic() + SUBMISSION_TIMEOUT
    while not panel.row(0).startswith(prefix):
        if time.monotonic() >= deadline:
            raise ValueError(f'LCD heading stayed {panel.row(0)!r}, expected {prefix!r}')
        time.sleep(POLL_SECONDS)


def verify_morph(panel, controls, usb, report):
    """Panel LOAD B with B != A, Program browsing, blend save and sequencer pages while Morph blends, per engine on A."""
    report['foreground'] = []
    report['morph'] = {}
    failures = []
    client = panel.client
    editor = PublicParameterEditor(client, read_json(ROOT / 'firmware/generated/parameters/midi_map.json'),
                                   parameters.inputs()[0])
    receive_timbre_channels(controls)
    for engine in PERFORMANCE_ENGINES:
        with held_engine_mix(controls, usb, engine):
            panel.press('sound')
            if not panel.frame()[0].startswith('A '):
                panel.press('timbre')
            status, reply = client.confirm_all(
                'a', *client.library_program('a', 'save', DISPOSABLE_SLOT, bank=MORPH_PROGRAM_BANK,
                                             name=MORPH_SOURCE_NAME))
            if status not in ('ok', 'staged'):
                raise ValueError(f'{engine} Morph source save returned {status}: {reply}')
            offset_morph_a(controls, (0,))
            authored = controls.value(RANDOM_PROBE, 0)
            before = panel.capture.read()
            try:
                with foreground_window(panel.capture, f'morph {engine}', report['foreground']):
                    panel.select_page('perf', MORPH_PAGE)
                    panel.turn(2, 1)
                    wait_heading(panel, 'MORPH B')
                    panel.select_program((MORPH_PROGRAM_BANK, DISPOSABLE_SLOT))
                    panel.wait(2, MORPH_SOURCE_NAME)
                    panel.press('push')
                    wait_heading(panel, 'PERF MORPH')
                    if client.live_status()['timbre'][0]['morph_state'] != MORPH_STATE_ACTIVE:
                        raise ValueError(f'{engine} panel LOAD B did not activate Morph')
                    panel.turn(1, MORPH_BLEND_DETENTS)
                    time.sleep(OBSERVATION_SECONDS)
                    published = controls.value(RANDOM_PROBE, 0)
                    if editor.read(RANDOM_PROBE, 0) != authored or published == authored:
                        raise ValueError(f'{engine} {RANDOM_PROBE}: authored {authored}, published {published}')
                    panel.open(TOOL_PROGRAM)
                    panel.turn(2, 1)
                    panel.turn(2, -1)
                    panel.turn(3, 1)
                    panel.select_program((MORPH_PROGRAM_BANK, MORPH_RESULT_SLOT))
                    panel.wait(3, 'PUSH Save    E4:Edit')
                    panel.submit('Saved        E4:Edit', 'PUSH Overwrite')
                    panel.turn(3, -1)
                    panel.press('sound')
                    panel.press('seq')
                    for _ in range(panel.page_count(panel.cells())):
                        time.sleep(POLL_SECONDS)
                        panel.press('seq')
                    if client.live_status()['timbre'][0]['morph_state'] != MORPH_STATE_ACTIVE:
                        raise ValueError(f'{engine} Morph lost B while browsing, saving or paging')
                    report['morph'][engine] = dict(authored=authored, published=published, saved=[MORPH_PROGRAM_BANK, MORPH_RESULT_SLOT])
            finally:
                panel.select_page('perf', MORPH_PAGE)
                panel.turn(1, -MORPH_BLEND_DETENTS * TOOLS_NAVIGATION_LIMIT)
                client.library_program('a', 'morph_clear_b', DISPOSABLE_SLOT, bank=MORPH_PROGRAM_BANK, guard=(0, 0))
            if foreground_failure(report['foreground'][-1], before, panel.capture.read()):
                failures.append(engine)
    if failures:
        raise ValueError('foreground or audio limits exceeded while Morph blends on ' + ', '.join(failures))


def verify_audio_load(usb, panel, report):
    capture = panel.capture
    before = capture.read()
    budget = before['block_budget_cycles']

    def readings():
        title, header, now, worst = panel.frame()
        if title != 'STATUS    PUSH:RESET' or header != '      CYCLES  LOAD %':
            raise ValueError(f'unexpected Status heading: {title!r}, {header!r}')
        result = []
        for label, row in (('NOW', now), ('WORST', worst)):
            cycles = int(row[6:12])
            tenths = (cycles * 1000 + budget // 2) // budget
            percentage = f'{tenths // 10}.{tenths % 10}%'
            if row != f'{label:<6}{cycles:>6} {percentage:>7}':
                raise ValueError(f'unexpected Status reading: {row!r}')
            result.append(cycles)
        if not 0 < result[0] <= result[1] < budget:
            raise ValueError(f'out-of-budget or inconsistent Status readings: {result}')
        return result

    panel.open(TOOL_STATUS)
    panel.wait(0, 'STATUS    PUSH:RESET')
    report['foreground'] = []
    with foreground_window(capture, 'audio load status', report['foreground']):
        for channel, note in enumerate(ROOTS):
            usb.short(NOTE_ON | channel, note, VELOCITY)
        try:
            time.sleep(STATUS_REFRESH_WAIT_SECONDS)
            report['held_cycles'] = readings()
        finally:
            for channel, note in enumerate(ROOTS):
                usb.short(NOTE_OFF | channel, note, 0)
        time.sleep(STATUS_REFRESH_WAIT_SECONDS)
        report['before_reset_cycles'] = readings()
        lifetime_peak = capture.read()['producer_maximum_cycles']
        panel.turn(1, 1)
        readings()
        for _ in range(3):
            panel.press('push')
            report['after_reset_cycles'] = readings()
            if report['after_reset_cycles'][1] < report['before_reset_cycles'][1]:
                break
        else:
            raise ValueError('PUSH did not reduce the displayed peak')
        if capture.read()['producer_maximum_cycles'] < lifetime_peak:
            raise ValueError('PUSH changed the developer lifetime peak')
        panel.press('menu')
        panel.wait(0, 'TOOLS')
    profile, = report['foreground']
    peak = next(row['maximum_cycles'] for row in profile['scopes'] if row['name'] == 'foreground')
    ceiling = health.service_cycle_ceiling(profile['audio']['core_clock_hz'])
    after = capture.read()
    if peak > ceiling or profile['conversion_fault'] or any(after[key] != before[key] for key in
            ('underrun_frames', 'audio_faults', 'producer_deadline_misses', 'foreground_overruns')):
        raise ValueError(f'Status workload breached runtime limits ({peak}/{ceiling} foreground cycles)')


def run(args):
    if not args.output_controls:
        commands.require_verification(profile='timing')
        image = dfu_identity(args.dfu_exit, 'timing')
        built = artifacts.inspection('application', timing=True)['developer_image']
        if built['source_identity_sha256'] != image['source_identity_sha256']:
            raise ValueError('the verified build and installed image differ')
    args.output.mkdir(parents=True, exist_ok=False)
    report = dict(passed=False, panel=[], storage=[])
    path = args.output / 'panel.json'
    try:
        if args.output_controls:
            verify_output_recall(args, report)
            report['passed'] = True
            print(path, 'PASS')
            return 0
        report.update(image=image, verification=commands.verification_receipt(profile='timing'))
        if not (args.audio_load or args.edits or args.random or args.morph):
            restart(args, built, report)
        if not (args.audio_load or args.edits or args.random or args.morph):
            # Switching re-enumerates USB, so it happens before any port is open.
            usb_audio_setting.select(args.usb_port, True)
        with connect(args.usb_port, built, report['panel']) as (usb, panel, controls):
            if args.audio_load:
                verify_audio_load(usb, panel, report)
                report['passed'] = True
                print(path, 'PASS')
                return 0
            if args.edits or args.random or args.morph:
                verify = verify_random if args.random else verify_morph if args.morph else verify_edits
                verify(panel, controls, usb, report)
                report['passed'] = True
                print(path, 'PASS')
                return 0
            if args.navigation:
                before_setup = panel.capture.read()
                prepare_navigation(panel, controls)
                after_setup = panel.capture.read()
                report['fixture_setup'] = dict(
                    foreground_overruns=after_setup['foreground_overruns'] - before_setup['foreground_overruns'],
                    lifetime_foreground_peak_cycles=after_setup['foreground_maximum_cycles'])
                report['foreground'] = []
                with ReaperCapture(args) as reaper, foreground_window(panel.capture, 'panel navigation', report['foreground']):
                    report['reaper'] = reaper.identity
                    verify_navigation(reaper, panel, controls, usb, report)
                profile, = report['foreground']
                peak = next(row['maximum_cycles'] for row in profile['scopes'] if row['name'] == 'foreground')
                ceiling = health.service_cycle_ceiling(profile['audio']['core_clock_hz'])
                if peak > ceiling or profile['conversion_fault']:
                    raise ValueError(f'Panel navigation exceeded foreground or conversion limits ({peak}/{ceiling} cycles)')
                report['passed'] = True
                print(path, 'PASS')
                return 0
            capture = panel.capture
            media = capture.read(protocol.MSC_STATUS)
            report['attachment'] = media
            if not media['attached'] or media['fat_state'] != READY:
                raise ValueError('fitted FAT32 key is unavailable')
            free_project = vacant_project(capture, report)
            # The test Programs go to the test Project.
            status, reply = panel.client.library_project('init', free_project - 1)
            if status != 'ok':
                raise ValueError(f'test Project INIT returned {status}: {reply}')
            populated = panel.client.catalog_banks('program')['banks']
            bank = next((number for number in range(preset_files.BANK_COUNT) if number not in populated), None)
            if bank is None:
                raise ValueError('no empty Program bank in the test Project')
            programs = [(bank, slot) for slot in range(1, len(SLOT_LEVELS) + 1)]
            report['selection'] = dict(programs=programs, project=free_project)
            report['selection']['active_project'] = panel.client.live_status()['header']['active_project']
            controls.set('output.mode', 'mix')
            controls.expect(STARTUP, 0)
            for target, source in enumerate(THRU):
                controls.expect(PC, 1, target)
                controls.expect(source, 'off')
            groups = 'midi.din.rx.groups'
            controls.expect(groups, midi_group_mask(read_json(ROOT / 'firmware/generated/parameters/midi_map.json')['midi_groups']))
            report['health_before'] = capture.read()
            panel.open(TOOL_PROGRAM)
            panel.turn(3, 1)
            for address, level in zip(programs, SLOT_LEVELS):
                panel.select_program(address)
                panel.wait(2, 'Empty slot')
                controls.set(LEVEL, level)
                panel.submit('Saved        E4:Edit', 'PUSH Overwrite')
            panel.turn(3, -1)
            for target in range(len(ROOTS)):
                if target:
                    panel.press('timbre')
                other = 1 - target
                companion = controls.read(LEVEL, other)
                note = ROOTS[other]
                usb.short(NOTE_ON | other, note, VELOCITY)
                try:
                    for address, level in zip(programs, SLOT_LEVELS):
                        panel.select_program(address)
                        panel.wait(3, 'E3:Mode E4:ALL')
                        panel.submit('Loaded       E3:Mode', 'PUSH discard edits')
                        controls.expect(LEVEL, level, target)
                        if (controls.read(LEVEL, other) != companion or
                            health.timbre_held_count(capture.read(), 'ab'[other]) != 1):
                            raise ValueError('Program changed the companion sound or released its note')
                finally:
                    usb.short(NOTE_OFF | other, note)

            controls.command('transport.command', 'stop')
            controls.set('transport.clock_source', 'internal_master')
            for target, root in enumerate(ROOTS):
                controls.set('linear.division', 'fraction_1_4', target)
                controls.set('linear.gate_percent', 85, target)
                controls.record(usb, target, (root,), root)
            panel.open(TOOL_PROJECTS)
            panel.turn(2, free_project - 1)
            panel.turn(3, 1)
            panel.wait(1, project_slot_label(free_project))
            panel.wait(2, 'Empty slot')
            panel.submit('Saved', 'PUSH Overwrite')
            panel.open_setup(SETUP_MIDI)
            panel.wait(0, 'MIDI B RECEIVE', 'MIDI B RECEIVE     *')
            panel.turn(3, -1)
            panel.press('push')
            panel.press('push')
            panel.turn(2, 1)
            panel.turn(3, -1)
            panel.wait(3, 'Notes')
            panel.press('push')
            panel.turn(1, 1)
            panel.turn(2, 2)
            panel.wait(2, '  DIN  USB   ON   ON')
            panel.open_setup(SETUP_GENERAL)
            panel.turn(2, free_project)
            panel.wait(1, f'P{free_project - 1:03}' + ' ' * 7 + 'SAVR MODE')
            panel.submit('Saved', 'PUSH Overwrite')
            report['health_after'] = capture.read()

        restart(args, built, report)
        usb_audio_setting.select(args.usb_port, True)
        with connect(args.usb_port, built, report['panel']) as (_, panel, controls):
            controls.expect(STARTUP, free_project)
            controls.expect('transport.status', 'stopped')
            controls.expect(PC, 1, 0)
            controls.expect(PC, 0, 1)
            for target, root in enumerate(ROOTS):
                controls.expect('linear.length', 1, target)
                controls.expect('linear.playback_root', root, target)
                controls.expect(THRU[target], ('din', 'usb')[target])
            panel.open_setup(SETUP_MIDI)
            panel.press('push')
            panel.wait(2, '  MIX  ALL  ALL  ALL')
            panel.transport()
            panel.wait(2, 'START  120 WRAP STOP')
            try:
                with ReaperCapture(args) as reaper:
                    score_start(reaper, panel, controls, report)
            finally:
                restore_startup_settings(panel, controls)
        for counter in ('underrun_frames', 'audio_faults', 'producer_deadline_misses', 'foreground_overruns'):
            if report['health_after'][counter] != report['health_before'][counter]:
                raise ValueError(f'panel workload increased {counter}')
        report['passed'] = True
    except (OSError, RuntimeError, TimeoutError, ValueError) as error:
        report['error'] = str(error)
    finally:
        write_json(path, report)
    print(path, 'PASS' if report['passed'] else f"FAIL {report['error']}")
    return 0 if report['passed'] else 1


if __name__ == '__main__':
    if not sys.flags.isolated or not sys.flags.no_site:
        raise SystemExit('Run with pinned Python -I -S')
    parser = argparse.ArgumentParser(description=__doc__)
    add_hardware_arguments(parser, require_dfu_exit=False)
    add_reaper_arguments(parser)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument('--output-controls', action='store_true',
                      help='save and recall Timbre Level, Mute and Output Mode on the fitted key')
    mode.add_argument('--navigation', action='store_true',
                      help='qualify panel navigation, held audio and LINEAR capture over USB audio')
    mode.add_argument('--audio-load', action='store_true',
                      help='qualify Status alignment, peak reset and foreground cost')
    mode.add_argument('--edits', action='store_true',
                      help='measure the foreground cost of every sound field edit per engine')
    mode.add_argument('--random', action='store_true',
                      help='measure PERF RANDOM FULL rolls, UNDO and rolls while Morph blends per engine')
    mode.add_argument('--morph', action='store_true',
                      help='measure panel LOAD B with B != A, Program browsing, blend save and sequencer pages per engine')
    arguments = parser.parse_args()
    if not arguments.output_controls and arguments.dfu_exit is None:
        parser.error('panel qualification requires --dfu-exit')
    raise SystemExit(run(arguments))
