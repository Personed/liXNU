#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Build a test-only staging manifest for a fixture or the pinned Intel BootKC."""
import argparse
import hashlib
import json
import runpy
import struct
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
PLANNER = runpy.run_path(str(ROOT / "tools/dev/x86_64/plan-bootkc-stage.py"))
PLAN = PLANNER["plan"]
REHEARSE_COPY = PLANNER["rehearse_copy"]
HEX_VALUE = PLANNER["hex_value"]
MACH_HEADER_BYTES = PLANNER["MACH_HEADER_BYTES"]
OTA_AUDIT = runpy.run_path(str(ROOT / "scripts/x86_64/audit-tahoe-ota.py"))
SYSTEM_AUDIT = runpy.run_path(str(ROOT / "scripts/x86_64/audit-tahoe-system-volume.py"))
PINNED_OTA = (OTA_AUDIT["OTA_BYTES"], OTA_AUDIT["OTA_SHA256"])
PINNED_COLLECTION = (SYSTEM_AUDIT["PINNED_INTEL_OTA_BOOTKC_BYTES"],
                     SYSTEM_AUDIT["PINNED_INTEL_OTA_BOOTKC_SHA256"])
ALIAS = 0xFFFFFF8000000000
CANONICAL_SLIDE = 0x02000000
PLANNER_RESERVE = 0x05000000
ALLOCATION_BYTES = 0x08000000
MAGIC = b"LIXNUBM1"
VERSION = 1
HEADER_SIZE = 128
REAL_VERSION = 2
REAL_HEADER_SIZE = 184
REAL_MAX_ENTRIES = 1024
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
            segment("__PRELINK_INFO", meta["prelink_info_unslid"], meta["prelink_info_vmsize"],
                    meta["prelink_info_fileoff"], meta["prelink_info_bytes"]),
            segment("__DATA", meta["data_unslid"], meta["data_vmsize"], meta["data_fileoff"], meta["data_filesize"]),
            segment("__HIB", meta["hib_unslid"], meta["hib_vmsize"], meta["hib_fileoff"], meta["hib_bytes"]),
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


def encode_manifest(boot, entries, source_size, source_sha256, positions, *, real_fields=None):
    version, header_size = (VERSION, HEADER_SIZE) if real_fields is None else (REAL_VERSION, REAL_HEADER_SIZE)
    header = bytearray(header_size)
    header[:8] = MAGIC
    struct.pack_into("<IIII", header, 8, version, header_size, ENTRY_SIZE, len(entries))
    struct.pack_into("<QQQQQ", header, 24, source_size, ALLOCATION_BYTES, 0x200000,
                     0x100000, boot["ksize"])
    header[64:96] = bytes.fromhex(source_sha256)
    struct.pack_into("<IIQQQ", header, 96, LAYOUT_VERSION, PLAN_VERSION, *positions)
    if real_fields is not None:
        lengths, staged_sha256 = real_fields
        struct.pack_into("<QQQ", header, 128, *lengths)
        header[152:184] = bytes.fromhex(staged_sha256)
    return bytes(header) + b"".join(struct.pack("<IIQQQ", *entry) for entry in entries)


def build_fixture_manifest(metadata, collection, mutation):
    meta = read_metadata(metadata)
    source = collection.read_bytes()
    if len(source) != meta["fileset_bytes"]:
        raise ValueError("collection size does not match fixture metadata")
    planned = PLAN(inventory(meta), CANONICAL_SLIDE, CANONICAL_SLIDE, PLANNER_RESERVE)
    boot = planned["boot_args_fields"]
    entries = []
    for placement in sorted(planned["placements"], key=lambda item: item["destination_pa"]):
        offset = placement["destination_pa"] - boot["kaddr"]
        entries.append((COPY, 0, offset, placement["copy_bytes"], placement["source_file_offset"]))
        if placement["zero_fill_bytes"]:
            entries.append((ZERO_FILL, 0, offset + placement["copy_bytes"],
                            placement["zero_fill_bytes"], 0))
    by_name = {}
    for item in planned["placements"]:
        name = bytes.fromhex(item["name_bytes_hex"]).split(b"\0", 1)[0]
        by_name[name] = item
    outer = by_name[b"__TEXT"]["destination_pa"] - boot["kaddr"]
    kernel = by_name[b"__DATA"]["destination_pa"] - boot["kaddr"]
    fixups = (by_name[b"__LINKEDIT"]["destination_pa"] + meta["fixups_fileoff"] -
              meta["linkedit_fileoff"] - boot["kaddr"])
    digest = hashlib.sha256(source).hexdigest()
    blob = encode_manifest(boot, entries, len(source), digest, (outer, kernel, fixups))
    return mutate(blob, mutation), len(entries), boot["ksize"], digest


