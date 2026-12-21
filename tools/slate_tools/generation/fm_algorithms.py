# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""FM algorithm catalog: routing masks, stepped groups and front-panel topology maps."""

from pathlib import Path
import re

from slate_tools.common.files import read_json
from slate_tools.common.licensing import licensed_artifacts
from slate_tools.common.paths import ROOT

DEFINITION = Path('definitions/dsp/fm_algorithms.json')
HEADER = Path('firmware/generated/dsp/fm_algorithms.h')
SCHEMA_VERSION = 1
OPERATORS = 4
MAXIMUM_ALGORITHMS = 64
MAXIMUM_TITLE_CHARACTERS = 11
MAP_ROWS = 3
MAP_COLUMNS = 20
NAME = re.compile(r'[a-z][a-z0-9_]*\Z')
DIGITS = {str(op + 1): op for op in range(OPERATORS)}
NORTH, EAST, SOUTH, WEST = (-1, 0), (0, 1), (1, 0), (0, -1)
OPPOSITE = {NORTH: SOUTH, SOUTH: NORTH, EAST: WEST, WEST: EAST}
ALL_SIDES = frozenset((NORTH, EAST, SOUTH, WEST))
FORWARD_WIRES = {'-': {WEST, EAST}, '|': {NORTH, SOUTH}, '+': ALL_SIDES}
DELAYED_WIRES = {'=': {WEST, EAST}, ':': {NORTH, SOUTH}, '*': ALL_SIDES}
ARROWHEADS = {'>': EAST, '<': WEST, '^': NORTH, 'v': SOUTH}


def _cells(algorithm):
    rows = algorithm['map']
    if type(rows) is not list or len(rows) != MAP_ROWS or \
            any(type(row) is not str or len(row) > MAP_COLUMNS for row in rows):
        raise ValueError(f"FM algorithms: {algorithm['name']} map must be {MAP_ROWS} rows of <= {MAP_COLUMNS} cells")
    return [row.ljust(MAP_COLUMNS) for row in rows]


def _sides(cell):
    if cell in FORWARD_WIRES:
        return FORWARD_WIRES[cell]
    if cell in DELAYED_WIRES:
        return DELAYED_WIRES[cell]
    return ALL_SIDES - {ARROWHEADS[cell]}


def map_edges(name, rows):
    """Parse a drawing into (immediate, delayed) edge sets of zero-based (source, destination) pairs."""
    at = {}
    digits = {}
    for r, row in enumerate(rows):
        for c, cell in enumerate(row):
            if cell == ' ':
                continue
            if cell in DIGITS:
                if cell in digits:
                    raise ValueError(f'FM algorithms: {name} map repeats operator {cell}')
                digits[cell] = (r, c)
            elif cell not in FORWARD_WIRES and cell not in DELAYED_WIRES and cell not in ARROWHEADS:
                raise ValueError(f'FM algorithms: {name} map has stray character {cell!r}')
            at[(r, c)] = cell
    if set(digits) != set(DIGITS):
        raise ValueError(f'FM algorithms: {name} map must show each operator once')

    def neighbour(position, side):
        return (position[0] + side[0], position[1] + side[1])

    wires = {position for position, cell in at.items() if cell not in DIGITS}
    seen = set()
    edges = {False: set(), True: set()}
    for start in sorted(wires):
        if start in seen:
            continue
        net, pending = set(), [start]
        while pending:
            position = pending.pop()
            if position in net:
                continue
            net.add(position)
            for side in _sides(at[position]):
                other = neighbour(position, side)
                if other in wires and OPPOSITE[side] in _sides(at[other]):
                    pending.append(other)
        seen |= net
        kinds = {at[p] in DELAYED_WIRES for p in net if at[p] not in ARROWHEADS}
        if len(kinds) != 1:
            raise ValueError(f'FM algorithms: {name} map net must be one wire kind')
        delayed = kinds.pop()
        sources, destinations = set(), set()
        for position in net:
            cell = at[position]
            if cell in ARROWHEADS:
                target = at.get(neighbour(position, ARROWHEADS[cell]))
                if target not in DIGITS:
                    raise ValueError(f'FM algorithms: {name} map arrowhead must point at an operator')
                destinations.add(DIGITS[target])
            for side in _sides(cell):
                touched = at.get(neighbour(position, side))
                if touched in DIGITS:
                    if cell in ARROWHEADS:
                        raise ValueError(f'FM algorithms: {name} map arrowhead side touches an operator')
                    sources.add(DIGITS[touched])
        if not sources or not destinations:
            raise ValueError(f'FM algorithms: {name} map net needs a source and a destination')
        for edge in ((s, d) for s in sorted(sources) for d in sorted(destinations)):
            if edge[0] == edge[1] or edge in edges[False] or edge in edges[True]:
                raise ValueError(f'FM algorithms: {name} map draws a self or duplicate edge')
            edges[delayed].add(edge)
    return edges[False], edges[True]


