# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""USB wavetable bank format and generated firmware constants."""

import struct
from pathlib import Path

from slate_tools.common.files import read_json
from slate_tools.common.generated_artifacts import synchronize
from slate_tools.common.licensing import licensed_artifacts
from slate_tools.common.paths import ROOT
from slate_tools.common.text import ASCII_PRINTABLE_MINIMUM_CODEPOINT, ASCII_PRINTABLE_MAXIMUM_CODEPOINT
from slate_tools.generation import oscillator_waveforms

DEFINITION = Path("definitions/wavetables/format.json")
DIRECTORY = Path("firmware/generated/wavetables")
FORMAT = read_json(ROOT / DEFINITION)


def validate_definition(definition):
    """Reject definitions that cannot describe the bounded bank file."""
    if definition.get("magic") != "SLATEWT1" or definition.get("version") != 1:
        raise ValueError("wavetable format: magic and version")
    if (type(definition.get("initial_bank_id")) is not int or definition["initial_bank_id"] != 0
            or type(definition.get("max_banks")) is not int or definition["max_banks"] != 256
            or type(definition.get("pcm_sample_bytes")) is not int or definition["pcm_sample_bytes"] != 2):
        raise ValueError("wavetable format: bank numbering and PCM width")
    morph = definition.get("morph", {})
    single = definition.get("single", {})
    if (not isinstance(morph, dict) or not isinstance(single, dict)
            or type(morph.get("kind")) is not int or type(single.get("kind")) is not int
            or morph["kind"] == single["kind"] or not 1 <= morph["kind"] <= 255 or not 1 <= single["kind"] <= 255
            or type(morph.get("frames")) is not int or not 1 <= morph["frames"] <= 255
            or type(single.get("min_frames")) is not int or type(single.get("max_frames")) is not int
            or not 1 <= single["min_frames"] <= single["max_frames"] <= 255
            or type(morph.get("cycle_samples")) is not int or morph["cycle_samples"] < 1
            or type(single.get("cycle_samples")) is not int or single["cycle_samples"] < 1
            or type(morph.get("minimum_first_row")) is not int
            or type(single.get("minimum_first_row")) is not int):
        raise ValueError("wavetable format: invalid MORPH or SINGLE geometry")
    fields = definition.get("header", {})
    if (not isinstance(fields, dict) or not fields
            or any(not isinstance(name, str) or not isinstance(code, str) for name, code in fields.items())):
        raise ValueError("wavetable format: invalid header fields")
    try:
        header = struct.Struct("<" + "".join(fields.values()))
    except struct.error as error:
        raise ValueError("wavetable format: invalid header encoding") from error
    if header.size != 128:
        raise ValueError("wavetable format: header must be 128 bytes")
    rows = definition.get("rows", [])
    if (not isinstance(rows, list) or not rows
            or any(not isinstance(row, dict) or type(row.get("samples")) is not int or row["samples"] <= 0
                   for row in rows)
            or not 0 <= morph["minimum_first_row"] < len(rows)
            or not 0 <= single["minimum_first_row"] < len(rows)
            or any(rows[bank["minimum_first_row"]]["samples"] != bank["cycle_samples"]
                   for bank in (morph, single))):
        raise ValueError("wavetable format: mip row geometry")
    return header


HEADER = validate_definition(FORMAT)
HEADER_BYTES = HEADER.size
MAX_FRAMES = FORMAT["single"]["max_frames"]
MAX_CYCLE_SAMPLES = max(FORMAT["morph"]["cycle_samples"], FORMAT["single"]["cycle_samples"])
PCM_BYTES = FORMAT["pcm_sample_bytes"]


def stored_samples(start, end=None):
    """Samples per frame summed over the stored rows start..end."""
    return sum(row["samples"] for row in FORMAT["rows"][start:end])


MORPH_PCM_MAX_BYTES = FORMAT["morph"]["frames"] * stored_samples(FORMAT["morph"]["minimum_first_row"]) * PCM_BYTES
SINGLE_PCM_MAX_BYTES = stored_samples(FORMAT["single"]["minimum_first_row"]) * PCM_BYTES
FRAME_DIGEST_BYTES = struct.calcsize("<" + FORMAT["header"]["content_sha256"])
MAX_BANK_FILE_BYTES = HEADER_BYTES + MAX_FRAMES * (FRAME_DIGEST_BYTES + SINGLE_PCM_MAX_BYTES)


