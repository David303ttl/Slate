# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Regression checks for the user guide sources, generators and Markdown converter."""

from __future__ import annotations

from pathlib import Path
import re

from slate_tools.common.paths import ROOT
from slate_tools.guide import catalog, fm_graph, render
from slate_tools.guide.markdown import GENERATE_DIRECTIVE, render as render_markdown

GUIDE_SOURCES = ROOT / "docs" / "user"
LINK = re.compile(r"\]\(([^)\s]+)\)")
FIGURE_FILES = frozenset(path.name for path in (GUIDE_SOURCES / "figures").glob("*.svg"))
FM_ALGORITHM_COUNT = 34
ENGINE_COUNT = 5


def _sources():
    return sorted(GUIDE_SOURCES.glob("[0-9][0-9]-*.md"))


def _test_links_and_directives():
    generators = catalog.generators()
    for source in _sources():
        text = source.read_text(encoding="utf-8")
        for target in LINK.findall(text):
            if target.startswith("figures/"):
                if Path(target).name not in FIGURE_FILES:
                    raise RuntimeError(f"{source.name}: figure {target} is missing")
        for line in text.splitlines():
            match = GENERATE_DIRECTIVE.match(line.strip())
            if match and match.group(1) not in generators:
                raise RuntimeError(f"{source.name}: unknown generator {match.group(1)}")

    for spec in render.DOCUMENTS:
        document, headings, metadata = render.assemble(spec.key)
        pending = render.unset_fields(metadata)
        if pending:
            raise RuntimeError(f"guide metadata has unset release fields: {', '.join(pending)}")
        identifiers = {heading.identifier for heading in headings}
        for target in re.findall(r'href="#([^"]+)"', document):
            if target not in identifiers:
                raise RuntimeError(f"{spec.key}: rendered anchor #{target} has no heading")
        if re.search(r'href="[^"#]+\.md', document):
            raise RuntimeError(f"{spec.key}: unresolved markdown link in HTML output")
        if spec.key in ("manual", "signal-chain", "sequencer-modulation",
                        "engine-sub", "engine-acid", "engine-wavetable", "engine-fm", "engine-kick"):
            if "<svg" not in document:
                raise RuntimeError(f"{spec.key}: guide renders no figures")
        if spec.key == "manual" and len([h for h in headings if h.level == 1]) != len(_sources()):
            raise RuntimeError("manual does not include every chapter source")


def _test_fm_graphs():
    entries = fm_graph.algorithms()
    if len(entries) != FM_ALGORITHM_COUNT:
        raise RuntimeError(f"expected {FM_ALGORITHM_COUNT} FM algorithms, found {len(entries)}")
    fm_graph.validate(entries)
    drawn = fm_graph.gallery(entries, False) + fm_graph.gallery(entries, True)
    if drawn.count("<svg") != FM_ALGORITHM_COUNT:
        raise RuntimeError("FM gallery does not draw every algorithm")


def _test_generated_tables():
    midi_map = catalog._midi()
    if not catalog.cc("shared").count("\n") or not catalog.nrpn("shared").count("\n"):
        raise RuntimeError("shared CC or NRPN table is empty")
    for engine in catalog.engines():
        if not catalog.nrpn(engine).count("\n") or not catalog.fields(engine).count("\n"):
            raise RuntimeError(f"{engine} reference table is empty")
    if sum(len(names) * instances for _, _, names, instances in catalog._layout_blocks()) != len(midi_map["nrpn"]):
        raise RuntimeError("NRPN address map does not cover every NRPN route")
    groups = set(catalog._parameters()["midi_groups"])
    if groups != set(catalog.MIDI_GROUP_TRAFFIC):
        raise RuntimeError("MIDI group descriptions differ from the canonical groups")
    commands = set(catalog._wire()["commands"])
    if commands != set(catalog.SYSEX_COMMAND_PURPOSE):
        raise RuntimeError("SysEx command descriptions differ from wire.json")
    if len(midi_map["supported_engines"]) != ENGINE_COUNT or len(catalog.engines()) != ENGINE_COUNT:
        raise RuntimeError("engine list differs between parameters and MIDI map")
    if not catalog.factory_patterns().count("\n"):
        raise RuntimeError("factory pattern table is empty")
    wavetable_cc = catalog.cc("wavetable")
    if "OSC1 Frame" not in wavetable_cc or "OSC2 Frame" not in wavetable_cc:
        raise RuntimeError("wavetable CC table does not distinguish OSC1 and OSC2")


def _test_converter():
    generators = {"table": lambda: "| A | B |\n|---|---:|\n| 1 | 2 |", "raw": lambda: "<!--html--><p>raw</p>"}
    text = ("# One\n\n## Two\n\n## Two\n\n1. first\n2. second\n\n- bullet `code`\n\n"
            "> **Note** careful\n\n<!-- @generate table -->\n\n<!-- @generate raw -->\n")
    document, headings = render_markdown(text, GUIDE_SOURCES, generators)
    identifiers = [heading.identifier for heading in headings]
    if identifiers != ["one", "two", "two-1"]:
        raise RuntimeError(f"heading identifiers {identifiers}")
    for fragment in ("<ol>", "<ul>", "<code>code</code>", "<table>", "<p>raw</p>", "callout"):
        if fragment not in document:
            raise RuntimeError(f"converter output lacks {fragment}")


def run():
    _test_converter()
    _test_fm_graphs()
    _test_links_and_directives()
    _test_generated_tables()
    print("PASS guide sources resolve, FM graphs match their masks and generators cover the canonical definitions")
