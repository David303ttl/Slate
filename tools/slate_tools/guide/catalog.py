# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Reference tables for the user guide, generated from the canonical parameter, MIDI and preset definitions."""

from functools import cache
import re

from slate_tools.common.files import read_json
from slate_tools.common.paths import ROOT
from slate_tools.generation.parameter_validation import expand_layout_pattern
from slate_tools.guide import flow, fm_graph
from slate_tools.guide.markdown import RAW_HTML_MARK

PARAMETERS = ROOT / "definitions/parameters/parameters.json"
NRPN_LAYOUT = ROOT / "definitions/parameters/nrpn_layout.json"
MIDI_MAP = ROOT / "firmware/generated/parameters/midi_map.json"
LIMITS = ROOT / "firmware/generated/parameters/preset_limits.json"
WIRE = ROOT / "definitions/midi/wire.json"
BANKS = ROOT / "definitions/presets/official_banks.json"
PATTERNS = ROOT / "definitions/presets/patterns.json"
WAVE_FORMAT = ROOT / "definitions/wavetables/format.json"
WAVE_FACTORY = ROOT / "definitions/wavetables/factory.json"
PRESET_SOURCES = ROOT / "definitions/presets"
SECTION_ORDER = ("sound", "env", "mod", "seq", "perf")
ENGINE_TITLES = {"sub": "SUB", "acid": "Acid", "wavetable": "Wavetable", "fm": "FM", "kick": "Kick"}
INDEX_PLACEHOLDER = "{index}"
ENUM_LISTING_LIMIT = 8
CATEGORY_LISTING_LIMIT = 6
HEX_DIGITS_PER_BYTE = 2


def _cell(text):
    return str(text).replace("|", "\\|")


def table(headers, rows, aligns=None):
    aligns = aligns or [""] * len(headers)
    rule = ["---:" if align == "right" else "---" for align in aligns]
    lines = ["| " + " | ".join(headers) + " |", "| " + " | ".join(rule) + " |"]
    lines += ["| " + " | ".join(_cell(cell) for cell in row) + " |" for row in rows]
    return "\n".join(lines)


@cache
def _parameters():
    return read_json(PARAMETERS)


@cache
def _midi():
    return read_json(MIDI_MAP)


@cache
def _limits():
    return read_json(LIMITS)


@cache
def _wire():
    return read_json(WIRE)["public_sysex"]


@cache
def _expanded_parameters():
    """Map every parameter name, including expanded family members, to its definition."""
    definition = _parameters()
    result = {parameter["name"]: parameter for parameter in definition["parameters"]}
    for family in definition["parameter_families"]:
        for field in family["fields"]:
            template = field["parameter"]
            for number in range(1, family["count"] + 1):
                token = str(number).zfill(family["digits"])
                expanded = _substitute(template, token)
                result[expanded["name"]] = expanded
    return result


def _substitute(value, token):
    if isinstance(value, dict):
        return {key: _substitute(item, token) for key, item in value.items()}
    if isinstance(value, list):
        return [_substitute(item, token) for item in value]
    if isinstance(value, str):
        return value.replace(INDEX_PLACEHOLDER, token)
    return value


def engines():
    return _midi()["supported_engines"]


def engine_title(engine):
    return ENGINE_TITLES[engine]


def label(name):
    return _expanded_parameters()[name]["display"]["label"]


def _panel_parameters():
    definition = _parameters()
    templates = [(field["parameter"], family["count"]) for family in definition["parameter_families"]
                 for field in family["fields"]]
    return [(parameter, 0) for parameter in definition["parameters"]] + templates


def _slot_labels(page_name):
    slots = {}
    for parameter, count in _panel_parameters():
        for binding in parameter.get("ui", []):
            if binding["page"] != page_name or binding.get("read_only"):
                continue
            text = parameter["display"].get("compact_label") or parameter["display"]["label"]
            if binding["slot"] == INDEX_PLACEHOLDER:
                for number in range(1, count + 1):
                    slots.setdefault(number, []).append(text.replace(INDEX_PLACEHOLDER, str(number)))
            else:
                slots.setdefault(binding["slot"], []).append(text.replace(INDEX_PLACEHOLDER, "n"))
    return {slot: " / ".join(dict.fromkeys(texts)) for slot, texts in slots.items()}


