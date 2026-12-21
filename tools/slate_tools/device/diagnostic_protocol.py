# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Timing-build DIAGNOSTICS subset of Slate's SysEx v1 envelope."""
import binascii
import struct

from slate_tools.device import diagnostic_snapshot
from slate_tools.device import profile_snapshot

from slate_tools.common.files import read_json
from slate_tools.common.preset_files import PROJECT_COUNT, local_limits
from slate_tools.common.paths import ROOT

FORMAT = read_json(ROOT / "firmware/generated/diagnostics/diagnostic_format.json")
DISPLAY = read_json(ROOT / "definitions/platform/display.json")
# Public spellings derive directly from the generated wire definition.
globals().update({name.upper(): value for name, value in FORMAT["constants"].items()})
IDENTITY = bytes((PROTOTYPE_MANUFACTURER, MODEL, DEVICE, MAJOR, MINOR))
HEADER_BYTES = PAYLOAD_OFFSET
READ_SNAPSHOT = FORMAT["operations"]["snapshot"]
PAUSE_AUDIO = FORMAT["operations"]["pause_audio"]
PAUSE_MIDI = FORMAT["operations"]["pause_midi"]
STOP_AUDIO = FORMAT["operations"]["stop_audio"]
RESUME_AUDIO = FORMAT["operations"]["resume_audio"]
PHASE_SNAPSHOT = FORMAT["operations"]["phase_snapshot"]
PAUSE_OPERATIONS = frozenset((PAUSE_AUDIO, PAUSE_MIDI, STOP_AUDIO, RESUME_AUDIO))
PAUSE_OPERATIONS |= frozenset(value for name, value in FORMAT['operations'].items()
                             if name.startswith('workload_') and name != 'workload_status')
PARAMETER_READ = FORMAT['operations']['parameter_read']
PARAMETER_WRITE = FORMAT['operations']['parameter_write']
MIDI_EDIT_STATUS = FORMAT['operations']['midi_edit_status']
USB_TIMING = FORMAT['operations']['usb_timing']
MSC_READ = FORMAT['operations']['msc_read']
MSC_STATUS = FORMAT['operations']['msc_status']
FAT_BROWSE, FAT_READ = (FORMAT['operations'][name] for name in ('fat_browse', 'fat_read'))
PRESET_RECALL, PRESET_SAVE, PRESET_SAVE_ALTERNATE = (FORMAT['operations'][name] for name in (
    'preset_recall', 'preset_save', 'preset_save_alternate'))
PRESET_LOAD_A, PRESET_LOAD_B, PRESET_CAPTURE_A, PRESET_CAPTURE_B = (FORMAT['operations'][name] for name in (
    'preset_load_a', 'preset_load_b', 'preset_capture_a', 'preset_capture_b'))
FAT_OPERATIONS = frozenset((FAT_BROWSE, FAT_READ, PRESET_RECALL, PRESET_SAVE, PRESET_SAVE_ALTERNATE,
                            PRESET_LOAD_A, PRESET_LOAD_B, PRESET_CAPTURE_A, PRESET_CAPTURE_B))
PAUSE_OPERATIONS |= FAT_OPERATIONS
PARAMETER_OPERATIONS = frozenset((PARAMETER_READ, PARAMETER_WRITE))
PAUSE_OPERATIONS |= frozenset((PARAMETER_WRITE, MSC_READ))
PROGRAM_STATE = tuple(FORMAT['operations'][name] for name in ('program_state_a', 'program_state_b'))
OUTPUT_TONE = FORMAT['operations']['output_tone']
PAUSE_OPERATIONS |= frozenset((OUTPUT_TONE,))
PROFILE_OPERATIONS = frozenset(value for name, value in FORMAT['operations'].items() if name.startswith('profile_'))
PROFILE_ARM = FORMAT['operations']['profile_arm']
PROFILE_STOP = FORMAT['operations']['profile_stop']
PROFILE_STATUS = FORMAT['operations']['profile_status']
PROFILE_PAGE = FORMAT['operations']['profile_page']
BYTE_MASK = 0xFF
BYTE_BITS = BYTE_MASK.bit_length()


def seven_bit(value, parts):
    if not 0 <= value < 1 << (DATA_BITS * parts):
        raise ValueError("SysEx integer out of range")
    return bytes((value >> (part * DATA_BITS)) & DATA_MASK for part in range(parts))


