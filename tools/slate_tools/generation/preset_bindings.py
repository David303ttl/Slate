# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Derive v1 field layouts and byte bounds from the parameter catalog."""

from slate_tools.common.paths import ROOT
from slate_tools.common.files import read_json
from itertools import product
import json

from slate_tools.generation.parameter_validation import (
    ENGINE_SELECTOR, LINEAR_STEP_INDEX, MIDI_NRPN_CAPABILITY_ENGINES, compatible_engines, midi_group_mask, require, symbol,
)
from slate_tools.generation.wavetable_format import FORMAT

STARTUP_PROJECT = 'preset.startup_project'
PORTS = ('din', 'usb')
PATHS = tuple(f'midi.{port}.{direction}' for port in PORTS for direction in ('rx', 'tx'))
LOCAL_HEADER_BYTES = 20
PORTABLE_HEADER_BYTES = 16
FIELD_HEADER_BYTES = 4
FIELD_COUNT_BYTES = 2
EMBEDDED_LENGTH_BYTES = 2
SCALAR_BYTES = 4
PHRASE_COUNT_BYTES = 1
NOTE_BYTES = 3
PATTERN_NAME_BYTES = 15
ACID_METADATA_BYTES = 3
ACID_ADDITIONAL_ROLE_COUNT = 4
SLOT_COUNT = 128  # Slots in one Program or Pattern file.
BANK_COUNT = 128  # Program and Pattern banks of one project; the number equals MIDI Bank Select LSB.
BANKS_PER_GROUP = 16
PROJECT_COUNT = 128
FAT_SHORT_NAME_BYTES = 11
FAT_BASE_NAME_BYTES = 8
RECORD_EXTENSION = 'SLT'
# Short names under SLATE: the Config file, the projects folder and, in each project folder, the project's
# files. Folders are a prefix plus a zero-padded number: PROJ/Pppp/Ggg/Bbbb with bbb the bank and
# gg = bbb // 16. Bank folders hold the Program and Pattern files and the bank name.
CONFIG_FILE = 'CONFIG'
PROJECTS_FOLDER = 'PROJ'
PROJECT_FOLDER_PREFIX = 'P'
PROJECT_FOLDER_DIGITS = 3
GROUP_FOLDER_PREFIX = 'G'
GROUP_FOLDER_DIGITS = 2
BANK_FOLDER_PREFIX = 'B'
BANK_FOLDER_DIGITS = 3
PROJECT_FILE = 'PROJECT'
PROGRAM_FILE = 'PROGRAM'
BANK_NAME_FILE = 'BANK'
WAVE_FOLDER = 'WAVES'
WAVE_FILE_PREFIX = 'W'
WAVE_FILE_DIGITS = 3
WAVE_EXTENSION = 'BIN'
ASSET_REF_BYTES = 1
SCALAR_CODECS = {'float32': 1, 'int32': 2, 'enum_token': 3, 'asset_ref': 4}
RECORD_KINDS = {'program': 1, 'project': 2, 'config': 3, 'bank_name': 7}
# Pattern record kinds: SLTR kind byte, catalog label and the file holding the kind's slots in each bank folder.
PATTERN_KINDS = (
    ('acid_pattern', 4, 'ACID Pattern', 'ACID'),
    ('linear_pattern', 5, 'LINEAR Pattern', 'LINEAR'),
    ('euclidean_pattern', 6, 'Euclidean Rhythm', 'EUCLID'),
)


def short_name(base, extension=RECORD_EXTENSION):
    return base.ljust(FAT_BASE_NAME_BYTES) + extension.ljust(FAT_SHORT_NAME_BYTES - FAT_BASE_NAME_BYTES)


# A Euclidean Pattern stores the rhythm and its per-step cells; mute is a playing state.
EUCLIDEAN_STEP_INDEX = 'euclidean.step_index'
EUCLIDEAN_RHYTHM = ('euclidean.steps', 'euclidean.pulses', 'euclidean.rotation', 'euclidean.density_lock',
                    'euclidean.reference_steps', 'euclidean.reference_pulses', 'euclidean.source_division',
                    'euclidean.velocity_random')