def _page_rows(engine):
    rows = []
    pages = [page for page in _parameters()["pages"] if engine in page.get("engines", [])
             and page["section"] in ("sound", "env", "perf")]
    pages.sort(key=lambda page: (SECTION_ORDER.index(page["section"]), page["order"]))
    for page in pages:
        slots = _slot_labels(page["name"])
        rows.append([page["section"].upper(), page["label"].replace(INDEX_PLACEHOLDER, "n"),
                     *(slots.get(slot, "") for slot in range(1, 5))])
    return rows


def pages(engine):
    return table(["Section", "Page", "E1", "E2", "E3", "E4"], _page_rows(engine))


UNIT_SUFFIX = {"seconds": " s", "hertz": " Hz", "semitones": " st", "cents": " ct", "decibels": " dB",
               "beats_per_minute": " BPM"}
DEFAULT_PRECISION = 4
CHOICE_LISTING_LIMIT = 9


def _wave_bank_bounds():
    stored = _limits()
    max_banks = read_json(WAVE_FORMAT)["max_banks"]
    prefix = stored["wave_file_prefix"]
    digits = stored["wave_file_digits"]
    return f"{prefix}{0:0{digits}d}", f"{prefix}{max_banks - 1:0{digits}d}"


_FIRST_WAVE_BANK, _LAST_WAVE_BANK = _wave_bank_bounds()
SYMBOLIC_LIMITS = {
    "initial_bank_id": _FIRST_WAVE_BANK,
    "last_bank_id": _LAST_WAVE_BANK,
    "max_frames": "frame count",
    "midi_groups": "all groups",
}
BANK_SYMBOL = "initial_bank_id"
THOUSANDS_LIMIT = 1000


def _number(value):
    if abs(value) >= THOUSANDS_LIMIT:
        return f"{value:,.0f}"
    return f"{value:.{DEFAULT_PRECISION}g}"


def _physical(parameter, native):
    law = parameter["law"]
    if law.get("shared") == "filter_frequency":
        frequency = _parameters()["filter_frequency_law"]
        return frequency["physical_min"] * (frequency["physical_max"] / frequency["physical_min"]) ** native, "hertz"
    if "physical_min" not in law:
        return native, parameter["native"]["unit"]
    domain = parameter["native"]
    span = domain["max"] - domain["min"]
    fraction = (native - domain["min"]) / span if span else 0
    return law["physical_min"] + fraction * (law["physical_max"] - law["physical_min"]), law["unit"]


def _display_parts(parameter, native):
    value, unit = _physical(parameter, native)
    if parameter["display"].get("projection") == "percent":
        return _number(value * 100), " %"
    if unit in ("normalized", "bipolar", "ratio", "count", "boolean", "choice"):
        return _number(value), ""
    return _number(value), UNIT_SUFFIX.get(unit, f" {unit}")


def _display(parameter, native):
    return "".join(_display_parts(parameter, native))


def _catalog_choices(parameter):
    entry = _nrpn_by_parameter().get(parameter["name"].replace(INDEX_PLACEHOLDER, "1"))
    if entry is None or entry["projection"]["kind"] != "choice_codes":
        return []
    return [choice["name"] for choice in entry["projection"]["choices"]]


def _token_label(parameter, token, position):
    if parameter.get("choice_catalog") == "fm_algorithm":
        return f"A{position + 1:02d}"
    ratio = re.fullmatch(r"ratio_(\d+)_(\d+)", token)
    if ratio:
        return f"{ratio.group(1)}:{ratio.group(2)}"
    return token.upper().replace("_", " ")


