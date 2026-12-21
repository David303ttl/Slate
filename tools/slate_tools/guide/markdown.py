# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Markdown subset to HTML for the user guide: headings, lists, tables, code, quotes, figures and generated blocks."""

from dataclasses import dataclass
import html
from pathlib import Path
import re

GENERATE_DIRECTIVE = re.compile(r"<!--\s*@generate\s+(\S+)(?:\s+(.*?))?\s*-->$")
PAGE_BREAK_DIRECTIVE = re.compile(r"<!--\s*@pagebreak\s*-->$")
RAW_HTML_MARK = "<!--html-->"
HEADING = re.compile(r"(#{1,4})\s+(.*?)\s*#*$")
FENCE = re.compile(r"```")
BULLET = re.compile(r"(\s*)[-*]\s+(.*)")
ORDERED = re.compile(r"(\s*)\d+\.\s+(.*)")
TABLE_RULE = re.compile(r"\|?\s*:?-{3,}:?\s*(\|\s*:?-{3,}:?\s*)*\|?$")
FIGURE = re.compile(r"!\[([^\]]*)\]\(([^)\s]+)\)$")
CALLOUT = re.compile(r"\*\*(Note|Warning|Tip)\*\*", re.IGNORECASE)
CODE_SPAN = re.compile(r"`([^`]+)`")
BOLD = re.compile(r"\*\*(.+?)\*\*")
ITALIC = re.compile(r"(?<![\w*])\*([^*\s][^*]*?)\*(?![\w*])")
LINK = re.compile(r"\[([^\]]+)\]\(([^)\s]+)\)")
LIST_INDENT_SPACES = 2
SVG_PROLOG = re.compile(r"^\s*(<\?xml[^>]*\?>\s*)?", re.S)


@dataclass(frozen=True)
class Heading:
    level: int
    identifier: str
    text: str


def slug(text):
    return re.sub(r"[^\w\- ]", "", text.lower()).strip().replace(" ", "-")


def inline(text):
    spans = []

    def keep(match):
        spans.append(f"<code>{html.escape(match.group(1), quote=False)}</code>")
        return f"\x00{len(spans) - 1}\x00"

    text = CODE_SPAN.sub(keep, text)
    text = html.escape(text, quote=False)
    text = BOLD.sub(r"<strong>\1</strong>", text)
    text = ITALIC.sub(r"<em>\1</em>", text)
    text = LINK.sub(lambda match: f'<a href="{html.escape(match.group(2), quote=True)}">{match.group(1)}</a>', text)
    return re.sub(r"\x00(\d+)\x00", lambda match: spans[int(match.group(1))], text)


def _cells(row):
    row = row.strip()
    row = row[1:] if row.startswith("|") else row
    row = row[:-1] if row.endswith("|") and not row.endswith("\\|") else row
    return [cell.strip().replace("\\|", "|") for cell in re.split(r"(?<!\\)\|", row)]


def _alignment(rule_cell):
    right, left = rule_cell.endswith(":"), rule_cell.startswith(":")
    return "right" if right and not left else "center" if right and left else ""


def _table(lines):
    head, rule, *body = lines
    aligns = [_alignment(cell) for cell in _cells(rule)]

    def row(cells, tag):
        cells = cells + [""] * (len(aligns) - len(cells))
        return "<tr>" + "".join(
            f'<{tag}{f" class={chr(34)}{align}{chr(34)}" if align else ""}>{inline(cell)}</{tag}>'
            for cell, align in zip(cells, aligns)) + "</tr>"

    return ("<table><thead>" + row(_cells(head), "th") + "</thead><tbody>"
            + "".join(row(_cells(line), "td") for line in body) + "</tbody></table>")


def _list(items):
    out, stack = [], []
    for indent, text, item_ordered in items:
        depth = indent // LIST_INDENT_SPACES
        while len(stack) > depth + 1:
            out.append(f"</li></{stack.pop()}>")
        if len(stack) == depth + 1:
            out.append("</li>")
        elif len(stack) <= depth:
            stack.append("ol" if item_ordered else "ul")
            out.append(f"<{stack[-1]}>")
        out.append(f"<li>{inline(text)}")
    while stack:
        out.append(f"</li></{stack.pop()}>")
    return "".join(out)


