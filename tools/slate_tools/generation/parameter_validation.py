# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Closed parameter definitions and current external identity validation."""

import json
import math
import re
import struct
from slate_tools.common.text import ASCII_PRINTABLE_MINIMUM_CODEPOINT, ASCII_PRINTABLE_MAXIMUM_CODEPOINT
from slate_tools.common.files import read_json
from slate_tools.common.paths import ROOT

from slate_tools.generation.wavetable_format import FORMAT as WAVE_FORMAT, MAX_FRAMES
from slate_tools.generation.shared_contracts import LOCKED_DISPLAY_COLUMNS, LOCKED_MIDI_DATA_BITS, midi_wire_definition

SCHEMA_VERSION = 1
IDENTITY_SCHEMA_VERSION = 1
NRPN_LAYOUT_SCHEMA_VERSION = 1
MIDI_COARSE_VALUE_BITS = LOCKED_MIDI_DATA_BITS
MIDI_COARSE_VALUE_COUNT = 1 << MIDI_COARSE_VALUE_BITS
MIDI_FINE_DATA_BYTES = 2
MIDI_FINE_VALUE_BITS = MIDI_FINE_DATA_BYTES * MIDI_COARSE_VALUE_BITS
MIDI_FINE_VALUE_COUNT = 1 << MIDI_FINE_VALUE_BITS
MIDI_NRPN_UNASSIGNED_CHOICE_CODE = (1 << (MIDI_COARSE_VALUE_BITS + 1)) - 1
MIDI_NRPN_ADDRESS_RADIX = 1 << MIDI_COARSE_VALUE_BITS
PERSISTENCE_ID_BITS = 16
MIDI_GROUP_MASK_BITS = 16
NRPN_NULL_SELECTION_ADDRESS = MIDI_FINE_VALUE_COUNT - 1
NRPN_ALLOCATABLE_ADDRESS_COUNT = NRPN_NULL_SELECTION_ADDRESS
PERSISTENCE_ID_COUNT = 1 << PERSISTENCE_ID_BITS
# USB-only public editor scalars occupy a band above the 14-bit NRPN space.
PUBLIC_SCALAR_BAND = midi_wire_definition()['public_sysex']['public_scalar_band']
PUBLIC_SCALAR_OWNERS = ('global', 'system', 'performance')
IDENTITY_SPACE_LIMITS = {'persistence': PERSISTENCE_ID_COUNT, 'public': PUBLIC_SCALAR_BAND['count']}
MAX_PARAMETERS = 1024
MAX_ENGINES = 8
MAX_CHOICES = 256
MAX_TABLE_POINTS = 1024
MAX_CONTEXTS = 32
MAX_UI_BINDINGS_PER_PARAMETER = 32
MAX_PARAMETER_EDITOR_SCALES = 16
MAX_PARAMETER_PAGES = 128
MAX_FAMILY_FIELDS = 32
MAX_COMPACT_LABEL_CHARACTERS = 7
MAX_PAGE_LABEL_CHARACTERS = 16
TIMBRE_PAGE_LABEL_COLUMNS = 8
TIMBRE_SECTION_PAGE_LIMIT = 99
MAX_EDITOR_POSITION_COUNT = 65535
OWNER_CONTEXTS = {'system': ('a', 'b'), 'global': ('startup',), 'performance': ('a', 'b')}
UI_SECTIONS = ('sound', 'env', 'mod', 'midi', 'system', 'perf', 'seq', 'tools')
UI_ACTIONS = ('pages',)
INDEX_TOKEN = '{index}'
FAMILY_LABEL_DIGIT = '9'
FAMILY_PAGE_SECTIONS = ('sound', 'env')
MAX_FAMILY_PAGE_MEMBERS = 9
UPDATE_CLASSES = ('block_value', 'block_ramp')
PARAMETER_OPERATIONS = ('engine_selection',)
DISPLAY_PROJECTIONS = ('physical', 'native', 'percent')
PANEL_FORMATS = ('standard', 'omit_unit', 'frequency', 'fraction', 'two_digits')
PANEL_MINIMUM_PADDED_DIGITS = 2
DECIBELS_PER_AMPLITUDE_DECADE = 20.0
ENVELOPE_ROLES = ('amp', 'filter', 'mod1', 'mod2')
KICK_GRAPHS = ('kick_body', 'kick_punch', 'kick_sweep')
GRAPH_VIEWS = ENVELOPE_ROLES + KICK_GRAPHS
ENVELOPE_SEGMENTS = ('attack', 'decay', 'sustain_ramp', 'release')
ENVELOPE_FIELDS = ('duration', 'target')
ENVELOPE_BINDINGS = (('attack', 'duration'), ('decay', 'duration'),
                     ('sustain_ramp', 'target'), ('release', 'duration'))
ENVELOPE_MAXIMUM_DURATION_SECONDS = 16.0
ENVELOPE_TIME_POSITION_COUNT = 471
ENVELOPE_TIME_SEGMENTS = (
    (0, 101, 0.0, 0.001),
    (101, 80, 0.105, 0.005),
    (181, 150, 0.51, 0.01),
    (331, 140, 2.1, 0.1),
)
FIXED_FREQUENCY_MINIMUM_HERTZ = 0.01
FIXED_FREQUENCY_MAXIMUM_HERTZ = 10000.0
FIXED_FREQUENCY_POSITION_COUNT = 580
FIXED_FREQUENCY_SEGMENTS = (
    (0, 20, 0.01, 0.01),
    (20, 15, 0.22, 0.02),
    (35, 10, 0.55, 0.05),
    (45, 10, 1.1, 0.1),
    (55, 15, 2.2, 0.2),
    (70, 10, 5.5, 0.5),
    (80, 90, 11.0, 1.0),
    (170, 100, 102.0, 2.0),
    (270, 140, 305.0, 5.0),
    (410, 100, 1020.0, 20.0),
    (510, 70, 3100.0, 100.0),
)
MIDI_CC_COUNT = 1 << MIDI_COARSE_VALUE_BITS
ENCODER_SLOTS = 4
PANEL_VALUE_COLUMNS = LOCKED_DISPLAY_COLUMNS // ENCODER_SLOTS
PANEL_LABEL_COLUMNS = PANEL_VALUE_COLUMNS - 1
PANEL_GESTURES = ('turn', 'alternate', 'third', 'push')
PANEL_KILOHERTZ_THRESHOLD_HZ = 10_000
PANEL_KILOHERTZ_TENTH_HZ = 100
PANEL_UNAVAILABLE_VALUE_COLUMNS = 2
PANEL_SCALED_NUMBER_LIMIT = 1 << 32
FLOAT32_MAX = float.fromhex('0x1.fffffep+127')
FLOAT32_MIN_SUBNORMAL = float.fromhex('0x1p-149')
FLOAT32_SIGNIFICAND_BITS = 24
FLOAT32_EXACT_INTEGER_MAX = 1 << FLOAT32_SIGNIFICAND_BITS
FLOAT32_MAX_NATIVE_GRID_INTERVALS = 1 << (FLOAT32_SIGNIFICAND_BITS - 1)
FLOAT32_MIN_NORMAL = float.fromhex('0x1p-126')
FLOAT32_MIN_GRID_STEP = FLOAT32_MIN_NORMAL * FLOAT32_EXACT_INTEGER_MAX
MAX_DESCRIPTOR_TEXT_CHARACTERS = 96
QUANTIZATION_ALIGNMENT_TOLERANCE_STEPS = 1e-6
QUANTIZATION_HALF_STEP = 0.5
MIN_TABLE_POINT_COUNT = 2
TABLE_POINT_COORDINATE_COUNT = 2
MAX_DISPLAY_DECIMAL_PLACES = 6
DISPLAY_RADIX = 10
GENERATED_FLOAT_DECIMAL_DIGITS = 17
COMPOSITION_DOMAINS = {'unipolar': (0.0, 1.0), 'bipolar': (-1.0, 1.0)}
MODULATION_DEPTH_LIMIT = 1.0
ENGINE_SELECTOR = 'engine.selector.engine'
ENGINE_ENUMERATOR = re.compile(r'[a-z][a-z0-9_]*\Z')
_CANONICAL_DEFINITION = read_json(ROOT / 'definitions/parameters/parameters.json')
_CANONICAL_ENGINES = tuple(_CANONICAL_DEFINITION['engines'])
ENGINE_NAMES = tuple(engine['name'] for engine in _CANONICAL_ENGINES)


def parameter_engines(name):
    """Return the engines that carry a canonical parameter, in canonical engine order."""
    return next(tuple(parameter['engines']) for parameter in _CANONICAL_DEFINITION['parameters']
                if parameter['name'] == name)


# Engines driven by the shared AMP envelope, which the note-articulated sequencer and filter-gain checks cover.
AMP_ENVELOPE_ENGINES = parameter_engines('env.amp.attack.duration')
# Engines that own at most one timbre and never share a Performance with each other.
SINGLE_INSTANCE_ENGINES = tuple(engine['name'] for engine in _CANONICAL_ENGINES if engine['single_instance'])


def engine_names(definition):
    return tuple(engine['name'] for engine in definition['engines'])


def engine_masks(definition):
    return {engine['name']: 1 << index for index, engine in enumerate(definition['engines'])}


def compatible_engines(first, second):
    return not (first in SINGLE_INSTANCE_ENGINES and second in SINGLE_INSTANCE_ENGINES)
ENGINE_MASKS = {engine: 1 << index for index, engine in enumerate(ENGINE_NAMES)}
MORPH_KINDS = ('native', 'editor_scale', 'snap')
MORPH_KIND_SYMBOLS = {'none': 'SLATE_PARAMETER_MORPH_NONE',
                      **{kind: 'SLATE_PARAMETER_MORPH_' + kind.upper() for kind in MORPH_KINDS}}
TYPE_SYMBOLS = {kind: 'SLATE_PARAMETER_' + kind.upper()
                for kind in ('continuous', 'discrete', 'enum', 'bool')}