def _choice_label(parameter, value):
    for choice in parameter["choices"]:
        if choice["name"] == value:
            return choice.get("label", choice["name"])
    tokens = _catalog_choices(parameter)
    if value in tokens:
        return _token_label(parameter, value, tokens.index(value))
    return str(value)


def _range_text(parameter):
    tokens = _catalog_choices(parameter) if not parameter["choices"] else []
    if parameter["choices"] or tokens:
        labels = ([choice.get("label", choice["name"]) for choice in parameter["choices"]] or
                  [_token_label(parameter, token, index) for index, token in enumerate(tokens)])
        if len(labels) > CHOICE_LISTING_LIMIT:
            return f"{len(labels)} choices"
        return ", ".join(labels)
    if parameter["type"] == "bool":
        return "OFF, ON"
    domain = parameter["native"]
    if isinstance(domain["min"], str) or isinstance(domain["max"], str):
        return " … ".join(SYMBOLIC_LIMITS.get(limit, str(limit)) for limit in (domain["min"], domain["max"]))
    low, suffix = _display_parts(parameter, domain["min"])
    high, _ = _display_parts(parameter, domain["max"])
    return f"{low} … {high}{suffix}"


def _default_text(parameter, context, engine):
    if parameter["name"] == "engine.selector.engine":
        return engine_title(engine)
    defaults = parameter["defaults"]
    if context not in defaults:
        if not defaults:
            return ""
        context = next(iter(defaults))
    value = defaults[context]
    if parameter["choices"] or parameter["type"] == "enum":
        return _choice_label(parameter, value)
    if parameter["type"] == "bool":
        return "ON" if value else "OFF"
    if isinstance(value, str):
        return SYMBOLIC_LIMITS.get(value, value)
    if parameter["native"]["min"] == BANK_SYMBOL:
        return f"W{value:03d}"
    if isinstance(parameter["native"]["max"], str):
        return str(value)
    return _display(parameter, value)


def fields(engine):
    engine_entry = next(entry for entry in _parameters()["engines"] if entry["name"] == engine)
    context = engine_entry["default_context"]
    pages_ = [page for page in _parameters()["pages"] if engine in page.get("engines", [])
              and page["section"] in ("sound", "env", "perf")]
    pages_.sort(key=lambda page: (SECTION_ORDER.index(page["section"]), page["order"]))
    rows = []
    for page in pages_:
        bindings = []
        for parameter, _ in _panel_parameters():
            if parameter["engines"] and engine not in parameter["engines"]:
                continue
            for binding in parameter.get("ui", []):
                if binding["page"] == page["name"] and not binding.get("read_only"):
                    bindings.append((str(binding["slot"]).replace(INDEX_PLACEHOLDER, "1"), parameter))
        for slot, parameter in sorted(bindings, key=lambda item: int(item[0])):
            name = parameter["display"]["label"].replace(INDEX_PLACEHOLDER, "n")
            compact = (parameter["display"].get("compact_label") or "").replace(INDEX_PLACEHOLDER, "n")
            rows.append([page["label"].replace(INDEX_PLACEHOLDER, "n"), f"E{slot}", compact, name,
                         _range_text(parameter), _default_text(parameter, context, engine)])
    return table(["Page", "Enc", "Label", "Field", "Range", "Default"], rows)


def section_pages(section):
    pages_ = [page for page in _parameters()["pages"]
              if page["section"] == section and (section == "mod" or not page.get("engines"))]
    pages_.sort(key=lambda page: page["order"])
    rows = []
    for page in pages_:
        slots = _slot_labels(page["name"])
        rows.append([page["label"], *(slots.get(slot, "") for slot in range(1, 5))])
    return table(["Page", "E1", "E2", "E3", "E4"], rows)


def _numeric_range(entry, parameter):
    native = entry["domain"]["native"]
    physical = entry["domain"]["physical"]
    unit = physical["unit"] if native["unit"] == "normalized" and physical["unit"] != "normalized" else native["unit"]
    low, high = (physical["min"], physical["max"]) if unit == physical["unit"] else (native["min"], native["max"])
    return f"{low:g} … {high:g} {unit}"