def _figure(alt, target, base):
    path = (base / target).resolve()
    if not path.is_file():
        raise ValueError(f"figure {target} not found")
    svg = SVG_PROLOG.sub("", path.read_text(encoding="utf-8"), count=1)
    return f"<figure>{svg}<figcaption>{inline(alt)}</figcaption></figure>"


def render(text, base: Path, generators, used=None):
    """Return (html, headings). `generators` maps a directive name to a callable returning Markdown or marked raw HTML."""
    lines = text.splitlines()
    output, headings = [], []
    used = {} if used is None else used
    index = 0

    def block(markdown):
        if markdown.startswith(RAW_HTML_MARK):
            output.append(markdown[len(RAW_HTML_MARK):])
            return
        inner, inner_headings = render(markdown, base, generators, used)
        output.append(inner)
        headings.extend(inner_headings)

    while index < len(lines):
        line = lines[index]
        stripped = line.strip()
        if not stripped:
            index += 1
            continue
        directive = GENERATE_DIRECTIVE.match(stripped)
        if directive:
            name, argument = directive.group(1), directive.group(2) or ""
            if name not in generators:
                raise ValueError(f"unknown generated block {name!r}")
            block(generators[name](*argument.split()))
            index += 1
            continue
        if PAGE_BREAK_DIRECTIVE.match(stripped):
            output.append('<div class="page-break"></div>')
            index += 1
            continue
        if FENCE.match(stripped):
            code = []
            index += 1
            while index < len(lines) and not FENCE.match(lines[index].strip()):
                code.append(lines[index])
                index += 1
            index += 1
            output.append("<pre>" + html.escape("\n".join(code), quote=False) + "</pre>")
            continue
        heading = HEADING.match(stripped)
        if heading:
            level, title = len(heading.group(1)), heading.group(2)
            base_id = slug(re.sub(r"[`*]", "", title))
            count = used.get(base_id, 0)
            used[base_id] = count + 1
            identifier = base_id if count == 0 else f"{base_id}-{count}"
            headings.append(Heading(level, identifier, re.sub(r"[`*]", "", title)))
            output.append(f'<h{level} id="{identifier}">{inline(title)}</h{level}>')
            index += 1
            continue
        figure = FIGURE.match(stripped)
        if figure:
            output.append(_figure(figure.group(1), figure.group(2), base))
            index += 1
            continue
        if "|" in stripped and index + 1 < len(lines) and TABLE_RULE.match(lines[index + 1].strip()):
            table = [stripped, lines[index + 1].strip()]
            index += 2
            while index < len(lines) and "|" in lines[index] and lines[index].strip():
                table.append(lines[index].strip())
                index += 1
            output.append(_table(table))
            continue
        if stripped.startswith(">"):
            quote = []
            while index < len(lines) and lines[index].strip().startswith(">"):
                quote.append(lines[index].strip()[1:].strip())
                index += 1
            body = " ".join(quote)
            kind = CALLOUT.match(body)
            css = f' class="callout {kind.group(1).lower()}"' if kind else ""
            output.append(f"<blockquote{css}>{inline(body)}</blockquote>")
            continue
        if BULLET.match(line) or ORDERED.match(line):
            items = []
            while index < len(lines) and lines[index].strip():
                match = BULLET.match(lines[index]) or ORDERED.match(lines[index])
                if match:
                    items.append((len(match.group(1)), match.group(2), bool(ORDERED.match(lines[index]))))
                else:
                    last = items[-1]
                    items[-1] = (last[0], last[1] + " " + lines[index].strip(), last[2])
                index += 1
            output.append(_list(items))
            continue
        paragraph = []
        while index < len(lines) and lines[index].strip() and not _starts_block(lines, index):
            paragraph.append(lines[index].strip())
            index += 1
        output.append(f"<p>{inline(' '.join(paragraph))}</p>")
    return "\n".join(output), headings


def _starts_block(lines, index):
    stripped = lines[index].strip()
    return bool(HEADING.match(stripped) or FENCE.match(stripped) or BULLET.match(lines[index])
                or ORDERED.match(lines[index]) or stripped.startswith(">")
                or GENERATE_DIRECTIVE.match(stripped) or PAGE_BREAK_DIRECTIVE.match(stripped)
                or FIGURE.match(stripped))