LAW_SYMBOLS = {kind: 'SLATE_PARAMETER_LAW_' + kind.upper() for kind in ('linear', 'log', 'table', 'decibels')}
PROJECTION_CONSTANTS = {
    'MIDI_COARSE_VALUE_BITS': MIDI_COARSE_VALUE_BITS,
    'MIDI_FINE_VALUE_BITS': MIDI_FINE_VALUE_BITS,
    'DISPLAY_RADIX': DISPLAY_RADIX,
    'QUANTIZATION_HALF_STEP': QUANTIZATION_HALF_STEP,
    'ENVELOPE_ROLE_COUNT': len(ENVELOPE_ROLES),
    'ENVELOPE_SEGMENT_COUNT': len(ENVELOPE_SEGMENTS),
    'ENVELOPE_TIME_POSITION_COUNT': ENVELOPE_TIME_POSITION_COUNT,
    'MILLISECONDS_PER_SECOND': 1000.0,
    'SECONDS_PER_SECOND': 1.0,
    'CENTISECONDS_PER_SECOND': 100.0,
    'TENTHS_PER_MILLISECOND': 10.0,
    'TEN_MILLISECONDS': 10.0,
    'TENTHS_PER_SECOND': 10.0,
    'TEN_SECONDS': 10.0,
    'EDITOR_BINARY_DIVISOR': 2,
    'EDITOR_INDEX_INCREMENT': 1,
    'DECIBELS_PER_AMPLITUDE_DECADE': DECIBELS_PER_AMPLITUDE_DECADE,
    'DECIBELS_TO_OCTAVES': math.log2(DISPLAY_RADIX) / DECIBELS_PER_AMPLITUDE_DECADE,
    'PERCENT_PER_UNIT': 100.0,
    'DISPLAY_RADIX_OCTAVES': math.log2(DISPLAY_RADIX),
    'COMPACT_LABEL_MAXIMUM_CHARACTERS': MAX_COMPACT_LABEL_CHARACTERS,
    'PANEL_VALUE_COLUMNS': PANEL_VALUE_COLUMNS,
    'PANEL_LABEL_COLUMNS': PANEL_LABEL_COLUMNS,
    'PANEL_MINIMUM_PADDED_DIGITS': PANEL_MINIMUM_PADDED_DIGITS,
    'PANEL_KILOHERTZ_THRESHOLD_HZ': PANEL_KILOHERTZ_THRESHOLD_HZ,
    'PANEL_KILOHERTZ_TENTH_HZ': PANEL_KILOHERTZ_TENTH_HZ,
}
RESERVED_PARAMETER_SYMBOLS = (
    {'COUNT', 'CONTEXT_COUNT', 'SCHEMA_VERSION', 'SYSTEM_TARGET_A', 'SYSTEM_TARGET_B',
     'PERFORMANCE_TARGET_A', 'PERFORMANCE_TARGET_B', 'LINEAR_DIVISION_COUNT', 'LINEAR_DIVISION_FRACTIONS',
     'LINEAR_STEP_INDEX_MAXIMUM',
     'RUNTIME_STARTUP', 'ANY_PROVIDER', 'PAGE_COUNT', 'UI_BINDING_COUNT', 'FILTER_CEILING_HZ'} | set(PROJECTION_CONSTANTS)
    | {'ENGINE_' + engine.upper() for engine in ENGINE_NAMES}
    | {'OPERATION_' + operation.upper() for operation in ('value', *PARAMETER_OPERATIONS)}
    | {value.upper() for value in UPDATE_CLASSES}
    | {'DISPLAY_' + value.upper() for value in DISPLAY_PROJECTIONS}
    | {'PANEL_' + value.upper() for value in PANEL_FORMATS}
    | {'SECTION_' + value.upper() for value in UI_SECTIONS}
    | {'ACTION_' + value.upper() for value in UI_ACTIONS}
    | {value.removeprefix('SLATE_PARAMETER_') for value in (*TYPE_SYMBOLS.values(), *LAW_SYMBOLS.values(), *MORPH_KIND_SYMBOLS.values())}
)
PERSISTENCE_SCOPE_OWNERS = {
    'timbre_sound': ('timbre',), 'system_config': ('system', 'global'), 'project': ('global', 'performance'),
}
LINEAR_DIVISION = 'linear.division'
LINEAR_STEP_INDEX = 'linear.step_index'
LINEAR_STEP_INDEX_LIMIT = 255
# MIDI route coverage follows editable bindings for executable owners.
MIDI_NRPN_CAPABILITY_ENGINES = ENGINE_NAMES
MIDI_NRPN_CAPABILITY_OWNERS = ('timbre', 'performance', 'global')
MIDI_NRPN_ONLY_PARAMETER_PREFIXES = ('mod.lfo.', 'env.mod1.', 'env.mod2.', 'mod.sequence.', 'engine.fm.', 'engine.kick.')
MIDI_OWNER_CONSTRAINTS = ('coupled_utility_window',)
# Pages whose panel editor binds parameters by name prefix at run time instead of fixed slots.
DYNAMIC_PAGE_PARAMETER_PREFIXES = {'sound.fm.routes': 'engine.fm.route_'}
WHOLE_NOTE_FRACTION = re.compile(r'([1-9][0-9]*)/([1-9][0-9]*)\Z')
NAME = re.compile(r'[a-z][a-z0-9_]*(?:\.(?:[a-z][a-z0-9_]*|[0-9]+))*\Z')
SUB_CHOICE_TOKEN = re.compile(r'[A-Z][A-Z0-9]*(?:_[A-Z0-9]+)*\Z')
UNITS = {'choice', 'boolean', 'normalized', 'bipolar', 'seconds', 'hertz', 'decibels', 'percent',
         'count', 'semitones', 'cents', 'ratio', 'beats_per_minute'}
UNIT_SUFFIXES = {'seconds': 's', 'hertz': 'Hz', 'decibels': 'dB', 'percent': '%', 'semitones': 'st'}
MIDI_WIRE = midi_wire_definition()
MIDI_PROTOCOL_CONTROLLERS = MIDI_WIRE['protocol_controllers']
MIDI_SEMANTIC_CONTROLLERS = {
    'bank_select_msb': MIDI_PROTOCOL_CONTROLLERS['bank_select_msb'],
    'mod_wheel': MIDI_PROTOCOL_CONTROLLERS['mod_wheel'],
    'bank_select_lsb': MIDI_PROTOCOL_CONTROLLERS['bank_select_lsb'],
    'sustain': MIDI_PROTOCOL_CONTROLLERS['sustain'],
    **MIDI_WIRE['parameter_controllers'],
}
MIDI_CHANNEL_MODE_FIRST_CC = MIDI_PROTOCOL_CONTROLLERS['all_sound_off']
MIDI_LSB_FIRST_CC = 32  # LSB partner of CC0; CC32-63 pair with CC0-31.
MIDI_LSB_CC_COUNT = 32
MIDI_VELOCITY_PREFIX_CC = 88
# An ordered pair's low byte may use the LSB range.
MIDI_STANDARD_PREFIX_CC = (frozenset(range(MIDI_LSB_FIRST_CC, MIDI_LSB_FIRST_CC + MIDI_LSB_CC_COUNT)) |
                           {MIDI_VELOCITY_PREFIX_CC})
RESERVED_CC = frozenset(MIDI_SEMANTIC_CONTROLLERS.values()) | frozenset(range(MIDI_CHANNEL_MODE_FIRST_CC, MIDI_CC_COUNT))
MODULATION_PROTOCOL_RESERVED_CC = RESERVED_CC - {MIDI_SEMANTIC_CONTROLLERS['mod_wheel']}
MODULATION_SOURCE_CC_PARAMETERS = tuple(f'midi.source_cc.{slot}' for slot in ('a', 'b', 'c', 'd'))


def eligible_modulation_ccs(definition):
    """Canonical sorted MIDI CC numbers eligible for CC A-D modulation slots.

    A controller bound on every engine never reaches a source. One bound on some engines stays eligible:
    each timbre feeds the source only while its active engine has no binding for that controller.
    """
    bound_engines = {}
    performance_ccs = set()
    for parameter in definition.get('parameters', ()):
        owner = parameter.get('owner')
        if owner not in ('timbre', 'performance'):
            continue
        midi = parameter.get('midi', {})
        controllers = (*midi.get('cc', ()), *midi.get('cc_pair', ()))
        if owner == 'performance':
            performance_ccs.update(controllers)
            continue
        for controller in controllers:
            bound_engines.setdefault(controller, set()).update(parameter.get('engines', ()))
    return tuple(
        controller for controller in range(MIDI_CC_COUNT)
        if controller not in MODULATION_PROTOCOL_RESERVED_CC
        and controller not in performance_ccs
        and not set(ENGINE_NAMES) <= bound_engines.get(controller, set())
    )


class ParameterError(ValueError):
    """Invalid canonical definition or current identity ledger."""


def family_member_pages(definition):
    """Family member name -> (family page, one-based member index)."""
    return {field['parameter']['name'].replace(INDEX_TOKEN, f'{index:0{family["digits"]}d}'): (family['page'], index)
            for family in definition.get('parameter_families', []) for field in family['fields']
            for index in range(1, family['count'] + 1)}


def parameter_page_names(parameter, member_pages):
    """Pages that edit a parameter: its bindings, else its family page, else a dynamic page."""
    pages = [ui['page'] for ui in parameter['ui']]
    if not pages and parameter['name'] in member_pages:
        pages.append(member_pages[parameter['name']][0])
    if not pages:
        pages.extend(page for page, prefix in DYNAMIC_PAGE_PARAMETER_PREFIXES.items()
                     if parameter['name'].startswith(prefix))
    return pages


def require(condition, message):
    if not condition:
        raise ParameterError(message)


def closed(value, keys, path, optional=''):
    required = set(keys.split())
    allowed = required | set(optional.split())
    require(type(value) is dict and required <= set(value) <= allowed,
            f'{path}: expected fields {keys}' + (f' and optional {optional}' if optional else ''))


def name(value, path):
    require(type(value) is str and len(value) <= MAX_DESCRIPTOR_TEXT_CHARACTERS and NAME.fullmatch(value), f'{path}: invalid semantic name')


def number(value, path):
    require(type(value) in (int, float) and abs(value) <= FLOAT32_MAX and math.isfinite(value),
            f'{path}: expected finite float32-range number')
    require(value == 0 or float32(value) != 0, f'{path}: value underflows float32')
    return float(value)


def boolean(value, path):
    require(type(value) is bool, f'{path}: expected boolean')


def member(value, allowed, path):
    require(type(value) is str and value in allowed, f'{path}: unsupported vocabulary')


def text(value, path):
    require(type(value) is str and 0 < len(value) <= MAX_DESCRIPTOR_TEXT_CHARACTERS
            and all(ASCII_PRINTABLE_MINIMUM_CODEPOINT <= ord(c) <= ASCII_PRINTABLE_MAXIMUM_CODEPOINT for c in value),
            f'{path}: expected printable ASCII text')


def unique_list(value, path, maximum):
    require(type(value) is list and len(value) <= maximum, f'{path}: invalid bounded list')
    require(len({json.dumps(v, sort_keys=True) for v in value}) == len(value), f'{path}: duplicate entries')


def symbol(value):
    return value.replace('.', '_').upper()

def whole_note_fractions(choices):
    ratios = []
    for choice in choices:
        fraction = WHOLE_NOTE_FRACTION.fullmatch(choice['label'])
        require(fraction is not None and 'compact_label' not in choice,
                f'{LINEAR_DIVISION}: expected a single fraction label')
        numerator, denominator = map(int, fraction.groups())
        require(math.gcd(numerator, denominator) == 1 and (numerator, denominator) not in ratios,
                f'{LINEAR_DIVISION}: expected distinct reduced fractions')
        ratios.append((numerator, denominator))
    return ratios


def default_contexts(definition, owner):
    return sorted(definition['contexts']) if owner == 'timbre' else OWNER_CONTEXTS[owner]


FILTER_FREQUENCY_PARAMETERS = ('filter.utility.base', 'filter.utility.width',
                               'filter.synthesis.lowpass.cutoff')
FM_FIXED_FREQUENCY_NAME = re.compile(r'engine\.fm\.op[1-9]\.fixed_frequency\Z')


def shares_filter_frequency_law(name):
    return name in FILTER_FREQUENCY_PARAMETERS


def parameter_law(definition, parameter):
    law = parameter['law']
    if shares_filter_frequency_law(parameter['name']):
        require(law == {'shared': 'filter_frequency'}, parameter['name'] + ': shared frequency law required')
        return definition['filter_frequency_law']
    return law


def physical_bounds(parameter, definition=None):
    law = parameter_law(definition, parameter) if definition is not None else parameter['law']
    if law['kind'] == 'decibels':
        return tuple(DISPLAY_RADIX ** (parameter['native'][key] / DECIBELS_PER_AMPLITUDE_DECADE)
                     for key in ('min', 'max'))
    return tuple(law['physical_' + key] for key in ('min', 'max'))


def validate_pages(records, symbols):
    unique_list(records, 'pages', MAX_PARAMETER_PAGES)
    pages, positions, timbre_counts = {}, set(), {}
    for page in records:
        closed(page, 'name section order label owner engines action', 'page',
               'parameter_owners alternate_selector family graph_view randomize')
        n = page['name']
        name(n, 'page.name')
        require(n not in pages, f'{n}: duplicate page identity')
        page_symbol = 'PAGE_' + symbol(n)
        require(page_symbol not in symbols, f'{n}: generated page symbol collision')
        member(page['section'], UI_SECTIONS, f'{n}.section')
        member(page['owner'], ('timbre', *OWNER_CONTEXTS), f'{n}.owner')
        parameter_owners = page.get('parameter_owners', [page['owner']])
        unique_list(parameter_owners, f'{n}.parameter_owners', len(OWNER_CONTEXTS) + 1)
        require(bool(parameter_owners), f'{n}.parameter_owners: expected at least one owner')
        for owner in parameter_owners:
            member(owner, ('timbre', *OWNER_CONTEXTS), f'{n}.parameter_owners')
        require(page['owner'] in parameter_owners,
                f'{n}.parameter_owners: must include the page owner')
        member(page['action'], UI_ACTIONS, f'{n}.action')
        text(page['label'], f'{n}.label')
        label_columns = (TIMBRE_PAGE_LABEL_COLUMNS if page['owner'] in ('timbre', 'performance') or page['section'] == 'tools'
                         else MAX_PAGE_LABEL_CHARACTERS)
        family = page.get('family')
        require(family is None or (type(family) is str and page['owner'] == 'timbre' and
                page['section'] in FAMILY_PAGE_SECTIONS and page['label'].count(INDEX_TOKEN) == 1),
                f'{n}: family page needs one indexed timbre SOUND or ENV label')
        require(family is not None or INDEX_TOKEN not in page['label'], f'{n}: indexed label needs a family')
        view = page.get('graph_view')
        require(view is None or (page['owner'] == 'timbre' and family is None),
                f'{n}: graph view needs a timbre page without a family')
        require(view is None or view in GRAPH_VIEWS, f'{n}.graph_view: unknown graph')
        require(view not in KICK_GRAPHS or page['engines'] == ['kick'], f'{n}: kick graph needs a Kick-only page')
        require(len(page['label'].replace(INDEX_TOKEN, FAMILY_LABEL_DIGIT)) <= label_columns,
                f'{n}: page label too wide')
        require(type(page['order']) is int and 0 <= page['order'] < MAX_PARAMETER_PAGES,
                f'{n}: invalid page order')
        unique_list(page['engines'], f'{n}.engines', len(ENGINE_NAMES))
        require(all(engine in ENGINE_NAMES for engine in page['engines'])
                and bool(page['engines']) == (page['owner'] == 'timbre'), f'{n}: invalid page applicability')
        for engine in page['engines'] or ('instrument',):
            key = (page['section'], engine)
            position = (*key, page['order'])
            require(position not in positions, f'{n}: duplicate page order')
            positions.add(position)
            if page['owner'] == 'timbre':
                timbre_counts[key] = timbre_counts.get(key, 0) + 1
                require(timbre_counts[key] <= TIMBRE_SECTION_PAGE_LIMIT, f'{n}: section page count too wide')
        pages[n] = page
        symbols.add(page_symbol)
    return pages


