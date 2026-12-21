# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Validate and render the shared cycle scope catalog."""
import json
import re
import zlib
from slate_tools.images import application_format

SNAPSHOT_SCOPES = ('dac_isr', 'producer', 'foreground', 'block_prepare',
                 'event_collection', 'event_render', 'output_conversion')
MAX_SCOPE_COUNT = 76
HISTOGRAM_PERCENT = (25, 40, 50, 60, 65, 75, 100)
NAME = re.compile(r'[a-z][a-z0-9_]*\Z')


def render(profile, require, payload_bytes, word_bytes):
    require(type(profile) is dict and set(profile) == {
        'version', 'event_offset_words', 'groups', 'scopes', 'histogram_percent', 'reference_cycles',
        'states', 'flags', 'block_flags', 'wire'}, 'profile fields')
    require(type(profile['version']) is int and profile['version'] == 5, 'profile version')
    require(type(profile['event_offset_words']) is int and
            0 < profile['event_offset_words'] <= payload_bytes // word_bytes,
            'profile event offset words')
    groups = profile['groups']
    require(groups == dict(baseline=0, engine=1, dsp=2, foreground=4, dsp_detail=8, runtime_detail=16) and
            all(type(value) is int for value in groups.values()), 'profile groups')
    scopes = profile['scopes']
    require(type(scopes) is list and len(SNAPSHOT_SCOPES) <= len(scopes) <= MAX_SCOPE_COUNT,
            'profile scope capacity')
    names = []
    for index, scope in enumerate(scopes):
        require(type(scope) is dict and set(scope) == {'id', 'name', 'group', 'unit', 'parent'},
                'profile scope fields')
        require(type(scope['id']) is int and scope['id'] == index and
                type(scope['name']) is str and NAME.fullmatch(scope['name']) and
                type(scope['group']) is str and scope['group'] in groups and
                scope['unit'] in ('lifetime', 'block', 'callback', 'slice') and
                type(scope['parent']) is int and -1 <= scope['parent'] < index, 'profile scope binding')
        names.append(scope['name'])
    require(len(set(names)) == len(names) and tuple(names[:len(SNAPSHOT_SCOPES)]) == SNAPSHOT_SCOPES,
            'profile stable scope identities')
    dsp = []
    for index, scope in enumerate(scopes):
        if scope['group'] != 'dsp' or not scope['name'].startswith('a_'):
            continue
        require(index + 1 < len(scopes) and scopes[index + 1]['name'] == 'b_' + scope['name'][2:] and
                scopes[index + 1]['group'] == 'dsp', 'profile DSP timbre pair')
        dsp.append(scope)
    require(len(dsp) * 2 == sum(scope['group'] == 'dsp' for scope in scopes), 'profile DSP pairs')
    require(profile['histogram_percent'] == list(HISTOGRAM_PERCENT) and
            all(type(value) is int for value in profile['histogram_percent']), 'profile histogram')
    require(set(profile['reference_cycles']) == {'dual_sub', 'full_instrument'} and
            all(type(cycles) is int and cycles > 0 for cycles in profile['reference_cycles'].values()),
            'profile references')
    require(profile['states'] == ['idle', 'armed', 'active', 'frozen'], 'profile states')
    for key in ('flags', 'block_flags'):
        values = profile[key]
        require(type(values) is dict and values and all(type(name) is str and NAME.fullmatch(name) for name in values) and
                list(values.values()) == [1 << index for index in range(len(values))] and
                all(type(value) is int for value in values.values()), 'profile flags')
    require(type(profile['wire']) is dict, 'profile wire')
    wire = dict(profile['wire'])
    require(set(wire) == {'tag', 'header_fields', 'metadata_fields', 'peak_fields', 'statistics_fields'} and
            type(wire['tag']) is int and 0 < wire['tag'] < 1 << 32, 'profile wire fields')
    for key in ('header_fields', 'metadata_fields', 'peak_fields', 'statistics_fields'):
        fields = wire[key]
        require(type(fields) is list and 0 < len(fields) <= payload_bytes // word_bytes and
                all(type(name) is str and NAME.fullmatch(name) for name in fields) and
                len(set(fields)) == len(fields), 'profile wire layout')
    for key, prefix in (('metadata_fields', 'admission_offsets'), ('peak_fields', 'event_offsets')):
        fields = wire[key]
        require([field for field in fields if field.startswith(prefix + '_')] == [prefix + '_0'],
                'profile event offset origin')
        first = fields.index(prefix + '_0')
        wire[key] = [*fields[:first], *(f'{prefix}_{index}' for index in range(profile['event_offset_words'])),
                     *fields[first + 1:]]
    identity_words = application_format.SHA256_SIZE_BYTES // word_bytes
    histogram_bins = len(profile['histogram_percent']) + 1
    wire['metadata_fields'] = [*wire['metadata_fields'],
        *(f'histogram_{index}' for index in range(histogram_bins)),
        *(f'source_identity_{index}' for index in range(identity_words)),
        *(f'image_digest_{index}' for index in range(identity_words))]
    header_words = len(wire['header_fields'])
    payload_words = payload_bytes // word_bytes
    peak_per_page = payload_words - header_words - len(wire['peak_fields'])
    statistics_per_page = (payload_words - header_words) // len(wire['statistics_fields'])
    require(header_words + len(wire['metadata_fields']) <= payload_words and
            peak_per_page > 0 and statistics_per_page > 0, 'profile page capacity')
    peak_pages = (len(scopes) + peak_per_page - 1) // peak_per_page
    statistics_pages = (len(scopes) + statistics_per_page - 1) // statistics_per_page
    epoch_offset = 2
    page_offset = epoch_offset + word_bytes
    constants = dict(tag=wire['tag'], identity_words=identity_words, header_words=header_words,
        metadata_words=len(wire['metadata_fields']), peak_words=len(wire['peak_fields']),
        statistics_words=len(wire['statistics_fields']), peak_scopes_per_page=peak_per_page,
        statistics_per_page=statistics_per_page, peak_pages=peak_pages,
        page_count=1 + peak_pages + statistics_pages,
        request_payload_bytes=page_offset + 1, request_groups_offset=1,
        request_epoch_offset=epoch_offset, request_page_offset=page_offset,
        event_offset_words=profile['event_offset_words'], mixed_engine=(1 << 32) - 1,
        unobserved_engine=(1 << 32) - 2, status_page=(1 << 32) - 1)
    host = dict(profile, wire=wire, constants=constants)
    schema_id = zlib.crc32(json.dumps(host, sort_keys=True, separators=(',', ':')).encode())
    header = ['/* Generated from definitions/diagnostics/runtime.json. Do not edit. */',
              '#ifndef SLATE_TIMING_SCOPES_H', '#define SLATE_TIMING_SCOPES_H', '#include <stdint.h>',
              'enum slate_timing_scope {']
    header += [f'    SLATE_TIMING_{scope["name"].upper()} = {scope["id"]},' for scope in scopes]
    header += [f'    SLATE_TIMING_SCOPE_COUNT = {len(SNAPSHOT_SCOPES)},',
               f'    SLATE_PROFILE_SCOPE_COUNT = {len(scopes)}', '};', '#ifdef __cplusplus',
               'namespace slate {', f'constexpr uint32_t profile_version = {profile["version"]};',
               f'constexpr uint32_t profile_schema_id = UINT32_C({schema_id});']
    header += [f'constexpr uint8_t profile_group_{name} = {value};' for name, value in groups.items()]
    header += ['enum class ProfileDspOperation : uint8_t { ' + ', '.join(
        scope['name'][2:] + ' = SLATE_TIMING_' + scope['name'].upper() for scope in dsp) + ' };']
    header += ['enum class ProfileState : uint8_t { ' + ', '.join(profile['states']) + ' };']
    for key, typename in (('flags', 'ProfileFlag'), ('block_flags', 'ProfileBlockFlag')):
        header += [f'enum {typename} : uint32_t {{ ' + ', '.join(
            f'profile_{name} = UINT32_C({value})' for name, value in profile[key].items()) + ' };']
    header += [f'constexpr uint32_t profile_{name} = UINT32_C({value});' for name, value in constants.items()]
    for key, typename in (('header_fields', 'ProfileHeaderField'), ('metadata_fields', 'ProfileMetadataField'),
                          ('peak_fields', 'ProfilePeakField'), ('statistics_fields', 'ProfileStatisticsField')):
        header += [f'enum class {typename} : uint32_t {{ ' + ', '.join(wire[key]) + ', count };']
    header += ['constexpr uint8_t profile_group_mask = ' + ' | '.join(
        'profile_group_' + name for name in groups if name != 'baseline') + ';',
        'constexpr uint8_t profile_scope_groups[SLATE_PROFILE_SCOPE_COUNT] = { ' +
        ', '.join('profile_group_' + scope['group'] for scope in scopes) + ' };',
        'constexpr int8_t profile_scope_parents[SLATE_PROFILE_SCOPE_COUNT] = { ' +
        ', '.join(str(scope['parent']) for scope in scopes) + ' };',
        'constexpr uint8_t profile_histogram_percent[] = { ' +
        ', '.join(map(str, profile['histogram_percent'])) + ' };',
        'constexpr uint32_t profile_histogram_bins = sizeof(profile_histogram_percent) + 1;',
        '}', '#endif', '#endif', '']
    return '\n'.join(header).encode(), dict(host, schema_id=schema_id)
