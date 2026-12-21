# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Check documentation tooling-retention and link rules."""

from slate_tools.common.documentation_policy import document_violations, link_violations


def run():
    rejected = (
        ("Run `build/hardware/capture.py` with the Timing image.",),
        ("Extract `build/reaper.lua` and run it.",),
        ("Open [the project](artifacts/qualification/test.rpp) in REAPER.",),
    )
    for (text,) in rejected:
        if not document_violations("fixture.md", text):
            raise RuntimeError(f"disposable tooling instruction was accepted: {text}")

    accepted = (
        "Run `tools/qualify.py` and save the result under `artifacts/take/result.json`.",
        "The maintained project is [here](tests/fixtures/reaper/campaign.rpp).",
    )
    for text in accepted:
        if document_violations("fixture.md", text):
            raise RuntimeError(f"result or maintained-source reference was rejected: {text}")

    print("PASS documentation rejects disposable tooling instructions and permits output paths")
    _links()


def _links():
    documents = {
        "docs/a.md": (
            "# Title\n\n## Bank and mip transitions\n\n## Repeat\n\n## Repeat\n\n"
            "[ok](b.md#target-heading) [self](#repeat-1) [spaced](My%20Doc.md) "
            "[`code`](../tools/run.py) [web](https://example.com/x.md#none) "
            "[heading](#bank-and-mip-transitions)\n"
            "`[ignored](missing.md)`\n```\n[fenced](missing.md)\n```\n"
        ),
        "docs/b.md": "# Intro\n\n### `Target` heading\n",
        "docs/My Doc.md": "",
    }
    present = set(documents) | {"tools/run.py"}
    if link_violations(documents, present.__contains__):
        raise RuntimeError("valid relative links were rejected")

    documents["docs/a.md"] = (
        "[file](gone.md)\n[anchor](b.md#old-heading)\n[self](#missing)\n"
        "[escape](../../outside.md)\n[tool](../tools/gone.py)\n"
        "[result](../build/take/result.json)\n[capture](../artifacts/take.wav)\n"
    )
    found = [(line, reason) for _, line, _, reason in link_violations(documents, present.__contains__)]
    expected = [(1, "missing file"), (2, "missing anchor"), (3, "missing anchor"),
                (4, "missing file"), (5, "missing file"), (6, "disposable output"), (7, "disposable output")]
    if found != expected:
        raise RuntimeError(f"broken links were not reported exactly: {found}")

    print("PASS documentation rejects links to missing files, heading anchors and disposable output")