def covered_entries(planned):
    boot = planned["boot_args_fields"]
    cursor = 0
    entries = []
    for placement in sorted(planned["placements"], key=lambda item: item["destination_pa"]):
        offset = placement["destination_pa"] - boot["kaddr"]
        copy_bytes = placement["copy_bytes"]
        zero_bytes = placement["zero_fill_bytes"]
        end = offset + copy_bytes + zero_bytes
        if offset < cursor or end > boot["ksize"]:
            raise ValueError("placement is outside the intact staging image")
        if offset > cursor:
            entries.append((ZERO_FILL, 0, cursor, offset - cursor, 0))
        if copy_bytes:
            entries.append((COPY, 0, offset, copy_bytes, placement["source_file_offset"]))
        if zero_bytes:
            entries.append((ZERO_FILL, 0, offset + copy_bytes, zero_bytes, 0))
        cursor = end
    if cursor < boot["ksize"]:
        entries.append((ZERO_FILL, 0, cursor, boot["ksize"] - cursor, 0))
    if len(entries) > REAL_MAX_ENTRIES:
        raise ValueError("staging manifest exceeds the operation limit")
    return entries


def build_real_manifest(report, collection_path):
    if (report["schema_version"] != 1 or report["status"] != "ota_boot_collection_inspected"
            or report["source_digest_verified"] is not True
            or report["catalog_target_build"] != SYSTEM_AUDIT["TARGET_BUILD"]
            or (report["bytes"], report["sha256"]) != PINNED_OTA):
        raise ValueError("a verified pinned Intel Tahoe OTA inventory is required")
    collection = report["ota_boot_collection"]
    if (collection["path"] != OTA_AUDIT["BOOT_MEMBER"]
            or (collection["bytes"], collection["sha256"]) != PINNED_COLLECTION):
        raise ValueError("the inventory does not identify the pinned Intel BootKC")
    outer = collection["fileset"].get("outer", {})
    if not outer.get("segments"):
        raise ValueError("regenerate the OTA inventory with audit-tahoe-ota.py and the current --fileset-inspector")

    planned = PLAN(report, CANONICAL_SLIDE, CANONICAL_SLIDE, PLANNER_RESERVE)
    boot = planned["boot_args_fields"]
    entries = covered_entries(planned)
    rehearsal = REHEARSE_COPY(collection_path, collection, planned)
    fileset = collection["fileset"]
    lengths = (MACH_HEADER_BYTES + fileset["load_command_bytes"],
               MACH_HEADER_BYTES + fileset["kernel"]["load_command_bytes"],
               HEX_VALUE(fileset["chained_fixups"]["datasize"]))
    positions = tuple(rehearsal["verified_positions"][name] - boot["kaddr"]
                      for name in ("outer_header", "kernel_header", "outer_fixups"))
    digest = rehearsal["source_sha256"]
    blob = encode_manifest(boot, entries, collection["bytes"], digest, positions,
                           real_fields=(lengths, rehearsal["staged_sha256"]))
    return blob, len(entries), boot["ksize"], digest


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    profile = parser.add_mutually_exclusive_group(required=True)
    profile.add_argument("--metadata", type=Path, help="synthetic fixture metadata")
    profile.add_argument("--inventory", type=Path,
                         help="fresh Intel OTA audit JSON with the full outer segment inventory")
    parser.add_argument("--collection", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--mutate", default="valid",
                        choices=["valid", "bad-version", "trailing", "zero-length", "moved-destination", "overlap-destination", "overlap-source", "truncated"])
    args = parser.parse_args()

    try:
        for input_path in (args.collection, args.inventory or args.metadata):
            if (args.output.resolve() == input_path.resolve() or
                    (args.output.exists() and args.output.samefile(input_path))):
                raise ValueError("output must be different from each input file")
        if args.inventory is not None:
            if args.mutate != "valid":
                parser.error("--mutate is only supported with --metadata")
            with args.inventory.open(encoding="utf-8") as stream:
                blob, entries, image_bytes, digest = build_real_manifest(json.load(stream), args.collection)
        else:
            blob, entries, image_bytes, digest = build_fixture_manifest(args.metadata, args.collection, args.mutate)
        args.output.write_bytes(blob)
    except (OSError, KeyError, TypeError, ValueError) as error:
        parser.error(str(error))
    print(f"BOOTKC_MANIFEST entries={entries} image_bytes={image_bytes} sha256={digest}")


if __name__ == "__main__":
    main()
