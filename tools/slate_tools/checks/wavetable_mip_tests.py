# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Generated oscillator rows and mipmapped wavetable banks decoded independently of their generators."""

from decimal import Decimal, getcontext
from hashlib import sha256
from copy import deepcopy
from itertools import combinations
import json
import math
from pathlib import Path
import re
from tempfile import TemporaryDirectory

from slate_tools.common.paths import ROOT
from slate_tools.generation import oscillator_waveforms, wavetable_format
from slate_tools.images import wavetable_author, wavetable_mips, wavetable_twiddles
from slate_tools.waveform import reference, scoring
from slate_tools.waveform.production import Signals, WORK_DIRECTORY

DSP_HEADER = ROOT / "firmware/generated/dsp/builtin_saw_rows.h"
FORMAT_HEADER = ROOT / "firmware/generated/wavetables/wavetable_format.h"
MORPH_SAMPLES = wavetable_format.FORMAT["morph"]["cycle_samples"]
SINGLE_SAMPLES = wavetable_format.FORMAT["single"]["cycle_samples"]
PRECISION_DIGITS = 80
PI_DIGITS = "3.14159265358979323846264338327950288419716939937510582097494459230781640628620899"
CODE_TOLERANCE = 1
FACTORY_MANIFEST = ROOT / wavetable_format.DEFINITION.parent / "factory.json"
DISTINCT_CYCLE_DISTANCE = 0.075
GOLDEN_SYNTHETIC_PCM_SHA256 = {
    "morph": "a09f1cd9a131e49ffa48da139b43f1add5227a89f9d1af291a45b1072cb62f0f",
    "single": "62fdeaa8f8429c4eb8051d4ba55263bd70aa7e8dd335245d6db24ef5a11dfd4a",
}


def _expect(condition, message):
    if not condition:
        raise AssertionError(message)


def _reject(call, message):
    try:
        call()
    except ValueError:
        return
    raise AssertionError(f"accepted: {message}")


def _taylor(x, first, step):
    total, term, index = Decimal(0), first, step - 1
    while abs(term) > Decimal(10) ** -(PRECISION_DIGITS - 5):
        total += term
        index += 2
        term = -term * x * x / ((index - 1) * index)
    return total


def _twiddles():
    getcontext().prec = PRECISION_DIGITS
    pi = Decimal(PI_DIGITS)

    def exact(value):
        return 0.0 if abs(value) < Decimal(10) ** -30 else float(value)
    for k, (cosine, sine) in enumerate(zip(wavetable_twiddles.COSINES, wavetable_twiddles.SINES)):
        x = 2 * pi * k / wavetable_twiddles.TWIDDLE_POINTS
        _expect(cosine == exact(_taylor(x, Decimal(1), 1)) and sine == exact(_taylor(x, x, 2)),
                f"twiddle {k} is not the correctly rounded value")
        _expect(abs(cosine - math.cos(2 * math.pi * k / 256)) < 1e-15, f"twiddle {k} cosine")
    _expect(len(wavetable_twiddles.COSINES) == 128, "twiddle count")


def _array(text, name):
    match = re.search(rf"\b{name}(?:\[[^\]]*\])?\s*=\s*\{{([^}}]*)\}}", text)
    _expect(match is not None, f"{name} missing from generated header")
    return [int(value) for value in match.group(1).replace("\n", " ").split(",")]


def _boundary_words(length):
    shift = 32 - length.bit_length() + 1
    positions = [index << shift for index in range(length)]
    return positions + [position + (1 << (shift - 1)) for position in positions] + \
        [(position - 1) % reference.PHASE_PERIOD for position in positions]


def _decode(signals, cycle, label):
    """Production reader against binary64 at exact positions, midpoints and the final-to-first wrap."""
    words = _boundary_words(len(cycle))
    codes = signals.pcm16(cycle, words)
    expected = [reference.read_cycle(cycle, word) for word in words]
    _expect(scoring.max_abs_error(codes, expected) <= scoring.PCM_CODE_TOLERANCE, f"{label} reader error")
    _expect(codes[:len(cycle)] == [float(code) for code in cycle], f"{label} exact positions")
    _expect(abs(codes[2 * len(cycle)] - cycle[0]) <= 1, f"{label} final-to-first interpolation")


