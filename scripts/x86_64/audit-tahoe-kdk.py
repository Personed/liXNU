#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Identify the Intel development kernel extracted from the Tahoe target KDK."""

import argparse
import hashlib
import json
import os
import pathlib
import plistlib
import re
import struct
import subprocess
import time
from xml.etree import ElementTree

PRODUCT_VERSION = "26.7.3"
PRODUCT_BUILD = "25G342"
DARWIN_VERSION = b"25.6.0"
XNU_VERSION = b"12377.161.15.701.48~2"
INSTALL_LOCATION = f"/Library/Developer/KDKs/KDK_{PRODUCT_VERSION}_{PRODUCT_BUILD}.kdk"
KERNEL_IDENTITY = re.compile(
    rb"Darwin Kernel Version ([0-9]+\.[0-9]+\.[0-9]+): [^\x00\r\n]{1,160}; "
    rb"root:xnu_development-([0-9]+(?:\.[0-9]+){2,}(?:~[0-9]+)?)/DEVELOPMENT_X86_64\x00"
)
HIB_ENTRY_WINDOW_BYTES = 32
MAX_UUID_CANDIDATES = 256
MAX_MATCHING_DEBUG_CANDIDATES = 16
UUID_SCAN_SECONDS = 90
DWARF_DIE = re.compile(r"^0x[0-9a-f]+:( +)(DW_TAG_\w+|NULL)\s*$", re.MULTILINE)
UUID_X86_64 = re.compile(
    r"^UUID:\s+([0-9a-f]{8}(?:-[0-9a-f]{4}){3}-[0-9a-f]{12}) \(x86_64\)",
    re.MULTILINE | re.IGNORECASE,
)


def dwarf_number(attributes, attribute):
    match = re.search(rf"^\s*{attribute}\s+\((0x[0-9a-f]+|[0-9]+)\)\s*$",
                      attributes, re.MULTILINE)
    if match:
        number = match[1]
        return int(number, 16 if number.startswith("0x") else 10)
    return None


def dwarf_name(attributes):
    match = re.search(r'^\s*DW_AT_name\s+\("([A-Za-z_]\w*)"\)\s*$',
                      attributes, re.MULTILINE | re.ASCII)
    return match[1] if match else None


def boot_args_layout(output):
    entries = list(DWARF_DIE.finditer(output))
    definitions = set()
    for index, entry in enumerate(entries):
        if entry[2] != "DW_TAG_structure_type":
            continue
        following = index + 1
        attrs = output[entry.end():entries[following].start() if following < len(entries) else None]
        if dwarf_name(attrs) != "boot_args" or "DW_AT_declaration" in attrs:
            continue
        depth = len(entry[1])
        size = dwarf_number(attrs, "DW_AT_byte_size")
        members = {}
        # The C boot_args definition contains only direct members.
        while following < len(entries):
            child = entries[following]
            child_depth = len(child[1])
            if child_depth <= depth or (child_depth == depth + 2 and child[2] == "NULL"):
                break
            if child_depth != depth + 2 or child[2] != "DW_TAG_member":
                return {"status": "incomplete"}
            following += 1
            attrs = output[child.end():entries[following].start() if following < len(entries) else None]
            name = dwarf_name(attrs)
            offset = dwarf_number(attrs, "DW_AT_data_member_location")
            if not name or name in members or offset is None or size is None or offset >= size:
                return {"status": "incomplete"}
            members[name] = offset
        if not {"Revision", "Version"} <= members.keys():
            return {"status": "incomplete"}
        definitions.add((size, tuple(sorted(members.items()))))
    if len(definitions) != 1:
        return {"status": "ambiguous" if definitions else "not_found"}
    size, members = definitions.pop()
    return {"status": "observed", "byte_size": size, "member_offsets": dict(members)}


def kernel_debug_candidates(root):
    def raise_walk_error(error):
        raise error

    for directory, _, files in os.walk(root, followlinks=False, onerror=raise_walk_error):
        parent = pathlib.Path(directory)
        bundled = (len(parent.parts) >= 4
                   and parent.parts[-3:] == ("Contents", "Resources", "DWARF")
                   and parent.parts[-4].lower().endswith(".dsym"))
        kernel_bundle = bundled and parent.parts[-4].lower().startswith("kernel")
        for name in files:
            lower = name.lower()
            if not (kernel_bundle or (lower.startswith("kernel")
                                      and (bundled or lower.endswith(".dwarf")))):
                continue
            path = parent / name
            if not path.is_symlink() and path.is_file():
                yield path


