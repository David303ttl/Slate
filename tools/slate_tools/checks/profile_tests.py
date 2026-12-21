# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Check production profile wire vectors against independent arithmetic."""
from copy import deepcopy
import struct

from slate_tools.device import profile_snapshot as profile
from slate_tools.device import profile_report
from slate_tools.common.paths import ROOT


def rejected(action):
    try:
        action()
    except ValueError:
        return
    raise AssertionError('invalid profile accepted')


def run(pages):
    window = profile.assemble(pages)
    assert window['metadata']['blocks'] == 3
    assert window['metadata']['first_block'] == 10 and window['metadata']['last_block'] == 12
    assert window['metadata']['histogram'] == [0] * 7 + [3]
    assert window['peak']['block'] == 11 and window['peak']['cycles'] == 3000000100
    assert window['peak']['events'] == window['peak']['segments'] == 2
    assert window['peak']['a_frames'] == window['peak']['b_frames'] == 32
    assert window['peak']['a_members'] == 2 and window['peak']['b_members'] == 3
    rows = {scope['name']: row for scope, row in zip(profile.SCOPES, window['statistics'])}
    assert rows['producer']['total_cycles'] == 9000000100
    assert rows['producer']['processed_frames'] == 96
    assert rows['a_render']['total_cycles'] == rows['b_render']['total_cycles'] == 3000000000
    assert rows['a_source']['total_cycles'] == 120
    assert rows['a_source']['invocations'] == 3 and rows['a_source']['processed_frames'] == 96
    assert not rows['b_source']['invocations']
    workload = dict(settings_verified=True, source='USB explicit arithmetic vector', routing='A/B')
    health = dict(producer_maximum_cycles=3000000200, dac_maximum_cycles=456)
    report = profile_report.make(window, workload, health, health, {})
    assert not window['conversion_fault'] and not report['conversion_fault']
    assert report['producer']['average_cycles'] == 9000000100 / 3
    assert report['producer']['maximum_cycles'] == 3000000100
    assert report['producer']['reference_ceilings']['dual_sub']['cycles'] == 96000
    assert report['producer']['reference_ceilings']['full_instrument']['cycles'] == 121508
    source = next(row for row in report['scopes'] if row['name'] == 'a_source')
    assert source['average_per_invocation'] == source['average_per_window_block'] == 40
    assert source['average_per_frame'] == 1.25
    segmented = deepcopy(window)
    segmented['statistics'][source['scope']]['invocations'] = 9
    per_segment = profile_report.make(segmented, workload, health, health, {})['scopes'][source['scope']]
    assert per_segment['average_per_invocation'] == 120 / 9
    assert per_segment['average_per_window_block'] == 40 and per_segment['average_per_frame'] == 1.25
    unobserved = next(row for row in report['scopes'] if row['name'] == 'b_source')
    assert unobserved['status'] == 'not_observed' and unobserved['average_per_invocation'] is None
    assert report['peak']['phase_remainder_cycles'] == 1000000060
    faulted_pages = deepcopy(pages)
    for page in faulted_pages:
        page['flags'] |= profile.PROFILE['flags']['conversion_fault']
    faulted_window = profile.assemble(faulted_pages)
    assert faulted_window['conversion_fault']
    faulted_report = profile_report.make(faulted_window, workload, health, health, {})
    assert faulted_report['conversion_fault']
    for replacement in (dict(window, overflow=True), dict(window, metadata=dict(window['metadata'], blocks=0))):
        rejected(lambda: profile_report.make(replacement, workload, health, health, {}))
    sampled = dict(report, groups=0, samples=dict(inactive_producer_current_cycles=[100, 110],
                                               active_producer_current_cycles=[120, 130]))
    detailed = dict(sampled, groups=7, producer=dict(report['producer'], average_cycles=report['producer']['average_cycles'] + 30))
    costs = profile_report.observer_cost([sampled, detailed])['groups']
    assert costs[0]['estimated_collector_increment_cycles'] == 20
    assert costs[1]['detail_increment_cycles'] == 30
    rejected(lambda: profile_report.observer_cost([detailed]))
    rejected(lambda: profile_report.observer_cost([sampled, dict(detailed, engines={})]))
    path = ROOT / 'build/diagnostic-definition-tests/profile-sample.txt'
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(profile_report.text(report), encoding='utf-8')
    assert 'cycles/frame 1.25' in path.read_text(encoding='utf-8')
    rejected(lambda: profile.assemble(pages[:-1]))
    statistics_page = 1 + profile.CONSTANTS['peak_pages']
    for mutate in (
        lambda value: value.__setitem__(1, value[0]),
        lambda value: value.reverse(),
        lambda value: value[1].update(epoch=2),
        lambda value: value[0].update(state=profile.PROFILE['states'].index('active')),
        lambda value: value[0].update(flags=0),
        lambda value: value[0]['metadata'].update(blocks=0),
        lambda value: value[0]['metadata'].update(last_block=5),
        lambda value: value[0]['metadata'].update(admission_events=profile.EVENT_RECORD_CAPACITY + 1),
        lambda value: value[0]['metadata'].update(admission_block=0, admission_events=1),
        lambda value: value[0]['metadata'].update(admission_timbres=4),
        lambda value: value[0]['metadata']['histogram'].__setitem__(0, 1),
        lambda value: value[2]['peak'].update(events=9),
        lambda value: value[-1]['statistics'][0].update(scope=0),
        lambda value: value[statistics_page]['statistics'][1].update(maximum_cycles=0),
        lambda value: value[statistics_page]['statistics'][1].update(invocations=0),
        lambda value: value[statistics_page]['statistics'][1].update(active_blocks=4),
    ):
        bad = deepcopy(pages)
        mutate(bad)
        rejected(lambda: profile.assemble(bad))
    # A saturated capture remains decodable but cannot supply qualified averages.
    overflow = deepcopy(pages)
    for page in overflow:
        page['flags'] |= profile.PROFILE['flags']['overflow']
    assert profile.assemble(overflow)['overflow']
    wrapped = deepcopy(pages)
    wrapped[0]['metadata'].update(first_block=profile.UINT32_MAX, last_block=1)
    wrapped[0]['metadata']['admission_block'] = 0
    for page in wrapped[1:1 + profile.CONSTANTS['peak_pages']]:
        page['peak']['block'] = 0
    assert profile.assemble(wrapped)['peak']['block'] == 0
    # Independent malformed metadata vectors exercise the page decoder itself.
    header = dict(pages[0])
    body = [0] * profile.CONSTANTS['metadata_words']
    body[profile.WIRE['metadata_fields'].index('scope_count')] = len(profile.SCOPES)
    for name, value in (('core_clock_hz', 168000000), ('block_frames', 32), ('block_budget_cycles', 127904)):
        body[profile.WIRE['metadata_fields'].index(name)] = value
    valid = [header[name] for name in profile.WIRE['header_fields']] + body
    profile.decode(struct.pack('<' + 'I' * len(valid), *valid))
    for key, value in (('tag', 0), ('version', 1), ('schema_id', 0), ('page_count', 0),
                       ('page_index', profile.CONSTANTS['page_count']), ('state', 9),
                       ('groups', max(profile.PROFILE['groups'].values()) << 1),
                       ('flags', 8), ('epoch', 0)):
        bad = dict(header, **{key: value})
        words = [bad[name] for name in profile.WIRE['header_fields']] + body
        rejected(lambda: profile.decode(struct.pack('<' + 'I' * len(words), *words)))
    rejected(lambda: profile.decode(b'\0'))
    print('PASS profile: bounded frozen pages, C++/Python 64-bit agreement, coherent peak and malformed windows')
