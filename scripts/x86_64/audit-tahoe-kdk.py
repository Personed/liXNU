#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Identify the Intel development kernel extracted from the Tahoe target KDK."""

import argparse
import hashlib
import json
import pathlib
import plistlib
import re
import struct
import subprocess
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


def inspect(package, hib_inspector):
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

    return {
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


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("package", type=pathlib.Path)
    parser.add_argument("report", type=pathlib.Path)
    parser.add_argument("--hib-inspector", type=pathlib.Path, required=True)
    args = parser.parse_args()
    try:
        report = json.dumps(inspect(args.package, args.hib_inspector), indent=2) + "\n"
        args.report.write_text(report, encoding="utf-8")
        print(report, end="")
    except (OSError, ValueError, plistlib.InvalidFileException, ElementTree.ParseError) as error:
        parser.exit(1, f"KDK metadata audit: {error}\n")


if __name__ == "__main__":
    main()
