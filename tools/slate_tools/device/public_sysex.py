# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Public SysEx framing and stop-and-wait transactions."""

from binascii import crc_hqx
import re
import time

from slate_tools.common.paths import ROOT
from slate_tools.device import transaction_ledger
from slate_tools.device.midi_transport import POLL_SECONDS
from slate_tools.generation import editor_catalog, wire_layouts
from slate_tools.generation.shared_contracts import public_sysex_definition

WIRE = public_sysex_definition()
LAYOUTS = WIRE['compiled']
COMMANDS = {name: record['code'] for name, record in WIRE['commands'].items()}
TARGETS, STATUSES = WIRE['targets'], WIRE['statuses']
PENDING_CLASSES = WIRE['pending_classes']
PATTERN_KINDS = WIRE['pattern_kinds']
# Generated Pattern-kind key of the native ACID Pattern.
ACID_PATTERN = 'acid_pattern'
SEQUENCER_ACTIONS = WIRE['sequencer_actions']
IDENTITY = bytes(WIRE['manufacturer'])
MODEL = bytes(WIRE[key] for key in ('model', 'device', 'version'))
REPLY_BIT = WIRE['reply_bit']
MAX_BODY = WIRE['max_body_bytes']
CHUNK = WIRE['chunk_bytes']
DATA_BITS, DATA_MASK = 7, 0x7F
REPLY_SECONDS = 0.7
TRANSACTION_SECONDS = 4
STATUS_POLL_SECONDS = 0.01
ADDRESS_MAX = 0x3FFF


def pack(layout, **values):
    return wire_layouts.pack(LAYOUTS, layout, values)


def unpack(layout, data):
    return wire_layouts.unpack(LAYOUTS, layout, data)


def panel_controls():
    source = (ROOT / 'firmware/platform/panel_controls.h').read_text(encoding='utf-8')
    return {name.lower(): int(value) for name, value in
            re.findall(r'\bSLATE_(?:CONTROL_|PANEL_)(\w+)\s*=\s*(\d+)', source)}


def transfer_limit(target):
    kind = 'program' if target in ('a', 'b') else target
    return WIRE['transfer_max_bytes'].get(kind, 0) if target in TARGETS else 0


def split7(value, count):
    return bytes((value >> (index * DATA_BITS)) & DATA_MASK for index in range(count))


def join7(data):
    return sum(byte << (index * DATA_BITS) for index, byte in enumerate(data))


def frame(command, target, transaction, sequence=0, body=b''):
    if not 0 < transaction <= ADDRESS_MAX or not 0 <= sequence <= ADDRESS_MAX or len(body) > MAX_BODY:
        raise ValueError('public SysEx range')
    content = bytearray(MODEL + bytes((command, target)) + split7(transaction, 2) +
                        split7(sequence, 2) + split7(len(body), 2))
    for offset in range(0, len(body), DATA_BITS):
        group = body[offset:offset + DATA_BITS]
        content.append(sum((byte >> DATA_BITS) << index for index, byte in enumerate(group)))
        content.extend(byte & DATA_MASK for byte in group)
    return b'\xf0' + IDENTITY + content + split7(crc_hqx(content, 0xFFFF), 3) + b'\xf7'


def decode(wire):
    if not wire.startswith(b'\xf0' + IDENTITY + MODEL):
        return None
    content = wire[1 + len(IDENTITY):-4]
    if (len(content) < 11 or wire[-1:] != b'\xf7' or any(byte > DATA_MASK for byte in wire[1:-1])
            or crc_hqx(content, 0xFFFF) != join7(wire[-4:-1])):
        raise ValueError('invalid public SysEx envelope')
    raw_length = join7(content[9:11])
    if raw_length > MAX_BODY or len(content) != 11 + raw_length + (raw_length + DATA_BITS - 1) // DATA_BITS:
        raise ValueError('invalid public SysEx length')
    packed = memoryview(content)[11:]
    body = bytearray()
    for _ in range(0, raw_length, DATA_BITS):
        count = min(DATA_BITS, raw_length - len(body))
        if packed[0] >> count:
            raise ValueError('invalid public SysEx mask')
        body.extend(byte | ((packed[0] >> index & 1) << DATA_BITS) for index, byte in enumerate(packed[1:count + 1]))
        packed = packed[count + 1:]
    return (content[3], content[4], join7(content[5:7]), join7(content[7:9])), bytes(body)


