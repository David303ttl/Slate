# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Score every generated CC and NRPN route against Timing R5 readback on DIN and USB."""
import argparse
from contextlib import ExitStack
import math
from pathlib import Path
import struct
import sys
import time

if not sys.flags.isolated or not sys.flags.no_site:
    raise SystemExit('Run with the pinned Python: python -I -S tools/qualify_engine_midi.py')

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
from slate_tools.device.parameter_controls import set_value
from slate_tools.device.midi_transport import APPLICATION_PORT, add_din_port_argument, require_din_port
from measure_linear import PerformanceControls
from slate_tools.images import artifacts
from slate_tools.common.files import write_json
from slate_tools.device import commands, diagnostic_protocol as protocol, public_sysex, rom_entry
from slate_tools.device.midi_automation import (
    automation_map, automation_map_identity, bank_cc_messages, CONTROL_CHANGE, nrpn_messages, nrpn_wire_value,
)
from slate_tools.device.parameter_controls import parameter_catalog
from slate_tools.device.runtime_campaign import Capture
from slate_tools.device.sequencer_campaign import PublicParameterEditor
from slate_tools.device.sub_workload_campaign import check_identity
from slate_tools.device.windows_midi import MidiPort, POLL_SECONDS, TRANSFER_TIMEOUT_SECONDS
from slate_tools.generation.parameters import inputs
from slate_tools.generation.parameter_validation import ENGINE_NAMES, compatible_engines
from slate_tools.generation.wavetable_format import FORMAT as WAVETABLE_FORMAT
from slate_tools.device.bank_fixture import (
    boundary_banks, missing_bank, require_idle_sound, wait_bank_catalog, wait_bank_selection,
)

BOUNDARY_BANK_IDS = boundary_banks()
MISSING_BANK = missing_bank()
ENGINE_SELECTOR = 'engine.selector.engine'
ROLES = ('din', 'usb')
TIMBRES = (0, 1)
RECEIVE_CHANNELS = (1, 2)
LIVE_RUN_LIMIT_SECONDS = 300
CHOICE_SAMPLE_LIMIT = 12
LINEAR_PHRASE = tuple(range(36, 36 + 64))
BANK_KIND_ROUTE = 'absolute_bank_number'
ABSENT_BANK_KEPT_ENGINES = ('fm',)
WAVETABLE_WAVEFORM = 'wt'


def engine_mixes():
    """Legal engine pairs that put every engine on each timbre beside SUB (or Acid for SUB)."""
    mixes = []
    for engine in ENGINE_NAMES:
        partner = 'acid' if engine == 'sub' else 'sub'
        for mix in ((engine, partner), (partner, engine)):
            if compatible_engines(*mix) and mix not in mixes:
                mixes.append(mix)
    return mixes


def route_timbres(route):
    return (0,) if route['target_scope'] == 'global' else TIMBRES


def route_applies(route, engine):
    if route['target_scope'] == 'timbre':
        return engine in route['active_engines']
    return engine == 'acid' if route['parameter'].startswith('acid.') else True


class Coverage:
    """Every generated route is written on each applicable timbre and port, or the run fails."""

    def __init__(self, mapping):
        self.required = {(kind, route['parameter'], timbre, role)
                         for kind in ('cc', 'nrpn') for route in mapping[kind]
                         for timbre in route_timbres(route) for role in ROLES}
        self.required |= {('cc_pair', pair['parameter'], timbre, role)
                          for pair in mapping['cc_pairs'] for timbre in TIMBRES for role in ROLES}
        self.done = set()

    def mark(self, kind, field, timbre, role):
        key = (kind, field, timbre, role)
        if key not in self.required:
            raise RuntimeError(f'route checked outside the generated surface: {key}')
        self.done.add(key)

    def verify(self):
        missing = sorted(self.required - self.done)
        if missing:
            raise RuntimeError(f'{len(missing)} generated routes were not exercised: {missing[:8]}')
        return len(self.required)


