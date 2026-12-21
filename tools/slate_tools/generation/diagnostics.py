# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Bounded diagnostic wire and read-only display definitions."""
import json
import re
from pathlib import Path

from slate_tools.common.files import read_json
from slate_tools.common.generated_artifacts import synchronize
from slate_tools.common.licensing import licensed_artifacts
from slate_tools.common.paths import ROOT
from slate_tools.common.text import ASCII_PRINTABLE_MINIMUM_CODEPOINT, ASCII_PRINTABLE_MAXIMUM_CODEPOINT
from slate_tools.generation import shared_contracts, diagnostic_profile
DISPLAY_COLUMNS, DISPLAY_ROWS = shared_contracts.display_geometry()

DIRECTORY = Path('firmware/generated/diagnostics')
DEFINITION = Path('definitions/diagnostics/runtime.json')
MAX_METRICS = 112
MAX_METRIC_NAME_CHARACTERS = 64
MAX_SOURCE_CHARACTERS = 128
LOCKED_CRC_BITS = 16
LOCKED_WORD_BYTES = 4
LOCKED_INTEGER_BYTES = 2
LOCKED_MODEL_OFFSET_BYTES = 2
LOCKED_MAX_DECODED_PAYLOAD_BYTES = 192
LOCKED_MAX_SYSEX_WIRE_BYTES = 256
MODEL_HEADER_BYTES = 4
REQUEST_PAYLOAD_BYTES = 2
UINT32_BITS = 32
NAME = re.compile(r'[a-z][a-z0-9_]*\Z')
TIMING_SCOPES = tuple(name.upper() for name in diagnostic_profile.SNAPSHOT_SCOPES)
TIMING_SCOPE_PATTERN = '|'.join(TIMING_SCOPES)
SOURCE = re.compile(r'(?:status\.[a-z_]+(?:\[SLATE_MIDI_(?:DIN|USB)\])?(?:\.[a-z_]+)*|scopes\[SLATE_TIMING_(?:' + TIMING_SCOPE_PATTERN + r')\]\.(?:current|maximum|samples|sequence)|snapshot_version|now_us|SLATE_AUDIO_BLOCK_CYCLES|producer_margin_cycles|next_pause_transaction)\Z')


def require(condition, message):
    if not condition:
        raise ValueError('diagnostics: ' + message)


def text(value, maximum):
    return (type(value) is str and 0 < len(value) <= maximum and
            all(ASCII_PRINTABLE_MINIMUM_CODEPOINT <= ord(char) <= ASCII_PRINTABLE_MAXIMUM_CODEPOINT for char in value))