def bank_rows():
    """Return mip rows as (inclusive upper increment, samples per frame, highest harmonic)."""
    definition = oscillator_waveforms.load()
    rows = []
    for row in FORMAT["rows"]:
        shift = row.get("upper_increment_shift")
        upper = oscillator_waveforms.increment_limit(definition) if shift is None else 1 << shift
        rows.append((upper, row["samples"], oscillator_waveforms.harmonic_ceiling(definition, row["samples"], upper)))
    ascending = [row[0] for row in rows] == sorted({row[0] for row in rows})
    terminal_only = ("upper_increment_shift" not in FORMAT["rows"][-1]
                     and all("upper_increment_shift" in row for row in FORMAT["rows"][:-1]))
    if any(row[2] < 1 or row[1] > MAX_CYCLE_SAMPLES for row in rows) or not ascending or not terminal_only:
        raise ValueError("wavetable format: mip rows must ascend, end at the increment limit and keep a fundamental")
    return rows


def fields(layout):
    offset = 0
    for key, encoding in FORMAT[layout].items():
        size = struct.calcsize("<" + encoding)
        yield key, offset, size
        offset += size


def generate(*, check=False):
    lines = [f"/* Generated from {DEFINITION.as_posix()}. Do not edit. */",
             "#ifndef SLATE_GENERATED_WAVETABLE_FORMAT_H",
             "#define SLATE_GENERATED_WAVETABLE_FORMAT_H",
             "#include <stdint.h>"]
    constants = {
        "version": FORMAT["version"],
        "max_banks": FORMAT["max_banks"],
        "pcm_sample_bytes": PCM_BYTES,
        "header_bytes": HEADER_BYTES,
        "frame_digest_bytes": FRAME_DIGEST_BYTES,
        "maximum_bank_file_bytes": MAX_BANK_FILE_BYTES,
        "morph_pcm_max_bytes": MORPH_PCM_MAX_BYTES,
        "single_pcm_max_bytes": SINGLE_PCM_MAX_BYTES,
        "name_min_codepoint": ASCII_PRINTABLE_MINIMUM_CODEPOINT,
        "name_max_codepoint": ASCII_PRINTABLE_MAXIMUM_CODEPOINT,
        "morph_kind": FORMAT["morph"]["kind"],
        "morph_frames": FORMAT["morph"]["frames"],
        "morph_cycle_samples": FORMAT["morph"]["cycle_samples"],
        "morph_minimum_first_row": FORMAT["morph"]["minimum_first_row"],
        "single_kind": FORMAT["single"]["kind"],
        "single_minimum_frame_count": FORMAT["single"]["min_frames"],
        "single_maximum_frame_count": MAX_FRAMES,
        "single_cycle_samples": FORMAT["single"]["cycle_samples"],
    }
    for name, offset, size in fields("header"):
        constants[f"header_{name}_offset"] = offset
        constants[f"header_{name}_bytes"] = size
    lines.extend(["#ifdef __cplusplus", "namespace slate::wavetable_format {",
                  f'inline constexpr char magic[] = "{FORMAT["magic"]}";'])
    lines.extend(f"inline constexpr uint32_t {name} = UINT32_C({value});" for name, value in constants.items())
    rows = bank_rows()
    lines.append(f"inline constexpr uint32_t row_count = UINT32_C({len(rows)});")
    for kind, name, column in (("uint32_t", "upper_increment", 0), ("uint16_t", "samples", 1),
                               ("uint16_t", "harmonics", 2)):
        lines.append(f"inline constexpr {kind} row_{name}[] = {{" + ", ".join(str(row[column]) for row in rows) + "};")
    lines.extend(["}", "#endif", "#endif", ""])
    artifacts = licensed_artifacts({DIRECTORY / "wavetable_format.h": "\n".join(lines).encode()})
    return synchronize(ROOT, DIRECTORY, artifacts, check=check, error_type=ValueError, label="wavetable format")