def inspect_boot_args_debug(dwarfdump, kernel, package_root):
    def dump(path, *options, timeout=90):
        return subprocess.check_output(
            [dwarfdump, *options, str(path)], text=True, timeout=timeout,
            stderr=subprocess.DEVNULL,
        )

    try:
        kernel_uuids = UUID_X86_64.findall(dump(kernel, "--uuid", timeout=15))
        if len(kernel_uuids) != 1:
            return {"status": "kernel_uuid_unavailable"}
        uuid = kernel_uuids[0].upper()
        candidates = []
        for debug in kernel_debug_candidates(package_root):
            candidates.append(debug)
            if len(candidates) > MAX_UUID_CANDIDATES:
                return {"status": "candidate_limit", "kernel_uuid": uuid,
                        "debug_candidates_at_least": len(candidates)}
        matching = []
        deadline = time.monotonic() + UUID_SCAN_SECONDS
        for debug in sorted(candidates):
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                return {"status": "uuid_scan_timeout", "kernel_uuid": uuid,
                        "debug_candidates": len(candidates)}
            try:
                uuid_output = dump(debug, "--uuid", timeout=min(remaining, 15))
            except subprocess.TimeoutExpired:
                return {"status": "uuid_scan_timeout", "kernel_uuid": uuid,
                        "debug_candidates": len(candidates)}
            if [item.upper() for item in UUID_X86_64.findall(uuid_output)] == [uuid]:
                matching.append(debug)
                if len(matching) > MAX_MATCHING_DEBUG_CANDIDATES:
                    return {"status": "matching_candidate_limit", "kernel_uuid": uuid,
                            "debug_candidates": len(candidates),
                            "matching_debug_candidates_at_least": len(matching)}
        layout = boot_args_layout("\n".join(
            dump(debug, "--arch=x86_64", "--name=boot_args", "--show-children")
            for debug in [kernel, *matching]
        ))
    except (OSError, UnicodeError, subprocess.SubprocessError):
        return {"status": "inspection_failed"}
    return {
        **layout,
        "kernel_uuid": uuid,
        "debug_source": "kernel_and_uuid_matched_symbols" if matching else "kernel",
        "debug_candidates": len(candidates),
        "matching_debug_candidates": len(matching),
    }


