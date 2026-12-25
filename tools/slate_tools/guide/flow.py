# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Signal-flow diagrams drawn as inline SVG."""

import html

from slate_tools.guide.markdown import RAW_HTML_MARK

INK = "#1c2733"
SOURCE_FILL = "#ffffff"
STAGE_FILL = "#eef2f6"
OUTPUT_FILL = "#cfe0ef"
FONT_SIZE = 11
DISPLAY_SCALE = 0.9
SUBTITLE_SIZE = 9
CHARACTER_WIDTH = 6.4
SUBTITLE_CHARACTER_WIDTH = 5.2
BOX_HEIGHT = 40
BOX_PADDING = 18
MINIMUM_BOX_WIDTH = 64
BOX_GAP = 26
ROW_GAP = 14
MARGIN = 12
ARROW = 5
DIRECT_DROP = 26
DIRECT_CAPTION = "Direct lane (bypasses Utility, low-pass and Drive)"

STAGES = {
    "utility": ("Utility", "window"),
    "lowpass": ("Low-pass", "resonant"),
    "drive": ("Drive", ""),
    "amp": ("AMP/VCA", "soft knee"),
}
KERNEL = ("Level and Mute", "timbre bus")

FLOWS = {
    "sub": dict(
        sources=[("Saw", ""), ("Pulse", "width"), ("Noise", ""), ("Sub", "divided, 5 shapes")],
        direct=3, stages=["utility", "lowpass", "drive", "amp"]),
    "acid": dict(
        sources=[("Saw / square", "shaper")],
        direct=None, stages=["lowpass:Low-pass|Diode18", "drive", "amp:AMP/VCA|Accent gain"]),
    "wavetable": dict(
        sources=[("OSC1", "bank, position, warp"), ("OSC2", "bank, position, warp"), ("SUB osc", "")],
        edges=[(1, 0, "FM")], direct=2, stages=["utility", "lowpass", "drive", "amp"]),
    "fm": dict(
        sources=[("OP1 to OP4", "algorithm, feedback")],
        direct=None, stages=["utility", "lowpass", "drive", "amp:AMP/VCA|open role"]),
    "kick": dict(
        sources=[("Click", "beater, noise"), ("Punch", "pitch sweep"), ("Body", "to Body HP")],
        direct=2, stages=["utility", "lowpass", "drive", "amp:AMP/VCA|open role"]),
}

TIMBRE_STAGES = ["Source", "Utility", "Low-pass", "Drive", "AMP/VCA", "Timbre Level", "Mute"]
OUTPUT_STAGES = [("MIX or SPLIT", "A+B or A left, B right"), ("Master", "output gain"),
                 ("Output Safety", "clamp ±1"), ("DAC and USB Audio", "48 kHz")]


def _width(title, subtitle):
    return max(MINIMUM_BOX_WIDTH, CHARACTER_WIDTH * len(title) + BOX_PADDING,
               SUBTITLE_CHARACTER_WIDTH * len(subtitle) + BOX_PADDING)


def _box(x, y, width, title, subtitle, fill):
    center = x + width / 2
    text = (f'<text x="{center:.1f}" y="{y + (17 if subtitle else 25):.1f}" text-anchor="middle" '
            f'font-size="{FONT_SIZE}" font-weight="600">{html.escape(title)}</text>')
    if subtitle:
        text += (f'<text x="{center:.1f}" y="{y + 31:.1f}" text-anchor="middle" font-size="{SUBTITLE_SIZE}" '
                 f'fill="#4a5865">{html.escape(subtitle)}</text>')
    return (f'<rect x="{x:.1f}" y="{y:.1f}" width="{width:.1f}" height="{BOX_HEIGHT}" rx="4" fill="{fill}" '
            f'stroke="{INK}" stroke-width="1"/>{text}')


def _arrow(x1, y1, x2, y2, dashed=False):
    dash = ' stroke-dasharray="4 3"' if dashed else ""
    head = (f'<polygon points="{x2:.1f},{y2:.1f} {x2 - ARROW * 1.6:.1f},{y2 - ARROW / 1.6:.1f} '
            f'{x2 - ARROW * 1.6:.1f},{y2 + ARROW / 1.6:.1f}" fill="{INK}"/>')
    return f'<line x1="{x1:.1f}" y1="{y1:.1f}" x2="{x2 - ARROW:.1f}" y2="{y2:.1f}" stroke="{INK}"{dash}/>' + head