def _value_text(controller, entry, parameter):
    projection = controller["projection"] if controller else entry["projection"]
    kind = projection["kind"]
    if kind == "switch":
        return f"0–63 {projection['off']}, 64–127 {projection['on']}"
    if entry is None:
        return ""
    if kind == "choice_codes":
        choices = projection["choices"]
        if len(choices) > ENUM_LISTING_LIMIT:
            return f"{len(choices)} choices, codes 0–{len(choices) - 1}"
        return ", ".join(f"{choice['code']} {choice['name']}" for choice in choices)
    if entry.get("bank_kind") == "morph":
        return "0 … 1 position"
    if entry.get("bank_kind") == "single":
        return "1 … frame count"
    text = _numeric_range(entry, parameter)
    if projection.get("center_wire"):
        text += ", 64 = 0"
    return text


def _nrpn_by_parameter():
    return {entry["parameter"]: entry for entry in _midi()["nrpn"]}


def _group(entry):
    if entry["target_scope"] != "timbre":
        return "performance"
    return "shared" if len(entry["active_engines"]) > 1 else entry["active_engines"][0]


MSB_RADIX = 128
SECTIONED_GROUPS = ("shared", "performance")
SECTION_PREFIXES = ("env", "mod", "filter")


def _section(parameter):
    parts = parameter.split(".")
    if parts[0] == "engine":
        text = parts[2]
    elif parts[0] in SECTION_PREFIXES:
        text = f"{parts[0]} {parts[1]}"
    else:
        text = parts[0]
    return text.replace("_", " ").upper()


def _engine_list(names):
    return ", ".join(engine_title(name) for name in names) if len(names) < len(engines()) else "All"


def _cc_label(parameter):
    text = parameter["display"]["label"]
    for prefix, title in (("engine.wt.osc1.", "OSC1"), ("engine.wt.osc2.", "OSC2")):
        if parameter["name"].startswith(prefix) and not text.startswith(title):
            return f"{title} {text}"
    return text


def cc(group):
    nrpn = _nrpn_by_parameter()
    rows = []
    for controller in _midi()["cc"]:
        entry = nrpn.get(controller["parameter"])
        if entry is None:
            continue
        pseudo = dict(entry, target_scope=controller["target_scope"], active_engines=controller["active_engines"])
        if _group(pseudo) != group:
            continue
        parameter = _expanded_parameters()[controller["parameter"]]
        row = [controller["controller"]]
        if group in SECTIONED_GROUPS:
            row.append(_section(controller["parameter"]))
        if group == "shared":
            row.append(_engine_list(controller["active_engines"]))
        row += [_cc_label(parameter), _value_text(controller, entry, parameter)]
        rows.append(row)
    rows.sort(key=lambda row: (row[0], str(row[1])))
    headers = ["CC"] + (["Group"] if group in SECTIONED_GROUPS else []) + (["Engines"] if group == "shared" else []) + ["Field", "Value"]
    return table(headers, rows, ["right"] + [""] * (len(headers) - 1))


def cc_pairs():
    rows = [[pair["high_cc"], pair["low_cc"], label(pair["parameter"]), _engine_list(pair["engines"])]
            for pair in _midi()["cc_pairs"]]
    return table(["High CC", "Low CC", "Field", "Engines"], rows, ["right", "right", "", ""])


def _template(name):
    return re.sub(r"(?<=\.)(\d+)(?=\.|$)", "n", re.sub(r"(?<=op)\d(?=\.)", "n", name))


def _stride_text(stride):
    return f"+{stride // MSB_RADIX} MSB/step" if stride % MSB_RADIX == 0 else f"+{stride} LSB/step"