def _generated_geometry(signals):
    text = FORMAT_HEADER.read_text()
    rows = [(upper, samples, harmonics) for upper, samples, harmonics in zip(
        _array(text, "row_upper_increment"), _array(text, "row_samples"), _array(text, "row_harmonics"))]
    _expect(rows == [(row.upper, row.length, row.harmonics) for row in reference.BANK_ROWS], "bank row geometry")
    source = DSP_HEADER.read_text()
    physical = reference.coalesce(reference.BUILTIN_ROWS)
    columns = [_array(source, f"builtin_saw_row_{name}") for name in
               ("upper_increment", "samples", "harmonics", "pcm_offset")]
    packed_match = re.search(r"builtin_saw_packed\[[^\]]+\]\s*=\s*\{([^}]+)\}", source)
    _expect(packed_match is not None, "builtin_saw_packed table")
    packed = [int(token, 16) for token in re.findall(r"0x[0-9a-fA-F]+", packed_match.group(1))]
    _expect(list(zip(*columns[:3])) == [(row.upper, row.length, row.harmonics) for row in physical],
            "built-in row geometry")
    _expect(columns[3] == [sum(row.length for row in physical[:index]) for index in range(len(physical))]
            and len(packed) == sum(row.length for row in physical), "built-in table offsets")
    for row, offset in zip(physical, columns[3]):
        words = packed[offset:offset + row.length]
        cycle = [((w & 0xFFFF) ^ 0x8000) - 0x8000 for w in words]
        diffs = [(((w >> 16) & 0xFFFF) ^ 0x8000) - 0x8000 for w in words]
        expected_diffs = [cycle[(i + 1) % row.length] - cycle[i] for i in range(row.length)]
        _expect(diffs == expected_diffs, f"built-in {row.length}-sample row packed differences")
        _expect(scoring.max_abs_error(cycle, reference.saw_codes(row)) <= CODE_TOLERANCE, "built-in row codes")
        _decode(signals, cycle, f"built-in {row.length}-sample row")
    print(f"  built-in rows: {len(physical)} physical, {len(packed) * 4} bytes; bank mip rows: {len(rows)}")


def _definition_rejections():
    definition = json.loads((ROOT / oscillator_waveforms.DEFINITION).read_text())
    mutations = (
        {"builtin_saw_row_samples": [64, 128]}, {"builtin_saw_row_samples": [1024, 100]},
        {"builtin_saw_row_samples": [1024]}, {"increment_limit_percent": 50},
        {"pcm_unit_codes": 40000}, {"schema_version": 2}, {"extra": 1})
    with TemporaryDirectory(dir=WORK_DIRECTORY) as directory:
        root = Path(directory)
        (root / oscillator_waveforms.DEFINITION).parent.mkdir(parents=True)
        for mutation in mutations:
            (root / oscillator_waveforms.DEFINITION).write_text(json.dumps({**definition, **mutation}))
            _reject(lambda: oscillator_waveforms.load(root), f"definition {mutation}")


def _bank_format_schema():
    definition = wavetable_format.FORMAT
    offsets = [(name, offset, size) for name, offset, size in wavetable_format.fields("header")]
    expected_offsets = [
        ("magic", 0, 8), ("format", 8, 4), ("file_length", 12, 4), ("kind", 16, 1),
        ("frame_count", 17, 1), ("cycle_samples", 18, 2), ("first_row", 20, 1), ("row_count", 21, 1),
        ("reserved_a", 22, 2), ("pcm_offset", 24, 4), ("pcm_bytes", 28, 4), ("name", 32, 16),
        ("reserved_b", 48, 16), ("content_sha256", 64, 32), ("header_sha256", 96, 32),
    ]
    _expect(offsets == expected_offsets and wavetable_format.HEADER.size == 128, "bank header layout")
    _expect(definition["version"] == 1 and definition["initial_bank_id"] == 0 and definition["max_banks"] == 256,
            "bank numbering and unchanged format version")
    _expect(definition["morph"] == {"kind": 1, "cycle_samples": 128, "minimum_first_row": 1, "frames": 16}
            and definition["single"] == {"kind": 2, "cycle_samples": 256, "minimum_first_row": 0,
                                         "min_frames": 1, "max_frames": 32}, "bank geometry")
    _expect(wavetable_format.MAX_FRAMES == 32 and wavetable_format.MORPH_PCM_MAX_BYTES == 12288
            and wavetable_format.SINGLE_PCM_MAX_BYTES == 1280
            and wavetable_format.MAX_BANK_FILE_BYTES == 42112, "derived bank size bounds")

    for path, invalid in (("version", 2), ("header.header_sha256", "31s"), ("single.max_frames", 256),
                          ("morph.minimum_first_row", 0), ("single.kind", definition["morph"]["kind"]),
                          ("rows", [])):
        malformed = deepcopy(definition)
        group, _, key = path.rpartition(".")
        (malformed[group] if group else malformed)[key] = invalid
        _reject(lambda: wavetable_format.validate_definition(malformed), f"invalid bank format {path}")


