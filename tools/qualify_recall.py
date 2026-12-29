# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Check MIDI Program Change and Pattern recall on DIN and USB against public SysEx readback."""
import argparse
from contextlib import ExitStack
from pathlib import Path
import sys
import time

if not sys.flags.isolated or not sys.flags.no_site:
    raise SystemExit('Run with the pinned Python: python -I -S tools/qualify_recall.py')

sys.path.insert(0, str(Path(__file__).resolve().parent))
from slate_tools.common.files import read_json
from slate_tools.common.paths import MIDI_MAP, ROOT
from slate_tools.device.public_sysex import Client, PATTERN_KINDS, WIRE
from slate_tools.device.midi_transport import APPLICATION_PORT, add_din_port_argument, require_din_port
from slate_tools.device.sequencer_campaign import PublicParameterEditor
from slate_tools.device.windows_midi import MidiPort, POLL_SECONDS
from slate_tools.generation.parameter_validation import ENGINE_NAMES, SINGLE_INSTANCE_ENGINES
from slate_tools.generation.parameters import inputs
from slate_tools.generation.shared_contracts import midi_wire_definition

CONTROL, PROGRAM = 0xB0, 0xC0
_WIRE = midi_wire_definition()
_PROTOCOL_CC = _WIRE['protocol_controllers']
_RECALL_LIBRARIES = _WIRE['recall_libraries']
BANK_MSB, BANK_LSB = _PROTOCOL_CC['bank_select_msb'], _PROTOCOL_CC['bank_select_lsb']
PROGRAM_LIBRARY = _RECALL_LIBRARIES['program']  # CC0 library code.
# Pattern kind -> (CC0 library code, sequencer mode that admits it).
PATTERNS = {
    'acid_pattern': (_RECALL_LIBRARIES['acid_pattern'], 'acid'),
    'linear_pattern': (_RECALL_LIBRARIES['linear_pattern'], 'linear'),
    'euclidean_pattern': (_RECALL_LIBRARIES['euclidean_pattern'], 'euclidean_direct'),
}
PAIRED_ENGINES = tuple(code for code, name in enumerate(ENGINE_NAMES) if name not in SINGLE_INSTANCE_ENGINES)
OCCUPIED = 1 << WIRE['flags']['catalog_slot']['occupied']
ENGINE_MASK = WIRE['codes']['catalog_program_engine_mask']
RECALL_SECONDS = 8
UNCHANGED_SECONDS = 0.5
TIMBRES = {'a': 0, 'b': 1}


class SettingsEditor(PublicParameterEditor):
    """Adds the USB-only public scalars: they have no NRPN route and are addressed by scope."""

    def __init__(self, client):
        super().__init__(client, read_json(MIDI_MAP), inputs()[0])
        scalars = read_json(ROOT / 'firmware/generated/midi/editor_catalog.json')['device_parameters']
        self.scopes = {row['name']: row['scope'] for row in scalars}
        self.routes.update({row['name']: dict(address=row['address'], span=1) for row in scalars})

    def _target(self, name, timbre):
        scope = self.scopes.get(name)
        if scope is None:
            return super()._target(name, timbre)
        return 'device' if scope == 'device' else 'ab'[timbre]


def wait(read, expected, label):
    deadline = time.monotonic() + RECALL_SECONDS
    while (observed := read()) != expected:
        if time.monotonic() >= deadline:
            raise RuntimeError(f'{label}: expected {expected!r}, observed {observed!r}')
        time.sleep(POLL_SECONDS)


def unchanged(read, send, label):
    before = read()
    send()
    time.sleep(UNCHANGED_SECONDS)
    if (observed := read()) != before:
        raise RuntimeError(f'{label}: changed from {before!r} to {observed!r}')


def occupied(client, kind, bank=0):
    """Return the occupied catalog entries of one library and the slot count."""
    program = kind == 'program'
    page = WIRE['paging']['catalog_list_max_entries']['program' if program else 'pattern']
    entries, start, total = [], 1, page
    while start <= total:
        reply = client.catalog_list(kind, start, min(page, total - start + 1), bank=bank)
        total = reply['header']['total_slots']
        count = reply['header']['returned_count']
        if not count:
            break
        entries += [row for row in reply['entries'] if row['flags_engine' if program else 'flags'] & OCCUPIED]
        start += count
    return entries, total


def recall(port, slot, channel=0, selector=None):
    if selector:
        port.short(CONTROL | channel, BANK_MSB, selector[0])
        port.short(CONTROL | channel, BANK_LSB, selector[1])
    port.short(PROGRAM | channel, slot - 1)


