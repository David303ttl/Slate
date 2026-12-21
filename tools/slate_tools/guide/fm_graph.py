# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""FM algorithm routing graphs drawn from the generated algorithm masks."""

import html

from slate_tools.common.files import read_json
from slate_tools.common.paths import ROOT
from slate_tools.generation.fm_algorithms import DEFINITION, OPERATORS, map_edges

VIEW_WIDTH = 240
NODE_WIDTH = 46
NODE_HEIGHT = 26
MARGIN_X = 14
MARGIN_Y = 8
ROW_GAP = 8
SKIP_BASE = 22
SKIP_PITCH = 9
DELAY_BASE = 26
DELAY_PITCH = 8
ARROW_LENGTH = 7
ARROW_HALF_WIDTH = 3.5
STROKE = "#1c2733"
CARRIER_FILL = "#cfe0ef"
MODULATOR_FILL = "#ffffff"


def algorithms():
    entries = read_json(ROOT / DEFINITION)["algorithms"]
    return [dict(label=f"A{index:02d}", title=entry["title"], name=entry["name"],
                 immediate=_mask_edges(entry["immediate"]), delayed=_mask_edges(entry["delayed"]),
                 map=entry["map"]) for index, entry in enumerate(entries, 1)]


def _mask_edges(masks):
    return {(source, target) for source in range(OPERATORS) for target in range(OPERATORS)
            if masks[source] >> target & 1}


def validate(entries):
    for entry in entries:
        drawn_immediate, drawn_delayed = map_edges(entry["name"], entry["map"])
        if drawn_immediate != entry["immediate"] or drawn_delayed != entry["delayed"]:
            raise ValueError(f"FM algorithm {entry['label']} masks differ from its panel map")


def carriers(entry):
    sources = {source for source, _ in entry["immediate"] | entry["delayed"]}
    return [op for op in range(OPERATORS) if op not in sources]


def twin(entry, entries):
    if not entry["delayed"]:
        return None
    return next((other["label"] for other in entries
                 if not other["delayed"] and other["immediate"] == entry["immediate"]), None)


def _depths(entry):
    depth = {}

    def reach(op):
        if op not in depth:
            depth[op] = max((reach(target) + 1 for source, target in entry["immediate"] if source == op), default=0)
        return depth[op]

    return {op: reach(op) for op in range(OPERATORS)}


def _layout(entry):
    """Return per-operator top-left corners and column indices; operators without routes share one row."""
    depth = _depths(entry)
    deepest = max(depth.values())
    if deepest == 0:
        step = (VIEW_WIDTH - 2 * MARGIN_X - NODE_WIDTH) / (OPERATORS - 1)
        return {op: (MARGIN_X + op * step, 0.0) for op in range(OPERATORS)}, {op: op for op in range(OPERATORS)}, 1
    members_by_column = {}
    for op in range(OPERATORS):
        members_by_column.setdefault(deepest - depth[op], []).append(op)
    rows = max(len(members) for members in members_by_column.values())
    lane = rows * (NODE_HEIGHT + ROW_GAP) - ROW_GAP
    step = (VIEW_WIDTH - 2 * MARGIN_X - NODE_WIDTH) / deepest
    corners, columns = {}, {}
    for column, members in members_by_column.items():
        used = len(members) * (NODE_HEIGHT + ROW_GAP) - ROW_GAP
        for row, op in enumerate(sorted(members)):
            corners[op] = (MARGIN_X + column * step, (lane - used) / 2 + row * (NODE_HEIGHT + ROW_GAP))
            columns[op] = column
    return corners, columns, rows


def _arrow(x, y, direction):
    if direction == "right":
        points = [(x, y), (x - ARROW_LENGTH, y - ARROW_HALF_WIDTH), (x - ARROW_LENGTH, y + ARROW_HALF_WIDTH)]
    elif direction == "down":
        points = [(x, y), (x - ARROW_HALF_WIDTH, y - ARROW_LENGTH), (x + ARROW_HALF_WIDTH, y - ARROW_LENGTH)]
    else:
        points = [(x, y), (x - ARROW_HALF_WIDTH, y + ARROW_LENGTH), (x + ARROW_HALF_WIDTH, y + ARROW_LENGTH)]
    return f'<polygon points="{" ".join(f"{px:.1f},{py:.1f}" for px, py in points)}" fill="{STROKE}"/>'


def _blocked_below(op, corners):
    x, y = corners[op]
    return any(other != op and abs(cx - x) < NODE_WIDTH and cy > y for other, (cx, cy) in corners.items())


def _arc(start, end, rise, dashed, arrow_direction):
    (sx, sy), (tx, ty) = start, end
    reach_start, reach_end = (-rise, -rise) if arrow_direction == "down" else (rise, rise)
    tip = ty - ARROW_LENGTH if arrow_direction == "down" else ty + ARROW_LENGTH
    dash = ' stroke-dasharray="4 3"' if dashed else ""
    return (f'<path d="M{sx:.1f},{sy:.1f} C{sx:.1f},{sy + reach_start:.1f} {tx:.1f},{ty + reach_end:.1f} '
            f'{tx:.1f},{tip:.1f}" fill="none" stroke="{STROKE}" stroke-width="1.4"{dash}/>'
            + _arrow(tx, ty, arrow_direction))