def _mask_edges(masks):
    return {(source, destination) for source, mask in enumerate(masks)
            for destination in range(OPERATORS) if mask >> destination & 1}


def stepped_groups(immediate, delayed):
    """Strongly connected operator sets of more than one operator, as (first, last) ranges."""
    reach = [[source == destination or (source, destination) in immediate | delayed
              for destination in range(OPERATORS)] for source in range(OPERATORS)]
    for middle in range(OPERATORS):
        for source in range(OPERATORS):
            for destination in range(OPERATORS):
                reach[source][destination] |= reach[source][middle] and reach[middle][destination]
    groups = []
    for op in range(OPERATORS):
        members = [other for other in range(OPERATORS) if reach[op][other] and reach[other][op]]
        if len(members) > 1 and members[0] == op:
            if members != list(range(members[0], members[-1] + 1)):
                raise ValueError('FM algorithms: stepped group must be a contiguous operator range')
            groups.append((members[0], members[-1]))
    return groups


def validate_algorithm(algorithm):
    name = algorithm.get('name')
    if set(algorithm) != {'name', 'title', 'immediate', 'delayed', 'map'} or type(name) is not str or \
            NAME.fullmatch(name) is None:
        raise ValueError(f'FM algorithms: invalid fields for {name}')
    title = algorithm['title']
    if type(title) is not str or not 0 < len(title) <= MAXIMUM_TITLE_CHARACTERS or \
            not all(' ' <= character <= '}' and character != '\\' for character in title):
        raise ValueError(f'FM algorithms: {name} title must be 1..{MAXIMUM_TITLE_CHARACTERS} display characters')
    for field in ('immediate', 'delayed'):
        masks = algorithm[field]
        if type(masks) is not list or len(masks) != OPERATORS or \
                any(type(mask) is not int or not 0 <= mask < 1 << OPERATORS for mask in masks):
            raise ValueError(f'FM algorithms: {name} {field} masks')
    immediate = _mask_edges(algorithm['immediate'])
    delayed = _mask_edges(algorithm['delayed'])
    if any(destination <= source for source, destination in immediate):
        raise ValueError(f'FM algorithms: {name} immediate routes must ascend')
    if any(destination >= source for source, destination in delayed):
        raise ValueError(f'FM algorithms: {name} delayed routes must descend')
    if immediate & delayed:
        raise ValueError(f'FM algorithms: {name} route is both immediate and delayed')
    groups = stepped_groups(immediate, delayed)
    for source, destination in delayed:
        if not any(first <= destination and source <= last for first, last in groups):
            raise ValueError(f'FM algorithms: {name} delayed route must close a cycle')
    for first, last in groups:
        inside = {(source, destination) for source, destination in immediate
                  if first <= source <= last and first <= destination <= last}
        if inside != {(op, op + 1) for op in range(first, last)} or \
                {edge for edge in delayed if first <= edge[0] <= last} != {(last, first)}:
            raise ValueError(f'FM algorithms: {name} stepped group must be a ring')
    if map_edges(name, _cells(algorithm)) != (immediate, delayed):
        raise ValueError(f'FM algorithms: {name} map does not match its routes')
    return groups