def select_program_library(ports):
    """Bank Select is sticky per port and channel."""
    for _, port in ports:
        for channel in TIMBRES.values():
            port.short(CONTROL | channel, BANK_MSB, PROGRAM_LIBRARY)


def sound(client, target):
    """Return the loaded Program's name, engine, bank and slot."""
    row = client.live_status()['timbre'][TIMBRES[target]]
    return row['sound_name'].rstrip(), row['active_engine'], row['program_bank'], row['program_slot']


def identity(entry):
    return entry['name'].rstrip(), entry['flags_engine'] & ENGINE_MASK, entry['bank'], entry['slot']


def require_saved_sounds(status):
    """Recalls replace both sounds; a Project with unsaved changes is fine."""
    states = WIRE['flags']['live_status_state']
    unsaved = sum(1 << states[name] for name in ('program_dirty', 'audition', 'editor_audition'))
    if any(row['state_flags'] & unsaved for row in status['timbre']) or status['header']['pending_confirm_token']:
        raise SystemExit('Save or discard the current sound edits on the device first')


def expect_program(client, target, entry, wire, label):
    # Wait on live status: an export in flight makes the device reject an arriving recall as busy.
    wait(lambda: sound(client, target), identity(entry), label)
    if client.export(target) != wire:
        raise RuntimeError(f'{label}: the sound differs from its library load')


def load(client, target, entry):
    status, reply = client.library_program(target, 'load', entry['slot'], bank=entry['bank'])
    if status not in ('ok', 'staged'):
        raise RuntimeError(f'Program {entry["bank"]:03}/{entry["slot"]:03} load returned {status}: {reply}')
    wait(lambda: sound(client, target), identity(entry), f'USB load of {entry["bank"]:03}/{entry["slot"]:03}')


def library_programs(client):
    """Return the occupied Programs of every populated bank, each with its bank number."""
    return [dict(entry, bank=bank) for bank in client.catalog_banks('program')['banks']
            for entry in occupied(client, 'program', bank)[0]]


def check_programs(client, editor, ports, programs):
    # Timbre A recalls two sounds of one engine; only the second needs CC32.
    first, second = next(((row, other) for row in programs if row['bank'] == 0 for other in programs
                          if other['bank'] and identity(row)[1] == identity(other)[1] and row['name'] != other['name']),
                         (None, None))
    if second is None:
        raise RuntimeError('bank 000 and another Program bank need differently named sounds of one engine')
    # Timbre B recalls engines that run beside any other.
    paired = [row for row in programs if row['bank'] == 0 and identity(row)[1] in PAIRED_ENGINES][:2]
    if len(paired) < 2:
        raise RuntimeError('bank 000 needs two Programs of engines that can run beside any other')
    references = []
    for entry in (first, second):
        load(client, 'a', entry)
        references.append((entry, client.export('a')))
    banks = {row['bank'] for row in programs}
    missing = next(bank for bank in range(len(banks) + 1) if bank not in banks)

    for name, port in ports:
        companion = sound(client, 'b')
        select_program_library(((name, port),))
        for (entry, wire), selector in zip(references, (None, (PROGRAM_LIBRARY, second['bank']))):
            recall(port, entry['slot'], selector=selector)
            expect_program(client, 'a', entry, wire, f'{name} Program Change to {entry["bank"]:03}/{entry["slot"]:03}')
        if sound(client, 'b') != companion:
            raise RuntimeError(f'{name}: a channel 1 Program Change reached Timbre B')
        load(client, 'b', paired[1])
        recall(port, paired[0]['slot'], channel=1)
        wait(lambda: sound(client, 'b'), identity(paired[0]), f'{name} channel 2 Program Change')
        if client.export('a') != references[1][1]:
            raise RuntimeError(f'{name}: a channel 2 Program Change reached Timbre A')
        unchanged(lambda: client.export('a'), lambda: recall(port, first['slot'], selector=(PROGRAM_LIBRARY, missing)),
                  f'{name} missing Program bank {missing:03}')
        select_program_library(((name, port),))
        editor.set('midi.program_receive', 0, 0)
        unchanged(lambda: client.export('a'), lambda: recall(port, first['slot']), f'{name} Program Receive OFF')
        editor.set('midi.program_receive', 1, 0)
        print(f'PASS {name} Program Change: {first["bank"]:03}/{first["slot"]:03} and '
              f'{second["bank"]:03}/{second["slot"]:03}')


