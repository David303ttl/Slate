# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Send ordinary MIDI edits using the generated controller map."""
from slate_tools.common.files import read_json, sha256_file
from slate_tools.common.paths import ROOT
from slate_tools.device.diagnostic_protocol import DATA_BITS, DATA_MASK
from slate_tools.generation.shared_contracts import midi_wire_definition
from slate_tools.generation.wavetable_format import FORMAT as WAVETABLE_FORMAT

MIDI_MAP_PATH = ROOT / 'firmware/generated/parameters/midi_map.json'
CONTROL_CHANGE = 0xb0
PARAMETER_CC = midi_wire_definition()['parameter_controllers']
SOUND_VARIANTS = (
    ('env.amp.attack.duration', (0.01, 0.025)),
    ('filter.utility.width', (0.84, 0.91)),
    ('filter.utility.base', (0.67, 0.82)),
    ('output.timbre_level', (0.49, 0.57)),
    ('engine.sub.velocity.vca_depth', (0.85, 0.98)),
    ('engine.sub.velocity.vcf_depth', (0.68, 0.80)),
)
ACID_VARIANTS = (
    ('engine.acid.osc.waveform', (0.0, 1.0)),
    ('engine.acid.slide.time', (0.0, 0.28)),
    ('accent.filter', (0.4, 0.75)),
    ('filter.synthesis.lowpass.cutoff', (0.25, 0.92)),
    ('filter.synthesis.lowpass.resonance', (0.72, 1.0)),
)
WAVETABLE_VARIANTS = (
    ('engine.wt.osc1.position', (0.32, 0.62)),
    ('engine.wt.osc2.position', (0.36, 0.68)),
    ('engine.wt.osc1.level', (0.62, 0.86)),
    ('engine.wt.osc2.level', (0.54, 0.78)),
)
INDEXED_VARIANTS = (
    ('linear.step_offset', (0.49, 0.51)),
    ('linear.step_velocity', (0.60, 0.88)),
    ('linear.step_kind', (0.0, 0.0)),  # NOTE preserves the offset and velocity edits.
    ('acid.length', (0.20, 0.80)),
    ('acid.meter', (0.0, 1.0)),
    ('acid.grid', (0.0, 1.0)),
    ('acid.pitch_note', (0.15, 0.85)),
    ('acid.pitch_octave', (0.0, 1.0)),
    ('acid.pitch_accent', (0.0, 1.0)),
    ('acid.pitch_slide', (0.0, 1.0)),
    ('acid.time_kind', (0.0, 1.0)),
)


def automation_map():
    return read_json(MIDI_MAP_PATH)


def automation_map_identity():
    return dict(path=MIDI_MAP_PATH.relative_to(ROOT).as_posix(), sha256=sha256_file(MIDI_MAP_PATH))


def bank_cc_messages(mapping, parameter, channel, bank):
    """Encode the high bit and low seven bits on one zero-based MIDI channel."""
    if not 0 <= bank < WAVETABLE_FORMAT['max_banks'] or not 0 <= channel < 16:
        raise ValueError('invalid wavetable bank or MIDI channel')
    pair = next(row for row in mapping['cc_pairs'] if row['parameter'] == parameter)
    status = CONTROL_CHANGE | channel
    return [(status, pair['high_cc'], bank >> DATA_BITS), (status, pair['low_cc'], bank & DATA_MASK)]


