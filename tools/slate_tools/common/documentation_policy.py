# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Reject tracked documentation that sources tooling from disposable output or links to missing targets."""

import posixpath
import re
import subprocess
from urllib.parse import unquote

from slate_tools.common.paths import ROOT

_STORAGE_PATH = re.compile(
    r"(?i)(?<![\w./\\])(?:\.{1,2}[/\\])*?(?:build|artifacts)[/\\][^\s`<>\"')\]]+"
)
_TOOL_FILE = re.compile(
    r"(?i)\.(?:pyw?|lua|ps1|psm1|rpp|rpp-bak|sh|bat|cmd|js|vbs|rb|pl|c|h|cpp|hpp|cmake|mid|midi|tsv)$"
)
_TOOL_REFERENCE = re.compile(
    r"(?i)(?<![\w])(?:[.\w-]+[/\\])*[\w.-]+\.(?:pyw?|lua|ps1|psm1|rpp|rpp-bak|sh|bat|cmd|js|vbs|rb|pl|c|h|cpp|hpp|cmake|mid|midi|tsv)"
)
_OUTPUT_DIRECTORIES = frozenset(("build", "artifacts"))
_FENCE = re.compile(r"^\s*(?:```|~~~)")
_HEADING = re.compile(r"^#{1,6}\s+(.*?)(?:\s+#+)?\s*$")
_CODE_SPAN = re.compile(r"`+([^`\n]*)`+")
_LINK = re.compile(r"(?<!!)\[[^\]]*\]\(<?([^)\s>]+)>?(?:\s+\"[^\"]*\")?\)")
_LINK_TEXT = re.compile(r"\[([^\]]*)\]\([^)]*\)")
_URI_SCHEME = re.compile(r"^[a-z][a-z0-9+.-]*:", re.IGNORECASE)
_ACTION = re.compile(
    r"(?i)\b(?:run|execute|extract|copy|launch|invoke|open|save|use|import|load|compile|build)\b"
)


def document_violations(path, text):
    """Return line-numbered disposable-tooling instructions in one document."""
    violations = []
    lines = text.splitlines()
    paragraph = []
    paragraph_start = 1

    def inspect():
        if not paragraph:
            return
        content = " ".join(line.strip() for line in paragraph)
        storage_tools = []
        for match in _STORAGE_PATH.finditer(content):
            candidate = match.group(0).rstrip(".,;:!?)]")
            if _TOOL_FILE.search(candidate):
                storage_tools.append(candidate)
        if not storage_tools:
            return
        action_text = _STORAGE_PATH.sub(" ", content)
        action_text = _TOOL_REFERENCE.sub(" ", action_text)
        if not _ACTION.search(action_text):
            return
        violations.append(dict(path=path, line=paragraph_start, targets=storage_tools))

    for number, line in enumerate(lines, 1):
        if not line.strip():
            inspect()
            paragraph = []
            paragraph_start = number + 1
        else:
            if not paragraph:
                paragraph_start = number
            paragraph.append(line)
    inspect()
    return violations


def _prose_lines(text):
    """Yield (line number, line) outside fenced code blocks."""
    fenced = False
    for number, line in enumerate(text.splitlines(), 1):
        if _FENCE.match(line):
            fenced = not fenced
        elif not fenced:
            yield number, line


def heading_anchors(text):
    """Return the GitHub heading anchors of one Markdown document."""
    anchors = set()
    seen = {}
    for _, line in _prose_lines(text):
        heading = _HEADING.match(line)
        if not heading:
            continue
        title = _LINK_TEXT.sub(r"\1", heading.group(1))
        title = _CODE_SPAN.sub(r"\1", title).strip().lower()
        anchor = re.sub(r"[^\w\- ]", "", title).replace(" ", "-")
        count = seen.get(anchor, 0)
        seen[anchor] = count + 1
        anchors.add(anchor if count == 0 else f"{anchor}-{count}")
    return anchors


def link_violations(documents, exists):
    """Return (path, line, target, reason) for broken relative links and links into disposable output.

    `documents` maps repository-relative Markdown paths to text; `exists` tells
    whether a repository-relative path of any type is present.
    """
    anchors = {}
    violations = []
    for relative, text in documents.items():
        for number, line in _prose_lines(text):
            for match in _LINK.finditer(_CODE_SPAN.sub("x", line)):
                target = match.group(1)
                if _URI_SCHEME.match(target):
                    continue
                file_part, _, fragment = target.partition("#")
                if file_part:
                    resolved = posixpath.normpath(
                        posixpath.join(posixpath.dirname(relative), unquote(file_part)))
                else:
                    resolved = relative
                if resolved.split("/", 1)[0] in _OUTPUT_DIRECTORIES:
                    violations.append((relative, number, target, "disposable output"))
                elif resolved.startswith("..") or not exists(resolved):
                    violations.append((relative, number, target, "missing file"))
                elif fragment and resolved in documents:
                    if resolved not in anchors:
                        anchors[resolved] = heading_anchors(documents[resolved])
                    if unquote(fragment).lower() not in anchors[resolved]:
                        violations.append((relative, number, target, "missing anchor"))
    return violations


def tracked_markdown(root=ROOT):
    """List tracked Markdown paths without reading ignored or generated documents."""
    result = subprocess.run(
        ["git", "-C", str(root), "ls-files", "-z", "--", "*.md"],
        check=True, capture_output=True,
    )
    return tuple(path.decode("utf-8") for path in result.stdout.split(b"\0") if path)


def check(root=ROOT):
    """Fail on disposable-tooling instructions and on links to missing files or anchors."""
    root = root.resolve()
    violations = []
    documents = {}
    for relative in tracked_markdown(root):
        path = root / relative
        if not path.is_file():
            continue  # Deleted in the working tree and not yet committed.
        documents[relative] = path.read_text(encoding="utf-8")
        violations.extend(document_violations(relative, documents[relative]))
    if violations:
        details = "; ".join(
            f"{item['path']}:{item['line']} ({', '.join(item['targets'])})"
            for item in violations
        )
        raise RuntimeError(
            "tracked documentation must keep reusable tooling and fixtures in source "
            "directories; disposable build/artifacts reference: " + details
        )
    broken = link_violations(documents, lambda relative: (root / relative).exists())
    if broken:
        raise RuntimeError("tracked documentation has broken or disposable-output links: " + "; ".join(
            f"{path}:{line} ({target}: {reason})" for path, line, target, reason in broken))
    print("PASS tracked documentation tooling-retention and link policy")
