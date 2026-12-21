# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Explain frozen inclusive-cycle windows without combining unrelated maxima."""
from statistics import mean, median
import re

from slate_tools.common.paths import ROOT
from slate_tools.device import profile_snapshot as profile
from slate_tools.images import artifacts

PERCENT_SCALE = 100
MAXIMUM_DUE_EVENT_RECORDS_PER_BLOCK = int(re.search(
    r'constexpr uint32_t maximum_block_due_event_records = (\d+);',
    (ROOT / 'firmware/common/instrument_limits.h').read_text(encoding='utf-8')).group(1))


def resources():
    result = {}
    for name in ('firmware', 'firmware-timing'):
        current = artifacts.inspection('application', timing=name == 'firmware-timing')
        row = dict(flash_bytes=current['flash_used_bytes'], ram_bytes=current['ram_used_bytes'],
                   stack_reserved_bytes=current['stack']['size_bytes'])
        frames = {}
        for path in (ROOT / 'build' / name / 'CMakeFiles/slate_application.dir').rglob('*.su'):
            for line in path.read_text(encoding='utf-8').splitlines():
                symbol, size, _kind = line.rsplit('\t', 2)
                frames[symbol] = int(size)
        row['maximum_static_frame_bytes'] = max(frames.values())
        result[name] = row
    return result


def make(window, workload, before, after, memory):
    metadata = window['metadata']
    blocks = metadata['blocks']
    if window['overflow'] or not blocks:
        raise ValueError('overflowed or empty profile cannot supply qualified statistics')
    budget = metadata['block_budget_cycles']
    frames = metadata['block_frames']
    if not budget or not frames or not metadata['core_clock_hz']:
        raise ValueError('profile audio timebase unavailable')
    rows = []
    for scope, statistics in zip(profile.SCOPES, window['statistics']):
        calls = statistics['invocations']
        group = profile.PROFILE['groups'][scope['group']]
        observed = calls != 0
        state = ('lifetime_only' if scope['unit'] == 'lifetime' else
                 'disabled' if group and not group & window['groups'] else
                 'observed' if observed else 'not_observed')
        rows.append(dict(name=scope['name'], unit=scope['unit'], parent=scope['parent'],
            status=state, **statistics,
            average_per_invocation=statistics['total_cycles'] / calls if observed else None,
            average_per_window_block=statistics['total_cycles'] / blocks
                if observed and scope['unit'] in ('block', 'callback') else None,
            average_per_frame=statistics['total_cycles'] / statistics['processed_frames']
                if statistics['processed_frames'] else None,
            maximum_unit='invocation' if scope['unit'] == 'slice' else 'block_sum'))
    producer = next(row for row in rows if row['name'] == 'producer')
    collector = next(row for row in rows if row['name'] == 'collector_commit')
    if producer['invocations'] != blocks or producer['processed_frames'] != blocks * frames:
        raise ValueError('producer frame or block denominator mismatch')
    peak = window['peak']
    peak_scopes = {scope['name']: peak['scope_cycles'][scope['id']] for scope in profile.SCOPES
                   if scope['unit'] != 'lifetime' and scope['unit'] != 'slice'}
    phase_cycles = sum(peak_scopes[scope['name']] for scope in profile.SCOPES
                       if scope['parent'] == producer['scope'] and scope['group'] == 'baseline')
    if phase_cycles > peak['cycles']:
        raise ValueError('peak phases exceed their complete producer')
    ceilings = {name: dict(cycles=cycles, observed_margin_cycles=cycles - peak['cycles'])
                for name, cycles in profile.PROFILE['reference_cycles'].items()}
    return dict(source_identity_sha256=metadata['source_identity_sha256'],
        image_digest_sha256=metadata['image_digest_sha256'], schema_id=window['schema_id'],
        epoch=window['epoch'], groups=window['groups'], conversion_fault=window['conversion_fault'],
        workload=workload,
        window=dict(blocks=blocks, first_block=metadata['first_block'], last_block=metadata['last_block'],
                    audio_seconds=blocks * budget / metadata['core_clock_hz']),
        engines=dict(a=metadata['a_engine'], b=metadata['b_engine']),
        audio=dict(core_clock_hz=metadata['core_clock_hz'], block_frames=frames,
                   sample_rate_hz=metadata['core_clock_hz'] * frames / budget, block_budget_cycles=budget),
        producer=dict(average_cycles=producer['average_per_window_block'], maximum_cycles=peak['cycles'],
            average_budget_percent=producer['average_per_window_block'] * PERCENT_SCALE / budget,
            maximum_budget_percent=peak['cycles'] * PERCENT_SCALE / budget,
            observed_margin_cycles=budget - peak['cycles'], reference_ceilings=ceilings),
        collector=dict(average_cycles=collector['average_per_window_block'],
                       maximum_cycles=collector['maximum_cycles'],
                       producer_peak_cycles=peak_scopes['collector_commit']),
        admission=dict(block=metadata['admission_block'], events=metadata['admission_events'],
            offsets=profile.event_offsets(metadata, 'admission_offsets', metadata['admission_events'], frames),
            timbres=metadata['admission_timbres'], a_members=metadata['admission_a_members'],
            b_members=metadata['admission_b_members']),
        event_execution=dict(maximum_due_event_records_per_block=MAXIMUM_DUE_EVENT_RECORDS_PER_BLOCK,
            maximum_deferred_event_age_us=metadata['maximum_deferred_event_age_us']),
        histogram=[dict(upper_percent=percent, blocks=count) for percent, count in zip(
            [*profile.PROFILE['histogram_percent'], None], metadata['histogram'])],
        scopes=rows, peak=dict(peak, scope_cycles=peak_scopes,
            offsets=profile.event_offsets(peak, 'event_offsets', peak['events'], frames),
            phase_remainder_cycles=peak['cycles'] - phase_cycles,
            flag_names=[name for name, flag in profile.PROFILE['block_flags'].items() if peak['flags'] & flag]),
        health=dict(before=before, after=after), resources=memory,
        lifetime=dict(producer_maximum_cycles=after['producer_maximum_cycles'],
                      dac_maximum_cycles=after['dac_maximum_cycles']),
        limitations=['Inclusive elapsed cycles include interrupt preemption; nested scopes overlap.',
            'Window maxima are observed values, not WCET or qualification of future workloads.',
            'Unobserved scopes are not zero-cost; the DAC ISR retains lifetime statistics only.',
            'Collector commit is post-publication observer work; its final timestamp and tail-stat update remain outside the measured spans.',
            'Sound/control and routing verification evidence is supplied by the recorded workload.'])