def check_patterns(client, editor, ports, kind):
    library, mode = PATTERNS[kind]
    banks = client.catalog_banks(kind)['banks']
    entries = {bank: occupied(client, kind, bank) for bank in banks[:2]}
    targets = [(bank, rows[0]['slot']) for bank, (rows, _) in entries.items() if rows]
    if len(targets) < 2 and banks:
        targets = [(banks[0], row['slot']) for row in entries[banks[0]][0][:2]]
    if len(targets) < 2:
        raise RuntimeError(f'{kind} needs two occupied slots')
    missing = next(bank for bank in range(len(banks) + 1) if bank not in banks)
    rows, total = entries[targets[0][0]]
    empty = next((slot for slot in range(1, total + 1) if slot not in {row['slot'] for row in rows}), None)

    editor.set('linear.mode', mode, 0)
    editor.set('linear.mode', 'off', 1)

    def source(timbre=0):
        value = client.pattern_status(kind, timbre)['active_library']
        return value['source_kind'], value['bank'], value['slot']

    def working():
        return client.pattern_status(kind, 0)['working'][1]

    original = working()
    for name, port in ports:
        editor.set('midi.pattern_receive', 0, 0)
        unchanged(source, lambda: recall(port, targets[0][1], selector=(library, targets[0][0])),
                  f'{name} {kind} Pattern Receive OFF')
        editor.set('midi.pattern_receive', 1, 0)
        # Timbre B shares the channel and accepts Patterns, but its sequencer mode does not match.
        editor.set('midi.receive_channel', 1, 1)
        editor.set('midi.pattern_receive', 1, 1)
        companion = source(1)
        for bank, slot in targets:
            recall(port, slot, selector=(library, bank))
            wait(source, (PATTERN_KINDS[kind], bank, slot), f'{name} {kind} bank {bank:03} slot {slot}')
        if source(1) != companion:
            raise RuntimeError(f'{name}: {kind} reached a timbre in another sequencer mode')
        editor.set('midi.pattern_receive', 0, 1)
        editor.set('midi.receive_channel', 2, 1)
        unchanged(source, lambda: recall(port, targets[0][1], selector=(library, missing)),
                  f'{name} {kind} missing bank {missing:03}')
        if empty is not None:
            unchanged(source, lambda: recall(port, empty, selector=(library, targets[0][0])),
                      f'{name} {kind} empty slot {empty}')
        if working() != original:
            raise RuntimeError(f'{name}: {kind} recall changed the working Pattern')
        print(f'PASS {name} {kind} recall: ' + ', '.join(f'bank {bank:03} slot {slot}' for bank, slot in targets))
    client.library_pattern('return_to_working', kind, 0, 1, original['incarnation'], original['revision'])


def restore_sounds(client, sounds, programs):
    for target, before in sounds.items():
        entry = next((row for row in programs if identity(row) == before), None)
        if entry is None:
            print(f'NOTE Timbre {target.upper()} started as {before[0]!r}, not a library Program; reload the Project')
        else:
            load(client, target, entry)


def run(arguments):
    with ExitStack() as stack:
        incoming = stack.enter_context(MidiPort(arguments.usb_port, incoming=True))
        usb = stack.enter_context(MidiPort(arguments.usb_port))
        din = stack.enter_context(MidiPort(require_din_port(arguments.din_port)))
        client = Client(incoming, usb)
        client.verify_identity()
        require_saved_sounds(client.live_status())
        client.sequencer_action('transport_stop')
        editor = SettingsEditor(client)
        settings = [(name, timbre) for timbre in TIMBRES.values()
                    for name in ('midi.receive_channel', 'midi.program_receive', 'midi.pattern_receive', 'linear.mode')]
        settings += [(name, 0) for name in ('midi.usb.rx', 'midi.din.rx')]
        saved = [(name, timbre, editor.read(name, timbre)) for name, timbre in settings]
        programs = library_programs(client)
        sounds = {target: sound(client, target) for target in TIMBRES}
        try:
            for name in ('midi.usb.rx', 'midi.din.rx'):
                editor.set(name, 1)
            for timbre in TIMBRES.values():
                editor.set('midi.receive_channel', timbre + 1, timbre)
                editor.set('midi.program_receive', 1, timbre)
                editor.set('midi.pattern_receive', 0, timbre)
            ports = ((arguments.din_port, din), (arguments.usb_port, usb))
            select_program_library(ports)
            check_programs(client, editor, ports, programs)
            for kind in PATTERNS:
                check_patterns(client, editor, ports, kind)
        finally:
            select_program_library(((arguments.din_port, din), (arguments.usb_port, usb)))
            restore_sounds(client, sounds, programs)
            for name, timbre, value in saved:
                editor.set(name, value, timbre)
    print('PASS Program Change and Pattern recall')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--usb-port', default=APPLICATION_PORT)
    add_din_port_argument(parser)
    run(parser.parse_args())