def _nrpn_rows(group):
    sectioned = group in SECTIONED_GROUPS
    selected = [entry for entry in _midi()["nrpn"] if _group(entry) == group]
    selected.sort(key=lambda entry: entry["address"])
    families = {}
    for entry in selected:
        families.setdefault(_template(entry["parameter"]), []).append(entry)
    rows = []
    for template, members in families.items():
        first = members[0]
        parameter = _expanded_parameters()[first["parameter"]]
        text = parameter["display"]["label"]
        stride = ""
        if len(members) > 1 and template != first["parameter"]:
            text = re.sub(r"\b(OP|Op|Route |route |Step |step )\d+\b", lambda match: match.group(1) + "n", text)
            gaps = {b["address"] - a["address"] for a, b in zip(members, members[1:])}
            stride = f"n = 1–{len(members)}, {_stride_text(gaps.pop())}" if len(gaps) == 1 else f"n = 1–{len(members)}"
        span = f", span {first['span']}" if first["span"] > 1 else ""
        value = _value_text(None, first, parameter)
        row = [f"{first['address_msb']}/{first['address_lsb']}"] + ([_section(first["parameter"])] if sectioned else [])
        rows.append((first["address"], row + [text, value + (f" ({stride})" if stride else "") + span,
                                              first["resolution_bits"]]))
    rows.sort(key=lambda item: item[0])
    return [row for _, row in rows]


def nrpn(group):
    headers = ["MSB/LSB"] + (["Group"] if group in SECTIONED_GROUPS else []) + ["Field", "Value", "Bits"]
    rows = _nrpn_rows(group)
    if group == "shared":
        engines_by_address = {f"{entry['address_msb']}/{entry['address_lsb']}": entry["active_engines"]
                              for entry in _midi()["nrpn"]}
        headers.insert(2, "Engines")
        rows = [row[:2] + [_engine_list(engines_by_address[row[0]])] + row[2:] for row in rows]
    return table(headers, rows, [""] * (len(headers) - 1) + ["right"])


def _layout_blocks():
    """Yield each layout block with its first-instance field names and instance count."""
    for block in read_json(NRPN_LAYOUT)["blocks"]:
        repeat = block.get("repeat")
        token, values = (repeat["token"], repeat["values"]) if repeat else (None, [None])
        names = [name for field in block["fields"]
                 for name in expand_layout_pattern(field if token is None else field.replace(token, str(values[0])))]
        yield block, token, names, len(values)


def nrpn_map():
    entries = _nrpn_by_parameter()
    rows = []
    for block, token, names, instances in _layout_blocks():
        first = min(entries[name]["address"] for name in names)
        last = max(entries[name]["address"] + entries[name]["span"] - 1 for name in names)
        first_msb, last_msb = first // MSB_RADIX, last // MSB_RADIX + instances - 1
        label = block["label"] if token is None else block["label"].replace(token, "n")
        lsb = (f"span {entries[names[0]]['span']}" if len(names) == 1 and entries[names[0]]["span"] > 1
               else f"{first % MSB_RADIX}–{last % MSB_RADIX}")
        rows.append([f"{first_msb}" if first_msb == last_msb else f"{first_msb}–{last_msb}", label, lsb, len(names)])
    return table(["MSB", "Block", "LSB", "Fields"], rows, ["right", "", "right", "right"])


def engine_ids():
    rows = [[index, engine_title(engine["name"]), "yes" if engine["single_instance"] else "no"]
            for index, engine in enumerate(_parameters()["engines"])]
    return table(["Id", "Engine", "Single instance"], rows, ["right", "", ""])


def mod_sources():
    rows = [[source["token"], source["label"], source["domain"],
             _engine_list(source.get("engines", engines()))] for source in _parameters()["modulation_sources"]]
    return table(["Token", "Source", "Range", "Engines"], rows)


def mod_destinations(engine):
    labels = []
    for parameter in _parameters()["parameters"]:
        modulation = parameter["modulation"]
        if modulation["destination"] and engine in parameter["engines"]:
            labels.append(modulation.get("label") or modulation["token"])
    return ", ".join(f"`{text}`" for text in labels)


