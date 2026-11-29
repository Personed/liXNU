#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Build the test-only firmware manifest for synthetic BootKC placement staging."""
import argparse
import hashlib
import struct
import subprocess
import runpy
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
PLAN = runpy.run_path(str(ROOT / "tools/dev/x86_64/plan-bootkc-stage.py"))["plan"]
ALIAS = 0xFFFFFF8000000000
CANONICAL_SLIDE = 0x02000000
PLANNER_RESERVE = 0x05000000
ALLOCATION_BYTES = 0x08000000
MAGIC = b"LIXNUBM1"
VERSION = 1
HEADER_SIZE = 128
ENTRY_SIZE = 32
LAYOUT_VERSION = 1
PLAN_VERSION = 1
COPY = 1
ZERO_FILL = 2


def segment(name, unslid_pa, vmsize, fileoff, filesize):
    return {
        "name_bytes_hex": name.encode().ljust(16, b"\0").hex(),
        "vmaddr": hex(ALIAS + unslid_pa), "vmsize": hex(vmsize),
        "fileoff": hex(fileoff), "filesize": hex(filesize),
    }


def inventory(meta):
    return {"ota_boot_collection": {"bytes": meta["fileset_bytes"], "fileset": {
        "status": "accepted", "file_type": 12,
        "load_command_bytes": meta["load_command_bytes"],
        "outer": {"segment_result": 0, "segments": [
            segment("__TEXT", meta["text_unslid"], meta["text_vmsize"], meta["text_fileoff"], meta["text_bytes"]),
            segment("__HIB", meta["hib_unslid"], meta["hib_vmsize"], meta["hib_fileoff"], meta["hib_bytes"]),
            segment("__DATA", meta["data_unslid"], meta["data_vmsize"], meta["data_fileoff"], meta["data_filesize"]),
            segment("__LINKEDIT", meta["linkedit_unslid"], meta["linkedit_vmsize"], meta["linkedit_fileoff"], meta["linkedit_bytes"]),
        ]},
    }}}


def read_metadata(path):
    meta = {}
    for line in path.read_text().splitlines():
        key, value = line.split("=", 1)
        meta[key] = int(value, 16)
    return meta


def mutate(data, kind):
    blob = bytearray(data)
    if kind == "bad-version":
        struct.pack_into("<I", blob, 8, 0xdead)
    elif kind == "trailing":
        blob.extend(b"X")
    elif kind == "zero-length":
        struct.pack_into("<Q", blob, HEADER_SIZE + 16, 0)
    elif kind == "moved-destination":
        struct.pack_into("<Q", blob, HEADER_SIZE + ENTRY_SIZE + 8,
                         struct.unpack_from("<Q", blob, HEADER_SIZE + ENTRY_SIZE + 8)[0] + 0x1000)
    elif kind == "overlap-destination":
        overlapping = struct.unpack_from("<Q", blob, HEADER_SIZE + ENTRY_SIZE + 8)[0]
        struct.pack_into("<Q", blob, HEADER_SIZE + 8, overlapping)
    elif kind == "overlap-source":
        overlapping = struct.unpack_from("<Q", blob, HEADER_SIZE + ENTRY_SIZE + 24)[0]
        struct.pack_into("<Q", blob, HEADER_SIZE + 24, overlapping)
    elif kind == "truncated":
        blob = blob[:-1]
    elif kind != "valid":
        raise ValueError(kind)
    return bytes(blob)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--metadata", type=Path, required=True)
    parser.add_argument("--collection", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--mutate", default="valid",
                        choices=["valid", "bad-version", "trailing", "zero-length", "moved-destination", "overlap-destination", "overlap-source", "truncated"])
    args = parser.parse_args()

    meta = read_metadata(args.metadata)
    source = args.collection.read_bytes()
    if len(source) != meta["fileset_bytes"]:
        parser.error("collection size does not match fixture metadata")
    planned = PLAN(inventory(meta), CANONICAL_SLIDE, CANONICAL_SLIDE, PLANNER_RESERVE)
    boot = planned["boot_args_fields"]
    entries = []
    for placement in sorted(planned["placements"], key=lambda item: item["destination_pa"]):
        offset = placement["destination_pa"] - boot["kaddr"]
        entries.append((COPY, 0, offset, placement["copy_bytes"], placement["source_file_offset"]))
        if placement["zero_fill_bytes"]:
            entries.append((ZERO_FILL, 0, offset + placement["copy_bytes"],
                            placement["zero_fill_bytes"], 0))
    header = bytearray(HEADER_SIZE)
    header[:8] = MAGIC
    struct.pack_into("<IIII", header, 8, VERSION, HEADER_SIZE, ENTRY_SIZE, len(entries))
    struct.pack_into("<QQQQQ", header, 24, len(source), ALLOCATION_BYTES, 0x200000,
                     0x100000, boot["ksize"])
    header[64:96] = hashlib.sha256(source).digest()
    struct.pack_into("<II", header, 96, LAYOUT_VERSION, PLAN_VERSION)
    positions = {item["destination_pa"]: item for item in planned["placements"]}
    by_name = {}
    for item in planned["placements"]:
        name = bytes.fromhex(item["name_bytes_hex"]).split(b"\0", 1)[0]
        by_name[name] = item
    outer = by_name[b"__TEXT"]["destination_pa"] - boot["kaddr"]
    kernel = by_name[b"__DATA"]["destination_pa"] - boot["kaddr"]
    fixups = (by_name[b"__LINKEDIT"]["destination_pa"] + meta["fixups_fileoff"] -
              meta["linkedit_fileoff"] - boot["kaddr"])
    struct.pack_into("<QQQ", header, 104, outer, kernel, fixups)
    blob = bytes(header) + b"".join(
        struct.pack("<IIQQQ", *entry) for entry in entries
    )
    args.output.write_bytes(mutate(blob, args.mutate))
    print(f"BOOTKC_MANIFEST entries={len(entries)} image_bytes={boot['ksize']} sha256={hashlib.sha256(source).hexdigest()}")


if __name__ == "__main__":
    main()