def _partials_frames(count, samples, partials):
    return [[round(8000 * sum(math.sin(2 * math.pi * k * (j / samples + frame / 16)) / k
                              for k in range(1, partials + 1))) for j in range(samples)] for frame in range(count)]


def _square_frames(count, samples):
    return [[32000 if (j * (frame + 1) // (samples // 2)) % 2 == 0 else -32000 for j in range(samples)]
            for frame in range(count)]


def _reference_condition(frames, samples=SINGLE_SAMPLES):
    """Independent recursive FFT, time-domain sweep interpolation and binary64 gain."""
    base = []
    for frame in frames:
        bins = reference.spectrum_of(frame)
        kept = bins[1:min(samples // 2, len(frame) // 2 + 1)]
        if len(frame) < samples:
            kept[-1] /= 2
        base.append(reference.synthesize(kept, samples))
    if samples == MORPH_SAMPLES:
        sweep = []
        for index in range(16):
            position = index * (len(base) - 1) / 15
            left, fraction = int(position), position % 1
            right = min(left + 1, len(base) - 1)
            sweep.append([(1 - fraction) * a + fraction * b for a, b in zip(base[left], base[right])])
        base = sweep
    original = max(abs(value - sum(frame) / len(frame)) for frame in frames for value in frame)
    peak = max(original, max(abs(sample) for frame in base for sample in frame))
    return [[sample * 32767 / peak if peak else 0 for sample in frame] for frame in base]


def _compare_bank(bank, frames, samples, selected=None, expected=None):
    if expected is None:
        expected = reference.bank_rows(frames, samples)
    _expect(bank.cycle_samples == samples and bank.start == min(expected), "bank geometry or adaptive row")
    indices = list(range(len(frames))) if selected is None else list(selected)
    _expect(bank.frames == len(indices), "bank frame count")
    worst = 0
    for row_index, wanted_frames in expected.items():
        actual_frames = bank.row_frames(row_index)
        _expect(len(actual_frames) == len(indices), f"row {row_index} frame count")
        for actual, source_index in zip(actual_frames, indices):
            wanted = wanted_frames[source_index]
            worst = max(worst, max(abs(a - b) for a, b in zip(actual, wanted)))
    _expect(worst <= CODE_TOLERANCE, f"bank mip rows differ from independent binary64 synthesis by {worst} codes")
    return worst


def _threshold_checks():
    def spectrum(*pairs):
        values = [0j] * 16
        for harmonic, magnitude in pairs:
            values[harmonic] = complex(magnitude)
        return values
    _expect(wavetable_mips.significant_harmonic([spectrum((1, 1.0), (3, 0.001))]) == 3
            and wavetable_mips.significant_harmonic([spectrum((1, 1.0), (3, 0.00099999))]) == 1
            and wavetable_mips.significant_harmonic([spectrum((1, 1.0)), spectrum((5, 2.0), (7, 0.002))]) == 7
            and wavetable_mips.significant_harmonic([spectrum(), spectrum()]) == 0, "significance threshold")


def _synthetic(signals):
    partials = _partials_frames(8, SINGLE_SAMPLES, 20)
    conditioned = _reference_condition(partials)
    morph = wavetable_author.prepare_morph("Partials", partials)
    projected = _reference_condition(partials, MORPH_SAMPLES)
    _compare_bank(morph, projected, MORPH_SAMPLES)
    _expect((morph.kind, morph.frames, morph.cycle_samples) ==
            (wavetable_format.FORMAT["morph"]["kind"], wavetable_mips.MORPH_FRAMES, MORPH_SAMPLES),
            "MORPH bank geometry")
    for row in morph.row_frames():
        _decode(signals, row, "MORPH bank")

    single = wavetable_author.prepare_single("Partials", partials)
    _compare_bank(single, conditioned, SINGLE_SAMPLES)
    _expect((single.kind, single.frames, single.cycle_samples) ==
            (wavetable_format.FORMAT["single"]["kind"], len(partials), SINGLE_SAMPLES),
            "SINGLE bank geometry")
    for row in single.row_frames():
        _decode(signals, row, "SINGLE bank")

    clipped = wavetable_author.prepare_single("Clipped", _square_frames(8, 128))
    _compare_bank(clipped, _reference_condition(_square_frames(8, 128)), SINGLE_SAMPLES)
    clipped = wavetable_author.prepare_single("Full scale", _square_frames(8, 256))
    _compare_bank(clipped, _reference_condition(_square_frames(8, 256)), SINGLE_SAMPLES)
    peak = max(abs(sample) for row in range(clipped.start, len(reference.BANK_ROWS))
               for frame in clipped.row_frames(row) for sample in frame)
    _expect(peak == 32767, "common mip gain does not protect full-scale PCM")

    digests = {"morph": sha256(morph.pcm).hexdigest(), "single": sha256(single.pcm).hexdigest()}
    _expect(digests == GOLDEN_SYNTHETIC_PCM_SHA256, f"synthetic bank vectors {digests}")

    silent_frames = [[0] * SINGLE_SAMPLES for _ in range(8)]
    silent_morph = wavetable_author.prepare_morph("Silence", silent_frames)
    silent_single = wavetable_author.prepare_single("Silence", silent_frames)
    _expect(silent_morph.start == silent_single.start == len(reference.BANK_ROWS) - 1
            and not any(silent_morph.pcm) and not any(silent_single.pcm), "silent bank mip pruning")
    _threshold_checks()
    print(f"  synthetic MORPH and SINGLE banks: independently prepared mip rows within {CODE_TOLERANCE} code")


def _sweep_conversion():
    frames = [[round((frame + 1) * 1000 * math.sin(math.tau * j / SINGLE_SAMPLES)
                     + 9000 * math.cos(93 * math.tau * j / SINGLE_SAMPLES)) for j in range(SINGLE_SAMPLES)]
              for frame in range(8)]
    expected = _reference_condition(frames, MORPH_SAMPLES)
    projected = wavetable_author.prepare_morph("Sweep", frames)
    _compare_bank(projected, expected, MORPH_SAMPLES)
    _reject(lambda: wavetable_author.prepare_morph("Empty", [[]]), "empty source frame")

    narrow = [[0] * SINGLE_SAMPLES for _ in range(64)]
    narrow[2] = [round(10000 * math.sin(math.tau * 3 * j / SINGLE_SAMPLES)) for j in range(SINGLE_SAMPLES)]
    _expect(not any(wavetable_author.prepare_morph("Narrow", narrow).pcm),
            "isolated partial between MORPH positions")
    print("  MORPH projection: endpoints, all sweep positions and out-of-band partial rejection")


def _single_selection():
    frames = _partials_frames(37, SINGLE_SAMPLES, 7)
    selected = [36, 0, 20]
    expected = _reference_condition(frames)
    bank = wavetable_author.prepare_single("Selected", frames, selected)
    _compare_bank(bank, expected, SINGLE_SAMPLES, selected)
    split = wavetable_author.split_single("Split", frames)
    _expect([bank.frames for bank in split] == [32, 5], "SINGLE collection splitting")
    _compare_bank(split[0], expected, SINGLE_SAMPLES, range(32))
    _compare_bank(split[1], expected, SINGLE_SAMPLES, range(32, 37))
    _reject(lambda: wavetable_author.prepare_single("Too many", frames), "implicit SINGLE truncation")
    print("  SINGLE selection: source cycles and row PCM remain ordered across selection and split")


def _magnitudes(frame):
    magnitudes = [abs(value) for value in wavetable_mips.fft(frame)[1:len(frame) // 2]]
    norm = math.hypot(*magnitudes)
    return [value / norm for value in magnitudes]


def _distinct_cycles(label, cycles):
    spectra = {name: _magnitudes(frame) for name, frame in cycles.items()}
    distance, first, second = min((math.dist(spectra[a], spectra[b]), a, b) for a, b in combinations(spectra, 2))
    _expect(distance >= DISTINCT_CYCLE_DISTANCE,
            f"{label} {first} and {second} are duplicates ({distance:.3f} < {DISTINCT_CYCLE_DISTANCE})")


def _factory_library(manifest, banks):
    """Every factory source is a recipe of its bank's kind, and no factory cycle repeats another of that kind."""
    _expect(sorted(banks) == list(range(len(banks))), "factory bank numbers are not contiguous from 0")
    kinds = [banks[number].kind for number in sorted(banks)]
    _expect(kinds == sorted(kinds), "factory MORPH banks do not precede the SINGLE banks")
    recipes = {"morph": set(), "single": set()}
    for row in manifest["banks"]:
        spec = manifest["sources"][row["source"]]
        _expect("recipe" in spec, f"factory source {row['source']!r} is not generated")
        recipes[row["kind"]].add(spec["recipe"])
    _expect(recipes == {"morph": set(wavetable_author.MORPH_RECIPES), "single": set(wavetable_author.SINGLE_RECIPES)},
            "factory banks and recipes differ")
    sources = wavetable_author.load_sources(FACTORY_MANIFEST)[1]
    endpoints, cycles = {}, {}
    for row in manifest["banks"]:
        bank, frames = f"W{row['number']:03d}", sources[row["source"]]
        if row["kind"] == "morph":
            endpoints.update({f"{bank} frame {i + 1}": frames[i] for i in (0, len(frames) - 1)})
        else:
            cycles.update({f"{bank} frame {i}": frame for i, frame in enumerate(frames, 1)})
    _distinct_cycles("MORPH endpoints", endpoints)
    _distinct_cycles("SINGLE cycles", cycles)


def _factory(signals):
    manifest = json.loads(FACTORY_MANIFEST.read_text(encoding="utf-8"))
    banks = wavetable_author.load_manifest(FACTORY_MANIFEST)
    morphs = {n: b for n, b in banks.items() if b.kind == wavetable_author.MORPH}
    _factory_library(manifest, banks)
    singles = sorted(number for number in banks if number not in morphs)
    _expect(wavetable_author.factory_single_numbers() == singles, "factory SINGLE numbers")
    frames = [tuple(frame) for bank in morphs.values() for frame in bank.row_frames()]
    _expect(len(set(frames)) == len(frames) and all(any(frame) for frame in frames),
            "duplicate or silent factory MORPH frame")
    single_sources = {row["source"] for row in manifest["banks"] if row["kind"] == "single"}
    morph_sources = {row["source"]: banks[row["number"]] for row in manifest["banks"] if row["kind"] == "morph"}
    total_cycles = 0
    worst = 0
    for name, source in wavetable_author.load_sources(FACTORY_MANIFEST)[1].items():
        morph_expected = _reference_condition(source, MORPH_SAMPLES)
        morph_bank = morph_sources.get(name) or wavetable_author.prepare_morph(name, source)
        worst = max(worst, _compare_bank(morph_bank, morph_expected, MORPH_SAMPLES))
        for row in morph_bank.row_frames():
            _decode(signals, row, f"{name} MORPH")

        if name not in single_sources:
            continue
        total_cycles += len(source)
        conditioned = _reference_condition(source)
        start, all_rows_pcm = wavetable_mips.mip_rows(source, SINGLE_SAMPLES)
        expected_rows = reference.bank_rows(conditioned, SINGLE_SAMPLES)
        split_banks = wavetable_author.split_single(name, source)
        frame_bytes = wavetable_mips.stored_samples(start) * wavetable_mips.PCM_BYTES
        source_index = 0
        for bank in split_banks:
            indices = range(source_index, source_index + bank.frames)
            worst = max(worst, _compare_bank(bank, conditioned, SINGLE_SAMPLES, indices, expected_rows))
            for local_index, selected_index in enumerate(indices):
                expected_pcm = wavetable_mips.single_pcm(all_rows_pcm, start, len(source), selected_index)
                actual_pcm = bank.pcm[local_index * frame_bytes:(local_index + 1) * frame_bytes]
                _expect(actual_pcm == expected_pcm,
                        f"{name} source cycle {selected_index} changed stored pitch rows")
            for row in range(bank.start, len(reference.BANK_ROWS)):
                cycles = bank.row_frames(row)
                _decode(signals, cycles[0], f"{name} SINGLE row {row} first frame")
                _decode(signals, cycles[-1], f"{name} SINGLE row {row} last frame")
            source_index += bank.frames
        _expect(source_index == len(source), f"{name} SINGLE source frame count")
    _expect(total_cycles == len(singles) * wavetable_format.MAX_FRAMES, f"factory source cycle count {total_cycles}")
    print(f"  factory sources: {len(morphs)} MORPH banks and {total_cycles} SINGLE cycles; rows within {worst} code")


def run():
    WORK_DIRECTORY.mkdir(parents=True, exist_ok=True)
    _bank_format_schema()
    _twiddles()
    _definition_rejections()
    print("PASS wavetable format: header fields, bounds and invalid definitions")
    print("PASS wavetable constants: correctly rounded twiddles and rejected definitions")
    with TemporaryDirectory(dir=WORK_DIRECTORY) as scratch:
        signals = Signals(scratch)
        _generated_geometry(signals)
        _synthetic(signals)
        _sweep_conversion()
        _single_selection()
        _factory(signals)
    print("PASS wavetable rows: generated geometry, independent MORPH projection, SINGLE selection and mip synthesis")
