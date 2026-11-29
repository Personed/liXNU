#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Validate a physical staging plan from Intel OTA BootKC inspection metadata."""

import argparse
import json
from pathlib import Path
import sys

ALIAS = 0xFFFFFF8000000000
IMAGE_BASE = 0x100000
PA_END = 1 << 32
PAGE_BYTES = 4096
RESERVATION_ALIGNMENT = 1 << 21
MACH_HEADER_BYTES = 32


def hex_value(value):
    if not isinstance(value, str) or not value.startswith("0x"):
        raise ValueError("expected a hexadecimal address or length")
    number = int(value, 16)
    if not 0 <= number < 1 << 64:
        raise ValueError("address or length exceeds 64 bits")
    return number


def end_without_overlap(spans, description):
    end = 0
    for start, size in sorted(spans):
        if start < end:
            raise ValueError(f"overlapping {description} ranges")
        end = start + size
    return end


def plan(report, slide, owned_pa, owned_bytes):
    collection = report["ota_boot_collection"]
    fileset = collection["fileset"]
    outer = fileset["outer"]
    if fileset["status"] != "accepted" or fileset["file_type"] != 12 or outer["segment_result"] != 0:
        raise ValueError("successful outer Intel fileset inspection required")
    file_bytes = collection["bytes"]
    if type(file_bytes) is not int or file_bytes <= 0:
        raise ValueError("collection byte size is invalid")
    command_bytes = fileset["load_command_bytes"]
    if type(command_bytes) is not int or command_bytes < 8 or command_bytes % 8:
        raise ValueError("invalid outer load command size")
    header_bytes = MACH_HEADER_BYTES + command_bytes
    owned_end = owned_pa + owned_bytes
    if (owned_pa <= 0 or owned_bytes <= 0 or owned_end > PA_END
            or (owned_pa | owned_bytes) % RESERVATION_ALIGNMENT):
        raise ValueError("reservation must be nonzero, 2 MiB aligned, and below 4 GiB")
    if not 0 <= slide < PA_END or slide % PAGE_BYTES:
        raise ValueError("slide must be a 4 KiB-aligned 32-bit offset")

    placements = []
    file_spans = []
    memory_spans = []
    header = None
    for segment in outer["segments"]:
        name = bytes.fromhex(segment["name_bytes_hex"])
        if len(name) != 16:
            raise ValueError("invalid segment name width")
        name = name.split(b"\0", 1)[0]
        va = hex_value(segment["vmaddr"])
        vm_bytes = hex_value(segment["vmsize"])
        fileoff = hex_value(segment["fileoff"])
        size = hex_value(segment["filesize"])
        if fileoff > file_bytes or size > file_bytes - fileoff or size > vm_bytes:
            raise ValueError("segment file range does not fit the collection or its VM range")
        if va < ALIAS:
            raise ValueError("segment VM address is below the bootstrap high alias")
        pa = va - ALIAS + slide
        if name == b"__TEXT":
            if header is not None or fileoff != 0 or size < header_bytes:
                raise ValueError("unique outer __TEXT must cover the header and load commands")
            header = pa
        if not vm_bytes:
            continue
        if pa < owned_pa or pa + vm_bytes > owned_end:
            raise ValueError("slid segment lies outside the reservation")
        if size:
            file_spans.append((fileoff, size))
        memory_spans.append((pa, vm_bytes))
        placements.append({
            "name_bytes_hex": segment["name_bytes_hex"],
            "source_file_offset": fileoff,
            "copy_bytes": size,
            "destination_pa": pa,
            "zero_fill_bytes": vm_bytes - size,
        })

    image_pa = IMAGE_BASE + slide
    if header is None or not memory_spans or min(pa for pa, _ in memory_spans) != image_pa:
        raise ValueError("fileset does not match the pinned x86 image base")
    image_end = end_without_overlap(memory_spans, "slid physical")
    end_without_overlap(file_spans, "file")
    first_free = (image_end + PAGE_BYTES - 1) // PAGE_BYTES * PAGE_BYTES
    if first_free >= PA_END or first_free > owned_end:
        raise ValueError("rounded bootstrap allocation start leaves the reservation")

    return {
        "status": "staging_plan",
        "reservation_pa": owned_pa,
        "reservation_bytes": owned_bytes,
        "boot_args_fields": {
            "Version": 2,
            "Revision": 1,
            "KC_hdrs_vaddr": header,
            "kaddr": image_pa,
            "ksize": image_end - image_pa,
            "kslide": slide,
        },
        "first_free_pa": first_free,
        "placement_count": len(placements),
        "placements": placements,
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("inventory", type=Path, help="JSON from the Intel Tahoe OTA audit")
    parser.add_argument("--slide", required=True, type=lambda s: int(s, 0))
    parser.add_argument("--reservation-pa", required=True, type=lambda s: int(s, 0))
    parser.add_argument("--reservation-bytes", required=True, type=lambda s: int(s, 0))
    args = parser.parse_args()
    try:
        with args.inventory.open() as stream:
            inventory = json.load(stream)
        result = plan(inventory, args.slide, args.reservation_pa, args.reservation_bytes)
    except (OSError, KeyError, TypeError, ValueError) as exc:
        print(f"BootKC staging plan: {exc}", file=sys.stderr)
        return 1
    json.dump(result, sys.stdout, indent=2)
    print()
    return 0


if __name__ == "__main__":
    sys.exit(main())