def render(data):
    require(type(data) is dict and set(data) == {'schema', 'constants', 'operations', 'metrics', 'fields', 'phase_fields', 'workload_fields', 'midi_edit_fields', 'usb_timing_fields', 'display', 'profile', 'parameter', 'msc', 'program', 'tone'} and type(data['schema']) is int and data['schema'] == 1, 'schema')
    require(type(data['constants']) is dict, 'constants')
    constants = dict(data['constants'])
    expected = 'start end prototype_manufacturer model device major minor command reply_bit crc_bits crc_polynomial crc_initial integer_bytes model_offset command_offset transaction_offset sequence_offset length_offset payload_offset max_wire_bytes max_payload_bytes transfer_timeout_us snapshot_version word_bytes'.split()
    require(set(constants) == set(expected), 'constant fields')
    require(all(type(value) is int and 0 <= value < 1 << UINT32_BITS for value in constants.values()), 'constant bounds')
    constants['data_bits'] = shared_contracts.midi_data_bits()
    require(constants['crc_bits'] == LOCKED_CRC_BITS and constants['word_bytes'] == LOCKED_WORD_BYTES and constants['integer_bytes'] == LOCKED_INTEGER_BYTES, 'wire scalar representation')
    require(0 < constants['max_payload_bytes'] <= LOCKED_MAX_DECODED_PAYLOAD_BYTES and
            0 < constants['max_wire_bytes'] <= LOCKED_MAX_SYSEX_WIRE_BYTES, 'locked wire maxima')
    scope_header, profile = diagnostic_profile.render(data['profile'], require,
        constants['max_payload_bytes'], constants['word_bytes'])
    require(constants['model_offset'] == LOCKED_MODEL_OFFSET_BYTES and constants['command_offset'] == constants['model_offset'] + MODEL_HEADER_BYTES and constants['transaction_offset'] == constants['command_offset'] + 1 and constants['sequence_offset'] == constants['transaction_offset'] + constants['integer_bytes'] and constants['length_offset'] == constants['sequence_offset'] + constants['integer_bytes'] and constants['payload_offset'] == constants['length_offset'] + constants['integer_bytes'], 'header offsets')
    constants.update(data_mask=(1 << constants['data_bits']) - 1, pack_group_bytes=constants['data_bits'], crc_high_bit=1 << (constants['crc_bits'] - 1), crc_parts=(constants['crc_bits'] + constants['data_bits'] - 1) // constants['data_bits'])
    constants.update(trailer_bytes=constants['crc_parts'] + 1, transaction_limit=1 << (constants['data_bits'] * constants['integer_bytes']))
    constants.update(request_bytes=constants['payload_offset'] + REQUEST_PAYLOAD_BYTES + constants['trailer_bytes'])
    constants['profile_request_bytes'] = (constants['payload_offset'] + profile['constants']['request_payload_bytes'] +
        (profile['constants']['request_payload_bytes'] + constants['pack_group_bytes'] - 1) // constants['pack_group_bytes'] +
        constants['trailer_bytes'])
    operations = data['operations']
    require(type(operations) is list and operations[:4] == ['snapshot', 'pause_audio', 'pause_midi', 'phase_snapshot'] and
            all(type(name) is str and NAME.fullmatch(name) for name in operations) and len(set(operations)) == len(operations) and
            len(operations) <= constants['data_mask'], 'operations')
    metrics = data['metrics']
    require(type(metrics) is list and 0 < len(metrics) <= MAX_METRICS, 'metric bound')
    require(all(type(item) is dict and set(item) == {'name', 'source', 'timing'} and type(item['name']) is str and len(item['name']) <= MAX_METRIC_NAME_CHARACTERS and NAME.fullmatch(item['name']) and type(item['source']) is str and len(item['source']) <= MAX_SOURCE_CHARACTERS and SOURCE.fullmatch(item['source']) and type(item['timing']) is bool for item in metrics), 'metric binding')
    names = [item['name'] for item in metrics]
    require(len(set(names)) == len(names), 'duplicate metric')
    require(all(item['timing'] == (item['source'].startswith(('scopes[', 'status.output_safety.', 'status.midi_edit', 'status.midi_tx[',
                                                            'status.midi_performance_edit')) or
                item['source'] in ('producer_margin_cycles', 'status.stack_high_water_bytes',
                                   'status.filter_state_resets', 'next_pause_transaction'))
                for item in metrics), 'timing binding')
    fields = data['fields']
    phase_fields = data['phase_fields']
    require(type(fields) is list and all(type(name) is str and name in names for name in fields) and len(set(fields)) == len(fields), 'wire fields')
    require(type(phase_fields) is list and all(type(name) is str and name in names for name in phase_fields) and len(set(phase_fields)) == len(phase_fields), 'phase wire fields')
    require(len(phase_fields) < len(fields), 'phase snapshot must be a shorter distinct layout')
    workload_fields = data['workload_fields']
    require(type(workload_fields) is list and workload_fields[:1] == ['version'] and
            all(type(name) is str and NAME.fullmatch(name) for name in workload_fields) and
            len(workload_fields) == 10 and len(set(workload_fields)) == len(workload_fields),
            'fixed workload status fields')
    midi_edit_fields = data['midi_edit_fields']
    require(type(midi_edit_fields) is list and midi_edit_fields[:1] == ['version'] and
            all(name in names for name in midi_edit_fields) and len(set(midi_edit_fields)) == len(midi_edit_fields) and
            len(midi_edit_fields) not in {len(fields), len(phase_fields), len(workload_fields)},
            'distinct MIDI edit status wire layout')
    usb_timing_fields = data['usb_timing_fields']
    other_layout_sizes = {len(fields), len(phase_fields), len(workload_fields), len(midi_edit_fields)}
    require(type(usb_timing_fields) is list and usb_timing_fields[:1] == ['version'] and
            all(type(name) is str and NAME.fullmatch(name) for name in usb_timing_fields) and
            len(usb_timing_fields) == len(set(usb_timing_fields)) and len(usb_timing_fields) not in other_layout_sizes,
            'distinct USB timing wire layout')
    def require_wire_layout(layout, label):
        payload = len(layout) * constants['word_bytes']
        wire = constants['payload_offset'] + payload + (payload + constants['pack_group_bytes'] - 1) // constants['pack_group_bytes'] + constants['trailer_bytes']
        require(0 < payload <= constants['max_payload_bytes'] and wire <= constants['max_wire_bytes'], label + ' wire bound')
    require_wire_layout(fields, 'snapshot')
    require_wire_layout(phase_fields, 'phase snapshot')
    require_wire_layout(workload_fields, 'workload status')
    require_wire_layout(midi_edit_fields, 'MIDI edit status')
    require_wire_layout(usb_timing_fields, 'USB timing')
    parameter = data['parameter']
    require(type(parameter) is dict and set(parameter) == {'constants', 'fields', 'results'}, 'parameter wire definition')
    parameter_constants = parameter['constants']
    require(type(parameter_constants) is dict and set(parameter_constants) == {
        'tag', 'request_payload_bytes', 'timbre_offset', 'parameter_offset', 'value_offset'}, 'parameter constants')
    require(all(type(value) is int and 0 <= value < 1 << UINT32_BITS for value in parameter_constants.values()),
            'parameter constant bounds')
    require(parameter_constants['timbre_offset'] == 1 and parameter_constants['parameter_offset'] == 2 and
            parameter_constants['value_offset'] == 2 + LOCKED_WORD_BYTES and
            parameter_constants['request_payload_bytes'] == 2 + 2 * LOCKED_WORD_BYTES, 'parameter request layout')
    require(parameter['fields'] == ['tag', 'result', 'timbre', 'parameter', 'value_bits', 'generation_low', 'generation_high'] and
            parameter['results'] == ['success', 'busy', 'invalid'], 'parameter reply layout')
    require_wire_layout(parameter['fields'], 'parameter reply')
    constants.update({f'parameter_{name}': value for name, value in parameter_constants.items()})
    constants['parameter_request_bytes'] = (constants['payload_offset'] + parameter_constants['request_payload_bytes'] +
        (parameter_constants['request_payload_bytes'] + constants['pack_group_bytes'] - 1) // constants['pack_group_bytes'] +
        constants['trailer_bytes'])
    msc = data['msc']
    require(type(msc) is dict and set(msc) == {'tag', 'max_reads', 'fields'} and
            type(msc['tag']) is int and 0 < msc['tag'] < 1 << UINT32_BITS and
            msc['tag'] not in (parameter_constants['tag'], profile['constants']['tag'], constants['snapshot_version']) and
            type(msc['max_reads']) is int and 1 <= msc['max_reads'] <= (1 << 16) - 1 and
            type(msc['fields']) is list and msc['fields'][:1] == ['tag'] and
            all(type(name) is str and NAME.fullmatch(name) for name in msc['fields']) and
            len(set(msc['fields'])) == len(msc['fields']), 'MSC diagnostic definition')
    require_wire_layout(msc['fields'], 'MSC reply')
    program = data['program']
    require(type(program) is dict and set(program) == {'tag', 'fields'} and
            type(program['tag']) is int and 0 < program['tag'] < 1 << UINT32_BITS and
            program['tag'] not in (msc['tag'], parameter_constants['tag'], profile['constants']['tag'], constants['snapshot_version']) and
            program['fields'] == ['tag', 'status', 'project', 'slot', 'mask', 'engine', 'binding',
                                  'control_generation', 'total_count', 'page', 'value_count'],
            'Program state reply layout')
    require_wire_layout(program['fields'], 'Program state header')
    program_request_payload = 2
    constants.update(program_state_tag=program['tag'], program_request_payload_bytes=program_request_payload,
                     program_request_bytes=constants['payload_offset'] + program_request_payload + 1 +
                     constants['trailer_bytes'],
                     program_values_per_page=constants['max_payload_bytes'] // LOCKED_WORD_BYTES - len(program['fields']))
    tone = data['tone']
    require(type(tone) is dict and set(tone) == {'tag', 'fields'} and
            type(tone['tag']) is int and 0 < tone['tag'] < 1 << UINT32_BITS and
            tone['tag'] not in (program['tag'], msc['tag'], parameter_constants['tag'], profile['constants']['tag'],
                                constants['snapshot_version']) and
            tone['fields'] == ['tag', 'accepted', 'left_peak_bits', 'right_peak_bits'], 'output tone reply')
    require_wire_layout(tone['fields'], 'output tone reply')
    constants['tone_tag'] = tone['tag']
    msc_request_payload = 1 + 2 * LOCKED_WORD_BYTES
    constants.update(msc_tag=msc['tag'], msc_max_reads=msc['max_reads'], msc_lba_offset=1,
                     msc_count_offset=1 + LOCKED_WORD_BYTES, msc_request_payload_bytes=msc_request_payload,
                     msc_request_bytes=constants['payload_offset'] + msc_request_payload +
                     (msc_request_payload + constants['pack_group_bytes'] - 1) // constants['pack_group_bytes'] +
                     constants['trailer_bytes'])
    require(len({constants[name] for name in ('request_bytes', 'profile_request_bytes',
            'parameter_request_bytes', 'msc_request_bytes', 'program_request_bytes')}) == 5, 'distinct request sizes')
    display = data['display']
    require(type(display) is dict and set(display) == {
        'title', 'unavailable_title', 'cycles_column', 'load_column', 'cycles_label',
        'load_label', 'current_label', 'worst_label'}, 'display fields')
    cycles_column, load_column = display['cycles_column'], display['load_column']
    require(DISPLAY_ROWS == 4 and type(cycles_column) is int and type(load_column) is int and
            1 < cycles_column < load_column < DISPLAY_COLUMNS, 'status columns')
    cycles_width = load_column - cycles_column - 1
    load_width = DISPLAY_COLUMNS - load_column
    require(cycles_width >= len('127904') and load_width >= len('100.0%') and
            all(text(display[key], width) for key, width in (
                ('title', DISPLAY_COLUMNS), ('unavailable_title', DISPLAY_COLUMNS),
                ('cycles_label', cycles_width), ('load_label', load_width),
                ('current_label', cycles_column - 1), ('worst_label', cycles_column - 1))),
            'status field widths')
    header = ['/* Generated from definitions/diagnostics/runtime.json. Do not edit. */', '#ifndef SLATE_DIAGNOSTIC_FORMAT_H', '#define SLATE_DIAGNOSTIC_FORMAT_H', '#include <stdint.h>', '#include "midi_wire.h"', 'namespace slate {', 'namespace diagnostic_format {']
    header += [f'constexpr uint32_t {name} = ' + ({'data_bits': 'SLATE_MIDI_DATA_BITS', 'data_mask': 'SLATE_MIDI_DATA_MASK'}.get(name, str(value))) + ';' for name, value in constants.items()]
    header += ['}', 'enum class DiagnosticOperation : uint8_t { ' + ', '.join(data['operations']) + ' };', 'enum class DiagnosticField : uint32_t { ' + ', '.join(fields) + ', count };', 'enum class DiagnosticPhaseField : uint32_t { ' + ', '.join(phase_fields) + ', count };', 'enum class DiagnosticWorkloadField : uint32_t { ' + ', '.join(workload_fields) + ', count };', 'constexpr uint32_t diagnostic_snapshot_version = diagnostic_format::snapshot_version;', 'constexpr uint32_t diagnostic_snapshot_words = static_cast<uint32_t>(DiagnosticField::count);', 'constexpr uint32_t diagnostic_phase_snapshot_words = static_cast<uint32_t>(DiagnosticPhaseField::count);', 'constexpr uint32_t diagnostic_workload_snapshot_words = static_cast<uint32_t>(DiagnosticWorkloadField::count);', '}', '#endif', '']
    header[-3:-3] = [
        f'constexpr uint32_t diagnostic_midi_edit_snapshot_words = {len(midi_edit_fields)};',
        'enum class DiagnosticUsbTimingField : uint32_t { ' + ', '.join(usb_timing_fields) + ', count };',
        'constexpr uint32_t diagnostic_usb_timing_words = static_cast<uint32_t>(DiagnosticUsbTimingField::count);',
        'enum class DiagnosticMscField : uint32_t { ' + ', '.join(msc['fields']) + ', count };',
        'constexpr uint32_t diagnostic_msc_words = static_cast<uint32_t>(DiagnosticMscField::count);',
        'struct DiagnosticMscRequest { uint32_t lba; uint32_t count; };',
        'enum class DiagnosticProgramField : uint32_t { ' + ', '.join(program['fields']) + ', count };',
        'constexpr uint32_t diagnostic_program_header_words = static_cast<uint32_t>(DiagnosticProgramField::count);',
        'enum class DiagnosticToneField : uint32_t { ' + ', '.join(tone['fields']) + ', count };',
        'constexpr uint32_t diagnostic_tone_words = static_cast<uint32_t>(DiagnosticToneField::count);',
        'enum class DiagnosticParameterField : uint32_t { ' + ', '.join(parameter['fields']) + ', count };',
        'enum class DiagnosticParameterResult : uint32_t { ' + ', '.join(parameter['results']) + ' };',
        'constexpr uint32_t diagnostic_parameter_words = static_cast<uint32_t>(DiagnosticParameterField::count);',
        'struct DiagnosticParameterRequest { uint32_t timbre; uint32_t parameter; uint32_t value_bits; };',
        'struct DiagnosticParameterReply { uint32_t words[diagnostic_parameter_words]; };']
    binding = ['/* Generated from definitions/diagnostics/runtime.json. Do not edit. */', '#ifndef SLATE_DIAGNOSTIC_METADATA_H', '#define SLATE_DIAGNOSTIC_METADATA_H', '#include "diagnostic_format.h"', 'namespace slate {', 'enum class DiagnosticMetric : uint32_t { ' + ', '.join(names) + ' };', 'template <typename Readings>', 'inline uint32_t diagnostic_metric(DiagnosticMetric metric, const Readings& readings) {', ' const auto& status = readings.status;', ' const uint32_t now_us = readings.now_us;', ' const uint32_t block_budget_cycles = Readings::block_budget_cycles;', ' using diagnostic_format::snapshot_version;', '#if defined(SLATE_TIMING)', ' const auto& scopes = readings.scopes;', ' const uint32_t observed = scopes[Readings::timing_producer].maximum;', ' const uint32_t producer_margin_cycles = observed <= block_budget_cycles ? block_budget_cycles - observed : observed - block_budget_cycles;', '#endif', ' switch (metric) {']
    for item in metrics:
        binding.append(' case DiagnosticMetric::' + item['name'] + ':')
        if item['timing']: binding.append('#if defined(SLATE_TIMING)')
        source = item['source'].replace('SLATE_AUDIO_BLOCK_CYCLES', 'block_budget_cycles')
        if source == 'next_pause_transaction': source = 'readings.next_pause_transaction'
        for symbol in ('SLATE_MIDI_DIN', 'SLATE_MIDI_USB'):
            source = source.replace(symbol, 'Readings::' + symbol.removeprefix('SLATE_').lower())
        for scope in TIMING_SCOPES:
            symbol = 'SLATE_TIMING_' + scope
            source = source.replace(symbol, 'Readings::timing_' + scope.lower())
        binding.append('  return ' + source + ';')
        if item['timing']: binding.extend(['#else', '  return 0;', '#endif'])
    binding += [' }', ' return 0;', '}', 'constexpr DiagnosticMetric diagnostic_wire_metrics[] = { ' + ', '.join('DiagnosticMetric::' + name for name in fields) + ' };', 'constexpr DiagnosticMetric diagnostic_phase_wire_metrics[] = { ' + ', '.join('DiagnosticMetric::' + name for name in phase_fields) + ' };', '}', '#endif', '']
    binding[-3:-3] = ['constexpr DiagnosticMetric diagnostic_midi_edit_wire_metrics[] = { ' +
                     ', '.join('DiagnosticMetric::' + name for name in midi_edit_fields) + ' };']
    status = ['/* Generated from definitions/diagnostics/runtime.json. Do not edit. */',
              '#ifndef SLATE_AUDIO_LOAD_DISPLAY_H', '#define SLATE_AUDIO_LOAD_DISPLAY_H',
              '#include <stdint.h>', 'namespace slate::audio_load_display {']
    for name in ('cycles_column', 'load_column', 'title', 'unavailable_title',
                 'cycles_label', 'load_label', 'current_label', 'worst_label'):
        value = display[name]
        declaration = (f'uint32_t {name} = {value}' if type(value) is int else
                       f'char {name}[] = {json.dumps(value)}')
        status.append(f'constexpr {declaration};')
    status += ['}', '#endif', '']
    host = dict(constants=constants, fields=fields, phase_fields=phase_fields,
                workload_fields=workload_fields, midi_edit_fields=midi_edit_fields, usb_timing_fields=usb_timing_fields,
                operations=dict(zip(data['operations'], range(len(data['operations'])))), profile=profile,
                parameter=parameter, msc=msc, program=program, tone=tone)
    return licensed_artifacts({DIRECTORY / 'diagnostic_format.h': '\n'.join(header).encode(), DIRECTORY / 'diagnostic_metadata.h': '\n'.join(binding).encode(), DIRECTORY / 'audio_load_display.h': '\n'.join(status).encode(), DIRECTORY / 'timing_scopes.h': scope_header, DIRECTORY / 'diagnostic_format.json': (json.dumps(host, indent=2) + '\n').encode()})


def generate(*, check=False, root=ROOT):
    data = read_json(ROOT / DEFINITION)
    shared_contracts.generate(root=root, check=check)
    return synchronize(root, DIRECTORY, render(data), check=check, error_type=ValueError, label='diagnostics')