class Client:
    def __init__(self, incoming, outgoing, trace=None, exchange=None):
        self.incoming, self.outgoing = incoming, outgoing
        self.trace = trace
        self.exchange = exchange
        self.transaction = 0
        self.port = getattr(outgoing, 'name', None)
        self.session_generation = None

    def next_id(self):
        if self.port is not None:
            return transaction_ledger.next_id(self.port)
        self.transaction += 1
        return self.transaction

    def identify(self):
        """Read the device identity and adopt its current session generation."""
        reply = unpack('identify_reply', self.complete('identify', 'device'))
        self.session_generation = reply['session_generation']
        return reply

    def renew_session(self):
        """Replace the current session generation; a retransmitted renewal returns the same generation."""
        body = pack('session_renew_request', expected_generation=self._session())
        reply = unpack('session_renew_reply', self.complete('session_renew', 'device', body=body))
        self.session_generation = reply['session_generation']
        return self.session_generation

    def verify_identity(self):
        """Require the generated capabilities, transfer bounds and catalog fingerprint; return the Pattern kind mask."""
        limits = WIRE['transfer_max_bytes']
        reply = self.identify()
        expected = dict(command_bitmap=sum(1 << (number - 1) for number in COMMANDS.values()),
                        max_body_bytes=MAX_BODY, program_max_bytes=limits['program'],
                        pattern_max_bytes=limits['pattern'])
        if {key: reply[key] for key in expected} != expected:
            raise ValueError('public Identify differs from the generated capabilities or transfer bounds')
        if reply['catalog_sha256'] != editor_catalog.generated_digest():
            raise ValueError('public Identify differs from the generated editor catalog')
        kind_mask = reply['pattern_kind_mask']
        if kind_mask != sum(1 << kind for kind in PATTERN_KINDS.values()):
            raise ValueError('public Identify differs from the generated Pattern kinds')
        return kind_mask

    def record(self, direction, wire):
        if self.trace is not None:
            self.trace.append((direction, wire.hex()))

    def request(self, command, target, transaction=None, sequence=0, body=b'', timeout=REPLY_SECONDS):
        if transaction is None:
            transaction = self.next_id()
        number, destination = COMMANDS[command], TARGETS[target]
        wire = frame(number, destination, transaction, sequence, body)
        self.record('send', wire)
        expected = (number | REPLY_BIT, destination, transaction, sequence)

        def receive():
            return self.receive_reply(expected, timeout, command, target, transaction)

        if self.exchange is not None:
            return self.exchange(wire, receive)
        self.outgoing.sysex(wire)
        return receive()

    def receive_reply(self, expected, timeout, command, target, transaction):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            for reply in self.incoming.receive():
                self.record('receive', reply)
                decoded = decode(reply)
                if decoded and decoded[0] == expected:
                    code, *data = decoded[1]
                    return next(name for name, status in STATUSES.items() if code == status), bytes(data)
            time.sleep(POLL_SECONDS)
        raise TimeoutError(f'public {command} {target} transaction {transaction} received no reply')

    def complete(self, *args, **kwargs):
        deadline = time.monotonic() + TRANSACTION_SECONDS
        while True:
            status, body = self.request(*args, **kwargs)
            if status == 'ok':
                return body
            if status != 'busy' or time.monotonic() >= deadline:
                raise ValueError(f'public {args[0]} {args[1]} returned {status}')
            time.sleep(POLL_SECONDS)

    def _session(self):
        if self.session_generation is None:
            raise ValueError('public session generation is unknown; identify the device first')
        return self.session_generation

    def session_body(self):
        """Body of a request that carries only the session generation (chunk, commit and abort)."""
        return pack('session', session_generation=self._session())

    @staticmethod
    def _pattern_kind(kind):
        try:
            return PATTERN_KINDS[kind]
        except KeyError as error:
            raise ValueError(f'unknown Pattern kind {kind!r}') from error

    @classmethod
    def _pattern_identity(cls, kind, timbre, resident_slot, incarnation, revision):
        if (not 0 <= timbre <= 0xFF or not 1 <= resident_slot <= 0xFF or
                not 0 <= incarnation <= 0xFFFFFFFF or not 0 <= revision <= 0xFFFFFFFF):
            raise ValueError('Pattern resident identity is outside the wire range')
        return dict(kind=cls._pattern_kind(kind), timbre=timbre, slot=resident_slot,
                    incarnation=incarnation, revision=revision)

    def _token_reset(self, command):
        token = self.complete(command, 'device')
        if len(token) != LAYOUTS['reset_token'].size:
            raise ValueError(f'public {command} token length')
        wire = frame(COMMANDS[command], TARGETS['device'], self.next_id(), body=token)
        self.record('send', wire)
        self.outgoing.sysex(wire)
        transaction_ledger.forget()

    def rom_dfu(self):
        """Request a one-shot token and spend it on a ROM DFU reset; ROM DFU enumeration acknowledges it."""
        self._token_reset('rom_dfu')

    def reboot(self):
        """Request a one-shot token and spend it on a USB-only normal synth restart."""
        self._token_reset('reboot')

    def panel_frame(self):
        """Read the current 20x4 display cells over USB without altering panel state."""
        reply = self.complete('panel', 'device')
        if len(reply) != LAYOUTS['panel_reply'].size:
            raise ValueError('public panel frame length')
        return reply.decode('ascii')

    def panel_event(self, kind, control, value):
        """Dispatch a button edge or nonzero signed 8-bit encoder delta over USB and return the display cells."""
        if not 0 <= kind <= 0xFF or not 0 <= control <= 0xFF or not -128 <= value <= 127:
            raise ValueError('public panel event out of range')
        reply = self.complete('panel', 'device', body=pack('panel_event', kind=kind, control=control,
                                                           value=value & 0xFF))
        if len(reply) != LAYOUTS['panel_reply'].size:
            raise ValueError('public panel event reply length')
        return reply.decode('ascii')

    def usb_audio(self, enabled=None):
        """Read the USB Audio setting, or select it as the panel does; USB-B reconnects when it changes."""
        body = b'' if enabled is None else pack('usb_audio_request', enabled=bool(enabled))
        reply = unpack('usb_audio_reply', self.complete('usb_audio', 'device', body=body))
        return {key: bool(value) for key, value in reply.items()}

    def parameter_read(self, target, address, *, timeout=REPLY_SECONDS):
        """Read one generated NRPN or USB-only public scalar."""
        body = pack('parameter_address', address=address)
        reply = unpack('parameter_read_reply', self.complete('parameter_read', target, body=body, timeout=timeout))
        record = unpack('scalar_record', reply['entries'])
        if reply['count'] != 1 or not record['length'] or len(record['value']) != record['length']:
            raise ValueError('public parameter_read returned no value')
        return record

    def parameter_write(self, target, address, codec, value, *, guard=(0, 0), transaction=None, timeout=REPLY_SECONDS):
        """Write one generated NRPN or USB-only public scalar with an explicit `(guard_a, guard_b)`."""
        data = bytes(value)
        body = pack('parameter_write_request', session_generation=self._session(), address=address,
                    guard_a=guard[0], guard_b=guard[1], codec=codec, length=len(data), value=data)
        status, reply = self.request('parameter_write', target, transaction=transaction, body=body, timeout=timeout)
        if status in ('ok', 'staged'):
            parsed = unpack('parameter_write_reply', reply)
            if len(parsed['value']) != parsed['length']:
                raise ValueError('public parameter_write value length differs from header')
            return status, parsed
        if status == 'confirm':
            return status, unpack('confirm', reply)
        return status, reply

    def live_status(self):
        """Read the session, media, transport, capture, confirmation and per-timbre state in one reply."""
        return unpack('live_status_reply', self.complete('live_status', 'device'))

    def sound_guard(self, target):
        """Observed `(sound_incarnation, sound_revision)` of Timbre `a` or `b`, the guard of an A/B import."""
        timbre = self.live_status()['timbre']['ab'.index(target)]
        return timbre['sound_incarnation'], timbre['sound_revision']

    def sequencer_action(self, action, timbre=WIRE['codes']['capture_owner_none'], index=0, phrase_identity=0, *,
                         transaction=None, timeout=REPLY_SECONDS):
        try:
            action_code = SEQUENCER_ACTIONS[action]
        except KeyError as error:
            raise ValueError('unknown Sequencer action') from error
        if (not 0 <= timbre <= 0xFF or not 0 <= index <= 0xFF or
                not 0 <= phrase_identity <= 0xFFFFFFFF):
            raise ValueError('Sequencer action is outside the wire range')
        body = pack('sequencer_action_request', session_generation=self._session(), action=action_code,
                    timbre=timbre, index=index, expected_phrase_identity=phrase_identity)
        status, result = self.request('sequencer_action', 'shared', transaction=transaction,
                                     body=body, timeout=timeout)
        if status not in ('ok', 'staged'):
            if result:
                raise ValueError('rejected Sequencer action returned data')
            return status, None
        return status, unpack('sequencer_action_reply', result)['resulting_phrase_identity']

    def asset_list(self, start_index=0, max_count=None, *, expected_media_epoch=0, timeout=TRANSACTION_SECONDS):
        """Read one page of shared USB banks. Zero accepts any medium; later pages name the first page's epoch."""
        limit = WIRE['paging']['asset_list_max_count']
        count = limit if max_count is None else max_count
        if not 0 <= start_index <= 0xFF or not 1 <= count <= limit:
            raise ValueError('asset_list paging arguments out of range')
        body = pack('asset_list_request', start_index=start_index, max_count=count,
                    expected_media_epoch=expected_media_epoch)
        reply = unpack('asset_list_reply', self.complete(
            'asset_list', 'device', transaction=self.next_id(), body=body, timeout=timeout))
        if len(reply['entries']) != reply['returned_count'] or not reply['scanned_count']:
            raise ValueError('public asset_list page is inconsistent')
        return reply

    def all_assets(self):
        """Read every populated bank number of one medium. A gap never ends the catalog."""
        start, epoch, banks = 0, 0, []
        while start <= 0xFF:
            page = self.asset_list(start, expected_media_epoch=epoch)
            if epoch and page['media_epoch'] != epoch:
                raise ValueError('the medium changed during asset_list')
            epoch = page['media_epoch']
            banks.extend(page['entries'])
            start += page['scanned_count']
        return dict(media_epoch=epoch, banks=banks)

    def _expected_binding(self, expected_project, expected_media_epoch):
        if expected_project is None or expected_media_epoch is None:
            header = self.live_status()['header']
            if expected_project is None:
                expected_project = header['active_project']
            if expected_media_epoch is None:
                expected_media_epoch = header['media_epoch']
        return expected_project, expected_media_epoch

    def catalog_banks(self, kind, *, expected_project=None, expected_media_epoch=None, timeout=TRANSACTION_SECONDS):
        """Read the populated banks of one banked kind in the active project; `banks` lists their numbers."""
        kind_code = WIRE['library_families']['program']['kind'] if kind == 'program' else self._pattern_kind(kind)
        expected_project, expected_media_epoch = self._expected_binding(expected_project, expected_media_epoch)
        body = pack('catalog_banks_request', kind=kind_code, expected_project=expected_project,
                    expected_media_epoch=expected_media_epoch)
        transaction = self.next_id()
        deadline = time.monotonic() + timeout
        while True:
            status, result = self.request('catalog_list', 'device', transaction=transaction, body=body)
            if status == 'ok':
                parsed = unpack('catalog_banks_reply', result)
                bitmap = parsed['bitmap']
                parsed['banks'] = [bank for bank in range(len(bitmap) * 8) if bitmap[bank // 8] >> bank % 8 & 1]
                return parsed
            if status != 'busy' or time.monotonic() >= deadline:
                raise ValueError(f'public catalog_banks returned {status}')
            time.sleep(POLL_SECONDS)

    def catalog_list(self, kind, start_slot, max_entries, *, bank=0, expected_project=None, expected_media_epoch=None,
                     timeout=TRANSACTION_SECONDS):
        """Read one page of Projects, Programs or Patterns bound to `(active_project, media_epoch)`."""
        expected_project, expected_media_epoch = self._expected_binding(expected_project, expected_media_epoch)
        if kind == 'project':
            kind_code = WIRE['library_families']['project']['kind']
            reply_layout = 'catalog_project_reply'
            page_max = WIRE['paging']['catalog_list_max_entries']['project']
        elif kind == 'program':
            kind_code = WIRE['library_families']['program']['kind']
            reply_layout = 'catalog_program_reply'
            page_max = WIRE['paging']['catalog_list_max_entries']['program']
        else:
            kind_code = self._pattern_kind(kind)
            reply_layout = 'catalog_pattern_reply'
            page_max = WIRE['paging']['catalog_list_max_entries']['pattern']
        if not 1 <= max_entries <= page_max:
            raise ValueError('catalog_list max_entries out of range')
        body = pack('catalog_list_request', kind=kind_code, bank=bank, start_slot=start_slot, max_entries=max_entries,
                    expected_project=expected_project, expected_media_epoch=expected_media_epoch)
        transaction = self.next_id()
        deadline = time.monotonic() + timeout
        while True:
            status, result = self.request('catalog_list', 'device', transaction=transaction, body=body)
            if status == 'ok':
                parsed = unpack(reply_layout, result)
                if len(parsed['entries']) != parsed['header']['returned_count']:
                    raise ValueError('public catalog_list returned_count differs from entry count')
                return parsed
            if status != 'busy' or time.monotonic() >= deadline:
                raise ValueError(f'public catalog_list returned {status}')
            time.sleep(POLL_SECONDS)

    def _library_header(self, kind_code, action_code, expected_project, expected_media_epoch):
        expected_project, expected_media_epoch = self._expected_binding(expected_project, expected_media_epoch)
        return dict(session_generation=self._session(), kind=kind_code, action=action_code,
                    expected_project=expected_project, expected_media_epoch=expected_media_epoch)

    def _poll_mutation(self, command, target, body, *, transaction=None, timeout=TRANSACTION_SECONDS):
        tx = self.next_id() if transaction is None else transaction
        deadline = time.monotonic() + timeout
        while True:
            status, result = self.request(command, target, transaction=tx, body=body)
            if status == 'confirm':
                return status, unpack('confirm', result)
            if status != 'busy' or time.monotonic() >= deadline:
                return status, result
            time.sleep(POLL_SECONDS)

    def library_program(self, target, action, slot, *, bank=0, guard=None, name=None, expected_project=None,
                        expected_media_epoch=None, transaction=None, timeout=TRANSACTION_SECONDS):
        """Invoke a USB Program bank action (`audition`, `audition_keep`, `audition_cancel`, `load`, `save`, `rename`)."""
        spec = WIRE['library_families']['program']['actions'][action]
        header = self._library_header(WIRE['library_families']['program']['kind'], spec['code'],
                                      expected_project, expected_media_epoch)
        if guard is None:
            guard = (0, 0) if action in ('rename', 'audition_cancel') else self.sound_guard(target)
        fields = dict(header=header, bank=bank, slot=slot, expected_sound_incarnation=guard[0],
                      expected_sound_revision=guard[1])
        if spec['request'] == 'library_program_named':
            if name is None:
                raise ValueError(f'library_program {action} requires a name')
            fields['name'] = name
        body = pack(spec['request'], **fields)
        return self._poll_mutation('library_action', target, body, transaction=transaction, timeout=timeout)

    def library_project(self, action, target_project, *, expected_project=None, expected_media_epoch=None,
                        transaction=None, timeout=TRANSACTION_SECONDS):
        """Invoke a USB Project library action (`load`, `save`, `init`)."""
        spec = WIRE['library_families']['project']['actions'][action]
        header = self._library_header(WIRE['library_families']['project']['kind'], spec['code'],
                                      expected_project, expected_media_epoch)
        body = pack(spec['request'], header=header, target_project=target_project)
        return self._poll_mutation('library_action', 'device', body, transaction=transaction, timeout=timeout)

    def library_pattern(self, action, kind, timbre, resident_slot, incarnation, revision, *, catalog_bank=0,
                        catalog_slot=None, name=None, expected_project=None, expected_media_epoch=None, transaction=None,
                        timeout=TRANSACTION_SECONDS):
        """Invoke a unified Pattern library or ACID launch action."""
        spec = WIRE['library_families']['pattern']['actions'][action]
        kind_code = self._pattern_kind(kind)
        header = self._library_header(kind_code, spec['code'], expected_project, expected_media_epoch)
        identity = self._pattern_identity(kind, timbre, resident_slot, incarnation, revision)
        fields = dict(header=header, identity=identity)
        if spec['request'] in ('library_pattern_slot', 'library_pattern_named'):
            if catalog_slot is None:
                raise ValueError(f'library_pattern {action} requires catalog_slot')
            fields['bank'] = catalog_bank
            fields['slot'] = catalog_slot
        if spec['request'] == 'library_pattern_named':
            if name is None:
                raise ValueError(f'library_pattern {action} requires name')
            fields['name'] = name
        body = pack(spec['request'], **fields)
        return self._poll_mutation('library_action', 'pattern', body, transaction=transaction, timeout=timeout)

    def confirm_decision(self, target, confirm_token, confirm, *, transaction=None, timeout=TRANSACTION_SECONDS):
        """Confirm or cancel a pending confirmation token returned by `Status::confirm`."""
        decision = WIRE['confirm_decisions']['confirm' if confirm else 'cancel']
        body = pack('confirm_decision_request', session_generation=self._session(),
                    confirm_token=confirm_token, decision=decision)
        return self._poll_mutation('confirm_decision', target, body, transaction=transaction, timeout=timeout)

    def device_action(self, action, *, transaction=None, timeout=TRANSACTION_SECONDS):
        """Invoke a USB-only device action (`save_config`, `panic`, `enter_maintenance`)."""
        try:
            code = WIRE['device_actions'][action]
        except KeyError as error:
            raise ValueError(f'unknown device action {action!r}') from error
        body = pack('device_action_request', session_generation=self._session(), action=code)
        return self._poll_mutation('device_action', 'device', body, transaction=transaction, timeout=timeout)

    def confirm_maintenance(self, confirm_token):
        """Spend a pending `enter_maintenance` confirmation token; stops audio and resets with no reply."""
        body = pack('confirm_decision_request', session_generation=self._session(),
                    confirm_token=confirm_token, decision=WIRE['confirm_decisions']['confirm'])
        wire = frame(COMMANDS['confirm_decision'], TARGETS['device'], self.next_id(), body=body)
        self.record('send', wire)
        self.outgoing.sysex(wire)
        transaction_ledger.forget()

    def pattern_status(self, kind, timbre, resident_slot=1):
        if not 0 <= timbre <= 0xFF or not 1 <= resident_slot <= 0xFF:
            raise ValueError('Pattern status selector is outside the wire range')
        selector = dict(kind=self._pattern_kind(kind), timbre=timbre, slot=resident_slot)
        reply = unpack('pattern_status_reply', self.complete('pattern_status', 'pattern',
                                                             body=pack('pattern_selector', **selector)))
        if reply['selector'] != selector:
            raise ValueError('public Pattern status does not match the request')

        def identity(entry):
            return None if entry['slot'] == 0 else entry

        pending = next((name for name, code in PENDING_CLASSES.items() if code == reply['pending']), None)
        job = next((name for name, code in STATUSES.items() if code == reply['job']), None)
        if pending is None or job is None:
            raise ValueError('public Pattern status contains an unknown code')
        return dict(kind=kind, timbre=timbre, slot=resident_slot, pending=pending, job=job,
                    playing=identity(reply['playing']), editor=identity(reply['editor']),
                    staged=identity(reply['staged']), queued=identity(reply['queued']),
                    active_library=reply['active_library'], queued_library=reply['queued_library'],
                    working=dict(enumerate(reply['working'], 1)))

    def export(self, target, *, identity=None):
        transaction = self.next_id()
        session = self._session()
        begin = (self.session_body() if identity is None else
                 pack('export_begin_pattern_request', session_generation=session, identity=identity))
        size = unpack('object_length', self.complete('export_begin', target, transaction, body=begin))['object_length']
        if not 0 < size <= transfer_limit(target):
            raise ValueError('public export size is outside the generated transfer bound')
        data = b''.join(self.complete('export_chunk', target, transaction, sequence, body=self.session_body())
                        for sequence, _ in enumerate(range(0, size, CHUNK), 1))
        if len(data) != size:
            raise ValueError('public export returned an incomplete object')
        return data

    def export_pattern(self, kind, timbre, resident_slot, incarnation, revision):
        return self.export('pattern', identity=self._pattern_identity(kind, timbre, resident_slot,
                                                                       incarnation, revision))

    def import_pattern(self, kind, timbre, resident_slot, incarnation, revision, data):
        identity = self._pattern_identity(kind, timbre, resident_slot, incarnation, revision)
        transaction, commit_sequence = self.upload('pattern', data, identity=identity)
        self.import_commit('pattern', transaction, commit_sequence)
        return transaction

    def import_commit(self, target, transaction, sequence, *, timeout=REPLY_SECONDS):
        return self.complete('import_commit', target, transaction, sequence, body=self.session_body(),
                             timeout=timeout)

    def confirm_owned(self, target, status, body, *, reasons, **expected):
        """Accept one confirmation that matches this request; cancel any other. Other statuses pass through."""
        if status != 'confirm':
            return status
        expected['target'] = TARGETS[target]
        owned = (body['reason'] in {WIRE['confirm_reasons'][name] for name in reasons} and
                 all(body[key] == value for key, value in expected.items()))
        status, _ = self.confirm_decision(target, body['confirm_token'], owned)
        if not owned:
            raise RuntimeError(f'confirmation is not bound to this request: {body}')
        return status

    def wait_status(self, ready, description, timeout=TRANSACTION_SECONDS):
        """Poll live status until `ready` accepts it."""
        deadline = time.monotonic() + timeout
        while True:
            status = self.live_status()
            if ready(status):
                return status
            if time.monotonic() >= deadline:
                raise TimeoutError(description)
            time.sleep(STATUS_POLL_SECONDS)

    def confirm_all(self, target, status, body):
        """Accept every confirmation a library mutation or import returns; body is a parsed confirm."""
        while status == 'confirm':
            status, body = self.confirm_decision(target, body['confirm_token'], True)
        return status, body

    def import_sound(self, target, data, *, timeout=TRANSACTION_SECONDS):
        """Import one portable Program into timbre `a` or `b`, accepting any discard confirmation."""
        transaction, sequence = self.upload(target, data, guard=self.sound_guard(target))
        deadline = time.monotonic() + timeout
        while True:
            status, body = self.request('import_commit', target, transaction, sequence, body=self.session_body())
            if status != 'busy' or time.monotonic() >= deadline:
                break
            time.sleep(POLL_SECONDS)
        if status == 'confirm':
            status, body = self.confirm_all(target, status, unpack('confirm', body))
        return status, body

    def upload(self, target, data, *, identity=None, guard=None):
        """Begin and stream one object; an A/B import carries the observed `(sound_incarnation, sound_revision)`."""
        if not 0 < len(data) <= transfer_limit(target):
            raise ValueError('public import size is outside the generated transfer bound')
        session = self._session()
        if identity is not None:
            begin = pack('import_begin_pattern_request', session_generation=session, identity=identity,
                         object_length=len(data))
        elif guard is not None:
            begin = pack('import_begin_sound_request', session_generation=session,
                         expected_sound_incarnation=guard[0], expected_sound_revision=guard[1],
                         object_length=len(data))
        else:
            raise ValueError('public import requires a Pattern identity or a sound guard')
        transaction = self.next_id()
        self.complete('import_begin', target, transaction, body=begin)
        sequence = 0
        for sequence, offset in enumerate(range(0, len(data), CHUNK), 1):
            self.complete('import_chunk', target, transaction, sequence,
                          body=pack('import_chunk_request', session_generation=session,
                                    data=data[offset:offset + CHUNK]))
        return transaction, sequence + 1


def discover_slate_ports(port_names, open_port, *, timeout=0.35):
    """Probe candidate MIDI port names via `identify` and return `(name, identify_reply)` pairs."""
    discovered = []
    for name in port_names:
        try:
            with open_port(name, incoming=True) as rx, open_port(name, incoming=False) as tx:
                client = Client(rx, tx)
                status, body = client.request('identify', 'device', timeout=timeout)
                if status == 'ok':
                    discovered.append((name, unpack('identify_reply', body)))
        except (OSError, TimeoutError, ValueError):
            continue
    return discovered
