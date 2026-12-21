# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Assemble the user guide from docs/user and print it to PDF with a Chromium-based browser."""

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
FILE_LINK = re.compile(r'href="([0-9][0-9]-[^"#]+\.md)#([^"]+)"')
WINDOWS_BROWSER_PATTERNS = (
    "Microsoft/EdgeCore/*/msedge.exe", "Microsoft/Edge/Application/msedge.exe",
    "Google/Chrome/Application/chrome.exe", "Chromium/Application/chrome.exe",
)
BROWSER_COMMANDS = ("msedge", "microsoft-edge", "google-chrome", "google-chrome-stable", "chromium", "chromium-browser")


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


def _sources():
    sources = sorted(GUIDE_DIRECTORY.glob("[0-9][0-9]-*.md"))
    if not sources:
        raise RuntimeError(f"no guide sources in {GUIDE_DIRECTORY.relative_to(ROOT).as_posix()}")
    return sources


def _contents(headings):
    entries = [f'<li class="level-{heading.level}"><a href="#{heading.identifier}">{inline(heading.text)}</a></li>'
               for heading in headings if heading.level in CONTENTS_LEVELS]
    return '<nav class="contents"><h1 class="contents-title">Contents</h1><ul>' + "".join(entries) + "</ul></nav>"


def _cover(metadata):
    version = html.escape(metadata["version"]) if metadata["version"] else UNSET_MARK
    downloads = "".join(f'<li>{html.escape(item["label"])}: {html.escape(item["url"]) if item["url"] else UNSET_MARK}</li>'
                        for item in metadata["downloads"])
    return (f'<section class="cover"><h1 class="cover-title">{html.escape(metadata["title"])}</h1>'
            f'<p class="cover-subtitle">{html.escape(metadata["subtitle"])}</p>'
            f'<dl class="cover-facts"><dt>Version</dt><dd>{version}</dd></dl>'
            f'<ul class="cover-downloads">{downloads}</ul>'
            f'<p class="cover-legal">{html.escape(metadata["legal"])}</p></section>')


def _resolve_links(chapter, targets):
    def resolve(match):
        key = (match.group(1), match.group(2))
        if key not in targets:
            raise ValueError(f"guide link {match.group(1)}#{match.group(2)} has no heading")
        return f'href="#{targets[key]}"'
    return FILE_LINK.sub(resolve, chapter)


def assemble():
    metadata = read_json(METADATA)
    generators = catalog.generators()
    chapters, headings, used, targets = [], [], {}, {}
    for source in _sources():
        body, found = render(source.read_text(encoding="utf-8"), GUIDE_DIRECTORY, generators, used)
        chapters.append(f'<section class="chapter">{body}</section>')
        headings.extend(found)
        for heading in found:
            targets.setdefault((source.name, slug(heading.text)), heading.identifier)
    chapters = [_resolve_links(chapter, targets) for chapter in chapters]
    document = (f'<!DOCTYPE html><html lang="en"><head><meta charset="utf-8">'
                f'<title>{html.escape(metadata["title"])}</title><style>{STYLESHEET.read_text(encoding="utf-8")}</style>'
                f'</head><body>{_cover(metadata)}{_contents(headings)}{"".join(chapters)}</body></html>')
    return document, headings, metadata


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


def build():
    document, headings, metadata = assemble()
    HTML_OUTPUT.parent.mkdir(parents=True, exist_ok=True)
    write_bytes(HTML_OUTPUT, document.encode("utf-8"))
    print_pdf(HTML_OUTPUT, PDF_OUTPUT)
    print(f"PASS guide: {PDF_OUTPUT.relative_to(ROOT).as_posix()} {PDF_OUTPUT.stat().st_size:,} bytes, "
          f"{len([h for h in headings if h.level == 1])} chapters")
    pending = unset_fields(metadata)
    if pending:
        print(f"WARN guide: unset release fields: {', '.join(pending)}", file=sys.stderr)
    return PDF_OUTPUT