def evenly_spaced(cases, limit):
    """Keep the first and last code and evenly spaced codes between them."""
    if len(cases) <= limit:
        return cases
    return [cases[(index * (len(cases) - 1)) // (limit - 1)] for index in range(limit)]


def vectors(route, record, mapping, is_cc, frame_count=0):
    projection = route['projection']
    if projection['kind'] == 'switch':
        tokens = [choice['name'] for choice in record['choices']]
        return [(wire, tokens.index(projection[key])) for wire, key in
                ((0, 'off'), (63, 'off'), (64, 'on'), (127, 'on'))]
    if projection['kind'] == 'boolean_codes':
        return [(item['code'], item['code']) for item in projection['values']]
    if projection['kind'] == 'choice_codes':
        tokens = [choice['name'] for choice in record['choices']]
        cases = [(entry['code'], tokens.index(entry['name'])) for entry in projection['choices']]
        return evenly_spaced(cases, CHOICE_SAMPLE_LIMIT)
    maximum = (1 << (protocol.DATA_BITS if is_cc else route['resolution_bits'])) - 1
    native = record['native']
    # A frame field spans the first to the last frame of its selected bank.
    cases = [(0, native['min']), (maximum, frame_count or native['max'])]
    if record['midi'].get('owner_constraint'):
        # A mid-grid bandwidth and base can coexist under the filter ceiling.
        mid = (maximum + 1) // 2
        fine = record['editor']['fine_step']
        last = round((native['max'] - native['min']) / fine)
        position = (mid * last + maximum // 2) // maximum
        cases[-1] = (mid, native['min'] + position * fine)
    if 'center_wire' in projection:
        cases.insert(1, (projection['center_wire'], 0))
    if projection['kind'] == 'editor_scale':
        first = projection['first_index']
        positions = mapping['editor_scales'][projection['scale']][first:first + projection['position_count']]
        mid = (maximum + 1) // 2
        cases.insert(1, (mid, positions[(mid * (len(positions) - 1) + maximum // 2) // maximum]))
    return cases


def default_last(cases, record, timbre, engine):
    """Leave each field at its default so one route cannot constrain the next (ACID mode and NOTE trigger)."""
    contexts = record['defaults']
    default = next((value for context, value in contexts.items() if context.split('.')[0] == engine),
                   contexts.get(('a', 'b')[timbre], contexts.get('startup')))
    if record['type'] == 'enum' and isinstance(default, str):
        default = [choice['name'] for choice in record['choices']].index(default)
    return sorted(cases, key=lambda case: case[1] == default)


def index_offsets(route):
    """Corner positions of every index dimension as span offsets."""
    dimensions = route.get('index_dimensions') or []
    if not dimensions:
        return [0]
    first = [0] * len(dimensions)
    last = [dimension['count'] - 1 for dimension in dimensions]
    corners = [first, last]
    if len(dimensions) == 2:
        corners += [[last[0], 0], [0, last[1]]]
    return [sum(position * dimension['stride'] for position, dimension in zip(corner, dimensions))
            for corner in corners]


def route_messages(route, kind, timbre, wire, offset=0):
    if kind == 'cc':
        return [(CONTROL_CHANGE | timbre, route['controller'], wire)]
    return nrpn_messages(dict(route, address=route['address'] + offset), timbre, wire)


def is_bank_dependent(route, record):
    return route['projection']['kind'] == BANK_KIND_ROUTE or bool(record.get('bank_parameter'))


def exercise_routes(device, mapping, records, coverage):
    """Write every non-bank route once per timbre and port and mark it covered."""
    for kind in ('cc', 'nrpn'):
        for route in mapping[kind]:
            field = route['parameter']
            record = records[field]
            if field == ENGINE_SELECTOR or is_bank_dependent(route, record):
                continue
            for timbre in route_timbres(route):
                if not route_applies(route, device.mix[timbre]):
                    continue
                for role in ROLES:
                    if (kind, field, timbre, role) in coverage.done:
                        continue
                    if field.startswith('linear.step_'):
                        device.record_phrase(timbre)
                    offsets = index_offsets(route) if kind == 'nrpn' else [0]
                    for offset in offsets:
                        cases = default_last(vectors(route, record, mapping, kind == 'cc'), record, timbre, device.mix[timbre])
                        for wire, expected in cases:
                            device.check(role, field, timbre, route_messages(route, kind, timbre, wire, offset),
                                         expected, offset=offset)
                    coverage.mark(kind, field, timbre, role)


def exercise_banks(device, mapping, records, coverage):
    """Select every boundary bank by CC pair and NRPN, then write the fields that depend on it."""
    pairs = {pair['parameter']: pair for pair in mapping['cc_pairs']}
    banks = device.banks
    for timbre, engine in enumerate(device.mix):
        for role in ROLES:
            for route in mapping['nrpn']:
                field = route['parameter']
                if route['projection']['kind'] != BANK_KIND_ROUTE or engine not in route['active_engines']:
                    continue
                pair = pairs.get(field)
                selected = BOUNDARY_BANK_IDS[-1]
                if pair:
                    for number in BOUNDARY_BANK_IDS:
                        device.select_bank(role, field, timbre, bank_cc_messages(mapping, field, timbre, number),
                                           number)
                    coverage.mark('cc_pair', field, timbre, role)
                for number in reversed(BOUNDARY_BANK_IDS):
                    device.select_bank(role, field, timbre,
                                       nrpn_messages(route, timbre, nrpn_wire_value(route, number)), number)
                coverage.mark('nrpn', field, timbre, role)
                if pair:
                    burst = [message for number in BOUNDARY_BANK_IDS
                             for message in bank_cc_messages(mapping, field, timbre, number)]
                    device.select_bank(role, field, timbre, burst, selected)
                device.check_missing_bank(role, route, pair, timbre)
                device.published(field, timbre, selected)
            for kind in ('cc', 'nrpn'):
                for route in mapping[kind]:
                    field = route['parameter']
                    record = records[field]
                    bank_field = record.get('bank_parameter')
                    if (route['target_scope'] != 'timbre' or engine not in route['active_engines']
                            or not bank_field or route['projection']['kind'] == BANK_KIND_ROUTE):
                        continue
                    required = WAVETABLE_FORMAT[record['bank_kind']]['kind']
                    present = [number for number, row in banks.items() if row['kind'] == required]
                    numbers = sorted({min(present), max(present), max(present, key=lambda n: banks[n]['frame_count'])})
                    bank_route = next(row for row in mapping['nrpn'] if row['parameter'] == bank_field)
                    bank_pair = pairs.get(bank_field)
                    waveform = bank_field.rsplit('.', 1)[0] + '.waveform'
                    if waveform in records:
                        # An FM operator reads its bank only while its waveform is WT, and only SINGLE banks load.
                        first = nrpn_messages(bank_route, timbre, nrpn_wire_value(bank_route, numbers[0]))
                        device.select_bank(role, bank_field, timbre, first, numbers[0])
                        device.controls.set(waveform, WAVETABLE_WAVEFORM, timbre)
                    for number in numbers:
                        messages = (bank_cc_messages(mapping, bank_field, timbre, number) if bank_pair else
                                    nrpn_messages(bank_route, timbre, nrpn_wire_value(bank_route, number)))
                        device.select_bank(role, bank_field, timbre, messages, number)
                        count = banks[number]['frame_count'] if record['bank_kind'] == 'single' else 0
                        for wire, expected in vectors(route, record, mapping, kind == 'cc', frame_count=count):
                            device.check(role, field, timbre, route_messages(route, kind, timbre, wire), expected)
                            if count:
                                device.published(bank_field, timbre, number, expected)
                    if waveform in records:
                        device.controls.set(waveform, records[waveform]['choices'][0]['name'], timbre)
                    coverage.mark(kind, field, timbre, role)


def exercise_selector(device, mapping, records, coverage):
    """Select every engine on both timbres by CC and NRPN while both patches are clean."""
    nrpn = next(route for route in mapping['nrpn'] if route['parameter'] == ENGINE_SELECTOR)
    cc = next(route for route in mapping['cc'] if route['parameter'] == ENGINE_SELECTOR)
    tokens = [choice['name'] for choice in records[ENGINE_SELECTOR]['choices']]
    pair = device.mix
    for role in ROLES:
        for timbre, engine in enumerate(pair):
            for kind, route in (('cc', cc), ('nrpn', nrpn)):
                for choice in sorted(nrpn['projection']['choices'], key=lambda c: c['name'] == engine):
                    device.check(role, ENGINE_SELECTOR, timbre,
                                 route_messages(route, kind, timbre, choice['code']), tokens.index(choice['name']))
                coverage.mark(kind, ENGINE_SELECTOR, timbre, role)


def exercise(device, mapping, records):
    """Run every route class against `device` and return the number of routes covered."""
    coverage = Coverage(mapping)
    exercise_selector(device, mapping, records, coverage)
    device.shared_channel_checks()
    for mix in engine_mixes():
        device.select_mix(mix)
        exercise_routes(device, mapping, records, coverage)
        exercise_banks(device, mapping, records, coverage)
    return coverage.verify()


def active_value(capture, catalog, field, timbre):
    parameter, descriptor = catalog[field]
    reply = capture.read(protocol.PARAMETER_READ, timbre=timbre, parameter=parameter)
    if reply['timbre'] != timbre or reply['parameter'] != parameter:
        raise ValueError(f'wrong readback identity: {reply}')
    if reply['result'] != protocol.FORMAT['parameter']['results'].index('success'):
        raise RuntimeError(f'{field} read failed: {reply}')
    wire_type = '<f' if descriptor['type'] == 'continuous' else '<i'
    return struct.unpack(wire_type, reply['value_bits'].to_bytes(4, 'little'))[0]


def matches(value, expected):
    return value == expected or (isinstance(value, float) and math.isclose(value, expected, rel_tol=1e-6, abs_tol=1e-7))


class Device:
    """Hardware side: write through MIDI, read back through the diagnostic or public protocol."""

    def __init__(self, capture, client, ports, mapping, records, catalog, report, banks):
        self.capture, self.client, self.ports = capture, client, ports
        self.mapping, self.records, self.catalog = mapping, records, catalog
        self.report, self.banks = report, banks
        self.controls = PerformanceControls(capture)
        self.editor = PublicParameterEditor(client, mapping, inputs()[0])
        self.deadline = time.monotonic() + LIVE_RUN_LIMIT_SECONDS
        self.mix = ('sub', 'acid')
        self.recorded = set()

    def select_mix(self, mix):
        self.controls.select_mix(mix)
        self.mix = mix

    def record_phrase(self, timbre):
        if timbre not in self.recorded:
            self.controls.record(self.ports['usb'], timbre, LINEAR_PHRASE)
            self.recorded.add(timbre)

    def check(self, role, field, timbre, messages, expected, *, offset=0):
        if time.monotonic() > self.deadline:
            raise TimeoutError(f'route qualification exceeded {LIVE_RUN_LIMIT_SECONDS} s')
        case = dict(field=field, timbre=timbre, messages=messages, expected=expected)
        self.report['routes'][role].append(case)
        record = self.records[field]
        if record['type'] == 'enum' and record['owner'] != 'timbre':
            expected = record['choices'][expected]['name']
        for message in messages:
            self.ports[role].short(*message)
        deadline = time.monotonic() + TRANSFER_TIMEOUT_SECONDS
        while time.monotonic() < deadline:
            if record['owner'] == 'timbre':
                value = active_value(self.capture, self.catalog, field, timbre)
            else:
                value = self.editor.read(field, timbre, offset)
            case['observed'] = value
            if matches(value, expected):
                return
            time.sleep(POLL_SECONDS)
        raise RuntimeError(f'active value did not match: {case}')

    def select_bank(self, role, field, timbre, messages, number):
        self.check(role, field, timbre, messages, number)
        self.published(field, timbre, number)

    def published(self, field, timbre, number, frame=None):
        selectors = [row['parameter'] for row in self.mapping['cc_pairs']]
        if field in selectors and number in self.banks:
            wait_bank_selection(self.client, number, self.banks[number], index=selectors.index(field),
                                frame=frame, timbre=timbre)

    def check_missing_bank(self, role, route, pair, timbre):
        """Wavetable rejects a bank absent from the shared USB catalog over the generated CC pair and NRPN."""
        field = route['parameter']
        prior = active_value(self.capture, self.catalog, field, timbre)
        if self.mix[timbre] in ABSENT_BANK_KEPT_ENGINES:
            # An absent optional bank silences its operator and stays selected.
            self.check(role, field, timbre, nrpn_messages(route, timbre, nrpn_wire_value(route, MISSING_BANK)),
                       MISSING_BANK)
            self.check(role, field, timbre, nrpn_messages(route, timbre, nrpn_wire_value(route, prior)), prior)
            return
        marker_route = next(row for row in self.mapping['cc']
                            if row['target_scope'] == 'timbre' and row['active_engines'] == [self.mix[timbre]]
                            and self.records[row['parameter']]['type'] == 'continuous'
                            and not is_bank_dependent(row, self.records[row['parameter']]))
        marker = marker_route['parameter']
        cases = vectors(marker_route, self.records[marker], self.mapping, True)
        low, high = cases[0], cases[-1]
        requests = {'NRPN': nrpn_messages(route, timbre, nrpn_wire_value(route, MISSING_BANK))}
        if pair:
            requests['CC'] = bank_cc_messages(self.mapping, field, timbre, MISSING_BANK)
        # Order each negative check behind an observable write on the same input.
        for protocol_name, messages in requests.items():
            target = high if matches(active_value(self.capture, self.catalog, marker, timbre), low[1]) else low
            messages.append((CONTROL_CHANGE | timbre, marker_route['controller'], target[0]))
            self.check(role, marker, timbre, messages, target[1])
            observed = active_value(self.capture, self.catalog, field, timbre)
            case = dict(field=field, timbre=timbre, bank=MISSING_BANK,
                        protocol=protocol_name, retained=observed, expected=prior)
            self.report['routes'][role].append(case)
            if observed != prior:
                raise RuntimeError(f'missing USB bank was accepted: {case}')

    def shared_channel_checks(self):
        cutoff = 'filter.synthesis.lowpass.cutoff'
        nrpn = next(r for r in self.mapping['nrpn'] if r['parameter'] == cutoff)
        cc, = {r['controller'] for r in self.mapping['cc'] if r['parameter'] == cutoff}
        self.capture.read()
        set_value(self.capture, self.catalog, 'midi.receive_channel', 1, timbre=1)
        try:
            for route_index, role in enumerate(ROLES):
                def check(timbre, messages, expected):
                    self.check(role, cutoff, timbre, messages, expected)
                check(0, [(CONTROL_CHANGE, cc, 0)], 0)
                check(1, [], 0)
                check(0, [(CONTROL_CHANGE, cc, 127)], 1)
                check(1, [], 1)
                check(0, nrpn_messages(nrpn, 0, 0), 0)
                check(1, [], 0)
                # CC125 Omni On followed by a write on the unmatched channel.
                # A positive same-input edit on a different field orders the observation.
                attack = 'env.amp.attack.duration'
                attack_cc = next(r['controller'] for r in self.mapping['cc'] if r['parameter'] == attack)
                marker_wire = 0 if route_index == 0 else protocol.DATA_MASK
                expected = self.catalog[attack][1]['native']['min' if route_index == 0 else 'max']
                from slate_tools.generation.shared_contracts import midi_wire_definition
                omni_on = midi_wire_definition()['protocol_controllers']['omni_on']
                self.check(role, attack, 0, [(CONTROL_CHANGE, omni_on, 0), (CONTROL_CHANGE | 1, cc, protocol.DATA_MASK),
                                             (CONTROL_CHANGE, attack_cc, marker_wire)], expected)
                check(1, [], 0)
        finally:
            set_value(self.capture, self.catalog, 'midi.receive_channel', 2, timbre=1)


def run(args):
    commands.require_verification(profile='timing')
    image = artifacts.inspection('application', timing=True)['developer_image']
    mapping = automation_map()
    catalog = parameter_catalog(engines=mapping['supported_engines'], include_system=True)
    records = {record['name']: record for record in inputs()[0]['parameters']}
    report = dict(image=image, mapping=automation_map_identity(), routes={role: [] for role in ROLES}, passed=False)
    if args.output.exists():
        raise FileExistsError(args.output)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    # Each run starts from a clean booted Project and leaves one.
    rom_entry.reboot(args.usb_port)
    try:
        with ExitStack() as stack:
            incoming = stack.enter_context(MidiPort(args.usb_port, incoming=True))
            usb = stack.enter_context(MidiPort(args.usb_port))
            din = stack.enter_context(MidiPort(require_din_port(args.din_port)))
            capture = Capture(incoming, usb)
            client = public_sysex.Client(incoming, usb)
            client.verify_identity()
            capture.read()
            check_identity(capture.read(protocol.PROFILE_STATUS), image)
            require_idle_sound(client.live_status())
            bank_data = report['usb_library'] = wait_bank_catalog(client)
            banks = {row['bank']: row for row in bank_data['banks']}
            device = Device(capture, client, {'din': din, 'usb': usb}, mapping, records, catalog, report, banks)
            for timbre, channel in enumerate(RECEIVE_CHANNELS):
                device.controls.set('midi.receive_channel', channel, timbre)
            device.mix = ('sub', 'acid')
            covered = exercise(device, mapping, records)
            report['passed'] = True
    finally:
        write_json(args.output, report)
        rom_entry.reboot(args.usb_port)
    print(f'PASS CC/NRPN adopted-value checks: {covered} routes on every timbre and port;',
          {role: len(cases) for role, cases in report['routes'].items()})


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--usb-port', default=APPLICATION_PORT)
    add_din_port_argument(parser)
    parser.add_argument('--output', type=Path, required=True)
    run(parser.parse_args())
