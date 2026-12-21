# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Program randomizer metadata: groups from panel pages, curated ranges and audible levels."""

from slate_tools.generation.parameter_validation import (
    boolean, closed, family_member_pages, member, number, parameter_page_names, require,
)

RANDOMIZE_GROUPS = ('osc', 'filter', 'env', 'mod', 'perf')
SECTION_GROUPS = {'sound': 'osc', 'env': 'env', 'mod': 'mod', 'perf': 'perf'}
ROUTE_FAMILY = 'mod_route'


def randomizable(parameter):
    """A timbre value that is not excluded, fixed or tied to a wavetable bank; written only when it has a group."""
    return (parameter['owner'] == 'timbre' and parameter.get('operation', 'value') == 'value' and
            not parameter.get('randomize', {}).get('exclude', False) and 'fixed_value' not in parameter and
            'bank_parameter' not in parameter and parameter['persistence']['codec'] != 'asset_ref')


def page_group(page):
    return page.get('randomize', SECTION_GROUPS.get(page['section']))


def parameter_groups(parameter, pages, member_pages):
    return {page_group(pages[page]) for page in parameter_page_names(parameter, member_pages)} - {None}


def validate(definition):
    settings = definition['randomize']
    closed(settings, 'audible_floor route_count_max', 'randomize')
    floor = number(settings['audible_floor'], 'randomize.audible_floor')
    require(0 < floor < 1, 'randomize.audible_floor: expected a normalized level above zero')
    routes = next((family for family in definition.get('parameter_families', []) if family['name'] == ROUTE_FAMILY),
                  None)
    require(type(settings['route_count_max']) is int and 0 < settings['route_count_max'] and
            (routes is None or settings['route_count_max'] <= routes['count']),
            'randomize.route_count_max: expected a route count')
    for page in definition['pages']:
        if 'randomize' in page:
            member(page['randomize'], RANDOMIZE_GROUPS, f'{page["name"]}.randomize')
            require(page['section'] in SECTION_GROUPS and page['randomize'] != SECTION_GROUPS[page['section']],
                    f'{page["name"]}.randomize: overrides only a randomized section group')
    for parameter in definition['parameters']:
        n = parameter['name']
        policy = parameter.get('randomize')
        timbre_value = parameter['owner'] == 'timbre' and parameter.get('operation', 'value') == 'value'
        if policy is not None:
            require(timbre_value, f'{n}: randomize applies only to timbre value parameters')
            closed(policy, '', f'{n}.randomize', 'exclude min max audible')
            require(policy, f'{n}.randomize: expected a field')
            if 'exclude' in policy:
                require(policy == {'exclude': True}, f'{n}.randomize: exclude stands alone')
            native = parameter['native']
            require(('min' in policy) == ('max' in policy), f'{n}.randomize: range needs min and max')
            if 'min' in policy:
                require(parameter['type'] in ('continuous', 'discrete'), f'{n}.randomize: range needs a numeric type')
                low = number(policy['min'], f'{n}.randomize.min')
                high = number(policy['max'], f'{n}.randomize.max')
                require(native['min'] <= low < high <= native['max'], f'{n}.randomize: range outside native bounds')
            if 'audible' in policy:
                boolean(policy['audible'], f'{n}.randomize.audible')
                require(policy['audible'] and parameter['type'] == 'continuous' and
                        (native['min'], native['max']) == (0, 1), f'{n}.randomize: audible needs a normalized level')


def render(definition, records, real):
    """Identities and the per-parameter table, in catalog ID order."""
    settings = definition['randomize']
    ids = [f'#define SLATE_RANDOMIZE_GROUP_{group.upper()} {1 << bit}u' for bit, group in enumerate(RANDOMIZE_GROUPS)]
    ids += [f'#define SLATE_RANDOMIZE_GROUP_COUNT {len(RANDOMIZE_GROUPS)}u',
            f'#define SLATE_RANDOMIZE_AUDIBLE_FLOOR {real(settings["audible_floor"])}',
            f'#define SLATE_RANDOMIZE_ROUTE_COUNT_MAX {settings["route_count_max"]}u']
    pages = {page['name']: page for page in definition['pages']}
    member_pages = family_member_pages(definition)
    rows = []
    for parameter in records:
        policy = parameter.get('randomize', {})
        groups = parameter_groups(parameter, pages, member_pages) if randomizable(parameter) else set()
        mask = sum(1 << RANDOMIZE_GROUPS.index(group) for group in groups)
        native = parameter['native']
        rows.append(f'    {{{real(policy.get("min", native["min"]))}, {real(policy.get("max", native["max"]))}, '
                    f'{mask}u, {str(policy.get("audible", False)).lower()}}}')
    data = ('extern "C" const slate_parameter_randomize slate_parameter_randomize_entries[SLATE_PARAMETER_COUNT] = {\n' +
            ',\n'.join(rows) + '\n};')
    return ids, data