def svg(entry):
    corners, columns, rows = _layout(entry)
    immediate_above = [edge for edge in sorted(entry["immediate"]) if columns[edge[1]] - columns[edge[0]] > 1]
    delayed_above, delayed_below = [], []
    for edge in sorted(entry["delayed"]):
        blocked = _blocked_below(edge[0], corners) or _blocked_below(edge[1], corners)
        (delayed_above if blocked else delayed_below).append(edge)
    above = immediate_above + delayed_above
    top = MARGIN_Y + (SKIP_BASE + SKIP_PITCH * (len(above) - 1) if above else 0)
    lane = rows * (NODE_HEIGHT + ROW_GAP) - ROW_GAP
    bottom = MARGIN_Y + (DELAY_BASE + DELAY_PITCH * (len(delayed_below) - 1) if delayed_below else 0)
    corners = {op: (x, y + top) for op, (x, y) in corners.items()}
    terminal = set(carriers(entry))
    parts = [f'<svg class="algorithm" viewBox="0 0 {VIEW_WIDTH} {top + lane + bottom:.0f}" role="img" '
             f'aria-label="{html.escape(entry["label"] + " " + entry["title"])}">']

    def top_centre(op):
        return corners[op][0] + NODE_WIDTH / 2, corners[op][1]

    def bottom_centre(op):
        return corners[op][0] + NODE_WIDTH / 2, corners[op][1] + NODE_HEIGHT

    for source, target in sorted(entry["immediate"]):
        if (source, target) in immediate_above:
            rise = SKIP_BASE + SKIP_PITCH * above.index((source, target))
            parts.append(_arc(top_centre(source), top_centre(target), rise, False, "down"))
            continue
        sx, sy = corners[source][0] + NODE_WIDTH, corners[source][1] + NODE_HEIGHT / 2
        tx, ty = corners[target][0], corners[target][1] + NODE_HEIGHT / 2
        reach = (tx - sx) / 2
        parts.append(f'<path d="M{sx:.1f},{sy:.1f} C{sx + reach:.1f},{sy:.1f} {tx - reach:.1f},{ty:.1f} '
                     f'{tx - ARROW_LENGTH:.1f},{ty:.1f}" fill="none" stroke="{STROKE}" stroke-width="1.4"/>')
        parts.append(_arrow(tx, ty, "right"))
    for source, target in delayed_above:
        rise = SKIP_BASE + SKIP_PITCH * above.index((source, target))
        parts.append(_arc(top_centre(source), top_centre(target), rise, True, "down"))
    for level, (source, target) in enumerate(delayed_below):
        start, end = bottom_centre(source), bottom_centre(target)
        parts.append(_arc(start, end, DELAY_BASE + DELAY_PITCH * level, True, "up"))
    for op, (x, y) in corners.items():
        fill = CARRIER_FILL if op in terminal else MODULATOR_FILL
        parts.append(f'<rect x="{x:.1f}" y="{y:.1f}" width="{NODE_WIDTH}" height="{NODE_HEIGHT}" rx="5" '
                     f'fill="{fill}" stroke="{STROKE}" stroke-width="1.4"/>')
        parts.append(f'<text x="{x + NODE_WIDTH / 2:.1f}" y="{y + NODE_HEIGHT / 2 + 4.5:.1f}" text-anchor="middle" '
                     f'font-size="13" font-weight="600" fill="{STROKE}">OP{op + 1}</text>')
    parts.append("</svg>")
    return "".join(parts)


def _route_text(entry):
    immediate = " ".join(f"{s + 1}→{t + 1}" for s, t in sorted(entry["immediate"])) or "no routes"
    delayed = " ".join(f"{s + 1}⇢{t + 1}" for s, t in sorted(entry["delayed"]))
    return immediate + (f" · delayed {delayed}" if delayed else "")


def gallery(entries, cyclic):
    selected = [entry for entry in entries if bool(entry["delayed"]) == cyclic]
    cells = []
    for entry in selected:
        notes = [f"Carrier only: {', '.join(f'OP{op + 1}' for op in carriers(entry))}"] if carriers(entry) else []
        if twin(entry, entries):
            notes.append(f"Immediate twin: {twin(entry, entries)}")
        cells.append(
            f'<div class="algorithm-cell">{svg(entry)}<div class="algorithm-caption">'
            f'<strong>{entry["label"]} {html.escape(entry["title"])}</strong>'
            f'<span>{html.escape(_route_text(entry))}</span>'
            f'<span>{html.escape(" · ".join(notes))}</span></div></div>')
    return '<div class="algorithm-grid">' + "".join(cells) + "</div>"
