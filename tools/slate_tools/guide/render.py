# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Assemble user guides and focused topic sheets from docs/user and print to PDF."""

from dataclasses import dataclass
import html
import os
import re
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

from slate_tools.common.files import read_json, write_bytes
from slate_tools.common.paths import BUILD, DISTR, ROOT
from slate_tools.guide import catalog
from slate_tools.guide.markdown import inline, render, slug

GUIDE_DIRECTORY = ROOT / "docs" / "user"
METADATA = GUIDE_DIRECTORY / "guide.json"
STYLESHEET = GUIDE_DIRECTORY / "guide.css"
HTML_OUTPUT = BUILD / "guide" / "Slate-Quickstart.html"
PDF_OUTPUT = DISTR / "docs" / "Slate-Quickstart.pdf"
BROWSER_ENVIRONMENT = "SLATE_BROWSER"
BROWSER_TIMEOUT_SECONDS = 180
PDF_SIGNATURE = b"%PDF-"
CONTENTS_LEVELS = (1, 2)
UNSET_MARK = "to be set at release"
ANCHOR_LINK = re.compile(r'<a href="([0-9][0-9]-[^"#]+\.md)#([^"]+)">(.*?)</a>')
WINDOWS_BROWSER_PATTERNS = (
    "Microsoft/EdgeCore/*/msedge.exe", "Microsoft/Edge/Application/msedge.exe",
    "Google/Chrome/Application/chrome.exe", "Chromium/Application/chrome.exe",
)
BROWSER_COMMANDS = ("msedge", "microsoft-edge", "google-chrome", "google-chrome-stable", "chromium", "chromium-browser")


@dataclass(frozen=True)
class DocumentSpec:
    key: str
    subtitle: str
    filename: str
    chapters: tuple[str, ...] | None


DOCUMENTS = (
    DocumentSpec("quickstart", "Quickstart Guide", "Slate-Quickstart.pdf",
                 ("01-overview.md", "02-setup.md", "03-first-10-minutes.md", "34-developer.md")),
    DocumentSpec("manual", "User Manual", "Slate-Manual.pdf", None),
    DocumentSpec("signal-chain", "Signal Chain", "Slate-Signal-Chain.pdf", ("05-signal-chain.md",)),
    DocumentSpec("sequencer-modulation", "Sequencer, Euclidean & Modulation",
                 "Slate-Sequencer-and-Modulation.pdf", ("06-sequencing.md", "15-modulation.md")),
    DocumentSpec("desktop-tools", "Desktop Tools", "Slate-Desktop-Tools.pdf", ("07-desktop-tools.md",)),
    DocumentSpec("engine-sub", "SUB Engine", "Slate-Engine-SUB.pdf", ("10-sub.md",)),
    DocumentSpec("engine-acid", "Acid Engine", "Slate-Engine-Acid.pdf", ("11-acid.md",)),
    DocumentSpec("engine-wavetable", "Wavetable Engine", "Slate-Engine-Wavetable.pdf", ("12-wavetable.md",)),
    DocumentSpec("engine-fm", "FM Engine", "Slate-Engine-FM.pdf", ("13-fm.md",)),
    DocumentSpec("engine-kick", "Kick Engine", "Slate-Engine-Kick.pdf", ("14-kick.md",)),
)
DOCUMENTS_BY_KEY = {spec.key: spec for spec in DOCUMENTS}


def find_browser():
    override = os.environ.get(BROWSER_ENVIRONMENT)
    if override:
        if not Path(override).is_file():
            raise RuntimeError(f"{BROWSER_ENVIRONMENT} names a missing file: {override}")
        return Path(override)
    for command in BROWSER_COMMANDS:
        found = shutil.which(command)
        if found:
            return Path(found)
    if os.name == "nt":
        for variable in ("ProgramFiles(x86)", "ProgramFiles", "LOCALAPPDATA"):
            base = os.environ.get(variable)
            for pattern in WINDOWS_BROWSER_PATTERNS if base else ():
                match = sorted(Path(base).glob(pattern))
                if match:
                    return match[-1]
    raise RuntimeError(f"no Chromium-based browser found; install Edge, Chrome or Chromium or set {BROWSER_ENVIRONMENT}")


def _all_sources():
    sources = sorted(GUIDE_DIRECTORY.glob("[0-9][0-9]-*.md"))
    if not sources:
        raise RuntimeError(f"no guide sources in {GUIDE_DIRECTORY.relative_to(ROOT).as_posix()}")
    return sources


def _sources_for(spec: DocumentSpec):
    if spec.chapters is None:
        return _all_sources()
    paths = [GUIDE_DIRECTORY / name for name in spec.chapters]
    missing = [path.name for path in paths if not path.is_file()]
    if missing:
        raise RuntimeError(f"missing guide source(s) for {spec.key}: {', '.join(missing)}")
    return paths


def _contents(headings):
    entries = [f'<li class="level-{heading.level}"><a href="#{heading.identifier}">{inline(heading.text)}</a></li>'
               for heading in headings if heading.level in CONTENTS_LEVELS]
    return '<nav class="contents"><h1 class="contents-title">Contents</h1><ul>' + "".join(entries) + "</ul></nav>"


def _cover(metadata, subtitle):
    version = html.escape(metadata["version"]) if metadata["version"] else UNSET_MARK
    downloads = "".join(f'<li>{html.escape(item["label"])}: {html.escape(item["url"]) if item["url"] else UNSET_MARK}</li>'
                        for item in metadata["downloads"])
    return (f'<section class="cover"><h1 class="cover-title">{html.escape(metadata["title"])}</h1>'
            f'<p class="cover-subtitle">{html.escape(subtitle)}</p>'
            f'<dl class="cover-facts"><dt>Version</dt><dd>{version}</dd></dl>'
            f'<ul class="cover-downloads">{downloads}</ul>'
            f'<p class="cover-legal">{html.escape(metadata["legal"])}</p></section>')


