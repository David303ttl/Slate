# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Generated diagnostic binding, status layout validation and wire agreement checks."""
from slate_tools.build import toolchain
from slate_tools.common.paths import HOST_TESTS, PRESET_LIMITS, ROOT
from copy import deepcopy
import json
from pathlib import Path
import tempfile
from unittest.mock import patch

from slate_tools.common.files import read_json
from slate_tools.common import preset_files
from slate_tools.common.licensing import notice
from slate_tools.device import diagnostic_snapshot as snapshot
from slate_tools.device import diagnostic_protocol as protocol
from slate_tools.device.runtime_campaign import Capture
from slate_tools.generation import diagnostics as generator
from slate_tools.generation import shared_contracts


def rejected(action):
    try:
        action()
    except ValueError:
        return
    raise AssertionError('malformed diagnostic definition accepted')


def agreement(payload, expected):
    assert snapshot.decode(payload) == expected, 'diagnostic field agreement'


def capture_phase_sequence():
    class Incoming:
        def __init__(self):
            self.frames = []

        def receive(self):
            frames, self.frames = self.frames, []
            return frames

    class Outgoing:
        def __init__(self, incoming):
            self.incoming = incoming
            self.requests = []

        def sysex(self, request):
            self.requests.append(request)
            self.incoming.frames = [bytes((protocol.START, protocol.END))]

    incoming = Incoming()
    outgoing = Outgoing(incoming)
    capture = Capture(incoming, outgoing)
    phase_reads = 0

    def fake_reply(_wire, transaction):
        nonlocal phase_reads
        request = outgoing.requests[-1]
        operation = request[protocol.PAYLOAD_OFFSET + 1]
        request_transaction = request[protocol.TRANSACTION_OFFSET] | (
            request[protocol.TRANSACTION_OFFSET + 1] << protocol.DATA_BITS)
        assert request_transaction == transaction
        if operation == protocol.PHASE_SNAPSHOT:
            phase_reads += 1
            return {'next_pause_transaction': 11} if phase_reads == 1 else {'phase': 1}
        assert operation == protocol.PAUSE_AUDIO
        assert transaction == 11, 'phase read must retain the next pause transaction'
        return {'next_pause_transaction': 12}

    with patch.object(protocol, 'reply', side_effect=fake_reply):
        first = capture.read(protocol.PHASE_SNAPSHOT)
        assert first['next_pause_transaction'] == 11
        second = capture.read(protocol.PHASE_SNAPSHOT)
        assert second == {'phase': 1} and capture.next_pause_transaction == 11
        paused = capture.read(protocol.PAUSE_AUDIO)
        assert paused['next_pause_transaction'] == 12
    assert [request[protocol.PAYLOAD_OFFSET + 1] for request in outgoing.requests] == [
        protocol.PHASE_SNAPSHOT, protocol.PHASE_SNAPSHOT, protocol.PAUSE_AUDIO]