# Each Euclidean step stores its COND code, then its velocity.
EUCLIDEAN_CELL_BYTES = 2
UINT8_MAX = (1 << 8) - 1
UINT16_MAX = (1 << 16) - 1
CANDIDATE_BUDGET_BYTES = 7152
APPLICATION_JOB_BUDGET_BYTES = 8192
SERVICE_BUDGET_BYTES = 2464


def render(definition, allocations, engine_local_indices):
    records = {p['name']: p for p in definition['parameters']}
    selector = records.get(ENGINE_SELECTOR)
    if not selector or not selector['persistence']['enabled']:
        return None  # Parameter-only fixtures have no preset layout.
    require(STARTUP_PROJECT in records and LINEAR_STEP_INDEX in records,
            'preset bindings: missing startup selection or LINEAR step bound')
    require(records[STARTUP_PROJECT]['native'] == {'unit': 'count', 'min': 0, 'max': PROJECT_COUNT, 'step': 1},
            'preset bindings: the startup Project selects INIT or one of the generated projects')
    require(FORMAT['max_banks'] <= 10 ** WAVE_FILE_DIGITS and FORMAT['max_banks'] <= UINT8_MAX + 1
            and len(WAVE_FILE_PREFIX) + WAVE_FILE_DIGITS <= FAT_BASE_NAME_BYTES, 'preset bindings: wave library names')
    require(PROJECT_COUNT <= 10 ** PROJECT_FOLDER_DIGITS and BANK_COUNT <= 10 ** BANK_FOLDER_DIGITS
            and BANK_COUNT // BANKS_PER_GROUP <= 10 ** GROUP_FOLDER_DIGITS and BANK_COUNT % BANKS_PER_GROUP == 0
            and BANK_COUNT <= 1 << 7 and PROJECT_COUNT <= 1 << 7, 'preset bindings: folder digits and bank count')
    for name in (CONFIG_FILE, PROJECTS_FOLDER, PROJECT_FILE, PROGRAM_FILE, BANK_NAME_FILE):
        require(0 < len(name) <= FAT_BASE_NAME_BYTES and name.isalnum() and name.isupper(),
                f'preset bindings: invalid file name {name}')
    acid_fields = ('acid.playing_slot', 'acid.pitch_index', 'acid.time_index', 'acid.pitch_note',
                   'acid.pitch_octave', 'acid.pitch_accent', 'acid.pitch_slide', 'acid.time_kind',
                   'acid.length', 'acid.meter', 'acid.grid')
    require(all(name in records for name in acid_fields), 'preset bindings: incomplete native ACID domains')
    engines = MIDI_NRPN_CAPABILITY_ENGINES
    require({c['name'] for c in selector['choices']} == set(engines),
            'preset bindings: selector and executable engines differ')
    group_mask = midi_group_mask(definition['midi_groups'])
    config_required = {STARTUP_PROJECT, 'transport.clock_source', 'midi.receive_channel', 'midi.program_receive',
                       'midi.pattern_receive'}
    config_required.update(f'midi.{port}.tx.{field}' for port in PORTS for field in ('thru_source', 'generated'))
    config_required.add('midi.out_channel')
    for path in PATHS:
        config_required.update((path, path + '.groups'))
        require(path + '.groups' in records and records[path + '.groups']['native']['max'] == group_mask
                and records[path + '.groups']['defaults']['startup'] == group_mask,
                f'{path}: missing generated group selection')
    require(all(records.get(name, {}).get('persistence', {}).get('scope') == 'system_config'
                for name in config_required), 'preset bindings: missing required System Config field')

    def field(p, index):
        identity, active, span = allocations['persistence', p['name']]
        require(active and span == 1 and identity <= UINT16_MAX, f"{p['name']}: invalid preset identity")
        codec = p['persistence']['codec']
        size = SCALAR_BYTES
        if codec == 'enum_token':
            size = max(len(c['name'].encode('ascii')) for c in p['choices'])
        elif codec == 'asset_ref':
            size = ASSET_REF_BYTES
        require(0 < size <= UINT8_MAX, f"{p['name']}: invalid preset field size")
        return identity, p['name'], index, codec, size

    engine_field = field(selector, 0)
    lists = {}
    for engine in engines:
        fields = [field(records[name], index) for name, index in engine_local_indices[engine].items()
                  if records[name]['persistence']['scope'] == 'timbre_sound']
        lists[engine] = fields
    for scope, owner, label in (('project', 'global', 'project_shared'),
                                ('project', 'performance', 'project_timbre'),
                                ('system_config', 'global', 'config_shared'),
                                ('system_config', 'system', 'config_timbre')):
        fields = [p for p in records.values() if p['persistence']['scope'] == scope and p['owner'] == owner]
        fields.sort(key=lambda p: allocations['persistence', p['name']][0])
        lists[label] = [field(p, index) for index, p in enumerate(fields)]

    def list_bytes(fields):
        require(len(fields) <= UINT16_MAX, 'preset bindings: field count overflow')
        return FIELD_COUNT_BYTES + sum(FIELD_HEADER_BYTES + f[-1] for f in fields)

    program = {engine: FIELD_HEADER_BYTES + len(engine) + list_bytes(lists[engine]) for engine in engines}
    require(max(program.values()) <= UINT16_MAX, 'preset bindings: embedded sound length overflow')
    phrase = PHRASE_COUNT_BYTES + NOTE_BYTES * records[LINEAR_STEP_INDEX]['native']['max']
    # One cell per Euclidean step follows the rhythm fields.
    euclidean_cells = records[EUCLIDEAN_STEP_INDEX]['native']['max']
    euclidean_cell_bytes = euclidean_cells * EUCLIDEAN_CELL_BYTES
    acid_pitch_positions = records['acid.pitch_index']['native']['max'] - records['acid.pitch_index']['native']['min'] + 1
    acid_timing_positions = records['acid.time_index']['native']['max'] - records['acid.time_index']['native']['min'] + 1
    require(acid_pitch_positions == acid_timing_positions,
            'preset bindings: ACID pitch and timing positions must have one capacity')
    acid_payload = acid_pitch_positions + acid_timing_positions + ACID_METADATA_BYTES
    require(acid_payload == 131, 'preset bindings: native ACID payload must be 131 bytes')
    acid_slots = records['acid.playing_slot']['native']['max']
    acid_roles = acid_slots + ACID_ADDITIONAL_ROLE_COUNT
    acid_total_payload = 2 * acid_roles * acid_payload
    require(acid_total_payload == 5240,
            'preset bindings: fixed ACID payload roles must match the resource envelope')
    timbre = (EMBEDDED_LENGTH_BYTES + list_bytes(lists['project_timbre']) + euclidean_cell_bytes + phrase +
              acid_payload * acid_slots)
    project = list_bytes(lists['project_shared']) + max(
        program[a] + program[b] + 2 * timbre for a, b in product(engines, repeat=2)
        if compatible_engines(a, b))
    config = list_bytes(lists['config_shared']) + 2 * list_bytes(lists['config_timbre'])
    require(max(project, config, *program.values()) + LOCAL_HEADER_BYTES <= UINT16_MAX,
            'preset bindings: streamed record exceeds 16-bit extent')
    limits = {
        'program_name_bytes': 20,
        'local_header_bytes': LOCAL_HEADER_BYTES, 'portable_header_bytes': PORTABLE_HEADER_BYTES,
        'field_header_bytes': FIELD_HEADER_BYTES, 'field_count_bytes': FIELD_COUNT_BYTES,
        'embedded_length_bytes': EMBEDDED_LENGTH_BYTES, 'scalar_bytes': SCALAR_BYTES,
        'asset_ref_bytes': ASSET_REF_BYTES,
        'phrase_count_bytes': PHRASE_COUNT_BYTES, 'note_bytes': NOTE_BYTES,
        'euclidean_cell_count': euclidean_cells, 'euclidean_cell_bytes': EUCLIDEAN_CELL_BYTES,
        'pattern_name_bytes': PATTERN_NAME_BYTES, 'acid_pitch_positions': acid_pitch_positions,
        'acid_timing_positions': acid_timing_positions, 'acid_pattern_metadata_bytes': ACID_METADATA_BYTES,
        'acid_sequence_payload_bytes': acid_payload, 'acid_working_slot_count': acid_slots,
        'acid_additional_role_count': ACID_ADDITIONAL_ROLE_COUNT, 'acid_payload_role_count': acid_roles,
        'acid_total_payload_bytes': acid_total_payload,
        'value_max_bytes': max(f[-1] for fields in lists.values() for f in fields + [engine_field]),
        'program_payload_max_bytes': max(program.values()), 'project_payload_max_bytes': project,
        'config_payload_max_bytes': config, 'project_count': PROJECT_COUNT,
        'bank_count': BANK_COUNT, 'banks_per_group': BANKS_PER_GROUP, 'project_folder_digits': PROJECT_FOLDER_DIGITS,
        'group_folder_digits': GROUP_FOLDER_DIGITS, 'bank_folder_digits': BANK_FOLDER_DIGITS,
        'slot_max': SLOT_COUNT,
        'candidate_budget_bytes': CANDIDATE_BUDGET_BYTES, 'service_budget_bytes': SERVICE_BUDGET_BYTES,
        'application_job_budget_bytes': APPLICATION_JOB_BUDGET_BYTES,
        'executable_engine_count': len(engines),
    }
    for kind in ('program', 'project', 'config'):
        limits[kind + '_local_max_bytes'] = limits[kind + '_payload_max_bytes'] + LOCAL_HEADER_BYTES
    limits['program_portable_max_bytes'] = limits['program_payload_max_bytes'] + PORTABLE_HEADER_BYTES
    # Performance fields keep their Project timbre index so one value array serves playback and snapshot handoff.
    lists['performance_timbre'] = [f for f in lists['project_timbre'] if not f[1].startswith(('program.', 'morph.'))]
    require(len(lists['performance_timbre']) < len(lists['project_timbre']),
            'preset bindings: missing program address separation')
    # Rhythm fields keep their Project timbre index so one value array serves both records.
    lists['euclidean_rhythm'] = [f for f in lists['project_timbre'] if f[1] in EUCLIDEAN_RHYTHM]
    require(len(lists['euclidean_rhythm']) == len(EUCLIDEAN_RHYTHM), 'preset bindings: incomplete Euclidean rhythm')
    pattern_payloads = {'acid_pattern': acid_payload, 'linear_pattern': phrase,
                        'euclidean_pattern': list_bytes(lists['euclidean_rhythm']) + euclidean_cell_bytes}
    require(set(pattern_payloads) == {kind[0] for kind in PATTERN_KINDS}, 'preset bindings: incomplete pattern kinds')
    pattern_kinds = []
    for key, record_kind, label, file in PATTERN_KINDS:
        require(record_kind <= UINT8_MAX and 0 < len(file) <= FAT_BASE_NAME_BYTES and file.isalnum()
                and file.isupper(), f'{key}: invalid pattern kind layout')
        payload = pattern_payloads[key]
        limits[f'{key}_record_kind'] = record_kind
        limits[f'{key}_local_max_bytes'] = LOCAL_HEADER_BYTES + PATTERN_NAME_BYTES + payload
        limits[f'{key}_portable_max_bytes'] = PORTABLE_HEADER_BYTES + payload
        pattern_kinds.append({'key': key, 'kind': record_kind, 'label': label, 'file': file,
                              'local_max_bytes': limits[f'{key}_local_max_bytes'],
                              'portable_max_bytes': limits[f'{key}_portable_max_bytes']})
    limits['pattern_portable_max_bytes'] = max(limits[f'{kind[0]}_portable_max_bytes'] for kind in PATTERN_KINDS)
    categories = read_json(ROOT / 'definitions/presets/categories.json')
    require(categories[0] == '----' and len(set(categories)) == len(categories) <= 127 and
            all(code.isascii() and code.isalpha() and code.isupper() and len(code) <= 4
                for code in categories[1:]), 'invalid Program categories')
    limits['program_metadata_bytes'] = limits['program_name_bytes'] + 1
    limits['bank_name_local_max_bytes'] = LOCAL_HEADER_BYTES + limits['program_name_bytes']
    for frame in ('local', 'portable'):
        limits[f'program_{frame}_max_bytes'] += limits['program_metadata_bytes']
    for engine, size in program.items():
        limits[engine + '_payload_max_bytes'] = size
    rows = [f'inline constexpr uint16_t {key} = {value}u;' for key, value in limits.items()]

    rows.append('inline constexpr char program_categories[][5] = {' +
                ', '.join(json.dumps(code) for code in categories) + '};')
    rows.append(f'inline constexpr uint8_t program_category_count = {len(categories)}u;')

    def entry(f):
        identity, name, index, codec, _ = f
        return f'{{{identity}u, SLATE_PARAMETER_{symbol(name)}, {index}u, ScalarCodec::{codec}}}'

    for label, name in (('config_file', short_name(CONFIG_FILE)), ('program_file', short_name(PROGRAM_FILE)),
                        ('project_file', short_name(PROJECT_FILE)),
                        ('bank_name_file', short_name(BANK_NAME_FILE)), ('projects_folder', short_name(PROJECTS_FOLDER, '')),
                        ('wave_folder', short_name(WAVE_FOLDER, ''))):
        rows.append(f'inline constexpr char {label}[] = "{name}";')
    for label, prefix in (('project', PROJECT_FOLDER_PREFIX), ('group', GROUP_FOLDER_PREFIX),
                          ('bank', BANK_FOLDER_PREFIX)):
        rows.append(f"inline constexpr char {label}_folder_prefix = '{prefix}';")
    rows.append(f"inline constexpr char wave_file_prefix = '{WAVE_FILE_PREFIX}';")
    rows.append(f'inline constexpr char wave_file_extension[] = "{WAVE_EXTENSION}";')
    rows.append(f'inline constexpr uint8_t wave_file_digits = {WAVE_FILE_DIGITS}u;')
    rows.append('struct PatternKindLayout { uint8_t kind; const char* file; };')
    rows.append('inline constexpr PatternKindLayout pattern_kinds[] = {\n    ' + ',\n    '.join(
        f'{{{k["kind"]}u, "{short_name(k["file"])}"}}'
        for k in pattern_kinds) + '\n};')
    rows.append(f'inline constexpr Field engine = {entry(engine_field)};')
    for label, fields in lists.items():
        require(fields, f'preset bindings: empty {label} layout')
        rows.append(f'inline constexpr Field {label}[] = {{\n    ' +
                    ',\n    '.join(map(entry, sorted(fields))) + '\n};')
    engine_enumerators = {e['name']: e['enumerator'] for e in definition['engines']}
    require(set(engines) == set(engine_enumerators),
            'preset bindings: engine list does not match engine metadata')
    engine_binding_rows = []
    for engine in engines:
        bound = sorted(f[2] for f in lists[engine])
        require(len(set(bound)) == len(bound), f'preset bindings: duplicate index in {engine}')
        local_count = len(engine_local_indices[engine])
        unbound = [i for i in range(local_count) if i not in set(bound)]
        if unbound:
            rows.append(f'inline constexpr uint16_t {engine}_unbound[] = {{{", ".join(f"{i}u" for i in unbound)}}};')
            unbound_ptr = f'{engine}_unbound'
        else:
            unbound_ptr = 'nullptr'
        engine_binding_rows.append(
            f'{{EngineId::{engine_enumerators[engine]}, {engine}, {len(lists[engine])}u, {unbound_ptr}, {len(unbound)}u}}'
        )
    rows.extend([
        'struct EngineBinding {',
        '    EngineId id;',
        '    const Field* fields;',
        '    uint16_t field_count;',
        '    const uint16_t* unbound;',
        '    uint16_t unbound_count;',
        '};',
        'inline constexpr EngineBinding engine_bindings[] = {\n    ' + ',\n    '.join(engine_binding_rows) + '\n};',
        'constexpr const EngineBinding* engine_binding(EngineId id) {',
        '    for (const auto& binding : engine_bindings)',
        '        if (binding.id == id) return &binding;',
        '    return nullptr;',
        '}',
        'static_assert(sizeof(engine_bindings) / sizeof(engine_bindings[0]) == engine_count,',
        '              "Every engine needs preset field and unbound-default bindings");',
    ])
    rows.extend([
        'inline constexpr uint16_t midi_group_all = ' + str(group_mask) + 'u;',
        'enum class MidiGroup : uint16_t {',
        ',\n'.join(f'    {group} = {1 << bit}u' for group, bit in sorted(
            definition['midi_groups'].items(), key=lambda pair: pair[1])),
        '};',
        'struct MidiDirection {',
        '    uint16_t enable, groups, supported_groups;',
        '    const char* label;',
        '    constexpr bool all_selected(uint16_t selection) const {',
        '        return (selection & supported_groups) == supported_groups;',
        '    }',
        '};',
    ])
    rows.append('struct MidiGroupLabel { MidiGroup group; const char* label; };')
    rows.append('inline constexpr MidiGroupLabel midi_group_labels[] = {\n    ' +
                ',\n    '.join(f'{{MidiGroup::{group}, "{group.replace("_", " ").title().replace("Cc", "CC")}"}}'
                              for group, _ in sorted(definition['midi_groups'].items(), key=lambda pair: pair[1])) +
                '\n};')
    for path in PATHS:
        name = symbol(path.removeprefix('midi.'))
        rows.append(f'inline constexpr MidiDirection {name.lower()}'
                    f'{{SLATE_PARAMETER_MIDI_{name}, SLATE_PARAMETER_MIDI_{name}_GROUPS, midi_group_all, '
                    f'{json.dumps(records[path]["display"]["label"])}}};')
    rows.append('struct MidiPortConfig { MidiDirection rx, tx; uint16_t thru_source, generated; };')
    for port in PORTS:
        rows.append(f'inline constexpr MidiPortConfig {port}_config'
                    f'{{{port}_rx, {port}_tx, SLATE_PARAMETER_MIDI_{port.upper()}_TX_THRU_SOURCE, '
                    f'SLATE_PARAMETER_MIDI_{port.upper()}_TX_GENERATED}};')
    rows.append('inline constexpr MidiPortConfig midi_ports[] = {' +
                ', '.join(port + '_config' for port in PORTS) + '};')
    local_limits = {key: limits[key] for key in (
        'local_header_bytes', 'portable_header_bytes', 'program_name_bytes', 'pattern_name_bytes', 'slot_max', 'candidate_budget_bytes',
        'application_job_budget_bytes', 'program_local_max_bytes', 'project_local_max_bytes',
        'program_portable_max_bytes', 'pattern_portable_max_bytes',
        'config_local_max_bytes', 'bank_name_local_max_bytes', 'project_count', 'bank_count', 'banks_per_group', 'project_folder_digits',
        'group_folder_digits', 'bank_folder_digits', 'euclidean_cell_count', 'euclidean_cell_bytes',
        'acid_pitch_positions', 'acid_timing_positions', 'acid_working_slot_count',
    )}
    local_limits['scalar_codecs'] = dict(SCALAR_CODECS)
    local_limits['record_kinds'] = {**RECORD_KINDS, **{entry['key']: entry['kind'] for entry in pattern_kinds}}
    local_limits['engine_selector_id'] = engine_field[0]
    local_limits['program_categories'] = categories
    local_limits['program_metadata_bytes'] = limits['program_metadata_bytes']
    local_limits['pattern_kinds'] = pattern_kinds
    local_limits['engine_payload_max_bytes'] = {engine: limits[engine + '_payload_max_bytes'] for engine in engines}
    local_limits.update({'projects_folder': PROJECTS_FOLDER, 'project_folder_prefix': PROJECT_FOLDER_PREFIX,
                         'group_folder_prefix': GROUP_FOLDER_PREFIX, 'bank_folder_prefix': BANK_FOLDER_PREFIX,
                         'config_file': CONFIG_FILE, 'program_file': PROGRAM_FILE, 'project_file': PROJECT_FILE,
                         'bank_name_file': BANK_NAME_FILE,
                         'record_extension': RECORD_EXTENSION, 'wave_folder': WAVE_FOLDER,
                         'wave_file_prefix': WAVE_FILE_PREFIX, 'wave_file_digits': WAVE_FILE_DIGITS,
                         'wave_extension': WAVE_EXTENSION})
    return '\n'.join(rows), local_limits