def load(root=ROOT):
    data = read_json(root / DEFINITION)
    if set(data) != {'schema_version', 'algorithms'} or data['schema_version'] != SCHEMA_VERSION:
        raise ValueError('FM algorithms: schema fields')
    algorithms = data['algorithms']
    if type(algorithms) is not list or not 0 < len(algorithms) <= MAXIMUM_ALGORITHMS:
        raise ValueError('FM algorithms: catalog size')
    names, titles = set(), set()
    for algorithm in algorithms:
        algorithm['groups'] = validate_algorithm(algorithm)
        if algorithm['name'] in names or algorithm['title'] in titles:
            raise ValueError('FM algorithms: duplicate name or title')
        names.add(algorithm['name'])
        titles.add(algorithm['title'])
    return algorithms


def routes(algorithms):
    """Every (source, destination) route of the catalog, one-based, forward routes first."""
    edges = {edge for algorithm in algorithms
             for edge in _mask_edges(algorithm['immediate']) | _mask_edges(algorithm['delayed'])}
    return sorted(((source + 1, destination + 1) for source, destination in edges),
                  key=lambda edge: (edge[1] < edge[0], edge))


def route_parameter(source, destination):
    return f'engine.fm.route_{source}_{destination}'


def check_route_parameters(parameters, root=ROOT):
    """Route depth parameters exist exactly for the catalog's routes."""
    expected = {route_parameter(*edge) for edge in routes(load(root))}
    fields = [p for p in parameters if p['name'].startswith('engine.fm.route_')]
    present = {field['name'] for field in fields}
    if present != expected:
        raise ValueError(f'FM algorithms: route parameters differ from catalog routes: {sorted(present ^ expected)}')
    if len(fields) != len(present):
        raise ValueError('FM algorithms: duplicate route depth')
    for field in fields:
        source, destination = field['name'].split('_')[-2:]
        label = f'{source}>{destination}' if source < destination else f'{destination}<{source}'
        mod = field['modulation']
        if (field['engines'] != ['fm'] or field['display']['compact_label'] != label or
                mod.get('token') != f'FM_R{source}{destination}' or not mod.get('destination') or
                mod.get('kind') != 'additive' or mod.get('domain') != 'bipolar' or mod.get('law') != 'linear' or
                field['type'] != 'continuous' or field['native'] != fields[0]['native'] or
                field['law'] != fields[0]['law'] or field['law']['kind'] != 'linear' or
                field['native']['min'] != -field['native']['max'] or any(field['defaults'].values()) or
                not field['midi']['nrpn'] or field['persistence'] !=
                {'enabled': True, 'codec': 'float32', 'scope': 'timbre_sound'}):
            raise ValueError(f"FM algorithms: inconsistent route depth {field['name']}")


def label(index):
    return f'A{index + 1:02d}'


def choices(root=ROOT):
    """Parameter choice catalog owned by the algorithm definition."""
    return [{'name': algorithm['name'], 'label': label(index), 'nrpn_code': index}
            for index, algorithm in enumerate(load(root))]


def _string(text):
    return '"' + text.replace('"', '\\"') + '"'


def algorithm_routes(algorithm, catalog_routes):
    """Indices into the catalog route table of the routes one algorithm uses, in table order."""
    edges = _mask_edges(algorithm['immediate']) | _mask_edges(algorithm['delayed'])
    return [index for index, (source, destination) in enumerate(catalog_routes)
            if (source - 1, destination - 1) in edges]