def observer_cost(reports):
    baseline_group = profile.PROFILE['groups']['baseline']
    baseline = [row for row in reports if row['groups'] == baseline_group]
    if not baseline:
        raise ValueError('observer comparison needs a detail-disabled window')
    for row in reports:
        for key in ('source_identity_sha256', 'image_digest_sha256', 'schema_id', 'workload', 'engines', 'audio'):
            if row[key] != baseline[0][key]:
                raise ValueError('unmatched observer workload: ' + key)
    base = median(row['producer']['average_cycles'] for row in baseline)
    groups = []
    for group in sorted({row['groups'] for row in reports}):
        selected = [row for row in reports if row['groups'] == group]
        averages = [row['producer']['average_cycles'] for row in selected]
        differences = [mean(row['samples']['active_producer_current_cycles']) -
                       mean(row['samples']['inactive_producer_current_cycles']) +
                       row['collector']['average_cycles'] for row in selected]
        increment = max(0, median(differences))
        groups.append(dict(groups=group, runs=len(selected), minimum_average_cycles=min(averages),
            median_average_cycles=median(averages), maximum_average_cycles=max(averages),
            detail_increment_cycles=max(0, median(averages) - base),
            collector_sample_difference=dict(minimum=min(differences), median=median(differences), maximum=max(differences)),
            estimated_collector_increment_cycles=increment,
            estimated_collector_increment_budget_percent=increment * PERCENT_SCALE / selected[0]['audio']['block_budget_cycles']))
    return dict(reference_groups=baseline_group, method='Repeated same-image window averages; inclusive elapsed cycles.',
        limitations='Collector estimates compare sampled current producer means during matched inactive/active traffic. '
            'Each estimate includes its measured mean post-publication collector tail, excluding the final timestamp/tail-stat update. '
            'Interrupt scheduling and unread control state remain sources of variation. '
            'Negative differences resolve no positive cost; they are not savings. Never deduct estimates from acceptance results.',
        groups=groups)


def text(report):
    producer, window = report['producer'], report['window']
    lines = [f"Source {report['source_identity_sha256']}", f"Image {report['image_digest_sha256']}",
        f"Epoch {report['epoch']}; groups {report['groups']}; {window['blocks']} blocks "
        f"[{window['first_block']}, {window['last_block']}]", str(report['workload']),
        f"Producer average {producer['average_cycles']:.2f} cycles ({producer['average_budget_percent']:.3f}%); "
        f"window maximum {producer['maximum_cycles']} ({producer['maximum_budget_percent']:.3f}%)",
        f"Output conversion fault: {report['conversion_fault']}",
        f"Lifetime producer maximum {report['lifetime']['producer_maximum_cycles']} cycles (separate observation)",
        f"Post-publication collector average {report['collector']['average_cycles']:.2f}, "
        f"maximum {report['collector']['maximum_cycles']}, producer-peak tail {report['collector']['producer_peak_cycles']} cycles",
        f"Same-block peak {report['peak']['block']}: {report['peak']['events']} events, "
        f"{report['peak']['segments']} segments, flags {report['peak']['flag_names']}"]
    lines.append('Admitted prefix: ' + str(report['admission']))
    lines.append('Producer-peak offsets: ' + str(report['peak']['offsets']))
    for name, ceiling in producer['reference_ceilings'].items():
        lines.append(f"{name}: reference {ceiling['cycles']} cycles; observed margin {ceiling['observed_margin_cycles']}")
    for row in report['scopes']:
        lines.append(f"{row['name']}: {row['status']}" + (f"; total {row['total_cycles']}, calls {row['invocations']}, "
            f"active blocks {row['active_blocks']}, frames {row['processed_frames']}; "
            f"cycles/call {row['average_per_invocation']}, cycles/window block {row['average_per_window_block']}, "
            f"cycles/frame {row['average_per_frame']}; maximum {row['maximum_cycles']} per {row['maximum_unit']}"
            if row['status'] == 'observed' else ''))
    lines.extend(('Same-block scopes: ' + str(report['peak']['scope_cycles']),
                  'Producer histogram: ' + str(report['histogram']), 'Resources: ' + str(report['resources'])))
    lines.extend(report['limitations'])
    return '\n'.join(lines) + '\n'