def request(transaction, operation=READ_SNAPSHOT, *, epoch=0, groups=0, page=0,
            timbre=None, parameter=None, value_bits=0, lba=None, reads=None, kind=None, slot=None, project=None,
            bank=None, tone=None):
    if operation not in FORMAT['operations'].values():
        raise ValueError("unsupported diagnostic operation")
    if operation == OUTPUT_TONE:
        buses, frequency_hz, peak = tone
        payload = bytes((operation, buses)) + struct.pack('<If', frequency_hz, peak)
    elif operation in PARAMETER_OPERATIONS:
        if epoch or groups or page or type(timbre) is not int or not 0 <= timbre <= BYTE_MASK or \
                type(parameter) is not int or not 0 <= parameter <= profile_snapshot.UINT32_MAX or \
                type(value_bits) is not int or not 0 <= value_bits <= profile_snapshot.UINT32_MAX or \
                (operation == PARAMETER_READ and value_bits):
            raise ValueError('parameter request scalar out of range')
        payload = bytes((operation, timbre)) + struct.pack('<II', parameter, value_bits)
    elif operation in FAT_OPERATIONS:
        if epoch or groups or page or kind not in (1, 2, 3) or type(slot) is not int or not 0 <= slot <= 0xffff:
            raise ValueError('invalid FAT fixture selection')
        if project is not None and not 0 <= project < PROJECT_COUNT:
            raise ValueError('project selection outside the generated project count')
        if bank is not None and not 0 <= bank < local_limits()['bank_count']:
            raise ValueError('bank selection outside the generated bank count')
        # Zero selects the active project; otherwise the one-based project number. The bank follows in the next byte.
        selection = kind | ((0 if project is None else project + 1) << BYTE_BITS) | ((bank or 0) << 2 * BYTE_BITS)
        payload = bytes((operation,)) + struct.pack('<II', selection, slot)
    elif operation == MSC_READ:
        if epoch or groups or page or type(lba) is not int or not 0 <= lba <= profile_snapshot.UINT32_MAX or \
                type(reads) is not int or not 1 <= reads <= MSC_MAX_READS:
            raise ValueError('MSC request scalar out of range')
        payload = bytes((operation,)) + struct.pack('<II', lba, reads)
    elif operation in PROFILE_OPERATIONS:
        if not 0 <= epoch <= profile_snapshot.UINT32_MAX or not 0 <= groups <= BYTE_MASK or not 0 <= page <= BYTE_MASK:
            raise ValueError('profile request scalar out of range')
        payload = bytes((operation, groups)) + epoch.to_bytes(WORD_BYTES, 'little') + bytes((page,))
    elif operation in PROGRAM_STATE:
        if epoch or groups or type(page) is not int or not 0 <= page <= BYTE_MASK:
            raise ValueError('Program state page out of range')
        payload = bytes((operation, page))
    else:
        if epoch or groups or page:
            raise ValueError('profile arguments require a profile operation')
        payload = bytes((operation,))
    if operation not in PARAMETER_OPERATIONS and (timbre is not None or parameter is not None or value_bits):
        raise ValueError('parameter arguments require a parameter operation')
    if operation != MSC_READ and (lba is not None or reads is not None):
        raise ValueError('MSC arguments require a sector read')
    if operation not in FAT_OPERATIONS and (kind is not None or slot is not None or project is not None or
                                            bank is not None):
        raise ValueError('slot selection requires a FAT operation')
    packed = bytearray()
    for offset in range(0, len(payload), PACK_GROUP_BYTES):
        group = payload[offset:offset + PACK_GROUP_BYTES]
        packed.append(sum((byte >> DATA_BITS) << index for index, byte in enumerate(group)))
        packed.extend(byte & DATA_MASK for byte in group)
    body = (IDENTITY[1:] + bytes((COMMAND,)) + seven_bit(transaction, INTEGER_BYTES) +
            bytes(INTEGER_BYTES) + seven_bit(len(payload), INTEGER_BYTES) + packed)
    crc = binascii.crc_hqx(body, CRC_INITIAL)
    return bytes((START, IDENTITY[0])) + body + seven_bit(crc, CRC_PARTS) + bytes((END,))