def wire_for_position(position, count, bits):
    if not 0 <= position < count:
        raise ValueError('position is outside the panel domain')
    if count == 1:
        return 0
    intervals = count - 1
    return (position * ((1 << bits) - 1) + intervals // 2) // intervals


def nrpn_wire_value(route, value):
    """Return the NRPN data value for a physical value; choice names resolve to their codes."""
    projection = route['projection']
    bits = route['resolution_bits']
    if projection['kind'] == 'absolute_bank_number':
        if not projection['minimum'] <= value <= projection['maximum']:
            raise ValueError('bank is outside the generated NRPN domain')
        return value
    if projection['kind'] == 'choice_codes':
        code = next(choice['code'] for choice in projection['choices'] if choice['name'] == value)
        return code << (bits - DATA_BITS)
    if projection['kind'] == 'boolean_codes':
        code = next(item['code'] for item in projection['values'] if item['code'] == int(value))
        return code << (bits - DATA_BITS)
    position = round((value - projection['minimum']) / projection.get('position_step', 1))
    return wire_for_position(position, projection['position_count'], bits)


def nrpn_messages(route, channel, value, *, reusing=False, bits=None):
    address = route['address']
    status = CONTROL_CHANGE | channel
    bits = route['resolution_bits'] if bits is None else bits
    if (bits not in (DATA_BITS, route['resolution_bits']) or not 0 <= value < 1 << bits or
            (route['requires_fine'] and bits == DATA_BITS)):
        raise ValueError('value resolution is unavailable for this NRPN')
    messages = [] if reusing else [
        (status, PARAMETER_CC['nrpn_msb'], address >> DATA_BITS),
        (status, PARAMETER_CC['nrpn_lsb'], address & DATA_MASK),
    ]
    if bits == DATA_BITS:
        messages.append((status, PARAMETER_CC['data_entry_msb'], value))
    else:
        messages.extend(((status, PARAMETER_CC['data_entry_msb'], value >> DATA_BITS),
                         (status, PARAMETER_CC['data_entry_lsb'], value & DATA_MASK)))
    return messages


class AutomationTraffic:
    """Use one 50 ms stream, divided between inputs in the concurrent cases."""
    interval_seconds = 0.050
    modes = ('baseline', 'din', 'usb', 'both', 'mixed')

    def __init__(self, ports, mode, shared_channel, mapping, *,
                 sequenced_channels=(), engines=('sub', 'sub'), fm_routes=()):
        # Completed edits that stage outside control publication, such as the morph amount.
        self.unpublished_completions = {'usb': 0, 'din': 0}
        self.ports = ports
        self.mode = mode
        self.shared_channel = shared_channel
        self.nrpn = {row['parameter']: row for row in mapping['nrpn']}
        # Keep the measured mixed workload stable as the controller map grows.
        probe_fields = {'engine.sub.articulation.portamento_time', 'engine.sub.articulation.portamento_mode',
                        'engine.sub.articulation.transition', 'env.amp.attack.duration'}
        self.cc = [row for row in mapping['cc'] if row['parameter'] in probe_fields
                   and row['projection']['kind'] != 'choice_codes']
        self.sequenced_channels = sequenced_channels
        self.engines = engines
        variants = SOUND_VARIANTS + ACID_VARIANTS + WAVETABLE_VARIANTS
        self.variants = tuple(variant for variant in variants
                              if set(self.nrpn[variant[0]]['active_engines']).intersection(engines))
        self.fm_channel = engines.index('fm') if fm_routes and not shared_channel else None
        if fm_routes:
            self.variants = tuple((name, (0.0, 1.0)) for name in fm_routes)
        elif sequenced_channels:
            self.variants = self.variants[:2] + INDEXED_VARIANTS + self.variants[2:]
        self.last_address = {}
        self.edits = []
        self.requests = dict(din=0, usb=0)
        self.expected_completions = dict(din=0, usb=0)
        self.expected_performance = dict(din=0, usb=0)
        self.due = 0

    def tick(self, elapsed):
        counts = dict(din=0, usb=0)
        if self.mode == 'baseline' or elapsed < self.due * self.interval_seconds:
            return counts
        port = ('din', 'usb')[self.due % 2] if self.mode in ('both', 'mixed') else self.mode
        port_index = self.requests[port]
        writes_per_channel = 4 if self.mode == 'mixed' else 2
        channel = 0 if self.shared_channel else (port_index // writes_per_channel) % 2
        cc_slot = port_index % (2 * len(self.cc))
        index = None
        if self.mode == 'mixed' and cc_slot % 2:
            binding = self.cc[cc_slot // 2]
            # Small attack and glide values keep the workload's phrase audible.
            value = DATA_MASK if binding['projection'].get('kind') == 'switch' else DATA_MASK // 16
            messages = [(CONTROL_CHANGE | channel, binding['controller'], value)]
            completions = 1
            mode = 'cc'
        else:
            nrpn_index = port_index // 2 if self.mode == 'mixed' else port_index
            sweep, variant = divmod(nrpn_index // 2, len(self.variants))
            key, positions = self.variants[variant]
            if self.fm_channel is not None:
                channel = self.fm_channel
            binding = self.nrpn[key]
            if binding['span'] > 1:
                channel = self.sequenced_channels[channel % len(self.sequenced_channels)]
                dimensions = binding['index_dimensions']
                index = sum((dimension['count'] - 1 if sweep & (1 << axis) else 0) * dimension['stride']
                            for axis, dimension in enumerate(dimensions))
                binding = dict(binding, address=binding['address'] + index)
            bits = binding['resolution_bits']
            opposite = self.mode in ('both', 'mixed') and port == 'usb'
            position = positions[(nrpn_index + opposite) % 2]
            choices = binding['projection'].get('choices', binding['projection'].get('values'))
            if choices is not None:
                value = choices[round(position * (len(choices) - 1))]['code'] << (bits - DATA_BITS)
            else:
                domain = binding['projection']
                count = domain['position_count']
                ordinal = round(position * (count - 1))
                value = wire_for_position(ordinal, count, bits)
            slot = port, channel
            address = binding['address']
            messages = nrpn_messages(binding, channel, value,
                                     reusing=self.last_address.get(slot) == address)
            self.last_address[slot] = address
            completions = 2 if bits > DATA_BITS and not binding['requires_fine'] else 1
            mode = 'nrpn'
        for message in messages:
            self.ports[port].short(*message)
        self.edits.append(dict(elapsed_seconds=elapsed, port=port, channel=channel + 1,
                               mode=mode, parameter=binding['parameter'], index=index, wire_value=value,
                               messages=messages))
        counts[port] = len(messages)
        self.requests[port] += 1
        expected = self.expected_performance if binding['target_scope'] == 'performance' else self.expected_completions
        targets = self.engines if self.shared_channel else (self.engines[channel],)
        applies = binding['active_engines']
        expected[port] += completions * sum(not applies or engine in applies for engine in targets)
        self.due += 1
        return counts

    def check(self, report, before, after, seconds):
        failures = report['check']['failures']
        for field in ('midi_edit_overflow', 'midi_performance_edit_overflow'):
            if after[field] != before[field]:
                failures.append(f'{field} advanced during paced automation')
        observation = {}
        for port, requests in self.requests.items():
            prefix = 'midi_edit_' + port
            submitted = [edit for edit in self.edits if edit['port'] == port]
            completed = after[prefix + '_completed'] - before[prefix + '_completed']
            published = after[prefix + '_published'] - before[prefix + '_published']
            performance_prefix = 'midi_performance_edit_' + port
            performance = after[performance_prefix + '_completed'] - before[performance_prefix + '_completed']
            if completed != self.expected_completions[port]:
                failures.append(f'{port} completed {completed} of {self.expected_completions[port]} expected owner edits')
            if self.expected_completions[port] - self.unpublished_completions[port] and published == 0:
                failures.append(f'{port} did not publish any automation')
            if performance != self.expected_performance[port]:
                failures.append(f'{port} completed {performance} of {self.expected_performance[port]} expected performance edits')
            observation[port] = dict(requests=requests, nrpn_requests=sum(edit['mode'] == 'nrpn' for edit in submitted),
                wire_messages=sum(len(edit['messages']) for edit in submitted), completed=completed,
                expected_completed=self.expected_completions[port], published=published,
                cumulative_max_publish_us=after[prefix + '_max_publish_us'], performance_completed=performance,
                expected_performance_completed=self.expected_performance[port],
                cumulative_max_performance_accept_us=after[performance_prefix + '_max_accept_us'])
        if self.mode != 'baseline' and len(self.edits) / seconds < 1 / self.interval_seconds:
            failures.append('host did not sustain the requested automation rate')
        report['automation'] = dict(mode=self.mode, requests_per_second=len(self.edits) / seconds,
                                    ports=observation, queue_high_water=after['midi_edit_queue_high_water'],
                                    interval_seconds=self.interval_seconds, edits=self.edits,
                                    before=before, after=after)