def _down_arrow(x, y1, y2):
    return (f'<line x1="{x}" y1="{y1}" x2="{x}" y2="{y2 - ARROW}" stroke="{INK}"/>'
            f'<polygon points="{x},{y2} {x - ARROW / 1.6:.1f},{y2 - ARROW * 1.6:.1f} '
            f'{x + ARROW / 1.6:.1f},{y2 - ARROW * 1.6:.1f}" fill="{INK}"/>')


def _stage(entry):
    key, _, override = entry.partition(":")
    title, subtitle = STAGES[key]
    if override:
        title, _, subtitle = override.partition("|")
    return title, subtitle


def _svg(width, height, body, label):
    return (f'<svg class="flow" xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {width:.0f} {height:.0f}" style="width:{width * DISPLAY_SCALE:.0f}px" '
            f'role="img" aria-label="{html.escape(label)}" font-family="Segoe UI, Helvetica, Arial, sans-serif" '
            f'fill="{INK}">{body}</svg>')


def engine_flow(name):
    flow = FLOWS[name]
    sources, direct, edges = flow["sources"], flow["direct"], flow.get("edges", [])
    left = MARGIN + (22 if edges else 0)
    source_width = max(_width(*source) for source in sources)
    top = MARGIN
    centers = [top + index * (BOX_HEIGHT + ROW_GAP) + BOX_HEIGHT / 2 for index in range(len(sources))]
    span_bottom = centers[-1] + BOX_HEIGHT / 2
    chain_center = (centers[0] + centers[-1]) / 2
    chain_top = chain_center - BOX_HEIGHT / 2
    body = []
    for index, (title, subtitle) in enumerate(sources):
        body.append(_box(left, centers[index] - BOX_HEIGHT / 2, source_width, title, subtitle, SOURCE_FILL))
    for upper_index, lower_index, text in edges:
        xa = MARGIN + 8
        ya, yb = centers[upper_index], centers[lower_index]
        body.append(f'<path d="M {left:.1f} {ya:.1f} H {xa} V {yb:.1f} H {left - ARROW:.1f}" fill="none" stroke="{INK}"/>'
                    f'<polygon points="{left:.1f},{yb:.1f} {left - ARROW * 1.6:.1f},{yb - ARROW / 1.6:.1f} '
                    f'{left - ARROW * 1.6:.1f},{yb + ARROW / 1.6:.1f}" fill="{INK}"/>'
                    f'<text x="{xa - 3}" y="{(ya + yb) / 2:.1f}" font-size="{SUBTITLE_SIZE}" text-anchor="middle" '
                    f'transform="rotate(-90 {xa - 3} {(ya + yb) / 2:.1f})">{html.escape(text)}</text>')
    bus_x = left + source_width + 14
    if len(sources) > 1:
        body.append(f'<line x1="{bus_x}" y1="{centers[0]:.1f}" x2="{bus_x}" y2="{centers[-1]:.1f}" stroke="{INK}"/>')
    for center in centers:
        body.append(f'<line x1="{left + source_width:.1f}" y1="{center:.1f}" x2="{bus_x}" y2="{center:.1f}" stroke="{INK}"/>')
    x = bus_x
    previous_right = bus_x
    join_x = None
    chain = [_stage(entry) for entry in flow["stages"]] + [KERNEL]
    for index, (title, subtitle) in enumerate(chain):
        width = _width(title, subtitle)
        x = previous_right + BOX_GAP if index else bus_x + BOX_GAP
        fill = OUTPUT_FILL if index == len(chain) - 1 else STAGE_FILL
        body.append(_arrow(previous_right, chain_center, x, chain_center))
        body.append(_box(x, chain_top, width, title, subtitle, fill))
        if index == len(chain) - 2:
            join_x = x + width + BOX_GAP / 2
        previous_right = x + width
    height = span_bottom + MARGIN
    if direct is not None:
        drop = span_bottom + DIRECT_DROP
        body.append(f'<path d="M {left + source_width:.1f} {centers[direct]:.1f} H {left + source_width + 7:.1f} '
                    f'V {drop:.1f} H {join_x:.1f} V {chain_center + 1:.1f}" fill="none" stroke="{INK}" stroke-dasharray="4 3"/>'
                    f'<polygon points="{join_x:.1f},{chain_center + 1:.1f} {join_x - ARROW / 1.6:.1f},{chain_center + 1 + ARROW * 1.6:.1f} '
                    f'{join_x + ARROW / 1.6:.1f},{chain_center + 1 + ARROW * 1.6:.1f}" fill="{INK}"/>'
                    f'<text x="{(left + source_width + join_x) / 2:.1f}" y="{drop - 4:.1f}" font-size="{SUBTITLE_SIZE}" '
                    f'text-anchor="middle" fill="#4a5865">{html.escape(DIRECT_CAPTION)}</text>')
        height = drop + MARGIN
    return _svg(previous_right + MARGIN, height, "".join(body), f"{name} signal flow")