def run():
    capture_phase_sequence()
    with tempfile.TemporaryDirectory() as temporary:
        root = Path(temporary)
        for definition in (shared_contracts.DISPLAY_DEFINITION, shared_contracts.MIDI_DEFINITION,
                           shared_contracts.USB_DEFINITION):
            path = root / definition
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes((ROOT / definition).read_bytes())
        limits = PRESET_LIMITS.relative_to(ROOT)
        (root / limits).parent.mkdir(parents=True, exist_ok=True)
        (root / limits).write_bytes((ROOT / limits).read_bytes())
        parameters = Path('definitions/parameters/parameters.json')
        (root / parameters).parent.mkdir(parents=True, exist_ok=True)
        (root / parameters).write_bytes((ROOT / parameters).read_bytes())
        assert shared_contracts.render(root) == shared_contracts.render()
        for definition, reader, mutations in (
            (shared_contracts.DISPLAY_DEFINITION, shared_contracts.display_geometry,
             ({'columns': 0}, {'columns': True}, {'rows': 2}, {'schema': True}, {'extra': 1})),
            (shared_contracts.MIDI_DEFINITION, shared_contracts.midi_data_bits,
             ({'data_bits': 8}, {'data_bits': True}, {'schema': 2}, {'extra': 1})),
            (shared_contracts.USB_DEFINITION, shared_contracts.usb_names,
             ({'product_name': ''}, {'product_name': 'Sl\u00e4te'}, {'product_name': 'A"B'}, {'editor_cable_name': 1},
              {'product_name': 'S' * (shared_contracts.USB_NAME_CHARACTERS + 1)}, {'schema': 2}, {'extra': 'x'})),
        ):
            path = root / definition
            original = read_json(path)
            for changes in mutations:
                path.write_text(json.dumps(original | changes), encoding='utf-8')
                rejected(lambda: reader(root))
            path.write_text(json.dumps(original), encoding='utf-8')
        shared_contracts.generate(root=root)
        for path in shared_contracts.render():
            original = (root / path).read_bytes()
            (root / path).write_bytes(original + b' ')
            rejected(lambda: shared_contracts.generate(root=root, check=True))
            (root / path).write_bytes(original)
        shared_contracts.generate(root=root, check=True)
    data = read_json(ROOT / generator.DEFINITION)
    assert generator.render(data) == generator.render(deepcopy(data))
    metric_limit = deepcopy(data)
    metrics = metric_limit['metrics']
    metrics.extend({'name': f'fixture_metric_{index}', 'source': 'snapshot_version', 'timing': False}
                   for index in range(len(metrics), generator.MAX_METRICS))
    assert len(metrics) == generator.MAX_METRICS
    generator.render(metric_limit)
    metrics.append({'name': 'excess_metric', 'source': 'snapshot_version', 'timing': False})
    rejected(lambda: generator.render(metric_limit))
    parameter_request = protocol.request(1, protocol.PARAMETER_WRITE, timbre=1, parameter=24,
                                         value_bits=0x3f666666)
    assert len(parameter_request) == protocol.PARAMETER_REQUEST_BYTES
    assert parameter_request[protocol.LENGTH_OFFSET] == protocol.PARAMETER_REQUEST_PAYLOAD_BYTES
    for operation in protocol.PROGRAM_STATE:
        program_request = protocol.request(1, operation, page=4)
        assert len(program_request) == protocol.PROGRAM_REQUEST_BYTES
        assert program_request[protocol.LENGTH_OFFSET] == protocol.PROGRAM_REQUEST_PAYLOAD_BYTES
        assert program_request[protocol.PAYLOAD_OFFSET + 1:protocol.PAYLOAD_OFFSET + 3] == bytes((operation, 4))
        rejected(lambda: protocol.request(1, operation, page=256))
    for arguments in ({'timbre': -1, 'parameter': 24}, {'timbre': 0, 'parameter': 1 << 32},
                      {'timbre': 0, 'parameter': 24, 'value_bits': -1}):
        rejected(lambda: protocol.request(1, protocol.PARAMETER_WRITE, **arguments))
    rejected(lambda: protocol.request(1, protocol.PARAMETER_READ, timbre=0, parameter=24, value_bits=1))
    # A FAT request carries kind, one-based project and bank in successive bytes of its first word.
    fat_request = protocol.request(1, protocol.FAT_BROWSE, kind=1, slot=1, project=2, bank=17)
    assert fat_request != protocol.request(1, protocol.FAT_BROWSE, kind=1, slot=1, project=2)
    rejected(lambda: protocol.request(1, protocol.FAT_BROWSE, kind=1, slot=1, bank=128))
    rejected(lambda: protocol.request(1, protocol.PARAMETER_READ, timbre=0, parameter=24, bank=1))
    assert len(data['fields']) * data['constants']['word_bytes'] == data['constants']['max_payload_bytes'] == 192
    assert len(data['phase_fields']) * data['constants']['word_bytes'] == 60
    phase_only = ['stack_high_water_bytes', 'clipped_samples', 'non_finite_samples', 'conversion_saturations',
                  'filter_state_resets']
    assert all(field not in data['fields'] for field in phase_only)
    assert data['phase_fields'][-len(phase_only):] == phase_only
    assert data['constants']['snapshot_version'] == 6
    profile = data['profile']
    assert [scope['id'] for scope in profile['scopes']] == list(range(len(profile['scopes'])))
    assert [scope['name'] for scope in profile['scopes'][:7]] == list(generator.diagnostic_profile.SNAPSHOT_SCOPES)
    for mutate in (
        lambda value: value['scopes'][0].update(id=1),
        lambda value: value['scopes'][1].update(name='dac_isr'),
        lambda value: value['scopes'][7].update(parent=7),
        lambda value: value['scopes'][7].update(unit='sample'),
        lambda value: value['scopes'][7].update(group='unknown'),
        lambda value: value['scopes'][18].update(name='b_wrong_operation'),
        lambda value: value['groups'].update(engine=True),
        lambda value: value['histogram_percent'].reverse(),
        lambda value: value.update(version=True),
        lambda value: value['states'].reverse(),
        lambda value: value['flags'].update(available=True),
        lambda value: value['wire']['header_fields'].append('tag'),
        lambda value: value['wire'].update(tag=True),
        lambda value: value['wire'].update(peak_fields=['word_' + str(index) for index in range(48)]),
    ):
        bad = deepcopy(data); mutate(bad['profile']); rejected(lambda: generator.render(bad))
    generated = json.loads(generator.render(data)[generator.DIRECTORY / 'diagnostic_format.json'])
    constants = generated['constants']
    wire_bytes = (constants['payload_offset'] + constants['max_payload_bytes'] +
                  (constants['max_payload_bytes'] + constants['pack_group_bytes'] - 1) //
                  constants['pack_group_bytes'] + constants['trailer_bytes'])
    assert wire_bytes == 237
    exact_wire_limit = deepcopy(data)
    exact_wire_limit['constants']['max_wire_bytes'] = wire_bytes
    generator.render(exact_wire_limit)
    for mutate in (
        lambda value: value.update(unknown=1),
        lambda value: value.update(schema=True),
        lambda value: value['metrics'][0].update(name='a' * (generator.MAX_METRIC_NAME_CHARACTERS + 1)),
        lambda value: value['metrics'][0].update(source='status.' + 'a' * generator.MAX_SOURCE_CHARACTERS),
        lambda value: value['fields'].append(value['fields'][0]),
        lambda value: value['phase_fields'].append(value['phase_fields'][0]),
        lambda value: value['midi_edit_fields'].append(value['midi_edit_fields'][0]),
        lambda value: value['usb_timing_fields'].append(value['usb_timing_fields'][0]),
        lambda value: value.update(phase_fields=list(value['fields'])),
        lambda value: value['metrics'][0].update(source='arbitrary_call()'),
        lambda value: value['metrics'][-1].update(timing=False),
        lambda value: value['metrics'][0].update(source='status.audio.faults; injected()'),
        lambda value: value['display'].update(load_column=19),
        lambda value: value['display'].update(cycles_column=13),
        lambda value: value['display'].update(worst_label='BIGGEST'),
        lambda value: value['display'].update(title='X' * 21),
        lambda value: value['constants'].update(payload_offset=14),
        lambda value: value['constants'].update(max_payload_bytes=193),
        lambda value: value['constants'].update(max_payload_bytes=208),
        lambda value: value['constants'].update(max_wire_bytes=wire_bytes - 1),
        lambda value: value['constants'].update(max_wire_bytes=generator.LOCKED_MAX_SYSEX_WIRE_BYTES + 1),
        lambda value: value['parameter']['constants'].update(request_payload_bytes=11),
        lambda value: value['parameter']['constants'].update(value_offset=7),
        lambda value: value['parameter']['fields'].reverse(),
        lambda value: value['parameter']['results'].append('unchecked'),
    ):
        bad = deepcopy(data); mutate(bad); rejected(lambda: generator.render(bad))
    with tempfile.TemporaryDirectory() as temporary:
        root = Path(temporary)
        generator.generate(root=root)
        generator.generate(root=root, check=True)
        for path in generator.render(data):
            original = (root / path).read_bytes()
            (root / path).write_bytes(original + b' ')
            rejected(lambda: generator.generate(root=root, check=True))
            (root / path).write_bytes(original)
    values, setup = {}, []
    for index, metric in enumerate(data['metrics']):
        name, source = metric['name'], metric['source']
        value = 100 + index
        if source == 'snapshot_version': value = data['constants']['snapshot_version']
        elif source == 'now_us': value = 0x12345678
        elif source == 'SLATE_AUDIO_BLOCK_CYCLES': value = 127904
        elif source == 'producer_margin_cycles': value = 127904 - values['producer_maximum_cycles']
        elif source == 'next_pause_transaction': setup.append(f' const uint16_t {source} = {value};')
        else:
            if source == 'status.timing_available': value = 1
            if source == 'status.storage_status': value = 4  # FAT directory traversal limit
            setup.append(f' {source} = {value};')
        values[name] = value
    source = notice('test.cpp') + '''#include "diagnostic_snapshot.h"
#include "timing_profile.h"
#include "diagnostics.h"
#include "usb_audio_endpoint.h"
#include <cassert>
#include <cstring>
#include <cstdio>
static slate::CycleStatistics scopes[SLATE_TIMING_SCOPE_COUNT];
volatile struct slate_diagnostics slate_diagnostics{};
void slate::timing_snapshot(CycleStatistics (&result)[SLATE_TIMING_SCOPE_COUNT]) {
 for (uint32_t index = 0; index < SLATE_TIMING_SCOPE_COUNT; ++index) result[index] = scopes[index];
}
slate::CycleStatistics slate::timing_usb_irq_snapshot() { return {345, 625, 73, 73}; }
slate::CycleStatistics slate::timing_host_irq_snapshot() { return {103, 190, 21, 21}; }
const slate::ProfileWindow& slate::timing_profile_window() {
 static slate::ProfileWindow window{};
 window.usb_service_maximum_gap_us = 71;
 window.host_service_maximum_gap_us = 108;
 window.wavetable_fade_blocks = 29;
 window.wavetable_dual_fade_blocks = 17;
 return window;
}
extern "C" uint32_t slate_audio_ring_minimum(void) { return 42; }
extern "C" struct slate_usb_audio_stats slate_usb_audio_status(void) { return {1, 91, 4, 22, 32, 2, 87}; }
int main() {
 slate::RuntimeStatus status{};
''' + '\n'.join(setup) + '''
 slate::DiagnosticSnapshot captured{};
 slate::capture_diagnostics(captured, status, 0x12345678, slate::DiagnosticOperation::snapshot, next_pause_transaction);
 for (uint32_t word : captured.words) std::printf("%08x", static_cast<unsigned>(word));
 std::puts("");
 const uint32_t phase_words = slate::capture_diagnostics(captured, status, 0x12345678, slate::DiagnosticOperation::phase_snapshot, next_pause_transaction);
 for (uint32_t index = 0; index < phase_words; ++index) std::printf("%08x", static_cast<unsigned>(captured.words[index]));
 std::puts("");
 const uint32_t midi_edit_words = slate::capture_diagnostics(captured, status, 0x12345678, slate::DiagnosticOperation::midi_edit_status, next_pause_transaction);
 for (uint32_t index = 0; index < midi_edit_words; ++index) std::printf("%08x", static_cast<unsigned>(captured.words[index]));
 std::puts("");
 const uint32_t usb_timing_words = slate::capture_diagnostics(captured, status, 0x12345678, slate::DiagnosticOperation::usb_timing, next_pause_transaction);
 for (uint32_t index = 0; index < usb_timing_words; ++index) std::printf("%08x", static_cast<unsigned>(captured.words[index]));
 std::puts("");
}
'''
    path = HOST_TESTS / 'diagnostic_definition_bindings.cpp'
    path.parent.mkdir(parents=True, exist_ok=True)
    if not path.is_file() or path.read_text(encoding='utf-8') != source:
        path.write_text(source, encoding='utf-8', newline='\n')
    from slate_tools.checks.host_tests import build_targets
    build_targets('diagnostic_metadata_test', 'diagnostic_definition')
    executable = path.parent / ('diagnostic_definition' + toolchain.host_executable_suffix())
    output = toolchain.run([executable], capture=True)
    lines = output.splitlines()
    assert len(lines) == 4
    words = [int(lines[0][start:start + 8], 16) for start in range(0, len(lines[0]), 8)]
    payload = snapshot.WIRE.pack(*words)
    expected = {field: values[field] for field in data['fields']}
    agreement(payload, expected)
    # Every adjacent catalog swap must be detected, including loss/fault fields.
    for index in range(len(snapshot.FIELDS) - 1):
        names = list(snapshot.FIELDS)
        names[index], names[index + 1] = names[index + 1], names[index]
        with patch.object(snapshot, 'FIELDS', tuple(names)):
            try: agreement(payload, expected)
            except (AssertionError, ValueError): pass
            else: raise AssertionError('diagnostic catalog drift escaped agreement test')
    phase_words = [int(lines[1][start:start + 8], 16) for start in range(0, len(lines[1]), 8)]
    phase_payload = snapshot.PHASE_WIRE.pack(*phase_words)
    phase_expected = {field: values[field] for field in data['phase_fields']}
    agreement(phase_payload, phase_expected)
    phase_words[snapshot.PHASE_FIELDS.index('version')] = snapshot.SNAPSHOT_VERSION - 1
    rejected(lambda: snapshot.decode(snapshot.PHASE_WIRE.pack(*phase_words)))
    midi_edit_words = [int(lines[2][start:start + 8], 16) for start in range(0, len(lines[2]), 8)]
    agreement(snapshot.MIDI_EDIT_WIRE.pack(*midi_edit_words),
              {field: values[field] for field in data['midi_edit_fields']})
    usb_words = [int(lines[3][start:start + 8], 16) for start in range(0, len(lines[3]), 8)]
    usb = snapshot.decode(snapshot.USB_TIMING_WIRE.pack(*usb_words))
    expected_usb = dict(version=snapshot.SNAPSHOT_VERSION, usb_irq_samples=73, usb_irq_current_cycles=345,
                        usb_irq_maximum_cycles=625, audio_ring_minimum_frames=42,
                        usb_service_maximum_gap_us=71, host_service_maximum_gap_us=108,
                        sector_workspace_bytes=1024,
                        usb_audio_active=1, usb_audio_packets=91, usb_audio_missed_packets=4,
                        usb_audio_silence_frames=22, usb_audio_dropped_frames=32, usb_audio_faults=2,
                        usb_audio_buffered_frames=87, host_irq_samples=21, host_irq_maximum_cycles=190,
                        wavetable_fade_blocks=29,
                        wavetable_dual_fade_blocks=17)
    assert {name: usb[name] for name in expected_usb} == expected_usb
    assert 0 < usb['preset_candidate_bytes'] <= preset_files.local_limits()['candidate_budget_bytes']
    assert all(usb[name] > 0 for name in ('control_snapshot_bytes', 'linear_phrase_bytes', 'engine_timbre_bank_bytes'))
    for index in range(len(snapshot.PHASE_FIELDS) - 1):
        names = list(snapshot.PHASE_FIELDS)
        names[index], names[index + 1] = names[index + 1], names[index]
        with patch.object(snapshot, 'PHASE_FIELDS', tuple(names)):
            try: agreement(phase_payload, phase_expected)
            except (AssertionError, ValueError): pass
            else: raise AssertionError('phase diagnostic catalog drift escaped agreement test')
    print('PASS diagnostics: field bindings, exhaustive catalog swaps, schema bounds and freshness')
