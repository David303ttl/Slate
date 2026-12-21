# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Closed schema validation and derived target allocation ranges."""

from __future__ import annotations

from pathlib import Path
import re
from typing import Any

from slate_tools.common.paths import ROOT
from slate_tools.common.files import read_json
DEFAULT_DEFINITION_PATH = ROOT / "definitions" / "target" / "stm32f405.json"
SCHEMA_VERSION = 1
TARGET_DEVICE = "stm32f405rg"
UINT32_MAX = (1 << 32) - 1
UINT32_BYTES = 4
KIBIBYTE_BYTES = 1024
# These values are independent rejection guards for fixed device and BOOT
# contracts. Generated consumers still derive all emitted values from JSON.
F405_FLASH_BASE_ADDRESS = 0x08000000
F405_FLASH_SIZE_BYTES = 1024 * KIBIBYTE_BYTES
F405_FLASH_SECTOR_GROUPS = (
    {"first_sector_index": 0, "sector_count": 4,
     "sector_size_bytes": 16 * KIBIBYTE_BYTES},
    {"first_sector_index": 4, "sector_count": 1,
     "sector_size_bytes": 64 * KIBIBYTE_BYTES},
    {"first_sector_index": 5, "sector_count": 7,
     "sector_size_bytes": 128 * KIBIBYTE_BYTES},
)
LOCKED_FLASH_REGION_SECTORS = {
    "bootloader": {"first_sector_index": 0, "sector_count": 4},
    "application": {"first_sector_index": 4, "sector_count": 8},
}
F405_MEMORY_BANK_LAYOUT = {
    "sram1": {"base_address": 0x20000000, "size_bytes": 112 * KIBIBYTE_BYTES},
    "sram2": {"base_address": 0x2001C000, "size_bytes": 16 * KIBIBYTE_BYTES},
    "ccm": {"base_address": 0x10000000, "size_bytes": 64 * KIBIBYTE_BYTES},
}
RESET_RECORD_WORD_COUNT = 4
RESET_REQUEST_SIZE_BYTES = RESET_RECORD_WORD_COUNT * UINT32_BYTES
RESET_REQUEST_RESERVATION_COUNT = 1
RESET_REQUEST_START_ADDRESS = 0x2001FFF0
APPLICATION_VECTOR_TABLE_OFFSET_BYTES = 0
ARM_STACK_ALIGNMENT_BYTES = 8
REQUIRED_FLASH_REGIONS = {
    "bootloader": "firmware",
    "application": "firmware",
}
REQUIRED_MEMORY_BANKS = {"sram1", "sram2", "ccm"}
FIRMWARE_IMAGE_NAMES = {"bootloader", "application"}
STACK_BANK_NAMES = frozenset({"sram1", "ccm"})
ADDRESS_PATTERN = re.compile(r"0[xX][0-9a-fA-F]+\Z")

class LayoutError(ValueError):
    """A target layout or its generated representation violates its contract."""


def _read_object(path: Path) -> dict[str, Any]:
    try:
        value = read_json(path)
    except (OSError, ValueError) as error:
        raise LayoutError(f"cannot read layout definition '{path}': {error}") from error
    if not isinstance(value, dict):
        raise LayoutError("layout root must be a JSON object")
    return value


def _expect_keys(value: Any, expected: set[str], owner: str) -> dict[str, Any]:
    if not isinstance(value, dict):
        raise LayoutError(f"{owner} must be an object")
    actual = set(value)
    missing = expected - actual
    extra = actual - expected
    if missing:
        raise LayoutError(f"{owner} is missing fields: {', '.join(sorted(missing))}")
    if extra:
        raise LayoutError(f"{owner} has unsupported fields: {', '.join(sorted(extra))}")
    return value


def _integer(value: Any, owner: str, *, minimum: int = 0) -> int:
    if isinstance(value, bool) or not isinstance(value, int):
        raise LayoutError(f"{owner} must be an integer")
    if value < minimum or value > UINT32_MAX:
        raise LayoutError(f"{owner} must be in [{minimum}, {UINT32_MAX}]")
    return value