MIDI_GROUP_TRAFFIC = {
    "notes": "Note On, Note Off (velocity 0 is a release), direct play, capture",
    "pressure": "Channel Pressure for the PRESSURE source; Thru also forwards polyphonic pressure",
    "bend": "Pitch Bend",
    "sustain": "CC64",
    "cc": "Engine CCs, controller sources, other CCs, Channel Mode CC120–127",
    "parameter_cc": "NRPN and RPN selectors CC98–101, Data Entry CC6 and CC38, CC96 and CC97",
    "program": "Program Change, Bank Select CC0 and CC32",
    "clock": "Timing Clock",
    "transport": "Start, Stop, Continue, Song Position",
    "system": "MTC Quarter Frame, Song Select, Tune Request, Active Sensing, System Reset",
    "identity": "Public SysEx `identify`",
    "editor": "Public SysEx parameter, status, catalog, action and panel requests",
    "presets": "Public SysEx object import and export, library and catalog requests",
}


def midi_groups():
    rows = [[name, 1 << bit, MIDI_GROUP_TRAFFIC[name]]
            for name, bit in sorted(_midi()["midi_groups"].items(), key=lambda item: item[1])]
    return table(["Group", "Bit", "Admitted traffic"], rows, ["", "right", ""])


def sysex_identity():
    wire = _wire()
    fields = [("Manufacturer", wire["manufacturer"][0]), ("Model", wire["model"]),
              ("Device", wire["device"]), ("Version", wire["version"])]
    return table(["Field", "Value"], [[name, f"{value:02X}"] for name, value in fields])


SYSEX_COMMAND_PURPOSE = {
    "identify": "Command bitmap, limits, catalog SHA-256, session generation",
    "parameter_read": "Read scalars",
    "parameter_write": "Write a scalar",
    "export_begin": "Start a Program or Pattern export",
    "export_chunk": "Read the next export chunk",
    "import_begin": "Start a Program or Pattern import",
    "import_chunk": "Send the next import chunk",
    "import_commit": "Apply the imported object",
    "abort": "Cancel a transfer",
    "library_action": "Program, Project and Pattern library operations",
    "pattern_status": "Pattern identity and revision",
    "live_status": "Device and timbre state",
    "sequencer_action": "Transport, capture and step edits",
    "rom_dfu": "Reset into ROM DFU (two-step reset token)",
    "usb_audio": "Read or set USB Audio",
    "panel": "Display text and panel events",
    "reboot": "Reset the device (two-step reset token)",
    "session_renew": "Rotate the session generation",
    "asset_list": "Wavetable banks on the key",
    "catalog_list": "Projects, Programs and Patterns on the key",
    "device_action": "save_config, panic, enter_maintenance",
    "confirm_decision": "Confirm or cancel a pending CONFIRM",
}
CONFIRMED_GROUP = "original"


def sysex_commands():
    rows = []
    for name, command in sorted(_wire()["commands"].items(), key=lambda item: item[1]["code"]):
        group = "per command" if command["group"] == CONFIRMED_GROUP else command["group"]
        rows.append([command["code"], f"`{name}`", SYSEX_COMMAND_PURPOSE[name], group,
                     "USB" if command["usb_only"] else "DIN, USB", "yes" if command.get("confirm") else ""])
    return table(["Code", "Command", "Purpose", "Group", "Port", "Confirm"], rows, ["right", "", "", "", "", ""])


def sysex_targets():
    rows = [[code, f"`{name}`"] for name, code in sorted(_wire()["targets"].items(), key=lambda item: item[1])]
    return table(["Target", "Name"], rows, ["right", ""])


def sysex_status():
    rows = [[code, f"`{name.upper()}`"] for name, code in sorted(_wire()["statuses"].items(), key=lambda item: item[1])]
    return table(["Code", "Status"], rows, ["right", ""])


def _bank_programs(source):
    document = read_json(PRESET_SOURCES / source)
    default_engine = document.get("engine")
    return [(program.get("engine", default_engine), program["category"]) for program in document["programs"]]


