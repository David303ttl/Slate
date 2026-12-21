# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Lexical boundaries admitted by the firmware source-policy checker."""

from functools import lru_cache
import re

# Maximal preprocessing numbers keep unsupported suffixes visible to rejection.
_PREPROCESSING_NUMBER = r"(?:\d|\.\d)(?:[eEpP][+-]|[\w.'])*"
NUMBER = re.compile(r"(?<![\w.])" + _PREPROCESSING_NUMBER)
_NUMBER_TOKEN = re.compile(_PREPROCESSING_NUMBER)
LITERALS = r'"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\''
_RAW = re.compile(r'(?:u8|u|U|L)?R"([^ ()\\\t\r\n]{0,16})\(')
_RAW_START = re.compile(r'(?:u8|u|U|L)?R"')
_QUOTED = re.compile(r'(?:u8|u|U|L)?(?:' + LITERALS + r')')
_IDENTIFIER = re.compile(r'[A-Za-z_]\w*')
_INTEGER_SUFFIX = r'(?:[uU](?:ll|LL|l|L)?|(?:ll|LL|l|L)[uU]?)?'
_DIGITS = r"[0-9](?:'?[0-9])*"
_HEX_DIGITS = r"[0-9a-fA-F](?:'?[0-9a-fA-F])*"
_DECIMAL_EXPONENT = r'[eE][+-]?' + _DIGITS
_INTEGER = re.compile(
    r'(?:0[xX]' + _HEX_DIGITS + r"|0[bB][01](?:'?[01])*|0(?:'?[0-7])*|[1-9](?:'?[0-9])*)"
    + _INTEGER_SUFFIX)
_FLOAT = re.compile(
    r'(?:(?:' + _DIGITS + r'\.(?:' + _DIGITS + r')?|\.' + _DIGITS + r')(?:'
    + _DECIMAL_EXPONENT + r')?|' + _DIGITS + _DECIMAL_EXPONENT + r')[fFlL]?')
_HEX_FLOAT = re.compile(
    r'0[xX](?:' + _HEX_DIGITS + r'(?:\.(?:' + _HEX_DIGITS + r')?)?|\.'
    + _HEX_DIGITS + r')[pP][+-]?' + _DIGITS + r'[fFlL]?')


@lru_cache(maxsize=None)
def without_comments(source: str) -> str:
    """Preserve quoted text, normalize numeric separators, reject unknown tokens.

    Raw strings become empty quoted strings because their contents cannot affect
    any source policy. User-defined numeric suffixes and raw-string line splices
    are deliberately unsupported.
    """
    splice_positions = []
    removed = 0
    for match in re.finditer(r'\\\r?\n', source):
        splice_positions.append(match.start() - removed)
        removed += len(match[0])
    source = re.sub(r'\\\r?\n', '', source)
    result = []
    position = 0
    while position < len(source):
        if source.startswith('//', position):
            end = source.find('\n', position)
            end = len(source) if end < 0 else end
            result.append(' ')
        elif source.startswith('/*', position):
            closing = source.find('*/', position + 2)
            if closing < 0:
                raise RuntimeError('unterminated source comment')
            end = closing + 2
            result.append(' ' + '\n' * source[position:end].count('\n'))
        elif match := _RAW.match(source, position):
            terminator = ')' + match[1] + '"'
            closing = source.find(terminator, match.end())
            if closing < 0:
                raise RuntimeError('unterminated raw string literal')
            end = closing + len(terminator)
            if any(position <= splice < end for splice in splice_positions):
                raise RuntimeError('unsupported line splice in raw string')
            result.append('""' + '\n' * source[position:end].count('\n'))
        elif _RAW_START.match(source, position):
            raise RuntimeError('unsupported raw string delimiter')
        elif match := _QUOTED.match(source, position):
            end = match.end()
            result.append(match[0])
        elif source[position] in '\"\'':
            raise RuntimeError('unterminated quoted literal')
        elif match := _NUMBER_TOKEN.match(source, position):
            token = match[0]
            if not any(pattern.fullmatch(token) for pattern in (_INTEGER, _FLOAT, _HEX_FLOAT)):
                raise RuntimeError(f'unsupported numeric token {token}')
            end = match.end()
            # Identifiers have already been consumed as whole tokens. Preserve
            # that boundary for later policy scans, including return.25f.
            result.append(' ' + token.replace("'", '') + ' ')
        elif match := _IDENTIFIER.match(source, position):
            end = match.end()
            result.append(match[0])
        else:
            end = position + 1
            result.append(source[position])
        position = end
    return ''.join(result)