def _resolve_links(chapter, targets, all_targets):
    def resolve(match):
        key = (match.group(1), match.group(2))
        if key not in all_targets:
            raise ValueError(f"guide link {match.group(1)}#{match.group(2)} has no heading")
        if key in targets:
            return f'<a href="#{targets[key]}">{match.group(3)}</a>'
        return f'<span class="xref">{match.group(3)}</span>'

    return ANCHOR_LINK.sub(resolve, chapter)


def _render_chapters(sources, generators):
    chapters, headings, used, targets = [], [], {}, {}
    for source in sources:
        body, found = render(source.read_text(encoding="utf-8"), GUIDE_DIRECTORY, generators, used)
        chapters.append((source.name, body))
        headings.extend(found)
        for heading in found:
            targets.setdefault((source.name, slug(heading.text)), heading.identifier)
    return chapters, headings, targets


def _footer_rule(title, subtitle):
    label = f"{title} {subtitle}".replace("\\", "\\\\").replace('"', '\\"')
    return f'@page {{ @bottom-left {{ content: "{label}"; }} }}'


def _assemble_spec(spec: DocumentSpec, metadata, generators, all_targets):
    sources = _sources_for(spec)
    rendered, headings, targets = _render_chapters(sources, generators)
    chapters = [f'<section class="chapter">{_resolve_links(body, targets, all_targets)}</section>'
                for _, body in rendered]
    toc = _contents(headings) if len(sources) > 1 else ""
    footer_css = _footer_rule(metadata["title"], spec.subtitle)
    document = (f'<!DOCTYPE html><html lang="en"><head><meta charset="utf-8">'
                f'<title>{html.escape(metadata["title"])} — {html.escape(spec.subtitle)}</title>'
                f'<style>{STYLESHEET.read_text(encoding="utf-8")}\n{footer_css}</style>'
                f'</head><body>{_cover(metadata, spec.subtitle)}{toc}{"".join(chapters)}</body></html>')
    return document, headings, metadata


def assemble(doc_key="quickstart"):
    if doc_key not in DOCUMENTS_BY_KEY:
        raise ValueError(f"unknown guide document {doc_key!r}")
    metadata = read_json(METADATA)
    generators = catalog.generators()
    _, _, all_targets = _render_chapters(_all_sources(), generators)
    return _assemble_spec(DOCUMENTS_BY_KEY[doc_key], metadata, generators, all_targets)


def unset_fields(metadata):
    return [name for name in ("version",) if not metadata[name]] + \
        [item["label"] for item in metadata["downloads"] if not item["url"]]


def print_pdf(html_path, pdf_path):
    browser = find_browser()
    pdf_path.parent.mkdir(parents=True, exist_ok=True)
    pdf_path.unlink(missing_ok=True)
    with tempfile.TemporaryDirectory(prefix="slate-guide-profile-") as profile:
        command = [str(browser), "--headless=new", "--disable-gpu", "--no-first-run", "--no-pdf-header-footer",
                   "--export-tagged-pdf", "--generate-pdf-document-outline", f"--user-data-dir={profile}",
                   f"--print-to-pdf={pdf_path}", html_path.as_uri()]
        result = subprocess.run(command, capture_output=True, timeout=BROWSER_TIMEOUT_SECONDS, check=False)
    if not pdf_path.is_file() or not pdf_path.read_bytes().startswith(PDF_SIGNATURE):
        raise RuntimeError(f"{browser.name} produced no PDF (exit {result.returncode}): "
                           f"{result.stderr.decode('utf-8', 'replace')[-400:]}")


def _write_document(spec: DocumentSpec, metadata, generators, all_targets, *, warn_unset: bool):
    document, headings, _ = _assemble_spec(spec, metadata, generators, all_targets)
    html_path = HTML_OUTPUT if spec.key == "quickstart" else HTML_OUTPUT.parent / f"{Path(spec.filename).stem}.html"
    pdf_path = PDF_OUTPUT if spec.key == "quickstart" else DISTR / "docs" / spec.filename
    html_path.parent.mkdir(parents=True, exist_ok=True)
    write_bytes(html_path, document.encode("utf-8"))
    print_pdf(html_path, pdf_path)
    print(f"PASS guide: {pdf_path.relative_to(ROOT).as_posix()} {pdf_path.stat().st_size:,} bytes, "
          f"{len([h for h in headings if h.level == 1])} chapters")
    if warn_unset:
        pending = unset_fields(metadata)
        if pending:
            print(f"WARN guide: unset release fields: {', '.join(pending)}", file=sys.stderr)
    return pdf_path


def build(doc_key="quickstart"):
    if doc_key not in DOCUMENTS_BY_KEY:
        raise ValueError(f"unknown guide document {doc_key!r}")
    metadata = read_json(METADATA)
    generators = catalog.generators()
    _, _, all_targets = _render_chapters(_all_sources(), generators)
    return _write_document(DOCUMENTS_BY_KEY[doc_key], metadata, generators, all_targets, warn_unset=True)


def build_all():
    metadata = read_json(METADATA)
    generators = catalog.generators()
    _, _, all_targets = _render_chapters(_all_sources(), generators)
    outputs = [_write_document(spec, metadata, generators, all_targets, warn_unset=False) for spec in DOCUMENTS]
    pending = unset_fields(metadata)
    if pending:
        print(f"WARN guide: unset release fields: {', '.join(pending)}", file=sys.stderr)
    return outputs
