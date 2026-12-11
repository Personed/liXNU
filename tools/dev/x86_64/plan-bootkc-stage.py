#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Plan BootKC placement and optionally rehearse copies and rebases in userspace."""

import argparse
import hashlib
import json
import mmap
import os
from pathlib import Path
import stat
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "scripts/x86_64"))
from inspect_bootkc_fixups import MACH_HEADER_64, outer_segments, rehearse_primary_fixups

ALIAS = 0xFFFFFF8000000000
IMAGE_BASE = 0x100000
PA_END = 1 << 32
PAGE_BYTES = 4096
RESERVATION_ALIGNMENT = 1 << 21
MACH_HEADER_BYTES = MACH_HEADER_64.size
COPY_CHUNK_BYTES = 1 << 20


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


def inventory_segment(segment):
    name = bytes.fromhex(segment["name_bytes_hex"])
    if len(name) != 16:
        raise ValueError("invalid segment name width")
    return (
        name.rstrip(b"\0"),
        hex_value(segment["vmaddr"]),
        hex_value(segment["vmsize"]),
        hex_value(segment["fileoff"]),
        hex_value(segment["filesize"]),
    )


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
        name, va, vm_bytes, fileoff, size = inventory_segment(segment)
        if fileoff > file_bytes or size > file_bytes - fileoff or size > vm_bytes:
            raise ValueError("segment file range does not fit the collection or its VM range")
        if va < ALIAS:
            raise ValueError("segment VM address is below the bootstrap high alias")
        pa = va - ALIAS + slide
        if name.split(b"\0", 1)[0] == b"__TEXT":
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


def apply_placements(source, image, result):
    image_pa = result["boot_args_fields"]["kaddr"]
    zeroes = bytes(COPY_CHUNK_BYTES)
    for placement in result["placements"]:
        dest = placement["destination_pa"] - image_pa
        source.seek(placement["source_file_offset"])
        copy_end = dest + placement["copy_bytes"]
        for start in range(dest, copy_end, COPY_CHUNK_BYTES):
            end = min(start + COPY_CHUNK_BYTES, copy_end)
            chunk = source.read(end - start)
            if len(chunk) != end - start:
                raise ValueError("BootKC source truncated during copies")
            image[start:end] = chunk
            if image[start:end] != chunk:
                raise ValueError("BootKC segment readback mismatch")
        fill_end = copy_end + placement["zero_fill_bytes"]
        for start in range(copy_end, fill_end, COPY_CHUNK_BYTES):
            end = min(start + COPY_CHUNK_BYTES, fill_end)
            chunk = zeroes[:end - start]
            image[start:end] = chunk
            if image[start:end] != chunk:
                raise ValueError("BootKC zero-fill readback mismatch")


def verify_boot_ranges(source, image, fileset, result):
    boot = result["boot_args_fields"]
    kernel = fileset["kernel"]
    fixups = fileset["chained_fixups"]
    fixups_fileoff = hex_value(fixups["dataoff"])
    linkedit = fixups["linkedit"]
    slide = boot["kslide"]
    ranges = (
        ("outer_header", 0, MACH_HEADER_BYTES + fileset["load_command_bytes"], boot["KC_hdrs_vaddr"]),
        ("kernel_header", hex_value(kernel["fileoff"]), MACH_HEADER_BYTES + kernel["load_command_bytes"],
         hex_value(kernel["vmaddr"]) - ALIAS + slide),
        ("outer_fixups", fixups_fileoff, hex_value(fixups["datasize"]),
         hex_value(linkedit["vmaddr"]) - ALIAS + slide + fixups_fileoff - hex_value(linkedit["fileoff"])),
    )
    positions = {}
    for name, offset, size, pa in ranges:
        if size <= 0 or not any(
            0 <= offset - p["source_file_offset"] <= p["copy_bytes"] - size
            and pa == p["destination_pa"] + offset - p["source_file_offset"]
            for p in result["placements"]
        ):
            raise ValueError(f"{name} does not match a file-backed placement")
        source.seek(offset)
        dest = pa - boot["kaddr"]
        for start in range(dest, dest + size, COPY_CHUNK_BYTES):
            end = min(start + COPY_CHUNK_BYTES, dest + size)
            if image[start:end] != source.read(end - start):
                raise ValueError(f"{name} readback mismatch")
        positions[name] = pa
    return positions


def verify_source_layout(source, source_size, fileset):
    source.seek(0)
    header = source.read(MACH_HEADER_BYTES)
    if len(header) != MACH_HEADER_BYTES:
        raise ValueError("truncated outer BootKC header")
    command_bytes = MACH_HEADER_64.unpack(header)[5]
    if command_bytes != fileset["load_command_bytes"]:
        raise ValueError("outer load command size does not match the BootKC inventory")
    if command_bytes > source_size - MACH_HEADER_BYTES:
        raise ValueError("outer load commands exceed the BootKC source")
    prefix = header + source.read(command_bytes)
    segments = outer_segments(prefix, file_size=source_size)
    actual = [
        (name, vmaddr, vmsize, fileoff, filesize)
        for name, vmaddr, vmsize, fileoff, filesize, _ in segments
    ]
    expected = [inventory_segment(segment) for segment in fileset["outer"]["segments"]]
    if actual != expected:
        raise ValueError("outer segment inventory does not match the BootKC source")