def _bank_id(bank):
    stored = _limits()
    return f"{stored['bank_folder_prefix']}{bank:0{stored['bank_folder_digits']}d}"


def factory_banks():
    rows = []
    for entry in read_json(BANKS)["programs"]:
        programs = _bank_programs(entry["source"])
        by_engine, by_category = {}, {}
        for engine, category in programs:
            by_engine[engine] = by_engine.get(engine, 0) + 1
            by_category[category] = by_category.get(category, 0) + 1
        top = sorted(by_category.items(), key=lambda item: (-item[1], item[0]))[:CATEGORY_LISTING_LIMIT]
        rows.append([_bank_id(entry['bank']), entry['title'], len(programs),
                     ", ".join(f"{engine_title(engine)} {count}" for engine, count in sorted(by_engine.items())),
                     ", ".join(f"{name} {count}" for name, count in top)])
    return table(["Bank", "Name", "Programs", "Engines", "Largest categories"], rows, ["", "", "right", "", ""])


def factory_engine(engine):
    rows = []
    for entry in read_json(BANKS)["programs"]:
        counts = {}
        for program_engine, category in _bank_programs(entry["source"]):
            if program_engine == engine:
                counts[category] = counts.get(category, 0) + 1
        if counts:
            top = sorted(counts.items(), key=lambda item: (-item[1], item[0]))[:CATEGORY_LISTING_LIMIT]
            rows.append([_bank_id(entry['bank']), entry['title'], sum(counts.values()), ", ".join(f"{name} {count}" for name, count in top)])
    return table(["Bank", "Name", "Programs", "Largest categories"], rows, ["", "", "right", ""])


def factory_patterns():
    rows = [[_bank_id(entry["bank"]), len(entry["acid"]), len(entry["linear"]), len(entry["rhythms"])]
            for entry in read_json(PATTERNS)["banks"]]
    return table(["Bank", "ACID", "LINEAR", "Euclidean"], rows, ["", "right", "right", "right"])


def wavetable_banks():
    rows = [[f"W{bank['number']:03d}", bank["name"], bank["kind"].upper()]
            for bank in read_json(WAVE_FACTORY)["banks"]]
    return table(["Bank", "Name", "Kind"], rows)


def categories():
    return " ".join(f"`{name}`" for name in _limits()["program_categories"])


def limits():
    stored = _limits()
    rows = [("Projects", stored["project_count"]),
            ("Program banks per Project", stored["bank_count"]),
            ("Slots per bank", stored["slot_max"]),
            (f"Wavetable banks ({_FIRST_WAVE_BANK}–{_LAST_WAVE_BANK})", read_json(WAVE_FORMAT)["max_banks"]),
            ("Program name characters", stored["program_name_bytes"]),
            ("Pattern name characters", stored["pattern_name_bytes"]),
            ("Euclidean steps", stored["euclidean_cell_count"])]
    return table(["Limit", "Value"], rows, ["", "right"])


def fm_algorithms(kind):
    entries = fm_graph.algorithms()
    fm_graph.validate(entries)
    return RAW_HTML_MARK + fm_graph.gallery(entries, kind == "delayed")


def generators():
    return {
        "pages": pages, "fields": fields, "section_pages": section_pages, "cc": cc, "cc_pairs": cc_pairs, "nrpn": nrpn, "nrpn_map": nrpn_map,
        "engine_ids": engine_ids, "mod_sources": mod_sources, "mod_destinations": mod_destinations,
        "sysex_identity": sysex_identity, "midi_groups": midi_groups, "sysex_commands": sysex_commands, "sysex_targets": sysex_targets,
        "sysex_status": sysex_status, "factory_banks": factory_banks, "factory_patterns": factory_patterns,
        "wavetable_banks": wavetable_banks, "factory_engine": factory_engine, "categories": categories,
        "limits": limits, "fm_algorithms": fm_algorithms, "flow": flow.generate,
    }