def float32(value):
    return struct.unpack('f', struct.pack('f', value))[0]


def panel_value_columns(parameter, physical_limits, physical_unit):
    display = parameter['display']
    kind = display['kind']
    signed = display.get('sign') == 'always'
    if kind == 'choice':
        return max(len(choice.get('compact_label', choice['label'])) for choice in parameter['choices'])
    if kind == 'time':
        tenths = math.floor(float32(physical_limits[1]) * PROJECTION_CONSTANTS['TENTHS_PER_SECOND']
                            + QUANTIZATION_HALF_STEP)
        seconds_columns = len(str(tenths)) + len('.')
        return max(len('999m'), seconds_columns) + signed

    projection = display.get('projection', 'physical')
    if projection == 'native':
        limits = [parameter['native'][key] for key in ('min', 'max')]
        unit = parameter['native']['unit']
    else:
        limits = physical_limits
        unit = 'percent' if projection == 'percent' else physical_unit
    multiplier = PROJECTION_CONSTANTS['PERCENT_PER_UNIT'] if projection == 'percent' else 1
    decimals = display['decimals']
    panel_format = display.get('panel_format', 'standard')
    if panel_format == 'frequency':
        require(unit == 'hertz' and not signed and decimals <= 2 and 0 <= limits[0] <= limits[1] < PANEL_SCALED_NUMBER_LIMIT,
                f"{parameter['name']}: compact frequency requires unsigned hertz")
        high_hz = math.floor(float32(limits[1]) + QUANTIZATION_HALF_STEP)
        if high_hz >= PANEL_KILOHERTZ_THRESHOLD_HZ:
            tenths = (high_hz + PANEL_KILOHERTZ_TENTH_HZ // 2) // PANEL_KILOHERTZ_TENTH_HZ
            high_columns = len(str(tenths)) + len('.K')
        else:
            high_columns = len(str(high_hz))
        low_columns = (decimals + 2) if decimals > 0 and limits[0] < DISPLAY_RADIX else 1
        return max(high_columns, low_columns)
    if panel_format == 'fraction':
        require(unit in ('normalized', 'bipolar') and decimals > 0 and -1 <= limits[0] <= limits[1] <= 1,
                f"{parameter['name']}: compact fraction requires a fractional unit interval")
        return decimals + 1 + (signed or limits[0] < 0)
    if panel_format == 'two_digits':
        require(parameter['type'] == 'discrete' and decimals == 0 and projection != 'percent',
                f"{parameter['name']}: padded digits require integers")
    suffix = 0 if panel_format in ('omit_unit', 'two_digits') else len(UNIT_SUFFIXES.get(unit, ''))
    # A compact number without a unit drops digits after the point until it fits.
    while True:
        columns = max(_panel_number_columns(parameter, value, multiplier, decimals, panel_format, signed) for value in limits)
        if panel_format != 'omit_unit' or decimals == 0 or columns <= PANEL_VALUE_COLUMNS:
            return columns + suffix
        decimals -= 1


def _panel_number_columns(parameter, value, multiplier, decimals, panel_format, signed):
    scale = DISPLAY_RADIX ** decimals
    projected = float32(value) * multiplier
    error = f"{parameter['name']}: number exceeds panel formatter range"
    require(abs(projected) * scale < PANEL_SCALED_NUMBER_LIMIT, error)
    rounded = math.floor(abs(float32(projected)) * scale + QUANTIZATION_HALF_STEP)
    require(float32(rounded) < PANEL_SCALED_NUMBER_LIMIT, error)
    minimum_digits = PANEL_MINIMUM_PADDED_DIGITS if panel_format == 'two_digits' else decimals + 1
    digits = max(minimum_digits, len(str(rounded)))
    return digits + (decimals != 0) + (signed or (value < 0 and rounded != 0))


def panel_field_ends(definition):
    pages = {page['name']: page for page in definition['pages']}
    widths_by_page = {}
    for parameter in definition['parameters']:
        bindings = [binding for binding in parameter['ui']
                    if pages[binding['page']]['section'] != 'system' and binding.get('gesture') != 'push']
        if not bindings:
            continue
        display = parameter['display']
        label_columns = len(display.get('compact_label', display['label']))
        law = parameter_law(definition, parameter)
        value_columns = panel_value_columns(parameter, physical_bounds(parameter, definition), law['unit'])
        for binding in bindings:
            page, slot = binding['page'], binding['slot']
            require(label_columns <= PANEL_LABEL_COLUMNS and value_columns <= PANEL_VALUE_COLUMNS,
                    f'{parameter["name"]}: label or value too wide for {page} encoder E{slot}')
            widths = widths_by_page.setdefault(page, [0] * ENCODER_SLOTS)
            widths[slot - 1] = max(widths[slot - 1], label_columns, value_columns, PANEL_UNAVAILABLE_VALUE_COLUMNS)

    field_ends = {}
    for page, widths in widths_by_page.items():
        if pages[page]['owner'] != 'timbre' or pages[page]['section'] == 'perf':
            field_ends[page] = [slot * PANEL_VALUE_COLUMNS for slot in range(1, ENCODER_SLOTS + 1)]
            continue
        next_column = 0
        ends = []
        for encoder, width in enumerate(widths):
            column = max(encoder * PANEL_VALUE_COLUMNS, next_column)
            end = column + width
            ends.append(end)
            if width:
                require(end <= LOCKED_DISPLAY_COLUMNS,
                        f'{page}: LCD fields exceed the row with a space between them')
                next_column = end + 1
        field_ends[page] = ends
    return field_ends


def logarithmic_coefficients(low, high):
    minimum = float32(math.log2(float32(low)))
    return minimum, float32(float32(math.log2(float32(high))) - minimum)


def float32_spacing_toward(value, toward):
    value = float32(value)
    if value == 0:
        return FLOAT32_MIN_SUBNORMAL
    bits = struct.unpack('<I', struct.pack('<f', value))[0]
    bits += 1 if (value > 0) == (toward > value) else -1
    neighbor = struct.unpack('<f', struct.pack('<I', bits))[0]
    return abs(neighbor - value)


def load_json(path):
    try:
        return read_json(path)
    except (OSError, ValueError) as error:
        raise ParameterError(f'{path}: {error}') from error


def identities(ledger):
    closed(ledger, 'schema_version events', 'identity ledger')
    require(type(ledger['schema_version']) is int
            and ledger['schema_version'] == IDENTITY_SCHEMA_VERSION,
            'identity ledger: unsupported schema_version')
    require(type(ledger['events']) is list, 'identity ledger: expected events')
    allocations = {}
    counters = dict.fromkeys(IDENTITY_SPACE_LIMITS, 0)
    for event in ledger['events']:
        closed(event, 'action space name', 'identity event')
        name(event['name'], 'identity event.name')
        member(event['space'], counters, 'identity event.space')
        key = (event['space'], event['name'])
        if event['action'] == 'allocate':
            require(key not in allocations, 'identity event: identity reuse')
            require(counters[event['space']] < IDENTITY_SPACE_LIMITS[event['space']],
                    'identity event: exhausted space')
            allocations[key] = (counters[event['space']], True, 1)
            counters[event['space']] += 1
        else:
            require(event['action'] == 'retire' and key in allocations and allocations[key][1],
                    'identity event: invalid retirement')
            allocations[key] = (allocations[key][0], False, 1)
    return allocations


def expand_layout_pattern(pattern):
    """Expand `{a,b}` lists and `{01..08}` ranges left to right, leftmost slowest."""
    start = pattern.find('{')
    if start < 0:
        return [pattern]
    end = pattern.find('}', start)
    require(end > start, f'nrpn layout: unbalanced braces in {pattern}')
    inner = pattern[start + 1:end]
    bounds = re.fullmatch(r'(\d+)\.\.(\d+)', inner)
    if bounds:
        first, last = bounds.groups()
        require(int(first) <= int(last), f'nrpn layout: empty range in {pattern}')
        items = [f'{value:0{len(first)}d}' for value in range(int(first), int(last) + 1)]
    else:
        items = inner.split(',')
        require(len(items) > 1 and all(items), f'nrpn layout: invalid list in {pattern}')
    tails = expand_layout_pattern(pattern[end + 1:])
    return [pattern[:start] + item + tail for item in items for tail in tails]


def nrpn_allocations(layout, records, index_spans):
    """Assign NRPN addresses from the authored layout: MSB selects the block, fields follow in order."""
    closed(layout, 'schema_version blocks', 'nrpn layout')
    require(type(layout['schema_version']) is int and layout['schema_version'] == NRPN_LAYOUT_SCHEMA_VERSION,
            'nrpn layout: unsupported schema_version')
    unique_list(layout['blocks'], 'nrpn layout.blocks', MAX_PARAMETERS)
    allocations, reserved, labels = {}, [], set()
    for block in layout['blocks']:
        closed(block, 'label msb fields', 'nrpn layout block', 'repeat')
        require(type(block['label']) is str and block['label'] and block['label'] not in labels,
                'nrpn layout: block labels are nonempty and unique')
        labels.add(block['label'])
        require(type(block['msb']) is int and 0 <= block['msb'] < MIDI_NRPN_ADDRESS_RADIX,
                f"nrpn layout {block['label']}: msb outside the 7-bit selector")
        require(type(block['fields']) is list and block['fields'] and all(type(f) is str for f in block['fields']),
                f"nrpn layout {block['label']}: expected field patterns")
        repeat = block.get('repeat')
        token, values = None, [None]
        if repeat is not None:
            closed(repeat, 'token values', f"nrpn layout {block['label']}.repeat")
            token, values = repeat['token'], repeat['values']
            require(type(token) is str and token and type(values) is list and len(values) > 1
                    and all(type(value) in (int, str) for value in values),
                    f"nrpn layout {block['label']}: invalid repeat")
        for offset, value in enumerate(values):
            first = (block['msb'] + offset) * MIDI_NRPN_ADDRESS_RADIX
            address = first
            fields = [field for pattern in block['fields']
                      for field in expand_layout_pattern(pattern if token is None else pattern.replace(token, str(value)))]
            for field in fields:
                parameter = records.get(field)
                require(parameter is not None and parameter['midi']['nrpn'],
                        f'nrpn layout {block["label"]}: {field} is not an NRPN parameter')
                require(('nrpn', field) not in allocations, f'nrpn layout: {field} placed twice')
                span = index_spans[parameter['midi']['nrpn_index_domain']] if 'nrpn_index_domain' in parameter['midi'] else 1
                allocations[('nrpn', field)] = (address, True, span)
                address += span
            require(len(fields) == 1 or address - first <= MIDI_NRPN_ADDRESS_RADIX,
                    f"nrpn layout {block['label']}: block exceeds its MSB")
            require(address <= NRPN_ALLOCATABLE_ADDRESS_COUNT,
                    f"nrpn layout {block['label']}: block reaches the null selection")
            reserved.append((first, -(-address // MIDI_NRPN_ADDRESS_RADIX) * MIDI_NRPN_ADDRESS_RADIX, block['label']))
    reserved.sort()
    for (_, previous_end, previous), (next_start, _, following) in zip(reserved, reserved[1:]):
        require(previous_end <= next_start, f'nrpn layout: {previous} overlaps {following}')
    return allocations


def validate_editor_scales(records):
    unique_list(records, 'editor_scales', MAX_PARAMETER_EDITOR_SCALES)
    scales = {}
    for scale in records:
        closed(scale, 'name unit segments', 'editor scale')
        name(scale['name'], 'editor scale.name')
        require(scale['name'] not in scales, 'editor_scales: duplicate name')
        member(scale['unit'], UNITS, f"{scale['name']}.unit")
        require(type(scale['segments']) is list and scale['segments'], f"{scale['name']}: empty segment list")
        next_index = 0
        positions = []
        for segment in scale['segments']:
            closed(segment, 'first_index count first_value step_value', f"{scale['name']}.segment")
            first_index, count = segment['first_index'], segment['count']
            require(type(first_index) is int and first_index == next_index
                    and type(count) is int and count > 0,
                    f"{scale['name']}: editor segments must be contiguous and bounded")
            first = number(segment['first_value'], f"{scale['name']}.first_value")
            step = number(segment['step_value'], f"{scale['name']}.step_value")
            require(step >= 0 and (count == 1 or step > 0), f"{scale['name']}: invalid editor segment step")
            for offset in range(count):
                value = float32(first + offset * step)
                require(not positions or value > positions[-1], f"{scale['name']}: positions must strictly increase")
                positions.append(value)
            next_index += count
        if scale['name'] == 'envelope_time':
            require(scale['unit'] == 'seconds' and len(positions) == ENVELOPE_TIME_POSITION_COUNT
                    and positions[0] == 0.0 and positions[-1] == ENVELOPE_MAXIMUM_DURATION_SECONDS,
                    'envelope_time: must define 471 seconds positions from 0 to 16')
            require(tuple((segment['first_index'], segment['count'], segment['first_value'],
                           segment['step_value']) for segment in scale['segments']) == ENVELOPE_TIME_SEGMENTS,
                    'envelope_time: editor step partitions differ from the envelope-time law')
        elif scale['name'] == 'fixed_frequency':
            require(scale['unit'] == 'hertz' and len(positions) == FIXED_FREQUENCY_POSITION_COUNT
                    and positions[0] == float32(FIXED_FREQUENCY_MINIMUM_HERTZ)
                    and positions[-1] == float32(FIXED_FREQUENCY_MAXIMUM_HERTZ),
                    'fixed_frequency: must define 580 hertz positions from 0.01 to 10000')
            require(tuple((segment['first_index'], segment['count'], segment['first_value'],
                           segment['step_value']) for segment in scale['segments']) == FIXED_FREQUENCY_SEGMENTS,
                    'fixed_frequency: editor step partitions differ from the fixed-frequency law')
        scales[scale['name']] = positions
    require('envelope_time' in scales, 'editor_scales: envelope_time law is required')
    require('fixed_frequency' in scales, 'editor_scales: fixed_frequency law is required')
    return scales


def editor_scale_window(parameter, scales):
    """Return the first index and the scale positions inside the parameter's native range."""
    positions = scales[parameter['law']['editor_scale']]
    low, high = (float32(parameter['native'][bound]) for bound in ('min', 'max'))
    require(low in positions and high in positions,
            f"{parameter['name']}: native range must start and end on its editor scale")
    first, last = positions.index(low), positions.index(high)
    return first, positions[first:last + 1]


def generated_panel_bindings(definition):
    """Return the normalized rows emitted for generated panel lookup."""
    records = sorted(definition['parameters'], key=lambda parameter: parameter['name'])
    pages = sorted(definition['pages'], key=lambda page: (UI_SECTIONS.index(page['section']),
                                                         page['order'], page['name']))
    page_indices = {page['name']: index for index, page in enumerate(pages)}
    page_records = {page['name']: page for page in pages}
    provider = next((parameter for parameter in records
                     if parameter['name'] == 'filter.synthesis.provider'), None)
    provider_choices = {choice['name']: index for index, choice in enumerate(provider['choices'])} if provider else {}
    field_ends = panel_field_ends(definition)
    bindings = []
    for parameter_index, parameter in enumerate(records):
        for binding in sorted(parameter['ui'], key=lambda row: (row['page'], row['slot'],
                                                                tuple(row.get('engines', parameter['engines'])))):
            engines = tuple(binding.get('engines', parameter['engines']))
            bindings.append({
                'parameter_index': parameter_index,
                'parameter': parameter,
                'page': page_records[binding['page']],
                'page_index': page_indices[binding['page']],
                'slot': binding['slot'],
                'member': binding.get('member', 0),
                'gesture': binding.get('gesture', 'turn'),
                'engines': engines,
                'engine_mask': sum(ENGINE_MASKS[engine] for engine in engines),
                'read_only': binding.get('read_only', False),
                'provider_choice': (provider_choices[binding['provider']]
                                    if 'provider' in binding else -1),
                'lcd_end_column': (field_ends[binding['page']][binding['slot'] - 1]
                                   if binding['page'] in field_ends and binding.get('gesture') != 'push' else 0),
            })
    return bindings


def midi_required_parameters(definition, panel_bindings=None, *,
                             capability_engines=MIDI_NRPN_CAPABILITY_ENGINES,
                             capability_owners=MIDI_NRPN_CAPABILITY_OWNERS):
    """Return editable panel values reachable through the supplied capabilities."""
    panel_bindings = (generated_panel_bindings(definition) if panel_bindings is None
                      else panel_bindings)
    required = {}
    for binding in panel_bindings:
        parameter = binding['parameter']
        page = binding['page']
        if (binding['read_only'] or parameter['midi'].get('nrpn_excluded', False)
                or parameter['owner'] not in capability_owners):
            continue
        if page['owner'] not in capability_owners:
            continue
        engines = set(binding['engines'])
        engines.intersection_update(page['engines'])
        if parameter['owner'] == 'timbre':
            engines.intersection_update(capability_engines)
        if engines or parameter['owner'] != 'timbre':
            required.setdefault(parameter['name'], set()).update(engines)
    for family in definition.get('parameter_families', []):
        page = next((candidate for candidate in definition['pages']
                     if candidate['name'] == family['page']), None)
        if page is None or page['section'] != 'mod' or page['owner'] != 'timbre':
            continue
        for field in family['fields']:
            template = field['parameter']['name']
            prefix, suffix = template.split('{index}', 1)
            for parameter in definition['parameters']:
                if parameter['name'].startswith(prefix) and parameter['name'].endswith(suffix):
                    required.setdefault(parameter['name'], set()).update(parameter['engines'])
    for page in definition['pages']:
        prefix = DYNAMIC_PAGE_PARAMETER_PREFIXES.get(page['name'])
        if prefix is None or page['owner'] not in capability_owners:
            continue
        for parameter in definition['parameters']:
            if parameter['name'].startswith(prefix):
                engines = set(parameter['engines']) & set(page['engines']) & set(capability_engines)
                if engines:
                    required.setdefault(parameter['name'], set()).update(engines)
    return required


def modulation_source_names(definition):
    sources = definition.get('modulation_sources')
    require(type(sources) is list and sources, 'modulation_sources: expected a nonempty list')
    unique_list(sources, 'modulation_sources', 32)
    names = set()
    tokens = set()
    for index, source in enumerate(sources):
        closed(source, 'name token label domain', f'modulation_sources[{index}]', 'engines compact_label')
        if 'engines' in source:
            unique_list(source['engines'], f'modulation_sources[{index}].engines', len(ENGINE_NAMES))
            require(source['engines'] and all(engine in ENGINE_NAMES for engine in source['engines']),
                    f'modulation_sources[{index}]: invalid engines')
        name(source['name'], f'modulation_sources[{index}].name')
        text(source['token'], f'modulation_sources[{index}].token')
        text(source['label'], f'modulation_sources[{index}].label')
        compact = source.get('compact_label', source['label'])
        text(compact, f'modulation_sources[{index}].compact_label')
        require(len(compact) <= PANEL_VALUE_COLUMNS, f'modulation_sources[{index}]: selector label too wide')
        member(source['domain'], ('bipolar', 'unipolar'), f'modulation_sources[{index}].domain')
        require(symbol(source['name']) not in names, 'modulation_sources: duplicate generated ID')
        require(source['token'] not in tokens, 'modulation_sources: duplicate choice token')
        names.add(symbol(source['name']))
        tokens.add(source['token'])
    return sources


def validate_parameter_families(definition, records):
    families = definition.get('parameter_families', [])
    unique_list(families, 'parameter_families', 16)
    names = set()
    for family in families:
        closed(family, 'name count digits page fields', 'parameter_family')
        name(family['name'], 'parameter_family.name')
        require(family['name'] not in names, 'parameter_families: duplicate name')
        names.add(family['name'])
        require(type(family['count']) is int and 1 <= family['count'] <= 255 and
                type(family['digits']) is int and 1 <= family['digits'] <= 2,
                f"{family['name']}: invalid family count or index width")
        page = next((candidate for candidate in definition['pages'] if candidate['name'] == family['page']), None)
        require(page is not None and page['owner'] == 'timbre', f"{family['name']}: missing family page")
        panel_family = page.get('family') == family['name']
        require(panel_family or (page['section'] == 'mod' and 'family' not in page),
                f"{family['name']}: family editor needs one modulation page or member-cursor pages")
        require(not panel_family or family['count'] <= MAX_FAMILY_PAGE_MEMBERS,
                f"{family['name']}: member cursor exceeds one label digit")
        unique_list(family['fields'], f"{family['name']}.fields", MAX_FAMILY_FIELDS)
        require(family['fields'], f"{family['name']}: empty family")
        family_fields = set()
        for field in family['fields']:
            closed(field, 'name parameter', f"{family['name']}.field")
            name(field['name'], f"{family['name']}.field.name")
            require(field['name'] not in family_fields, f"{family['name']}: duplicate field")
            family_fields.add(field['name'])
            template = field['parameter']
            require(type(template) is dict and '{index}' in template.get('name', ''),
                    f"{family['name']}.{field['name']}: invalid parameter template")
            for index in range(1, family['count'] + 1):
                parameter_name = template['name'].replace('{index}', f'{index:0{family["digits"]}d}')
                require(parameter_name in records,
                        f"{family['name']}: missing generated parameter {parameter_name}")
                parameter = records[parameter_name]
                require(parameter['owner'] == 'timbre' and parameter['midi']['nrpn'] and
                        (panel_family or (parameter['panel'] is False and parameter['ui'] == [])),
                        f"{parameter_name}: family fields must use the dynamic modulation editor")
                require(parameter['persistence']['enabled'],
                        f"{parameter_name}: family fields must be persisted")
                for ui in parameter['ui']:
                    member_page = next(candidate for candidate in definition['pages'] if candidate['name'] == ui['page'])
                    require(ui.get('member') == (index if member_page.get('family') == family['name'] else None),
                            f"{parameter_name}: member binding does not match its cursor page")
    family_names = {family['name'] for family in families}
    for page in definition['pages']:
        require(page.get('family') is None or page['family'] in family_names,
                f"{page['name']}: unknown page family")
    for parameter in records.values():
        for ui in parameter['ui']:
            member_page = next(candidate for candidate in definition['pages'] if candidate['name'] == ui['page'])
            require(('member' in ui) == ('family' in member_page), f"{parameter['name']}: member binding mismatch")
    return families


def _midi_panel_domain(parameter, editor_scales):
    choices = parameter['choices']
    if parameter['type'] == 'enum':
        return {'kind': 'choice_codes', 'position_count': len(choices), 'choices': choices,
                'coarse_positions': len(choices), 'coarse_step': None, 'fine_step': None}
    if parameter['type'] == 'bool':
        return {'kind': 'boolean_codes', 'position_count': 2, 'choices': (),
                'coarse_positions': 2, 'coarse_step': None, 'fine_step': None}
    law = parameter['law']
    if 'editor_scale' in law:
        first, positions = editor_scale_window(parameter, editor_scales)
        return {'kind': 'editor_scale', 'first_index': first, 'position_count': len(positions), 'choices': (),
                'coarse_positions': len(positions), 'coarse_step': None, 'fine_step': None}
    native = parameter['native']
    editor = parameter.get('editor', {})
    coarse_step = float(editor.get('step', native['step']))
    fine_step = float(editor.get('fine_step', coarse_step))
    require(coarse_step > 0 and fine_step > 0,
            f"{parameter['name']}: MIDI panel value grid is missing")
    minimum, maximum = float(native['min']), float(native['max'])
    coarse_intervals = (maximum - minimum) / coarse_step
    fine_intervals = (maximum - minimum) / fine_step
    require(abs(coarse_intervals - round(coarse_intervals)) < QUANTIZATION_ALIGNMENT_TOLERANCE_STEPS
            and abs(fine_intervals - round(fine_intervals)) < QUANTIZATION_ALIGNMENT_TOLERANCE_STEPS,
            f"{parameter['name']}: MIDI panel grids do not reach their endpoints")
    if 'editor' in parameter:
        coarse_to_fine = coarse_step / fine_step
        require(abs(coarse_to_fine - round(coarse_to_fine)) < QUANTIZATION_ALIGNMENT_TOLERANCE_STEPS,
                f"{parameter['name']}: fine grid must contain every coarse panel value")
    return {'kind': 'editor_grid', 'position_count': int(round(fine_intervals)) + 1,
            'coarse_positions': int(round(coarse_intervals)) + 1,
            'coarse_step': coarse_step, 'fine_step': fine_step}


def _midi_wire_value_bits(domain):
    if domain['kind'] in ('choice_codes', 'boolean_codes'):
        return MIDI_COARSE_VALUE_BITS
    if domain['position_count'] <= MIDI_COARSE_VALUE_COUNT:
        return MIDI_COARSE_VALUE_BITS
    require(domain['position_count'] <= MIDI_FINE_VALUE_COUNT,
            'MIDI panel domain exceeds complete NRPN resolution')
    return MIDI_FINE_VALUE_BITS


def editor_zero_position(parameter, editor_scales):
    if parameter['type'] in ('enum', 'bool') or 'fixed_value' in parameter or parameter.get('observed', False):
        return -1
    law = parameter['law']
    if 'editor_scale' in law:
        return next((index for index, value in enumerate(editor_scale_window(parameter, editor_scales)[1])
                     if float32(value) == 0.0), -1)
    editor = parameter.get('editor', {})
    step = float(editor.get('fine_step', parameter['native']['step']))
    minimum = float(parameter['native']['min'])
    if step <= 0 or minimum > 0 or parameter['native']['max'] < 0:
        return -1
    position = -minimum / step
    rounded = round(position)
    if abs(position - rounded) > QUANTIZATION_ALIGNMENT_TOLERANCE_STEPS:
        return -1
    maximum = round((parameter['native']['max'] - minimum) / step)
    return rounded if 0 <= rounded <= maximum else -1


def _midi_domain_is_reachable(domain, bits):
    if domain['kind'] == 'choice_codes':
        codes = [choice.get('nrpn_code') for choice in domain['choices']]
        return all(type(code) is int and 0 <= code < (1 << bits) for code in codes)
    if domain['kind'] == 'boolean_codes':
        return bits >= 1
    if domain['position_count'] == 1:
        return True
    wire_maximum = (1 << bits) - 1
    position_maximum = domain['position_count'] - 1
    reached = set()
    for position in range(domain['position_count']):
        wire = (position * wire_maximum + position_maximum // 2) // position_maximum
        resolved = (wire * position_maximum + wire_maximum // 2) // wire_maximum
        reached.add(resolved)
    return len(reached) == domain['position_count']


def _nrpn_index_dimension_count(parameter):
    native = parameter.get('native', {})
    minimum, maximum, step = (native.get(key) for key in ('min', 'max', 'step'))
    require(all(type(value) is int for value in (minimum, maximum, step)) and
            step == 1 and minimum == 1 and maximum >= minimum,
            f"{parameter.get('name', 'index')}: NRPN index dimensions must be one-based integer domains")
    return maximum - minimum + 1


def index_domain_span(dimensions, records):
    span = 1
    for dimension in dimensions:
        span *= _nrpn_index_dimension_count(records[dimension])
    return span


def validate_nrpn_index_domains(domains, parameters):
    require(type(domains) is dict and domains, 'nrpn_index_domains: expected named domains')
    records = {parameter['name']: parameter for parameter in parameters}
    sizes = {}
    for domain_name, dimensions in domains.items():
        name(domain_name, 'nrpn_index_domains.name')
        unique_list(dimensions, f'nrpn_index_domains.{domain_name}', 2)
        require(1 <= len(dimensions) <= 2,
                f'nrpn_index_domains.{domain_name}: expected one or two dimensions')
        for dimension in dimensions:
            name(dimension, f'nrpn_index_domains.{domain_name}.dimension')
            require(dimension in records, f'nrpn_index_domains.{domain_name}: unknown index parameter')
            index = records[dimension]
            require(index['owner'] == 'performance' and index['type'] == 'discrete' and
                    not index['midi']['nrpn'] and index['ui'] and
                    index['persistence']['enabled'] is False,
                    f'nrpn_index_domains.{domain_name}: dimensions must be unrouted editable cursors')
        sizes[domain_name] = index_domain_span(dimensions, records)
        require(sizes[domain_name] <= NRPN_ALLOCATABLE_ADDRESS_COUNT,
                f'nrpn_index_domains.{domain_name}: span exceeds NRPN address space')
    return sizes


def midi_nrpn_coverage(definition, allocations, panel_bindings=None, *,
                       capability_engines=MIDI_NRPN_CAPABILITY_ENGINES,
                       capability_owners=MIDI_NRPN_CAPABILITY_OWNERS):
    """Validate emitted routes against the independently derived editable surface."""
    required = midi_required_parameters(definition, panel_bindings,
                                        capability_engines=capability_engines,
                                        capability_owners=capability_owners)
    editor_scales = validate_editor_scales(definition['editor_scales'])
    records = {parameter['name']: parameter for parameter in definition['parameters']}
    family_names = family_member_pages(definition)
    index_domains = definition['nrpn_index_domains']
    bindings = {}
    for parameter_name, engines in required.items():
        parameter = records[parameter_name]
        require(parameter['midi']['nrpn'],
                f'{parameter_name}: editable supported panel value has no NRPN route')
        allocation = allocations.get(('nrpn', parameter_name))
        require(allocation is not None and allocation[1],
                f'{parameter_name}: editable supported panel value has no active NRPN identity')
        nrpn_only = parameter['name'].startswith(MIDI_NRPN_ONLY_PARAMETER_PREFIXES)
        if parameter['owner'] == 'timbre' and parameter['name'] not in family_names and not nrpn_only:
            controllers = parameter['midi']['cc']
            require(controllers or parameter['midi'].get('cc_pair'),
                    f'{parameter_name}: editable engine value has no direct CC route')
            switch = parameter['midi'].get('cc_projection', {})
            if switch.get('kind') == 'switch' and len(parameter['choices']) > 2:
                require(len(controllers) > 1, f'{parameter_name}: CC switch cannot reach every choice')
        domain_name = parameter['midi'].get('nrpn_index_domain')
        dimensions = index_domains[domain_name] if domain_name else ()
        expected_span = index_domain_span(dimensions, records) if domain_name else 1
        dimension_records = []
        stride = 1
        for dimension in reversed(dimensions):
            record = records[dimension]
            dimension_records.append({'parameter': dimension, 'minimum': record['native']['min'],
                                      'count': _nrpn_index_dimension_count(record), 'stride': stride})
            stride *= _nrpn_index_dimension_count(record)
        dimension_records.reverse()
        require(allocation[2] == expected_span,
                f'{parameter_name}: NRPN identity span does not match its generated index domain')
        domain = _midi_panel_domain(parameter, editor_scales)
        bits = _midi_wire_value_bits(domain)
        require(_midi_domain_is_reachable(domain, bits),
                f'{parameter_name}: NRPN cannot reach every editable panel value')
        requires_fine = parameter['midi'].get('nrpn_requires_fine', False)
        require(not requires_fine or bits == MIDI_FINE_VALUE_BITS,
                f'{parameter_name}: required fine write exceeds the NRPN value domain')
        bindings[parameter_name] = {
            'parameter': parameter,
            'engines': tuple(engine for engine in capability_engines if engine in engines),
            'span': expected_span,
            'index_domain': domain_name,
            'index_dimensions': dimension_records,
            'index_slot_stride': dimension_records[0]['stride'] if dimension_records else 0,
            'resolution_bits': bits,
            'requires_fine': requires_fine,
            'projection': domain,
        }
    for parameter in definition['parameters']:
        if parameter['midi']['nrpn']:
            require(parameter['name'] in bindings,
                    f"{parameter['name']}: NRPN route is outside supported editable panel capabilities")
    return bindings


def midi_group_mask(groups):
    require(type(groups) is dict and groups, 'midi_groups: expected message groups')
    for group, bit in groups.items():
        name(group, 'midi_groups')
        require(type(bit) is int, 'midi_groups: expected integer bit positions')
    require(sorted(groups.values()) == list(range(len(groups))) and len(groups) <= MIDI_GROUP_MASK_BITS,
            'midi_groups: bit positions must be unique, contiguous and exactly representable')
    return (1 << len(groups)) - 1


def validate_engines(definition):
    engines = definition.get('engines')
    require(type(engines) is list and 0 < len(engines) <= MAX_ENGINES, 'engines: expected a nonempty list within mask width')
    contexts = set(definition['contexts'])
    seen_names, seen_enumerators = set(), set()
    for index, engine in enumerate(engines):
        path = f'engines[{index}]'
        closed(engine, 'name enumerator default_context single_instance', path)
        name(engine['name'], f'{path}.name')
        require(engine['name'] not in seen_names, f'{path}: duplicate engine name')
        seen_names.add(engine['name'])
        enumerator = engine['enumerator']
        require(type(enumerator) is str and ENGINE_ENUMERATOR.fullmatch(enumerator) and enumerator != 'unbound',
                f'{path}.enumerator: invalid C++ enumerator')
        require(enumerator not in seen_enumerators, f'{path}: duplicate enumerator')
        seen_enumerators.add(enumerator)
        require(type(engine['default_context']) is str and engine['default_context'] in contexts,
                f'{path}.default_context: unknown context')
        boolean(engine['single_instance'], f'{path}.single_instance')
    return tuple(engines)


def validate(definition, ledger):
    closed(definition, 'schema_version contexts engines parameters editor_scales pages filter_frequency_law midi_groups nrpn_index_domains nrpn_layout randomize',
           'parameters', 'parameter_families modulation_sources')
    require(type(definition['schema_version']) is int and definition['schema_version'] == SCHEMA_VERSION,
            'parameters: unsupported schema_version')
    midi_group_mask(definition['midi_groups'])
    contexts = definition['contexts']
    unique_list(contexts, 'contexts', MAX_CONTEXTS)
    require(contexts, 'contexts: empty')
    for context in contexts:
        name(context, 'context')
    require(len({symbol(c) for c in contexts}) == len(contexts), 'contexts: generated symbol collision')
    validate_engines(definition)
    defined_engines = engine_names(definition)
    editor_scales = validate_editor_scales(definition['editor_scales'])
    scale_units = {scale['name']: scale['unit'] for scale in definition['editor_scales']}
    symbols = set(RESERVED_PARAMETER_SYMBOLS)
    pages = validate_pages(definition['pages'], symbols)
    records = definition['parameters']
    unique_list(records, 'parameters', MAX_PARAMETERS)
    require(records, 'parameters: empty catalog')
    modulation_source_names(definition)
    index_domain_sizes = validate_nrpn_index_domains(definition['nrpn_index_domains'], records)
    allocated = identities(ledger)
    allocated.update(nrpn_allocations(definition['nrpn_layout'], {p['name']: p for p in records}, index_domain_sizes))
    names, bindings, cc_routes, route_labels = set(), {}, set(), set()
    by_name = {p['name']: p for p in records}
    engine_selector = by_name.get(ENGINE_SELECTOR)
    require(engine_selector is None or [choice['name'] for choice in engine_selector['choices']] == list(defined_engines),
            f'{ENGINE_SELECTOR}: choices must follow the engines order')
    selector = next((p for p in records if p.get('name') == 'filter.synthesis.provider'), None)
    provider_tokens = {choice['name'] for choice in selector['choices']} if selector else set()
    active = set()
    envelope_bindings = set()
    for p in records:
        closed(p, 'name namespace owner engines type native choices defaults law display ui midi modulation persistence panel update',
                 'parameter', 'envelope_control fixed_value editor availability observed operation bank_parameter bank_kind bank_kinds inactive_when morph randomize')
        n = p['name']
        name(n, 'parameter.name')
        require(n not in names, f'{n}: duplicate semantic name')
        names.add(n)
        require(symbol(n) not in symbols, f'{n}: generated symbol collision')
        symbols.add(symbol(n))
        name(p['namespace'], f'{n}.namespace')
        require(n.startswith(p['namespace'] + '.'), f'{n}: namespace mismatch')
        member(p['owner'], ('timbre', *OWNER_CONTEXTS), f'{n}.owner')
        operation = p.get('operation', 'value')
        member(operation, ('value', *PARAMETER_OPERATIONS), f'{n}.operation')
        observed = p.get('observed', False)
        boolean(observed, f'{n}.observed')
        if p['owner'] != 'timbre':
            for context in default_contexts(definition, p['owner']):
                default_symbol = symbol(n) + '_DEFAULT_' + symbol(context)
                require(default_symbol not in symbols, f'{n}: generated default symbol collision')
                symbols.add(default_symbol)
        unique_list(p['engines'], f'{n}.engines', len(defined_engines))
        require(all(e in defined_engines for e in p['engines'])
                and bool(p['engines']) == (p['owner'] == 'timbre'), f'{n}: invalid engines')
        member(p['update'], UPDATE_CLASSES, f'{n}.update')
        member(p['type'], TYPE_SYMBOLS, f'{n}.type')
        envelope_control = p.get('envelope_control')
        binding_key = None
        if envelope_control is not None:
            closed(envelope_control, 'role segment field', f'{n}.envelope_control')
            member(envelope_control['role'], ENVELOPE_ROLES, f'{n}.envelope_control.role')
            member(envelope_control['segment'], ENVELOPE_SEGMENTS, f'{n}.envelope_control.segment')
            member(envelope_control['field'], ENVELOPE_FIELDS, f'{n}.envelope_control.field')
            binding_key = (envelope_control['role'], envelope_control['segment'], envelope_control['field'])
            require(binding_key not in envelope_bindings, f'{n}: duplicate envelope control binding')
            envelope_bindings.add(binding_key)
            require(n == 'env.' + '.'.join(binding_key), f'{n}: envelope control identity mismatch')
        native = p['native']
        closed(native, 'unit min max step', f'{n}.native', 'active_min')
        member(native['unit'], UNITS, f'{n}.native.unit')
        lo, hi, step = (number(native[k], f'{n}.native.{k}') for k in ('min', 'max', 'step'))
        require(lo < hi and step >= 0 and (step == 0 or step <= hi-lo), f'{n}: invalid range/resolution')
        # All numeric bounds must survive the actual production float representation.
        f32 = float32
        require(f32(lo) < f32(hi) and f32(hi)-f32(lo) <= FLOAT32_MAX, f'{n}: collapsed/overflowing native range')
        active_min = lo
        if 'active_min' in native:
            require(p['type'] == 'continuous', f'{n}: active_min requires continuous parameter')
            active_min = number(native['active_min'], f'{n}.native.active_min')
            require(f32(lo) < f32(active_min) <= f32(hi), f'{n}: invalid active_min')
        if step:
            count = (hi-lo)/step
            require(math.isfinite(count) and count <= FLOAT32_MAX_NATIVE_GRID_INTERVALS,
                    f'{n}: native grid exceeds the exact midpoint index limit')
            require(abs(count-round(count)) < QUANTIZATION_ALIGNMENT_TOLERANCE_STEPS,
                    f'{n}: endpoints must align to resolution')
            require(f32(step) >= FLOAT32_MIN_GRID_STEP,
                    f'{n}: resolution is below the float32 midpoint limit')
            require(f32(lo+step) > f32(lo) and f32(hi-step) < f32(hi), f'{n}: unrepresentable resolution')
            spacing = max(float32_spacing_toward(lo, hi), float32_spacing_toward(hi, lo))
            require(f32(step) >= spacing, f'{n}: resolution is finer than float32 spacing')
            require(f32(f32(lo) + round(count) * f32(step)) == f32(hi),
                    f'{n}: emitted resolution does not reach native maximum')
        if p['type'] != 'continuous':
            require(step == 1 and lo == int(lo) and hi == int(hi)
                    and lo >= -FLOAT32_EXACT_INTEGER_MAX and hi <= FLOAT32_EXACT_INTEGER_MAX,
                    f'{n}: integer domain required')
        unique_list(p['choices'], f'{n}.choices', MAX_CHOICES)
        tokens = []
        for choice in p['choices']:
            closed(choice, 'name label', f'{n}.choice', 'compact_label nrpn_code')
            token = choice['name']
            if not (type(token) is str and SUB_CHOICE_TOKEN.fullmatch(token)):
                name(token, f'{n}.choice.name')
            text(choice['label'], f'{n}.choice.label')
            if 'compact_label' in choice:
                text(choice['compact_label'], f'{n}.choice.compact_label')
            require(choice['name'] not in tokens, f'{n}: duplicate enum identity')
            if 'nrpn_code' in choice:
                require(type(choice['nrpn_code']) is int and 0 <= choice['nrpn_code'] < (1 << MIDI_COARSE_VALUE_BITS),
                        f'{n}: NRPN choice code outside the 7-bit domain')
                require(choice['nrpn_code'] not in [candidate.get('nrpn_code') for candidate in p['choices'][:len(tokens)]],
                        f'{n}: duplicate NRPN choice code')
            choice_symbol = symbol(n) + '_' + symbol(choice['name'])
            require(choice_symbol not in symbols, f'{n}: generated enum symbol collision')
            symbols.add(choice_symbol)
            tokens.append(choice['name'])
        if p['type'] == 'enum':
            require(lo == 0 and hi == len(tokens)-1 and native['unit'] == 'choice', f'{n}: invalid enum domain')
        else:
            require(not tokens, f'{n}: choices require enum')
        if n == LINEAR_DIVISION:
            require(p['type'] == 'enum', f'{n}: step divisions require named choices')
            whole_note_fractions(p['choices'])
        if n == LINEAR_STEP_INDEX:
            require(p['type'] == 'discrete' and lo == 1 and hi <= LINEAR_STEP_INDEX_LIMIT,
                    f'{n}: expected a one-based bounded index')
        member(p.get('availability', 'always'), ('always', 'executable'), f'{n}.availability')
        require(p.get('availability') != 'executable' or p['type'] == 'enum',
                f'{n}: executable availability requires an enum')
        if operation == 'engine_selection':
            require(p['owner'] == 'timbre' and p['type'] == 'enum'
                    and set(choice['name'] for choice in p['choices']) == set(p['engines']),
                    f'{n}: engine selection must expose its applicable engine choices')
        if p['type'] == 'bool':
            require((lo, hi, native['unit']) == (0, 1, 'boolean'), f'{n}: invalid bool domain')
        fixed_value = None
        if 'fixed_value' in p:
            require(p['type'] in ('continuous', 'bool'), f'{n}: fixed_value requires a continuous or boolean parameter')
            fixed_value = number(p['fixed_value'], f'{n}.fixed_value')
            require(lo <= fixed_value <= hi and (step == 0 or abs((fixed_value-lo)/step-round((fixed_value-lo)/step)) < QUANTIZATION_ALIGNMENT_TOLERANCE_STEPS),
                    f'{n}: fixed_value outside native grid')
        closed(p['defaults'], ' '.join(default_contexts(definition, p['owner'])), f'{n}.defaults')
        for default in p['defaults'].values():
            if tokens:
                require(default in tokens, f'{n}: invalid enum default')
            else:
                if p['type'] != 'continuous':
                    require(type(default) is int, f'{n}: integer JSON default required')
                value = number(default, f'{n}.default')
                require(lo <= value <= hi and (value == lo or value >= active_min)
                        and (step == 0 or abs((value-lo)/step-round((value-lo)/step)) < QUANTIZATION_ALIGNMENT_TOLERANCE_STEPS),
                        f'{n}: illegal default')
                if step and value not in (lo, hi):
                    steps = (f32(value) - f32(lo)) / f32(step)
                    snapped = f32(f32(lo) + math.floor(steps + QUANTIZATION_HALF_STEP) * f32(step))
                    require(snapped == f32(value), f'{n}: default fails generated float32 quantization')
        law = parameter_law(definition, p)
        require(type(law) is dict, f'{n}: invalid law')
        member(law.get('kind'), LAW_SYMBOLS, f'{n}.law.kind')
        closed(law, 'kind unit inverse' + ('' if law['kind'] == 'decibels' else ' physical_min physical_max')
               + (' points' if law['kind'] == 'table' else ''),
               f'{n}.law', 'editor_scale')
        member(law['unit'], UNITS, f'{n}.law.unit')
        boolean(law['inverse'], f'{n}.law.inverse')
        if law['kind'] == 'decibels':
            require(p['type'] == 'continuous' and native['unit'] == 'decibels' and law['unit'] == 'ratio',
                    f'{n}: amplitude law requires native decibels')
            require(max(abs(lo), abs(hi)) / DECIBELS_PER_AMPLITUDE_DECADE < math.log10(FLOAT32_MAX),
                    f'{n}: unrepresentable amplitude domain')
        low, high = (number(value, f'{n}.physical_bound') for value in physical_bounds(p, definition))
        require(low < high and f32(low) < f32(high) and f32(high)-f32(low) <= FLOAT32_MAX, f'{n}: invalid physical range')
        if law['kind'] == 'log':
            require(f32(low) > 0 and p['type'] == 'continuous', f'{n}: logarithmic law requires positive continuous range')
            minimum_log, span_log = logarithmic_coefficients(low, high)
            require(math.isfinite(minimum_log) and math.isfinite(span_log) and span_log > 0,
                    f'{n}: collapsed logarithmic coefficient range')
        if law['kind'] == 'table':
            points = law['points']
            unique_list(points, f'{n}.law.points', MAX_TABLE_POINTS)
            require(len(points) >= MIN_TABLE_POINT_COUNT, f'{n}: insufficient table points')
            previous = None
            for point in points:
                require(type(point) is list and len(point) == TABLE_POINT_COORDINATE_COUNT, f'{n}: invalid table point')
                x, y = (number(v, f'{n}.point') for v in point)
                require(lo <= x <= hi and low <= y <= high, f'{n}: table outside domain')
                require(previous is None or (f32(x) > f32(previous[0]) and f32(y) > f32(previous[1])), f'{n}: table must strictly increase')
                previous = (x, y)
            require(points[0] == [lo, low] and points[-1] == [hi, high], f'{n}: table endpoints mismatch')
        if 'editor_scale' in law:
            member(law['editor_scale'], editor_scales, f'{n}.law.editor_scale')
            envelope_ok = (p['type'] == 'continuous' and native['unit'] == 'seconds'
                           and law['editor_scale'] == 'envelope_time'
                           and (lo, hi) == (0, ENVELOPE_MAXIMUM_DURATION_SECONDS))
            fixed_ok = (p['type'] == 'continuous' and native['unit'] == 'hertz'
                        and law['editor_scale'] == 'fixed_frequency'
                        and FM_FIXED_FREQUENCY_NAME.fullmatch(n) is not None
                        and (lo, hi) == (FIXED_FREQUENCY_MINIMUM_HERTZ, FIXED_FREQUENCY_MAXIMUM_HERTZ))
            shared_ok = (p['type'] == 'continuous' and native['step'] == 0 and law['kind'] == 'linear'
                         and law['editor_scale'] not in ('envelope_time', 'fixed_frequency')
                         and native['unit'] == scale_units[law['editor_scale']])
            require(envelope_ok or fixed_ok or shared_ok, f'{n}: incompatible editor scale')
            _, window = editor_scale_window(p, editor_scales)
            if 'active_min' in native:
                require(len(window) >= 2 and f32(window[0]) == f32(lo) and f32(window[1]) >= f32(active_min),
                        f'{n}: editor scale violates active_min')
        if 'editor' in p:
            require('editor_scale' not in law, f'{n}: multiple editor laws')
            closed(p['editor'], 'step fine_step', f'{n}.editor')
            coarse, fine = (number(p['editor'][key], f'{n}.editor.{key}') for key in ('step', 'fine_step'))
            require(0 < fine <= coarse <= hi - lo, f'{n}: invalid editor steps')
            for editor_step in (coarse, fine):
                positions = (hi-lo) / editor_step
                require(positions < MAX_EDITOR_POSITION_COUNT
                        and abs(positions-round(positions)) < QUANTIZATION_ALIGNMENT_TOLERANCE_STEPS,
                        f'{n}: editor endpoints must align within bounded positions')
                require(f32(editor_step) >= FLOAT32_MIN_GRID_STEP,
                        f'{n}: editor step is below the float32 midpoint limit')
                require(f32(editor_step) >= max(float32_spacing_toward(lo, hi), float32_spacing_toward(hi, lo)),
                        f'{n}: unrepresentable editor step')
                require(step == 0 or abs(editor_step/step-round(editor_step/step)) < QUANTIZATION_ALIGNMENT_TOLERANCE_STEPS,
                        f'{n}: editor step conflicts with native grid')
        if p['owner'] == 'timbre' and operation == 'value':
            require('morph' in p, f'{n}: timbre value parameter requires morph law')
            morph = p['morph']
            member(morph, MORPH_KINDS, f'{n}.morph')
            if morph == 'editor_scale':
                require(p['type'] == 'continuous' and 'editor_scale' in law,
                        f'{n}: morph editor_scale requires continuous editor_scale law')
            elif morph == 'native':
                require(p['type'] == 'continuous' and 'editor_scale' not in law,
                        f'{n}: morph native requires continuous parameter without editor_scale')
            else:
                require(p['type'] in ('discrete', 'enum', 'bool'),
                        f'{n}: morph snap requires discrete/enum/bool parameter')
        else:
            require('morph' not in p, f'{n}: morph law applies only to timbre value parameters')
        closed(p['display'], 'label kind decimals', f'{n}.display', 'compact_label projection sign panel_format off_label')
        if 'off_label' in p['display']:
            require(p['type'] in ('continuous', 'discrete'), f'{n}: off_label requires a continuous or discrete parameter')
            text(p['display']['off_label'], f'{n}.display.off_label')
        text(p['display']['label'], f'{n}.display.label')
        compact = p['display'].get('compact_label', p['display']['label'])
        text(compact, f'{n}.display.compact_label')
        require(len(compact) <= MAX_COMPACT_LABEL_CHARACTERS, f'{n}: compact label too wide')
        projection = p['display'].get('projection', 'physical')
        member(projection, DISPLAY_PROJECTIONS, f'{n}.display.projection')
        member(p['display'].get('sign', 'negative'), ('negative', 'always'), f'{n}.display.sign')
        member(p['display'].get('panel_format', 'standard'), PANEL_FORMATS, f'{n}.display.panel_format')
        require(projection != 'percent' or law['unit'] in ('normalized', 'bipolar', 'ratio'),
                f'{n}: percent display requires a normalized physical law')
        require(p['display']['kind'] in ('number', 'choice', 'time')
                and (p['display']['kind'] == 'choice') == bool(tokens), f'{n}: incompatible display')
        require('panel_format' not in p['display'] or p['display']['kind'] == 'number',
                f'{n}: panel format requires a numeric display')
        require(type(p['display']['decimals']) is int and 0 <= p['display']['decimals'] <= MAX_DISPLAY_DECIMAL_PLACES, f'{n}: invalid display decimals')
        if p['display']['kind'] == 'time':
            require(p['type'] == 'continuous' and native['unit'] == 'seconds'
                    and law['unit'] == 'seconds' and lo >= 0 and p['display']['decimals'] <= 1,
                    f'{n}: time display requires nonnegative seconds and at most one millisecond decimal')
            if envelope_control is not None:
                require(envelope_control['field'] == 'duration'
                        and law.get('editor_scale') == 'envelope_time',
                        f'{n}: envelope time display requires its generated time law')
        if envelope_control is not None:
            field = envelope_control['field']
            if field == 'duration':
                require(p['type'] == 'continuous' and native['unit'] == 'seconds'
                        and (lo, hi) == (0.0, ENVELOPE_MAXIMUM_DURATION_SECONDS) and law.get('editor_scale') == 'envelope_time',
                        f'{n}: invalid envelope duration definition')
            else:
                require(p['type'] == 'continuous' and native['unit'] == 'normalized'
                        and (lo, hi) == (0.0, 1.0), f'{n}: invalid envelope target definition')
            require(fixed_value is None, f'{n}: envelope fields must be editable')
        if fixed_value is not None:
            require(all(number(v, f'{n}.default') == fixed_value for v in p['defaults'].values()),
                    f'{n}: defaults must match fixed_value')
        unique_list(p['ui'], f'{n}.ui', MAX_UI_BINDINGS_PER_PARAMETER)
        for ui in p['ui']:
            closed(ui, 'page slot', f'{n}.ui', 'engines read_only provider gesture member mirror')
            name(ui['page'], f'{n}.ui.page')
            require(ui['page'] in pages, f'{n}: unknown page')
            page = pages[ui['page']]
            require(p['owner'] in page.get('parameter_owners', [page['owner']]) or
                    (page['name'] == 'midi.receive' and p['owner'] == 'global'), f'{n}: page owner mismatch')
            require('editor' in p or 'editor_scale' in law or fixed_value is not None or observed,
                    f'{n}: UI binding requires an editor law')
            require(type(ui['slot']) is int and 1 <= ui['slot'] <= ENCODER_SLOTS, f'{n}: invalid encoder slot')
            applicable_ui_engines = ui.get('engines', p['engines'])
            page_parameter_owners = page.get('parameter_owners', [page['owner']])
            mixed_timbre_page = p['owner'] == 'timbre' and 'timbre' in page_parameter_owners and \
                page['owner'] != 'timbre'
            unique_list(applicable_ui_engines, f'{n}.ui.engines', len(ENGINE_NAMES))
            require(bool(applicable_ui_engines) == (p['owner'] == 'timbre')
                    and all(engine in p['engines'] and
                            (engine in page['engines'] or mixed_timbre_page) for engine in applicable_ui_engines),
                    f'{n}: UI binding has invalid engine applicability')
            read_only = ui.get('read_only', False)
            boolean(read_only, f'{n}.ui.read_only')
            require(read_only == (fixed_value is not None or observed),
                    f'{n}: UI mutability does not match parameter')
            provider = ui.get('provider')
            gesture = ui.get('gesture', 'turn')
            member(gesture, PANEL_GESTURES, f'{n}.ui.gesture')
            require(gesture == 'turn' or (provider is None and not read_only and
                    p['owner'] == 'timbre' and page['section'] in ('sound', 'mod') and
                    (gesture != 'push' or ui['slot'] == 1)),
                    f'{n}: alternate field and PUSH require an editable sound or modulation slot')
            require(gesture != 'push' or (p['type'] == 'enum' and len(p['choices']) == 2),
                    f'{n}: PUSH requires two choices')
            require(provider is None or (type(provider) is str and provider in provider_tokens
                    and p['owner'] == 'timbre' and all(engine in selector['engines'] for engine in applicable_ui_engines)),
                    f'{n}: unknown provider binding')
            for engine in applicable_ui_engines or ('instrument',):
                key = (engine, ui['page'], ui['slot'], gesture, ui.get('member', 0))
                prior = bindings.setdefault(key, [])
                for other_provider, other in prior:
                    different_provider = provider is not None and other_provider not in (None, provider)
                    different_kind = ('bank_parameter' in p and p['bank_parameter'] == other.get('bank_parameter')
                                      and p.get('bank_kind') != other.get('bank_kind'))
                    require(different_provider or different_kind, f'{n}: duplicate UI binding')
                prior.append((provider, p))
        closed(p['midi'], 'nrpn cc', f'{n}.midi',
               'cc_projection cc_pair nrpn_requires_fine nrpn_index_domain owner_constraint nrpn_excluded public '
               'automation')
        boolean(p['midi']['nrpn'], f'{n}.midi.nrpn')
        public = p['midi'].get('public', False)
        boolean(public, f'{n}.midi.public')
        require(not public or (not p['midi']['nrpn'] and not p['midi']['cc'] and p['owner'] in PUBLIC_SCALAR_OWNERS),
                f'{n}: a public editor scalar has no NRPN or CC route and a device or timbre owner')
        nrpn_excluded = p['midi'].get('nrpn_excluded', False)
        automation = p['midi'].get('automation', False)
        boolean(automation, f'{n}.midi.automation')
        require(not automation or (p['midi'].get('public', False) and p['owner'] == 'global'),
                f'{n}: an automation lane flag needs a public device scalar')
        boolean(nrpn_excluded, f'{n}.midi.nrpn_excluded')
        require(not nrpn_excluded or not p['midi']['nrpn'],
                f'{n}: excluded NRPN binding cannot emit a route')
        unique_list(p['midi']['cc'], f'{n}.midi.cc', MIDI_CC_COUNT)
        cc_pair = p['midi'].get('cc_pair', [])
        if 'cc_pair' in p['midi']:
            unique_list(cc_pair, f'{n}.midi.cc_pair', 2)
            require(len(cc_pair) == 2, f'{n}: expected high and low CCs')
        if 'cc_projection' in p['midi']:
            projection = p['midi']['cc_projection']
            label = f'{n}.midi.cc_projection'
            require(p['midi']['cc'] and p['owner'] == 'timbre', f'{label}: requires a timbre CC route')
            kind = projection.get('kind') if isinstance(projection, dict) else None
            member(kind, ('switch', 'editor_scale', 'native_range'), f'{label}.kind')
            if kind == 'switch':
                closed(projection, 'kind off on', label, 'controller')
                if 'controller' in projection:
                    require(type(projection['controller']) is int and projection['controller'] in p['midi']['cc'],
                            f'{label}: switch controller must be an assigned CC')
                else:
                    require(len(p['midi']['cc']) == 1, f'{label}: specify the switch controller for multiple CCs')
                choices = [choice['name'] for choice in p['choices']]
                member(projection['off'], choices, f'{label}.off')
                member(projection['on'], choices, f'{label}.on')
                require(projection['off'] != projection['on'], f'{label}: switch choices must differ')
            else:
                closed(projection, 'kind', label)
                if kind == 'editor_scale':
                    require('editor_scale' in law, f'{label}: requires a generated editor scale')
        requires_fine = p['midi'].get('nrpn_requires_fine', False)
        boolean(requires_fine, f'{n}.midi.nrpn_requires_fine')
        owner_constraint = p['midi'].get('owner_constraint')
        if owner_constraint is not None:
            member(owner_constraint, MIDI_OWNER_CONSTRAINTS, f'{n}.midi.owner_constraint')
            require(p['owner'] == 'timbre' and p['midi']['nrpn'] and requires_fine,
                    f'{n}: owner constraint requires a fine-only timbre NRPN binding')
        index_domain = p['midi'].get('nrpn_index_domain')
        if index_domain is not None:
            member(index_domain, definition['nrpn_index_domains'], f'{n}.midi.nrpn_index_domain')
            require(p['owner'] == 'performance' and p['midi']['nrpn'],
                    f'{n}: indexed NRPN domain requires an active performance route')
        require(not p['midi']['nrpn'] or not nrpn_excluded,
                f'{n}: excluded NRPN binding cannot emit a route')
        if p['midi']['nrpn']:
            require(p['type'] != 'enum' or len(tokens) > 0,
                    f'{n}: NRPN enum requires named choices')
            if p['type'] == 'enum':
                codes = [choice.get('nrpn_code') for choice in p['choices']]
                require(all(type(code) is int for code in codes),
                        f'{n}: every NRPN enum choice requires a stable code')
            require(not requires_fine or p['owner'] == 'timbre',
                    f'{n}: required fine data entry is only valid for timbre values')
        else:
            require(not requires_fine, f'{n}: required fine data entry needs an NRPN route')
        for cc in p['midi']['cc'] + cc_pair[:1]:
            require(cc not in MIDI_STANDARD_PREFIX_CC, f'{n}: CC{cc} has a MIDI 1.0 LSB or prefix meaning')
        for cc in p['midi']['cc'] + cc_pair:
            require(type(cc) is int and 0 <= cc < MIDI_CC_COUNT and cc not in RESERVED_CC, f'{n}: invalid/reserved CC')
            for applicability in p['engines'] or default_contexts(definition, p['owner']):
                key = (p['owner'], applicability, cc)
                require(key not in cc_routes, f'{n}: duplicate CC route')
                cc_routes.add(key)
        if 'inactive_when' in p:
            rules = p['inactive_when']
            require(type(rules) is list and len(rules) > 0, f'{n}.inactive_when: non-empty list required')
            require(p['owner'] == 'timbre', f'{n}.inactive_when: requires timbre parameter')
            for rule in rules:
                closed(rule, 'parameter', f'{n}.inactive_when', 'in not_in equals ignore_cc')
                target_name = rule['parameter']
                require(target_name in by_name and target_name != n, f'{n}.inactive_when: invalid target parameter')
                target = by_name[target_name]
                require(target['owner'] == 'timbre', f'{n}.inactive_when: target must be timbre parameter')
                if 'ignore_cc' in rule:
                    boolean(rule['ignore_cc'], f'{n}.inactive_when.ignore_cc')
                predicates = [k for k in ('in', 'not_in', 'equals') if k in rule]
                require(len(predicates) == 1, f'{n}.inactive_when: specify exactly one predicate')
                predicate = predicates[0]
                if predicate in ('in', 'not_in'):
                    require(target['type'] == 'enum', f'{n}.inactive_when: {predicate} requires enum target')
                    choices = rule[predicate]
                    target_tokens = [c['name'] for c in target['choices']]
                    require(type(choices) is list and len(choices) > 0 and all(c in target_tokens for c in choices),
                            f'{n}.inactive_when: invalid choice list')
                else:
                    require(target['type'] == 'continuous', f'{n}.inactive_when: equals requires continuous target')
                    val = number(rule['equals'], f'{n}.inactive_when.equals')
                    require(target['native']['min'] <= val <= target['native']['max'],
                            f'{n}.inactive_when: equals value outside target range')
        mod = p['modulation']
        require(type(mod) is dict and type(mod.get('destination')) is bool, f'{n}: invalid modulation')
        closed(mod, 'source destination' + (' domain law kind depth_min depth_max token' if mod['destination'] else ''),
               f'{n}.modulation', 'label capture' if mod['destination'] else '')
        if 'capture' in mod:
            member(mod['capture'], ('entry', 'hit', 'decay'), f'{n}.modulation.capture')
        boolean(mod['source'], f'{n}.modulation.source')
        if mod['destination']:
            require(p['type'] in ('continuous', 'enum') and type(mod['domain']) is str
                    and mod['domain'] in COMPOSITION_DOMAINS and law['inverse'], f'{n}: incompatible modulation')
            member(mod['law'], ('linear',), f'{n}.modulation.law')
            member(mod['kind'], ('additive', 'wavetable_scan'), f'{n}.modulation.kind')
            token = mod['token']
            require(type(token) is str and
                    (NAME.fullmatch(token) is not None or SUB_CHOICE_TOKEN.fullmatch(token) is not None),
                    f'{n}.modulation.token: invalid destination token')
            route_label = mod.get('label', p['display'].get('compact_label', p['display']['label']))
            text(route_label, f'{n}.modulation.label')
            require(len(route_label) <= PANEL_VALUE_COLUMNS, f'{n}: route destination label too wide')
            require(route_label not in route_labels, f'{n}: duplicate route destination label {route_label}')
            route_labels.add(route_label)
            a, b = number(mod['depth_min'], f'{n}.depth_min'), number(mod['depth_max'], f'{n}.depth_max')
            require(-MODULATION_DEPTH_LIMIT <= a <= 0 <= b <= MODULATION_DEPTH_LIMIT and a < b, f'{n}: invalid depth bounds')
        if envelope_control is not None and envelope_control['role'] in ('mod1', 'mod2'):
            require(not mod['destination'], f'{n}: modulation envelope controls cannot be destinations')
        if fixed_value is not None:
            require(not mod['destination'] and not p['midi']['nrpn']
                    and not p['midi']['cc'],
                    f'{n}: fixed parameter has mutable external access')
        if observed:
            require(p['owner'] != 'timbre' and fixed_value is None and not mod['destination'] and
                    not p['midi']['nrpn'] and not p['midi']['cc'],
                    f'{n}: observed field has mutable external access')
        persistence = p['persistence']
        closed(persistence, 'enabled codec scope', f'{n}.persistence')
        boolean(persistence['enabled'], f'{n}.persistence.enabled')
        require(not observed or not persistence['enabled'], f'{n}: observed field must be volatile')
        if n == 'output.master_gain':
            require(not persistence['enabled'], f'{n}: Digital Master is volatile')
        expected_codec = 'enum_token' if tokens else ('float32' if p['type'] == 'continuous' else 'int32')
        if 'bank_kinds' in p or persistence['codec'] == 'asset_ref':
            wt = p['engines'] == ['wavetable']
            require((wt or p['engines'] == ['fm']) and p['type'] == 'discrete'
                    and p['native'] == {'unit': 'count', 'min': 0, 'max': WAVE_FORMAT['max_banks'] - 1, 'step': 1}
                    and p.get('bank_kinds') == (['morph', 'single'] if wt else ['single']),
                    f'{n}: invalid bank selector or eligible kinds')
            require(persistence['enabled'] and p['midi']['nrpn'] and requires_fine and not p['midi']['cc']
                    and bool(cc_pair) == wt, f'{n}: bank selector requires absolute MIDI and persisted access')
            expected_codec = 'asset_ref'
        else:
            require(not cc_pair, f'{n}: paired CC requires a WT bank selector')
        if 'bank_parameter' in p or 'bank_kind' in p:
            bank_name = p.get('bank_parameter')
            kind = p.get('bank_kind')
            require(isinstance(bank_name, str) and bank_name == n.rpartition('.')[0] + '.bank'
                    and kind in ('morph', 'single'), f'{n}: bank dependency must belong to this oscillator or operator')
            if kind == 'single':
                require(p['native'] == {'unit': 'count', 'min': 1, 'max': MAX_FRAMES, 'step': 1},
                        f'{n}: invalid authored frame domain')
            bank = by_name.get(bank_name)
            require(bank is not None and kind in bank.get('bank_kinds', ())
                    and bank['engines'] == p['engines'] and bank['owner'] == p['owner']
                    and p['type'] == ('discrete' if kind == 'single' else 'continuous'),
                    f'{n}: bank dependency must name a compatible selector')
        require(persistence['codec'] == (expected_codec if persistence['enabled'] else 'none'), f'{n}: incompatible codec')
        if persistence['enabled']:
            member(persistence['scope'], PERSISTENCE_SCOPE_OWNERS, f'{n}.persistence.scope')
            require(p['owner'] in PERSISTENCE_SCOPE_OWNERS[persistence['scope']], f'{n}: persistence scope/owner mismatch')
        else:
            require(persistence['scope'] == 'none', f'{n}: disabled persistence scope must be none')
        boolean(p['panel'], f'{n}.panel')
        for space, enabled in (('nrpn', p['midi']['nrpn']), ('persistence', persistence['enabled']),
                               ('public', p['midi'].get('public', False))):
            if enabled:
                key = (space, n)
                require(key in allocated and allocated[key][1], f'{n}: missing active {space} allocation')
                active.add(key)
    records_by_name = {parameter['name']: parameter for parameter in records}
    validate_parameter_families(definition, records_by_name)
    page_bindings = {}
    for parameter in records:
        for ui in parameter['ui']:
            page_bindings.setdefault(ui['page'], set()).add(parameter['name'])
    for engine, page, slot, gesture, member_index in bindings:
        if gesture not in ('alternate', 'third'):
            continue
        selector = records_by_name.get(pages[page].get('alternate_selector'))
        require(selector and selector['type'] == 'enum' and len(selector['choices']) in (2, 3)
                and any(ui['page'] == page and ui.get('gesture', 'turn') == 'turn'
                        and engine in ui.get('engines', selector['engines']) and ui['slot'] != slot
                        for ui in selector['ui']),
                f'{page}: alternate field needs a two- or three-choice selector on another slot')
        for choice, binding in enumerate(('turn', 'alternate', 'third')):
            present = (engine, page, slot, binding, member_index) in bindings
            require(present == (choice < len(selector['choices'])),
                    f'{page}: alternate bindings must match selector choices')
    bound_pages = {(engine, page) for engine, page, *_ in bindings}
    for family in definition.get('parameter_families', []):
        for field in family['fields']:
            first = records_by_name[field['parameter']['name'].replace('{index}', f'{1:0{family["digits"]}d}')]
            bound_pages.update((engine, family['page']) for engine in first['engines'])
    for page, prefix in DYNAMIC_PAGE_PARAMETER_PREFIXES.items():
        bound_pages.update((engine, page) for parameter in records if parameter['name'].startswith(prefix)
                           for engine in parameter['engines'])
    for page in pages.values():
        for engine in page['engines']:
            require((engine, page['name']) in bound_pages, f"{page['name']}: page lists {engine} with no bound parameter")
    cursors = {cursor for domain in definition['nrpn_index_domains'].values() for cursor in domain}
    for parameter in records:
        homes = []
        mirrors = []
        for ui in parameter['ui']:
            if 'mirror' in ui:
                require(ui['mirror'] is True and pages[ui['page']]['section'] in ('perf', 'sound')
                        and parameter['owner'] == 'timbre' and not ui.get('read_only')
                        and ui.get('gesture', 'turn') == 'turn',
                        f"{parameter['name']}: only editable PERF or SOUND fields can mirror a home")
                mirrors.append(ui)
            else:
                homes.append(ui)
        if mirrors:
            require(len(homes) == len(mirrors) == 1 and pages[homes[0]['page']]['section'] in ('sound', 'env')
                    and homes[0]['page'] != mirrors[0]['page']
                    and homes[0].get('engines', parameter['engines']) == mirrors[0].get('engines', parameter['engines']),
                    f"{parameter['name']}: mirror requires one matching SOUND or ENV home on another page")
        require(len(homes) <= 1 or (parameter['name'] in cursors and len({ui['page'] for ui in homes}) == len(homes)),
                f"{parameter['name']}: a panel setting has exactly one page binding")
    panel_field_ends(definition)
    graph_views = [page['graph_view'] for page in pages.values() if 'graph_view' in page]
    require(len(graph_views) == len(set(graph_views)), 'pages: a graph has at most one page')
    for page in pages.values():
        role = page.get('graph_view')
        fields = {parameter['name'] for parameter in records
                  if parameter.get('envelope_control', {}).get('role') == role}
        require(role not in ENVELOPE_ROLES or page_bindings.get(page['name']) == fields,
                f"{page['name']}: envelope graph needs exactly the {role} envelope fields")
    expected_envelope_bindings = {(role, segment, field) for role in ENVELOPE_ROLES
                                  for segment, field in ENVELOPE_BINDINGS}
    require(envelope_bindings == expected_envelope_bindings,
            'parameters: each envelope must define attack, decay, sustain and release')
    role_engines = {}
    for parameter in records:
        control = parameter.get('envelope_control')
        if control is not None:
            role_engines.setdefault(control['role'], set()).add(tuple(parameter['engines']))
    require(all(len(engines) == 1 for engines in role_engines.values()),
            'parameters: an envelope applies to the same engines in every stage')
    owner_constraint_members = {}
    for parameter in records:
        constraint = parameter['midi'].get('owner_constraint')
        if constraint is not None:
            owner_constraint_members.setdefault(constraint, []).append(parameter)
    for constraint, members in owner_constraint_members.items():
        require(len(members) >= 2 and len({parameter['owner'] for parameter in members}) == 1,
                f'{constraint}: coupled owner constraint requires multiple fields from one owner')
    eligible_ccs = eligible_modulation_ccs(definition)
    expected_cc_tokens = {f'CC{controller}' for controller in eligible_ccs}
    require(len(eligible_ccs) > 0 and all(controller not in MODULATION_PROTOCOL_RESERVED_CC for controller in eligible_ccs),
            'parameters: eligible modulation CC table contains a protocol-reserved controller')
    canonical_cc_choices = None
    for parameter_name in MODULATION_SOURCE_CC_PARAMETERS:
        source_cc = records_by_name.get(parameter_name)
        require(source_cc is not None and source_cc['type'] == 'enum'
                and len(source_cc['choices']) == len(expected_cc_tokens)
                and {choice['name'] for choice in source_cc['choices']} == expected_cc_tokens
                and all(choice == {'name': choice['name'], 'label': choice['name']} for choice in source_cc['choices']),
                f'{parameter_name}: choices must match the generated eligible modulation CC list')
        if canonical_cc_choices is None:
            canonical_cc_choices = source_cc['choices']
        else:
            require(source_cc['choices'] == canonical_cc_choices,
                    f'{parameter_name}: choices must match midi.source_cc.a ordering')
    require(active == {key for key, (_, live, _) in allocated.items() if live},
            'identity ledger: active allocation has no eligible parameter')
    midi_nrpn_coverage(definition, allocated)
    from slate_tools.generation import randomize_metadata
    randomize_metadata.validate(definition)
    return allocated