def synth_flow():
    box_width = 96
    step = box_width + BOX_GAP
    width = MARGIN * 2 + step * len(TIMBRE_STAGES) - BOX_GAP
    rows = []
    body = []
    for row, label in enumerate("AB"):
        y = MARGIN + row * (BOX_HEIGHT + ROW_GAP)
        rows.append(y + BOX_HEIGHT / 2)
        for index, title in enumerate(TIMBRE_STAGES):
            x = MARGIN + index * step
            display = f"{title} {label}" if index == 0 else title
            fill = SOURCE_FILL if index == 0 else (OUTPUT_FILL if index >= 5 else STAGE_FILL)
            body.append(_box(x, y, box_width, display, "", fill))
            if index:
                body.append(_arrow(x - BOX_GAP, y + BOX_HEIGHT / 2, x, y + BOX_HEIGHT / 2))
    bus_x = width - MARGIN / 2
    last_right = MARGIN + step * (len(TIMBRE_STAGES) - 1) + box_width
    for center in rows:
        body.append(f'<line x1="{last_right}" y1="{center}" x2="{bus_x}" y2="{center}" stroke="{INK}"/>')
    lower_y = MARGIN + 2 * (BOX_HEIGHT + ROW_GAP) + 18
    sizes = [max(_width(title, subtitle), 120) for title, subtitle in OUTPUT_STAGES]
    entry_x = MARGIN + sizes[0] / 2
    body.append(f'<path d="M {bus_x} {rows[0]} V {lower_y - 12} H {entry_x:.1f} V {lower_y - ARROW}" '
                f'fill="none" stroke="{INK}"/>')
    body.append(_down_arrow(entry_x, lower_y - ARROW - 1, lower_y))
    left = MARGIN
    for index, (title, subtitle) in enumerate(OUTPUT_STAGES):
        if index:
            body.append(_arrow(left - BOX_GAP, lower_y + BOX_HEIGHT / 2, left, lower_y + BOX_HEIGHT / 2))
        fill = OUTPUT_FILL if index == len(OUTPUT_STAGES) - 1 else STAGE_FILL
        body.append(_box(left, lower_y, sizes[index], title, subtitle, fill))
        left += sizes[index] + BOX_GAP
    return _svg(width, lower_y + BOX_HEIGHT + MARGIN, "".join(body), "whole-synth signal chain")


def _bus_group(body, x, centers, width, bus_x, target_x, target_y):
    if len(centers) > 1:
        body.append(f'<line x1="{bus_x:.1f}" y1="{centers[0]:.1f}" x2="{bus_x:.1f}" y2="{centers[-1]:.1f}" stroke="{INK}"/>')
    for center in centers:
        body.append(f'<line x1="{x + width:.1f}" y1="{center:.1f}" x2="{bus_x:.1f}" y2="{center:.1f}" stroke="{INK}"/>')
    body.append(_arrow(bus_x, target_y, target_x, target_y))