def reply(data, transaction):
    if not HEADER_BYTES + TRAILER_BYTES <= len(data) <= MAX_WIRE_BYTES:
        raise ValueError("invalid diagnostic reply length")
    if data[:COMMAND_OFFSET] != bytes((START,)) + IDENTITY or data[COMMAND_OFFSET] != COMMAND | REPLY_BIT or data[-1] != END:
        raise ValueError("incorrect diagnostic reply identity")
    if any(byte > DATA_MASK for byte in data[1:-1]):
        raise ValueError("non-MIDI data in diagnostic reply")
    if data[TRANSACTION_OFFSET:SEQUENCE_OFFSET] != seven_bit(transaction, INTEGER_BYTES) or data[SEQUENCE_OFFSET:LENGTH_OFFSET] != bytes(INTEGER_BYTES):
        raise ValueError("stale diagnostic reply transaction")
    crc = binascii.crc_hqx(data[MODEL_OFFSET:-TRAILER_BYTES], CRC_INITIAL)
    if data[-TRAILER_BYTES:-1] != seven_bit(crc, CRC_PARTS):
        raise ValueError("diagnostic reply CRC mismatch")
    size = data[LENGTH_OFFSET] | (data[LENGTH_OFFSET + 1] << DATA_BITS)
    if size > MAX_PAYLOAD_BYTES:
        raise ValueError("diagnostic payload exceeds bound")
    payload = bytearray()
    packed = data[HEADER_BYTES:-TRAILER_BYTES]
    cursor = 0
    while cursor < len(packed):
        high = packed[cursor]
        cursor += 1
        count = min(PACK_GROUP_BYTES, size - len(payload))
        if count <= 0 or cursor + count > len(packed) or high >> count:
            raise ValueError("invalid diagnostic packing")
        payload.extend(packed[cursor + index] | (((high >> index) & 1) << DATA_BITS) for index in range(count))
        cursor += count
    if len(payload) != size:
        raise ValueError("short diagnostic payload")
    if len(payload) >= WORD_BYTES and int.from_bytes(payload[:WORD_BYTES], 'little') == profile_snapshot.CONSTANTS['tag']:
        return profile_snapshot.decode(payload)
    if len(payload) >= WORD_BYTES and int.from_bytes(payload[:WORD_BYTES], 'little') == PARAMETER_TAG:
        fields = FORMAT['parameter']['fields']
        if len(payload) != len(fields) * WORD_BYTES:
            raise ValueError('parameter reply length mismatch')
        result = dict(zip(fields, struct.unpack('<' + 'I' * len(fields), payload)))
        if result['result'] >= len(FORMAT['parameter']['results']):
            raise ValueError('parameter reply result out of range')
        return result
    if int.from_bytes(payload[:WORD_BYTES], 'little') == TONE_TAG:
        if size != len(FORMAT['tone']['fields']) * WORD_BYTES:
            raise ValueError('output tone reply length mismatch')
        _, accepted, left, right = struct.unpack('<IIff', payload)
        return {'accepted': accepted == 1, 'pre_safety_peak': [left, right]}
    if len(payload) >= WORD_BYTES and int.from_bytes(payload[:WORD_BYTES], 'little') == MSC_TAG:
        fields = FORMAT['msc']['fields']
        if len(payload) != len(fields) * WORD_BYTES:
            raise ValueError('MSC reply length mismatch')
        return dict(zip(fields, struct.unpack('<' + 'I' * len(fields), payload)))
    if int.from_bytes(payload[:WORD_BYTES], 'little') == PROGRAM_STATE_TAG:
        fields = FORMAT['program']['fields']
        if len(payload) < len(fields) * WORD_BYTES or len(payload) % WORD_BYTES:
            raise ValueError('Program state reply length mismatch')
        words = struct.unpack('<' + 'I' * (len(payload) // WORD_BYTES), payload)
        result = dict(zip(fields, words))
        result['values'] = words[len(fields):]
        remaining = max(0, result['total_count'] - result['page'] * PROGRAM_VALUES_PER_PAGE)
        if len(result['values']) != result['value_count'] or \
                result['value_count'] != min(remaining, PROGRAM_VALUES_PER_PAGE):
            raise ValueError('Program state count mismatch')
        return result
    return diagnostic_snapshot.decode(payload)