def rehearse_copy(path, collection, result, staged_image=None, *, rehearse_fixups=False):
    fd = os.open(path, os.O_RDONLY | os.O_NONBLOCK)
    with os.fdopen(fd, "rb") as source:
        before = os.fstat(fd)
        if not stat.S_ISREG(before.st_mode) or before.st_size != collection["bytes"]:
            raise ValueError("BootKC source must be a regular file of the inventoried size")
        digest = hashlib.sha256()
        remaining = before.st_size
        while remaining:
            chunk = source.read(min(remaining, COPY_CHUNK_BYTES))
            if not chunk:
                raise ValueError("BootKC source truncated during hashing")
            digest.update(chunk)
            remaining -= len(chunk)
        sha256 = digest.hexdigest()
        if sha256 != collection["sha256"]:
            raise ValueError("BootKC source SHA-256 does not match inventory")
        verify_source_layout(source, before.st_size, collection["fileset"])

        with mmap.mmap(-1, result["boot_args_fields"]["ksize"], flags=mmap.MAP_PRIVATE) as image:
            apply_placements(source, image, result)
            positions = verify_boot_ranges(source, image, collection["fileset"], result)
            fixup_rehearsal = None
            if rehearse_fixups:
                fixups = collection["fileset"]["chained_fixups"]
                boot = result["boot_args_fields"]
                with mmap.mmap(fd, 0, access=mmap.ACCESS_READ) as original:
                    rebased, count = rehearse_primary_fixups(
                        original, image, hex_value(fixups["dataoff"]), hex_value(fixups["datasize"]),
                        slide=boot["kslide"], staged_vm_base=ALIAS + boot["kaddr"],
                    )
                verify_boot_ranges(source, rebased, collection["fileset"], result)
                fixup_rehearsal = {"rebased_words": count,
                                   "rebased_sha256": hashlib.sha256(rebased).hexdigest()}
            after = os.fstat(fd)
            if (before.st_size, before.st_ctime_ns, before.st_mtime_ns) != (
                after.st_size, after.st_ctime_ns, after.st_mtime_ns
            ):
                raise ValueError("BootKC source changed during rehearsal")
            image_sha256 = hashlib.sha256(image).hexdigest()
            if staged_image is not None:
                output_fd = os.open(staged_image, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
                try:
                    with os.fdopen(output_fd, "wb") as output:
                        for start in range(0, len(image), COPY_CHUNK_BYTES):
                            output.write(image[start:start + COPY_CHUNK_BYTES])
                except BaseException:
                    os.unlink(staged_image)
                    raise

    report = {
        "source_sha256": sha256,
        "staged_sha256": image_sha256,
        "copied_bytes": sum(p["copy_bytes"] for p in result["placements"]),
        "zero_filled_bytes": sum(p["zero_fill_bytes"] for p in result["placements"]),
        "verified_positions": positions,
    }
    if fixup_rehearsal is not None:
        report["primary_fixup_rehearsal"] = fixup_rehearsal
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("inventory", type=Path, help="JSON from the Intel Tahoe OTA audit")
    parser.add_argument("--bootkc", type=Path,
                        help="verify the inventory against the BootKC file and rehearse the plan")
    parser.add_argument("--staged-image", type=Path,
                        help="write the verified private staging image to a new file")
    parser.add_argument("--rehearse-fixups", action="store_true",
                        help="report a private rebase rehearsal while preserving pre-rebase staging bytes")
    parser.add_argument("--slide", required=True, type=lambda s: int(s, 0))
    parser.add_argument("--reservation-pa", required=True, type=lambda s: int(s, 0))
    parser.add_argument("--reservation-bytes", required=True, type=lambda s: int(s, 0))
    args = parser.parse_args()
    if (args.staged_image is not None or args.rehearse_fixups) and args.bootkc is None:
        parser.error("--staged-image and --rehearse-fixups require --bootkc")
    try:
        with args.inventory.open() as stream:
            inventory = json.load(stream)
        result = plan(inventory, args.slide, args.reservation_pa, args.reservation_bytes)
        if args.bootkc is not None:
            result["copy_rehearsal"] = rehearse_copy(
                args.bootkc, inventory["ota_boot_collection"], result, args.staged_image,
                rehearse_fixups=args.rehearse_fixups,
            )
    except (OSError, KeyError, TypeError, ValueError) as exc:
        print(f"BootKC staging plan: {exc}", file=sys.stderr)
        return 1
    json.dump(result, sys.stdout, indent=2)
    print()
    return 0


if __name__ == "__main__":
    sys.exit(main())