def sequencer_flow():
    inputs = [
        ("Clock & Loop", "24 PPQN, AUTO / 1–16 bar"),
        ("MIDI Note In", "play, root, NOTE trig"),
        ("Euclidean", "N steps, K pulses, COND"),
    ]
    modes = [
        ("OFF Mode", "direct MIDI notes"),
        ("LINEAR", "CLOCK / EUC / NOTE"),
        ("ACID / EUC D", "CLOCK or EUC pulses"),
    ]
    chain = [
        ("COND Gate", "EUC × pattern COND", STAGE_FILL),
        ("KEY & Scale", "OCT, SEMI, KEY, SCL", STAGE_FILL),
    ]
    outputs = [
        ("Voice & Mod", "pitch, gate, Slide, Accent"),
        ("MIDI Out", "DIN / USB notes, Clk, Transp"),
    ]
    in_w = max(_width(*item) for item in inputs)
    mode_w = max(_width(*item) for item in modes)
    centers = [MARGIN + index * (BOX_HEIGHT + ROW_GAP) + BOX_HEIGHT / 2 for index in range(3)]
    body = []
    for index, (title, subtitle) in enumerate(inputs):
        body.append(_box(MARGIN, centers[index] - BOX_HEIGHT / 2, in_w, title, subtitle, SOURCE_FILL))
    in_bus = MARGIN + in_w + 14
    mode_x = in_bus + BOX_GAP
    _bus_group(body, MARGIN, centers, in_w, in_bus, mode_x, centers[1])
    if len(centers) > 1:
        body.append(f'<line x1="{in_bus + 12:.1f}" y1="{centers[0]:.1f}" x2="{in_bus + 12:.1f}" y2="{centers[2]:.1f}" stroke="{INK}"/>')
        for cy in (centers[0], centers[2]):
            body.append(_arrow(in_bus + 12, cy, mode_x, cy))
        body.append(f'<line x1="{in_bus:.1f}" y1="{centers[1]:.1f}" x2="{in_bus + 12:.1f}" y2="{centers[1]:.1f}" stroke="{INK}"/>')
    for index, (title, subtitle) in enumerate(modes):
        body.append(_box(mode_x, centers[index] - BOX_HEIGHT / 2, mode_w, title, subtitle, STAGE_FILL))
    mode_bus = mode_x + mode_w + 14
    body.append(f'<line x1="{mode_bus:.1f}" y1="{centers[1]:.1f}" x2="{mode_bus:.1f}" y2="{centers[2]:.1f}" stroke="{INK}"/>')
    for cy in (centers[1], centers[2]):
        body.append(f'<line x1="{mode_x + mode_w:.1f}" y1="{cy:.1f}" x2="{mode_bus:.1f}" y2="{cy:.1f}" stroke="{INK}"/>')
    cond_x = mode_bus + BOX_GAP
    cond_w = _width(chain[0][0], chain[0][1])
    key_x = cond_x + cond_w + BOX_GAP
    key_w = _width(chain[1][0], chain[1][1])
    out_bus = key_x + key_w + 14
    out_x = out_bus + BOX_GAP
    out_w = max(_width(*item) for item in outputs)
    seq_y = (centers[1] + centers[2]) / 2
    out_centers = [seq_y - (BOX_HEIGHT + ROW_GAP) / 2, seq_y + (BOX_HEIGHT + ROW_GAP) / 2]
    body.append(_arrow(mode_bus, seq_y, cond_x, seq_y))
    body.append(_box(cond_x, seq_y - BOX_HEIGHT / 2, cond_w, *chain[0]))
    body.append(_arrow(cond_x + cond_w, seq_y, key_x, seq_y))
    body.append(_box(key_x, seq_y - BOX_HEIGHT / 2, key_w, *chain[1]))
    body.append(f'<path d="M {mode_x + mode_w:.1f} {centers[0]:.1f} H {key_x + key_w / 2:.1f} V {seq_y - BOX_HEIGHT / 2 - ARROW:.1f}" fill="none" stroke="{INK}"/>')
    body.append(_down_arrow(key_x + key_w / 2, seq_y - BOX_HEIGHT / 2 - ARROW - 1, seq_y - BOX_HEIGHT / 2))
    body.append(f'<line x1="{key_x + key_w:.1f}" y1="{seq_y:.1f}" x2="{out_bus:.1f}" y2="{seq_y:.1f}" stroke="{INK}"/>')
    body.append(f'<line x1="{out_bus:.1f}" y1="{out_centers[0]:.1f}" x2="{out_bus:.1f}" y2="{out_centers[1]:.1f}" stroke="{INK}"/>')
    for index, (title, subtitle) in enumerate(outputs):
        body.append(_arrow(out_bus, out_centers[index], out_x, out_centers[index]))
        body.append(_box(out_x, out_centers[index] - BOX_HEIGHT / 2, out_w, title, subtitle, OUTPUT_FILL))
    bottom = max(centers[-1] + BOX_HEIGHT / 2, out_centers[-1] + BOX_HEIGHT / 2)
    return _svg(out_x + out_w + MARGIN, bottom + MARGIN, "".join(body), "sequencer and trigger flow")