def _address(value: Any, owner: str) -> int:
    if not isinstance(value, str) or not ADDRESS_PATTERN.fullmatch(value):
        raise LayoutError(f"{owner} must be a hexadecimal address string")
    parsed = int(value, 16)
    if parsed > UINT32_MAX:
        raise LayoutError(f"{owner} exceeds the 32-bit address space")
    return parsed


def _name(value: Any, owner: str) -> str:
    if not isinstance(value, str) or not value or value.strip() != value:
        raise LayoutError(f"{owner} must be a non-empty, trimmed string")
    return value


def _array(value: Any, owner: str) -> list[Any]:
    if not isinstance(value, list) or not value:
        raise LayoutError(f"{owner} must be a non-empty array")
    return value


def _fits_address_range(start: int, size: int, owner: str) -> int:
    end = start + size
    if end > UINT32_MAX:
        raise LayoutError(f"{owner} end address overflows 32 bits")
    return end


def _is_power_of_two(value: int) -> bool:
    return value > 0 and value & (value - 1) == 0


def build_model(layout: dict[str, Any]) -> dict[str, Any]:
    top = _expect_keys(
        layout,
        {
            "schema_version", "target", "flash", "regions", "application",
            "memory_banks", "reservations", "stack_alignment_bytes", "stacks",
        },
        "layout",
    )
    schema_version = _integer(top["schema_version"], "schema_version", minimum=1)
    if schema_version != SCHEMA_VERSION:
        raise LayoutError(f"unsupported schema_version {schema_version}; expected {SCHEMA_VERSION}")
    target = _name(top["target"], "target")
    if target != TARGET_DEVICE:
        raise LayoutError(f"target must be '{TARGET_DEVICE}'")

    flash = _expect_keys(top["flash"], {"base_address", "size_bytes", "sector_groups"}, "flash")
    flash_base = _address(flash["base_address"], "flash.base_address")
    flash_size = _integer(flash["size_bytes"], "flash.size_bytes", minimum=1)
    if flash_base != F405_FLASH_BASE_ADDRESS:
        raise LayoutError("flash.base_address does not match the F405 main Flash base")
    if flash_size != F405_FLASH_SIZE_BYTES:
        raise LayoutError("flash.size_bytes does not match the F405 main Flash capacity")
    flash_end = _fits_address_range(flash_base, flash_size, "flash")
    sector_groups_raw = _array(flash["sector_groups"], "flash.sector_groups")
    if len(sector_groups_raw) != len(F405_FLASH_SECTOR_GROUPS):
        raise LayoutError("Flash erase-sector group count does not match the F405RG map")
    sector_groups: list[dict[str, int]] = []
    sectors: list[dict[str, int]] = []
    next_sector_index = 0
    current_address = flash_base
    for group_number, raw_group in enumerate(sector_groups_raw):
        owner = f"flash.sector_groups[{group_number}]"
        group = _expect_keys(
            raw_group,
            {"first_sector_index", "sector_count", "sector_size_bytes"},
            owner,
        )
        first_index = _integer(group["first_sector_index"], f"{owner}.first_sector_index")
        count = _integer(group["sector_count"], f"{owner}.sector_count", minimum=1)
        size = _integer(group["sector_size_bytes"], f"{owner}.sector_size_bytes", minimum=1)
        expected_group = F405_FLASH_SECTOR_GROUPS[group_number]
        if (first_index != expected_group["first_sector_index"]
                or count != expected_group["sector_count"]
                or size != expected_group["sector_size_bytes"]):
            raise LayoutError(f"{owner} does not match the F405RG erase-sector map")
        if first_index != next_sector_index:
            raise LayoutError(f"{owner} does not continue the preceding sector group")
        if not _is_power_of_two(size):
            raise LayoutError(f"{owner}.sector_size_bytes must be a power of two")
        if current_address % size:
            raise LayoutError(f"{owner} begins at an address not aligned to its erase-sector size")
        group_bytes = count * size
        if group_bytes > UINT32_MAX or current_address + group_bytes > flash_end:
            raise LayoutError(f"{owner} exceeds the declared Flash range")
        sector_groups.append({
            "first_sector_index": first_index,
            "sector_count": count,
            "sector_size_bytes": size,
            "start_address": current_address,
            "end_address_exclusive": current_address + group_bytes,
        })
        for sector_index in range(first_index, first_index + count):
            sector_start = current_address + (sector_index - first_index) * size
            sectors.append({
                "index": sector_index,
                "start_address": sector_start,
                "end_address_exclusive": sector_start + size,
                "size_bytes": size,
            })
        next_sector_index += count
        current_address += group_bytes
    if current_address != flash_end:
        raise LayoutError("Flash sector groups do not cover the declared Flash range exactly")
    if not sectors:
        raise LayoutError("Flash geometry must contain at least one erase sector")

    regions_raw = _array(top["regions"], "regions")
    regions: dict[str, dict[str, Any]] = {}
    next_region_sector = 0
    for region_number, raw_region in enumerate(regions_raw):
        owner = f"regions[{region_number}]"
        region = _expect_keys(
            raw_region,
            {"name", "first_sector_index", "sector_count", "kind"},
            owner,
        )
        name = _name(region["name"], f"{owner}.name")
        if name in regions:
            raise LayoutError(f"duplicate Flash region '{name}'")
        if name not in REQUIRED_FLASH_REGIONS:
            raise LayoutError(f"unsupported Flash region '{name}'")
        kind = _name(region["kind"], f"{owner}.kind")
        if kind != REQUIRED_FLASH_REGIONS[name]:
            raise LayoutError(f"{owner}.kind must be '{REQUIRED_FLASH_REGIONS[name]}'")
        first_index = _integer(region["first_sector_index"], f"{owner}.first_sector_index")
        count = _integer(region["sector_count"], f"{owner}.sector_count", minimum=1)
        if first_index != next_region_sector:
            raise LayoutError(f"{owner} overlaps or leaves a gap in the Flash allocation")
        expected_region = LOCKED_FLASH_REGION_SECTORS[name]
        if (first_index != expected_region["first_sector_index"]
                or count != expected_region["sector_count"]):
            raise LayoutError(f"{owner} does not match the fixed image sector allocation")
        if first_index + count > len(sectors):
            raise LayoutError(f"{owner} extends beyond the final erase sector")
        first_sector = sectors[first_index]
        last_sector = sectors[first_index + count - 1]
        regions[name] = {
            "name": name,
            "kind": kind,
            "first_sector_index": first_index,
            "sector_count": count,
            "start_address": first_sector["start_address"],
            "end_address_exclusive": last_sector["end_address_exclusive"],
            "size_bytes": last_sector["end_address_exclusive"] - first_sector["start_address"],
        }
        next_region_sector += count
    if set(regions) != set(REQUIRED_FLASH_REGIONS):
        missing = set(REQUIRED_FLASH_REGIONS) - set(regions)
        raise LayoutError(f"Flash regions missing: {', '.join(sorted(missing))}")
    if next_region_sector != len(sectors):
        raise LayoutError("Flash regions do not own every erase sector exactly once")

    application = _expect_keys(
        top["application"], {"region_name", "vector_table_offset_bytes"}, "application"
    )
    application_region_name = _name(application["region_name"], "application.region_name")
    if application_region_name != "application":
        raise LayoutError("application.region_name must name the application Flash region")
    vector_offset = _integer(
        application["vector_table_offset_bytes"], "application.vector_table_offset_bytes"
    )
    if vector_offset != APPLICATION_VECTOR_TABLE_OFFSET_BYTES:
        raise LayoutError("application vector table must begin at its Flash region base")
    application_region = regions[application_region_name]
    if vector_offset >= application_region["size_bytes"]:
        raise LayoutError("application vector table lies outside the application Flash region")
    vector_address = application_region["start_address"] + vector_offset
    if vector_address % UINT32_BYTES:
        raise LayoutError("application vector table address must be word aligned")

    banks_raw = _array(top["memory_banks"], "memory_banks")
    banks: dict[str, dict[str, int]] = {}
    for bank_number, raw_bank in enumerate(banks_raw):
        owner = f"memory_banks[{bank_number}]"
        bank = _expect_keys(raw_bank, {"name", "base_address", "size_bytes"}, owner)
        name = _name(bank["name"], f"{owner}.name")
        if name in banks:
            raise LayoutError(f"duplicate memory bank '{name}'")
        if name not in REQUIRED_MEMORY_BANKS:
            raise LayoutError(f"unsupported memory bank '{name}'")
        start = _address(bank["base_address"], f"{owner}.base_address")
        size = _integer(bank["size_bytes"], f"{owner}.size_bytes", minimum=1)
        expected_bank = F405_MEMORY_BANK_LAYOUT[name]
        if (start != expected_bank["base_address"] or size != expected_bank["size_bytes"]):
            raise LayoutError(f"{owner} does not match the physical F405 memory bank")
        end = _fits_address_range(start, size, owner)
        banks[name] = {"name": name, "start_address": start,
                       "end_address_exclusive": end, "size_bytes": size}
    if set(banks) != REQUIRED_MEMORY_BANKS:
        missing = REQUIRED_MEMORY_BANKS - set(banks)
        raise LayoutError(f"memory banks missing: {', '.join(sorted(missing))}")
    address_order = sorted(banks.values(), key=lambda bank: bank["start_address"])
    for previous, following in zip(address_order, address_order[1:]):
        if previous["end_address_exclusive"] > following["start_address"]:
            raise LayoutError(f"memory banks '{previous['name']}' and '{following['name']}' overlap")

    reservations_raw = _array(top["reservations"], "reservations")
    if len(reservations_raw) != RESET_REQUEST_RESERVATION_COUNT:
        raise LayoutError("exactly one shared SRAM reset-request reservation is required")
    reservation_raw = _expect_keys(
        reservations_raw[0], {"name", "bank_name", "placement", "size_bytes"},
        "reservations[0]",
    )
    reservation_name = _name(reservation_raw["name"], "reservations[0].name")
    reservation_bank_name = _name(reservation_raw["bank_name"], "reservations[0].bank_name")
    placement = _name(reservation_raw["placement"], "reservations[0].placement")
    reservation_size = _integer(
        reservation_raw["size_bytes"], "reservations[0].size_bytes", minimum=1
    )
    if reservation_name != "reset_request" or reservation_bank_name != "sram2":
        raise LayoutError("the shared reset_request reservation must be in SRAM2")
    if placement != "bank_end":
        raise LayoutError("reservations[0].placement must be 'bank_end'")
    if reservation_size % UINT32_BYTES:
        raise LayoutError("reset_request reservation size must be a whole number of 32-bit words")
    if reservation_size != RESET_REQUEST_SIZE_BYTES:
        raise LayoutError("reset_request size does not match the four-word reset-request record")
    reservation_bank = banks[reservation_bank_name]
    if reservation_size >= reservation_bank["size_bytes"]:
        raise LayoutError("reset_request reservation leaves no usable SRAM2")
    reservation_start = reservation_bank["end_address_exclusive"] - reservation_size
    if reservation_start != RESET_REQUEST_START_ADDRESS:
        raise LayoutError("reset_request address does not match the locked SRAM2 reservation")
    if reservation_start % UINT32_BYTES:
        raise LayoutError("reset_request reservation start must be word aligned")
    reservation = {
        "name": reservation_name,
        "bank_name": reservation_bank_name,
        "start_address": reservation_start,
        "end_address_exclusive": reservation_bank["end_address_exclusive"],
        "size_bytes": reservation_size,
    }

    stack_alignment = _integer(
        top["stack_alignment_bytes"], "stack_alignment_bytes", minimum=1
    )
    if not _is_power_of_two(stack_alignment):
        raise LayoutError("stack_alignment_bytes must be a power of two")
    if stack_alignment != ARM_STACK_ALIGNMENT_BYTES:
        raise LayoutError("stack_alignment_bytes must satisfy the ARM procedure-call standard")
    stacks_raw = _array(top["stacks"], "stacks")
    stacks: dict[str, dict[str, Any]] = {}
    for stack_number, raw_stack in enumerate(stacks_raw):
        owner = f"stacks[{stack_number}]"
        stack = _expect_keys(raw_stack, {"image_name", "bank_name", "size_bytes"}, owner)
        image_name = _name(stack["image_name"], f"{owner}.image_name")
        bank_name = _name(stack["bank_name"], f"{owner}.bank_name")
        size = _integer(stack["size_bytes"], f"{owner}.size_bytes", minimum=1)
        if image_name not in FIRMWARE_IMAGE_NAMES:
            raise LayoutError(f"{owner}.image_name must identify a firmware image")
        if image_name in stacks:
            raise LayoutError(f"duplicate stack allocation for '{image_name}'")
        if bank_name not in STACK_BANK_NAMES:
            raise LayoutError(f"{owner}.bank_name must be one of: {', '.join(sorted(STACK_BANK_NAMES))}")
        bank = banks[bank_name]
        if size >= bank["size_bytes"]:
            raise LayoutError(f"{owner}.size_bytes leaves no {bank_name} for image sections")
        start = bank["end_address_exclusive"] - size
        end = bank["end_address_exclusive"]
        if start % stack_alignment or end % stack_alignment:
            raise LayoutError(f"{owner} bounds do not satisfy stack_alignment_bytes")
        if reservation["bank_name"] == bank_name and _ranges_overlap(
            start, end, reservation["start_address"], reservation["end_address_exclusive"]
        ):
            raise LayoutError(f"{owner} overlaps the reset_request reservation")
        stacks[image_name] = {
            "image_name": image_name,
            "bank_name": bank_name,
            "start_address": start,
            "end_address_exclusive": end,
            "size_bytes": size,
            "alignment_bytes": stack_alignment,
        }
    if set(stacks) != FIRMWARE_IMAGE_NAMES:
        missing = FIRMWARE_IMAGE_NAMES - set(stacks)
        raise LayoutError(f"stack allocations missing: {', '.join(sorted(missing))}")

    return {
        "schema_version": schema_version,
        "target": target,
        "flash": {
            "base_address": flash_base,
            "end_address_exclusive": flash_end,
            "size_bytes": flash_size,
            "sector_groups": sector_groups,
            "sectors": sectors,
        },
        "regions": regions,
        "application_vector_address": vector_address,
        "application_metadata_sector": sectors[regions["application"]["first_sector_index"]],
        "memory_banks": banks,
        "reservation": reservation,
        "stack_alignment_bytes": stack_alignment,
        "stacks": stacks,
    }


def _ranges_overlap(start_a: int, end_a: int, start_b: int, end_b: int) -> bool:
    return start_a < end_b and start_b < end_a


def validate_layout(layout: dict[str, Any]) -> dict[str, Any]:
    """Validate the closed layout schema and return derived F405 allocation ranges."""
    return build_model(layout)


def load_validated_layout(path: str | Path | None = None) -> tuple[dict[str, Any], dict[str, Any]]:
    """Load and validate the canonical layout or a test fixture, returning layout and model."""
    definition_path = Path(path) if path is not None else DEFAULT_DEFINITION_PATH
    layout = _read_object(definition_path)
    return layout, validate_layout(layout)


def load_layout(path: str | Path | None = None) -> dict[str, Any]:
    """Load and validate the canonical layout or a test fixture."""
    return load_validated_layout(path)[0]