def inspect(package, hib_inspector, dwarfdump=None):
    # The component package puts System/Library directly under Payload.
    metadata = ElementTree.parse(package / "PackageInfo").getroot()
    if (metadata.tag != "pkg-info"
        or metadata.get("identifier") != f"com.apple.pkg.KDK.{PRODUCT_BUILD}"
        or metadata.get("install-location") != INSTALL_LOCATION):
        raise ValueError("KDK PackageInfo does not identify the target component")
    library = package / "Payload/System/Library"
    with (library / "CoreServices/SystemVersion.plist").open("rb") as source:
        version = plistlib.load(source)
    if not isinstance(version, dict) or (
        version.get("ProductVersion"), version.get("ProductBuildVersion")
    ) != (PRODUCT_VERSION, PRODUCT_BUILD):
        raise ValueError("KDK SystemVersion.plist does not identify the target")

    kernel_path = library / "Kernels/kernel.development"
    kernel = kernel_path.read_bytes()
    if len(kernel) < 32 or struct.unpack_from("<II", kernel) != (0xFEEDFACF, 0x01000007):
        raise ValueError("KDK development kernel is not a thin x86_64 Mach-O")
    if struct.unpack_from("<I", kernel, 12)[0] != 2:
        raise ValueError("KDK development kernel is not MH_EXECUTE")
    if set(KERNEL_IDENTITY.findall(kernel)) != {(DARWIN_VERSION, XNU_VERSION)}:
        raise ValueError("KDK development kernel does not have the expected Intel XNU identity")

    try:
        result = subprocess.run(
            [str(hib_inspector), "--hib-entry-metadata", str(kernel_path)],
            capture_output=True,
            text=True,
            timeout=30,
            check=False,
        )
    except (OSError, subprocess.SubprocessError) as error:
        raise ValueError("could not inspect KDK __HIB entry metadata") from error
    if result.returncode != 0:
        raise ValueError("KDK development kernel has no accepted __HIB entry metadata")
    try:
        entry_report = json.loads(result.stdout)
    except json.JSONDecodeError as error:
        raise ValueError("Mach-O inspector returned invalid __HIB metadata JSON") from error
    if not isinstance(entry_report, dict) or (
        entry_report.get("architecture") != "x86_64"
        or entry_report.get("file_size_bytes") != len(kernel)
        or entry_report.get("format") != "Mach-O 64-bit little-endian MH_EXECUTE"
        or entry_report.get("load_status") != "not_loaded"
        or entry_report.get("execution_attempted") is not False
    ):
        raise ValueError("Mach-O inspector metadata does not describe the KDK kernel")
    declared_entry = entry_report.get("entry")
    hib_entry = entry_report.get("hib_entry")
    if not isinstance(declared_entry, dict) or not isinstance(hib_entry, dict):
        raise ValueError("Mach-O inspector omitted the declared entry or __HIB metadata")
    entry_unslid = declared_entry.get("unslid")
    file_offset_text = hib_entry.get("file_offset")
    section_bytes_remaining_text = hib_entry.get("section_bytes_remaining")
    if (not isinstance(entry_unslid, str) or not re.fullmatch(r"0x[0-9a-f]{16}", entry_unslid)
        or hib_entry.get("section") != "__HIB,__text"
        or not isinstance(file_offset_text, str)
        or not re.fullmatch(r"0x[0-9a-f]{16}", file_offset_text)
        or not isinstance(section_bytes_remaining_text, str)
        or not re.fullmatch(r"0x[0-9a-f]{16}", section_bytes_remaining_text)):
        raise ValueError("Mach-O inspector returned malformed __HIB entry metadata")
    file_offset = int(file_offset_text, 16)
    section_bytes_remaining = int(section_bytes_remaining_text, 16)
    if section_bytes_remaining < HIB_ENTRY_WINDOW_BYTES:
        raise ValueError("__HIB entry hash window extends beyond __HIB,__text")
    if (file_offset > len(kernel)
        or HIB_ENTRY_WINDOW_BYTES > len(kernel) - file_offset):
        raise ValueError("__HIB entry hash window extends beyond the KDK kernel")
    hib_window = kernel[file_offset:file_offset + HIB_ENTRY_WINDOW_BYTES]

    report = {
        "product_version": PRODUCT_VERSION,
        "product_build": PRODUCT_BUILD,
        "darwin_version": DARWIN_VERSION.decode("ascii"),
        "xnu_version": XNU_VERSION.decode("ascii"),
        "architecture": "x86_64",
        "flavor": "DEVELOPMENT",
        "mach_o_file_type": "MH_EXECUTE",
        "kernel_bytes": len(kernel),
        "kernel_sha256": hashlib.sha256(kernel).hexdigest(),
        "evidence_scope": "artifact_metadata_only",
        "load_status": "not_loaded",
        "execution_attempted": False,
        "boot_verified": False,
        "handoff_verified": False,
        "hib_entry": {
            "declared_entry_unslid": entry_unslid,
            "section": "__HIB,__text",
            "file_offset": file_offset_text,
            "section_bytes_remaining": section_bytes_remaining_text,
            "window_bytes": HIB_ENTRY_WINDOW_BYTES,
            "window_sha256": hashlib.sha256(hib_window).hexdigest(),
        },
    }
    if dwarfdump is not None:
        report["boot_args_debug"] = inspect_boot_args_debug(dwarfdump, kernel_path, package.parent)
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("package", type=pathlib.Path)
    parser.add_argument("report", type=pathlib.Path)
    parser.add_argument("--hib-inspector", type=pathlib.Path, required=True)
    parser.add_argument("--dwarfdump")
    args = parser.parse_args()
    try:
        report = json.dumps(inspect(args.package, args.hib_inspector, args.dwarfdump), indent=2) + "\n"
        args.report.write_text(report, encoding="utf-8")
        print(report, end="")
    except (OSError, ValueError, plistlib.InvalidFileException, ElementTree.ParseError) as error:
        parser.exit(1, f"KDK metadata audit: {error}\n")


if __name__ == "__main__":
    main()