def modulation_flow():
    sources = [
        ("Clocked / Free", "LFO 1–3, MOD SEQ 1–16"),
        ("Articulation", "AMP, FILT, MOD1–2, VEL, KEY, RND"),
        ("Live MIDI", "Bend, Press, MW, Brth, Expr, CC A–D"),
    ]
    targets = [
        ("Engine & Pitch", "osc, ops, layers, slide/port"),
        ("Filter & Output", "Utility, LP, VCA, Level, LFO, SQ"),
        ("MORPH Amount", "blends A ↔ B (16 targets)"),
    ]
    src_w = max(_width(*item) for item in sources)
    tgt_w = max(_width(*item) for item in targets)
    routes_title, routes_sub = "8 MOD Routes", "source × depth [-1, +1]"
    comp_title, comp_sub = "Compile & Refresh", "max 16 dests, 2-block cycle"
    routes_w = _width(routes_title, routes_sub)
    comp_w = _width(comp_title, comp_sub)
    centers = [MARGIN + index * (BOX_HEIGHT + ROW_GAP) + BOX_HEIGHT / 2 for index in range(3)]
    body = []
    for index, (title, subtitle) in enumerate(sources):
        body.append(_box(MARGIN, centers[index] - BOX_HEIGHT / 2, src_w, title, subtitle, SOURCE_FILL))
    src_bus = MARGIN + src_w + 14
    routes_x = src_bus + BOX_GAP
    _bus_group(body, MARGIN, centers, src_w, src_bus, routes_x, centers[1])
    body.append(_box(routes_x, centers[1] - BOX_HEIGHT / 2, routes_w, routes_title, routes_sub, STAGE_FILL))
    comp_x = routes_x + routes_w + BOX_GAP
    body.append(_arrow(routes_x + routes_w, centers[1], comp_x, centers[1]))
    body.append(_box(comp_x, centers[1] - BOX_HEIGHT / 2, comp_w, comp_title, comp_sub, STAGE_FILL))
    out_bus = comp_x + comp_w + BOX_GAP
    tgt_x = out_bus + 14
    body.append(f'<line x1="{comp_x + comp_w:.1f}" y1="{centers[1]:.1f}" x2="{out_bus:.1f}" y2="{centers[1]:.1f}" stroke="{INK}"/>')
    body.append(f'<line x1="{out_bus:.1f}" y1="{centers[0]:.1f}" x2="{out_bus:.1f}" y2="{centers[-1]:.1f}" stroke="{INK}"/>')
    for index, (title, subtitle) in enumerate(targets):
        body.append(_arrow(out_bus, centers[index], tgt_x, centers[index]))
        body.append(_box(tgt_x, centers[index] - BOX_HEIGHT / 2, tgt_w, title, subtitle, OUTPUT_FILL))
    return _svg(tgt_x + tgt_w + MARGIN, centers[-1] + BOX_HEIGHT / 2 + MARGIN, "".join(body), "modulation routing flow")


def generate(name):
    if name == "synth":
        diagram = synth_flow()
    elif name == "sequencer":
        diagram = sequencer_flow()
    elif name == "modulation":
        diagram = modulation_flow()
    else:
        diagram = engine_flow(name)
    return RAW_HTML_MARK + f'<figure class="flow-figure">{diagram}</figure>'