def render(algorithms):
    catalog_routes = routes(algorithms)
    used = [algorithm_routes(algorithm, catalog_routes) for algorithm in algorithms]
    capacity = max(len(indices) for indices in used)
    rows = []
    for index, algorithm in enumerate(algorithms):
        group_last = list(range(OPERATORS))
        for first, last in algorithm['groups']:
            for op in range(first, last + 1):
                group_last[op] = last
        masks = ', '.join(str(mask) for mask in algorithm['immediate'])
        delayed = ', '.join(str(mask) for mask in algorithm['delayed'])
        last = ', '.join(str(op) for op in group_last)
        drawing = ', '.join(_string(row) for row in _cells(algorithm))
        route_list = ', '.join(str(route) for route in used[index]) or '0'
        rows.append(f"    {{{{{masks}}}, {{{delayed}}}, {{{last}}}, {len(used[index])}, {{{route_list}}},\n"
                    f"     {_string(algorithm['title'])}, {{{drawing}}}}}, /* {label(index)} {algorithm['name']} */")
    def macro(prefix, edge):
        return prefix + route_parameter(*edge).upper().replace('.', '_')
    route_rows = ',\n'.join(
        f'    {{{source - 1}, {destination - 1}, {macro("SLATE_ENGINE_PARAMETER_FM_", (source, destination))}, '
        f'{macro("SLATE_PARAMETER_", (source, destination))}}}' for source, destination in catalog_routes)
    cases = '\n'.join(f'    case {macro("SLATE_PARAMETER_", edge)}: return &fm_route_fields[{index}];'
                      for index, edge in enumerate(catalog_routes))
    source = f'''/* Generated from {DEFINITION.as_posix()}. Do not edit. */
#ifndef SLATE_GENERATED_FM_ALGORITHMS_H
#define SLATE_GENERATED_FM_ALGORITHMS_H
#include <cstdint>
#include "parameters.h"
namespace slate {{
constexpr uint8_t fm_operator_count = {OPERATORS};
constexpr uint8_t fm_algorithm_count = {len(algorithms)};
/* Distinct routes used by the catalog; each has one depth parameter. */
constexpr uint8_t fm_route_count = {len(catalog_routes)};
/* Most routes any one algorithm uses. */
constexpr uint8_t fm_algorithm_route_capacity = {capacity};
constexpr uint8_t fm_algorithm_title_characters = {MAXIMUM_TITLE_CHARACTERS};
constexpr uint8_t fm_algorithm_map_rows = {MAP_ROWS};
constexpr uint8_t fm_algorithm_map_columns = {MAP_COLUMNS};
/* Bit d of destinations[m] routes operator m into operator d in the same sample (d > m);
 * bit d of delayed[m] routes the mean of m's two previous drives into d (d < m).
 * group_last[m] is the last operator of m's stepped (cyclic) group, or m for block rendering.
 * routes[0, route_count) index fm_route_fields in table order. */
struct FmAlgorithm {{
    uint8_t destinations[fm_operator_count];
    uint8_t delayed[fm_operator_count];
    uint8_t group_last[fm_operator_count];
    uint8_t route_count;
    uint8_t routes[fm_algorithm_route_capacity];
    char title[fm_algorithm_title_characters + 1];
    char map[fm_algorithm_map_rows][fm_algorithm_map_columns + 1];
}};
/* Route depth parameter by zero-based source and destination: engine-local value index and global ID. */
struct FmRouteField {{
    uint8_t source;
    uint8_t destination;
    uint16_t value;
    uint16_t parameter;
}};
inline constexpr FmRouteField fm_route_fields[fm_route_count] = {{
{route_rows}
}};
inline constexpr const FmRouteField* fm_route_field(uint16_t parameter) {{
    switch (parameter) {{
{cases}
    default: return nullptr;
    }}
}}
inline constexpr FmAlgorithm fm_algorithms[fm_algorithm_count] = {{
{chr(10).join(rows)}
}};
}}
#endif
'''
    return licensed_artifacts({HEADER: source.encode()})
