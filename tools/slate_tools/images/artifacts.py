# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Stable user-facing locations for inspected production images."""

import re

from slate_tools.common.paths import DISTR, ROOT
from slate_tools.common.files import read_json, write_json, sha256_bytes
from slate_tools.images import sanitization

IMAGE_DIRECTORIES = {"application": DISTR / "firmware", "bootloader": DISTR / "bootloader"}
INTERNAL_PROGRAMMING_NAMES = {"application": "slate_application.developer.bin", "bootloader": "slate_bootloader.bin"}
IMAGE_LABELS = {"application": "slate_firmware", "bootloader": "slate_bootloader"}
VERSION_DEFINITION = ROOT / "definitions/build/image_versions.json"


def version(owner):
    versions = read_json(VERSION_DEFINITION)
    if owner not in IMAGE_LABELS:
        raise ValueError(f"unknown production image {owner!r}")
    value = versions.get(owner) if isinstance(versions, dict) else None
    if not isinstance(value, str) or re.fullmatch(r"[0-9]+\.[0-9]+", value) is None:
        raise ValueError(f"{owner} image version must be a numeric major.minor string")
    return value


def image_stem(owner):
    return IMAGE_LABELS[owner] + "_v" + version(owner)


def image_directory(owner, *, timing=False):
    directory = IMAGE_DIRECTORIES[owner]
    return directory / "timing" if timing else directory


def inspection(owner, *, timing=False):
    return read_json(image_directory(owner, timing=timing) / "inspection.json")


def programming_path(owner, *, timing=False):
    return image_directory(owner, timing=timing) / (image_stem(owner) + ".bin")


def publish(build_directory, reports, *, timing=False):
    for report in reports:
        owner = report["image"]
        directory = image_directory(owner, timing=timing)
        directory.mkdir(parents=True, exist_ok=True)
        names = [(INTERNAL_PROGRAMMING_NAMES[owner],
                  programming_path(owner, timing=timing))]
        names.extend((f"slate_{owner}.{suffix}", directory / (image_stem(owner) + "." + suffix))
                     for suffix in ("elf", "map"))
        prepared = []
        for source, target in names:
            data = (build_directory / source).read_bytes()
            if target.suffix == ".map":
                data = sanitization.root_relative_map(data.decode("utf-8")).encode("utf-8")
            else:
                sanitization.require_clean_binary(data)
            prepared.append((target, data))
        for target, data in prepared:
            target.write_bytes(data)
        published = dict(report)
        published["linked_artifact_sha256"] = published.pop("sha256")
        published["published_sha256"] = {target.name: sha256_bytes(data) for target, data in prepared}
        published["programming_file"] = programming_path(
            owner, timing=timing).name
        write_json(directory / "inspection.json", published)
        print(f"Inspected {owner} image: "
              f"{programming_path(owner, timing=timing).relative_to(ROOT)}")
