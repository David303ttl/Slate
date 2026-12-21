# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Compile and apply the byte layouts declared by definitions/midi/wire.json.

A layout is an ordered field list. Field types are `u8`/`u16`/`u32`/`u64`/`f32` (little-endian),
`bytes:N`, `text:N` (printable ASCII, NUL padded), another layout optionally repeated (`name*N`) and
one trailing variable run (`bytes:*` or `name*`). Offsets are the running sum of field sizes.
"""

from collections import namedtuple
import re
import struct

SCALARS = {'u8': 'B', 'u16': 'H', 'u32': 'I', 'u64': 'Q', 'f32': 'f'}
TYPE = re.compile(r'([a-z][a-z0-9_]*)(?::(\d+|\*)|\*(\d*))?\Z')
PRINTABLE = range(0x20, 0x7F)

Field = namedtuple('Field', 'name type offset size kind arg count')
Layout = namedtuple('Layout', 'name fields size tail')


def _field(name, text, offset, sizes):
    match = TYPE.match(text) if isinstance(text, str) else None
    if match is None:
        raise ValueError(f'wire layout field type: {text!r}')
    base, colon, star = match.groups()
    if base in SCALARS and colon is None and star is None:
        return Field(name, text, offset, struct.calcsize('<' + SCALARS[base]), 'scalar', SCALARS[base], 1)
    if base in ('bytes', 'text') and colon is not None:
        if colon == '*':
            if base != 'bytes':
                raise ValueError(f'wire layout field type: {text!r}')
            return Field(name, text, offset, 0, 'tail', None, None)
        if int(colon) <= 0:
            raise ValueError(f'wire layout field type: {text!r}')
        return Field(name, text, offset, int(colon), base, None, 1)
    if base in SCALARS or base in ('bytes', 'text') or colon is not None:
        raise ValueError(f'wire layout field type: {text!r}')
    if base not in sizes:
        raise KeyError(base)
    if star == '':
        return Field(name, text, offset, 0, 'entries', base, None)
    count = int(star) if star else None
    if count == 0:
        raise ValueError(f'wire layout field type: {text!r}')
    return Field(name, text, offset, sizes[base] * (count or 1), 'layout', base, count)


def compile_layouts(table):
    """Return {name: Layout}; size excludes the trailing variable run, `tail` names its element or 'bytes'."""
    if not isinstance(table, dict) or not table:
        raise ValueError('wire layouts: expected named layouts')
    compiled, sizes, stack = {}, {}, []

    def build(name):
        if name in compiled:
            return
        if name in stack or name not in table:
            raise ValueError(f'wire layout reference: {name}')
        stack.append(name)
        fields, offset, tail, seen = [], 0, None, set()
        for entry in table[name]:
            if (not isinstance(entry, list) or len(entry) != 2 or not isinstance(entry[0], str)
                    or entry[0] in seen or tail is not None):
                raise ValueError(f'wire layout {name}: invalid field')
            seen.add(entry[0])
            while True:
                try:
                    field = _field(entry[0], entry[1], offset, sizes)
                    break
                except KeyError as missing:
                    build(missing.args[0])
            if field.kind in ('tail', 'entries'):
                tail = 'bytes' if field.kind == 'tail' else field.arg
            fields.append(field)
            offset += field.size
        compiled[name] = Layout(name, tuple(fields), offset, tail)
        sizes[name] = offset
        stack.pop()

    for name in table:
        build(name)
    for layout in compiled.values():
        if any(field.kind == 'layout' and compiled[field.arg].tail for field in layout.fields):
            raise ValueError(f'wire layout {layout.name}: embedded layout has a variable run')
        if layout.tail not in (None, 'bytes') and compiled[layout.tail].tail:
            raise ValueError(f'wire layout {layout.name}: repeated layout has a variable run')
    return compiled


def bounds(layouts, name, limit):
    """Smallest and largest body for one layout when the whole body may not exceed `limit` bytes."""
    layout = layouts[name]
    if layout.tail is None:
        return layout.size, layout.size
    if layout.size > limit:
        raise ValueError(f'wire layout {name}: exceeds the body limit')
    return layout.size, limit


def leaves(layouts, name, base=0, path=''):
    """(path, absolute offset, field) for every non-layout field, descending into single embedded layouts."""
    found = []
    for field in layouts[name].fields:
        if field.kind == 'layout' and field.count is None:
            found += leaves(layouts, field.arg, base + field.offset, f'{path}{field.name}.')
        else:
            found.append((path + field.name, base + field.offset, field))
    return found


def describe(layouts):
    """JSON form of every layout for host consumers."""
    return {name: {'bytes': layout.size, 'variable': layout.tail,
                   'fields': [{'name': field.name, 'type': field.type, 'offset': field.offset}
                              for field in layout.fields]}
            for name, layout in layouts.items()}


def pack(layouts, name, values):
    layout = layouts[name]
    if not isinstance(values, dict) or set(values) != {field.name for field in layout.fields}:
        raise ValueError(f'wire layout {name}: fields differ')
    return b''.join(_pack_field(layouts, field, values[field.name]) for field in layout.fields)


def _pack_field(layouts, field, value):
    if field.kind == 'scalar':
        return struct.pack('<' + field.arg, value)
    if field.kind == 'bytes' or field.kind == 'tail':
        data = bytes(value)
        if field.kind == 'bytes' and len(data) != field.size:
            raise ValueError(f'wire field {field.name}: expected {field.size} bytes')
        return data
    if field.kind == 'text':
        data = value.encode('ascii')
        if len(data) > field.size or any(byte not in PRINTABLE for byte in data):
            raise ValueError(f'wire field {field.name}: expected 0..{field.size} printable ASCII bytes')
        return data.ljust(field.size, b'\0')
    if field.kind == 'layout' and field.count is None:
        return pack(layouts, field.arg, value)
    if field.kind == 'layout' and len(value) != field.count:
        raise ValueError(f'wire field {field.name}: expected {field.count} entries')
    return b''.join(pack(layouts, field.arg, item) for item in value)


def unpack(layouts, name, data):
    layout = layouts[name]
    data = bytes(data)
    if len(data) < layout.size or (layout.tail is None and len(data) != layout.size):
        raise ValueError(f'wire layout {name}: invalid body size {len(data)}')
    result = {}
    for field in layout.fields:
        end = field.offset + field.size
        if field.kind == 'scalar':
            result[field.name], = struct.unpack_from('<' + field.arg, data, field.offset)
        elif field.kind == 'bytes':
            result[field.name] = data[field.offset:end]
        elif field.kind == 'text':
            raw = data[field.offset:end].rstrip(b'\0')
            if any(byte not in PRINTABLE for byte in raw):
                raise ValueError(f'wire field {field.name}: not printable ASCII')
            result[field.name] = raw.decode('ascii')
        elif field.kind == 'tail':
            result[field.name] = data[field.offset:]
        else:
            element = layouts[field.arg].size
            run = data[field.offset:] if field.kind == 'entries' else data[field.offset:end]
            if len(run) % element:
                raise ValueError(f'wire field {field.name}: partial entry')
            items = [unpack(layouts, field.arg, run[index:index + element])
                     for index in range(0, len(run), element)]
            result[field.name] = items[0] if field.kind == 'layout' and field.count is None else items
    return result
