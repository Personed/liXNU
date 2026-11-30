#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Inventory the ZIP directory of the pinned Intel Tahoe software update."""

import argparse
import hashlib
import json
import mmap
import os
from pathlib import Path, PurePosixPath
import plistlib
import re
import stat
import struct
import subprocess
import sys
import tempfile
from xml.parsers.expat import ExpatError
import zipfile


# AppleDB record 25G342 at 2d59226769714041389efda35daf4b9a938ba8a9.
OTA_URL = (
    "https://updates.cdn-apple.com/2026FallFCS/f3454894-99b2-4749-b569-b52fcfc410ea/"
    "com_apple_MobileAsset_MacSoftwareUpdate/f8edc36b86d55418b3534012d22e69c96720f6c3.zip"
)
OTA_BYTES = 1461006831
OTA_SHA256 = "b7b97ed3337af7408879da969964328f6d78282ab837333d1cc2f0507f4019a4"
BOOT_MEMBER = "AssetData/boot/System/Library/KernelCollections/BootKernelExtensions.kc"
BOOT_MEMBER_BYTES = 67_600_384
# Counts captured from the successful fileset audit of the pinned 25G342 OTA.
PINNED_BOOTKC_NLIST_COUNTS = {
    "fileset_entry_count": 204,
    "audited_member_count": 204,
    "backed_member_count": 204,
    "member_with_symtab_count": 204,
    "member_with_linkedit_count": 204,
    "member_with_nonempty_nlist_count": 204,
    "duplicate_symtab_command_count": "0",
    "duplicate_linkedit_segment_count": "0",
    "nlist_span_count": "204",
    "nlist_entry_count": "255845",
    "nlist_byte_count": "4093520",
    "nlist_span_overlap_pair_count": "0",
    "nlist_span_overlap_analysis_complete": True,
}
SYSTEM_BOOTKC = "System/Library/KernelCollections/BootKernelExtensions.kc"
SYSTEM_BOOTKC_DELTA = f"AssetData/payloadv2/patches/{SYSTEM_BOOTKC}"
DELTA_HEADER = struct.Struct("<8sQQQQ20sQ20s")
PREREQUISITE_BUILD = "25G76"
XNU_RELEASE_PATTERN = re.compile(rb"xnu-([0-9]+(?:\.[0-9]+){2,}(?:~[0-9]+)?)/RELEASE_X86_64\b")
TARGET_XNU_RELEASE = "12377.161.15.701.48~2"
AMD_VANILLA_COMMIT = "eaf52ef292abf4ebec899df6d48626569ba50cc6"
AMD_VANILLA_PATCHES_SHA256 = "4bc820109b3d020c3c547fa23c49e0098e4f4a2c625ed6184dd54e390e84e1ab"
# config/version.c.template defines the two NUL-terminated Darwin banners.
KERNEL_BANNER = re.compile(
    rb"Darwin Kernel Version ([0-9]+\.[0-9]+\.[0-9]+):[^;\x00\r\n]{1,240};[ \t]+"
    rb"[^:\x00\r\n]{1,32}:xnu-([0-9]+(?:\.[0-9]+){2,}(?:~[0-9]+)?)/RELEASE_X86_64\x00"
)
KERNEL_BANNER_SEGMENTS = {name.ljust(16, b"\0") for name in (b"__TEXT", b"__DATA_CONST")}
COLLECTION_NAMES = {"BootKernelExtensions.kc", "SystemKernelExtensions.kc"}
COLLECTION_DELTAS = {f"{name}.bxdiff" for name in COLLECTION_NAMES}
PAYLOAD_ROOT = PurePosixPath("AssetData/payloadv2")
NAMED_PAYLOADS = {PAYLOAD_ROOT / name for name in ("data_payload", "firmlinks_payload")}
PAYLOAD_PART = re.compile(r"payload\.\d+(?:\.(?:yaa|aar|aea))?", re.ASCII)
MAX_REPORT_ENTRIES = 32
ENTRY_WINDOW_BYTES = 32
TARGET_ENTRY_WINDOW_FILE_OFFSET = "0x000000000126c000"
STAGE_TOOL = Path(__file__).resolve().parents[2] / "tools/dev/x86_64/plan-bootkc-stage.py"
# The proposed 80 MiB reservation used by the target 25G342 placement audit.
STAGE_PA = "0x02000000"
STAGE_BYTES = "0x05000000"


class AuditError(Exception):
    pass


def entry_kind(filename):
    path = PurePosixPath(filename)
    name = path.name
    is_collection = name in COLLECTION_NAMES or name in COLLECTION_DELTAS
    if path.is_relative_to(PAYLOAD_ROOT / "ecc_data"):
        return "collection_ecc" if is_collection else None
    if path.is_relative_to(PAYLOAD_ROOT / "patches"):
        return "collection_delta" if is_collection else None
    if name in COLLECTION_DELTAS:
        return "collection_delta"
    if name in COLLECTION_NAMES:
        return "collection_file"
    if name.endswith(".bom"):
        return "bom"
    if path in NAMED_PAYLOADS or PAYLOAD_PART.fullmatch(name) or name.endswith((".yaa", ".aar", ".aea")):
        return "payload_archive"
    return None


def inventory(archive):
    entries = archive.infolist()
    groups = {kind: {"count": 0, "entries": []} for kind in (
        "collection_file", "collection_delta", "collection_ecc", "bom", "payload_archive",
    )}
    for entry in entries:
        mode = entry.external_attr >> 16
        if entry.is_dir() or (entry.create_system == 3 and stat.S_ISLNK(mode)):
            continue
        kind = entry_kind(entry.filename)
        if kind is None:
            continue
        group = groups[kind]
        group["count"] += 1
        if len(group["entries"]) < MAX_REPORT_ENTRIES:
            group["entries"].append({"path": entry.filename, "bytes": entry.file_size})
    return {"zip_entries": len(entries), "matches": groups}


def rehearse_staging(collection, report):
    inventory_path = collection.with_name("staging-inventory.json")
    inventory_path.write_text(json.dumps({"ota_boot_collection": report}), encoding="utf-8")
    result = subprocess.run([
        sys.executable, str(STAGE_TOOL), str(inventory_path), "--bootkc", str(collection),
        "--slide", STAGE_PA, "--reservation-pa", STAGE_PA, "--reservation-bytes", STAGE_BYTES,
    ], capture_output=True, text=True, timeout=120)
    if result.returncode:
        raise AuditError(f"BootKC copy rehearsal failed: {result.stderr.strip()}")
    plan = json.loads(result.stdout)
    return {key: plan[key] for key in (
        "reservation_pa", "reservation_bytes", "boot_args_fields", "first_free_pa",
        "placement_count", "copy_rehearsal",
    )}


def inspect_kernel_identity(image, kernel):
    """Attribute the pinned Darwin banner to the C inspector's nested kernel."""
    identities = set()
    counts = {}
    for segment in kernel["segments"]:
        try:
            name = bytes.fromhex(segment["name_bytes_hex"])
            if name not in KERNEL_BANNER_SEGMENTS:
                continue
            offset = int(segment["fileoff"], 16)
            size = int(segment["filesize"], 16)
            vm_size = int(segment["vmsize"], 16)
        except (KeyError, TypeError, ValueError) as error:
            raise AuditError("invalid nested kernel segment metadata") from error
        if not 0 <= offset <= len(image) or not 0 <= size <= min(vm_size, len(image) - offset):
            raise AuditError("nested kernel file-backed range exceeds bounds")

        segment_name = name.rstrip(b"\0").decode("ascii")
        for match in KERNEL_BANNER.finditer(image, offset, offset + size):
            identities.add(match.groups())
            counts[segment_name] = counts.get(segment_name, 0) + 1

    if not identities:
        raise AuditError("no Darwin release banner within the nested kernel's file-backed ranges")
    if len(identities) != 1:
        raise AuditError("conflicting Darwin release banners within the nested kernel")
    ((darwin, xnu),) = identities
    xnu_release = xnu.decode("ascii")
    if xnu_release != TARGET_XNU_RELEASE:
        raise AuditError("nested kernel XNU release does not match the 25G342 pin")
    return {"darwin_release": darwin.decode("ascii"), "xnu_release": xnu_release,
            "banner_counts_by_segment": counts}


def inspect_thread_entry(entry, segments, segment_result=0):
    """Report whether a declared thread RIP maps to one executable file range."""
    if not isinstance(entry, dict):
        return {
            "thread_state_status": "absent",
            "mapping_status": "thread_state_unavailable",
        }
    thread_status = entry.get("status")
    if thread_status != "valid":
        if thread_status not in ("absent", "unsupported", "malformed", "duplicate", "unknown"):
            raise AuditError("thread entry has an invalid state status")
        return {
            "thread_state_status": thread_status,
            "mapping_status": "thread_state_unavailable",
        }
    if (entry.get("source") != "LC_UNIXTHREAD.x86_THREAD_STATE64.RIP"
            or entry.get("flavor") != 4 or entry.get("count") != 42):
        raise AuditError("valid thread entry metadata has an unsupported x86_THREAD_STATE64 layout")
    try:
        rip_text = entry["declared_rip"]
        if not isinstance(rip_text, str) or not re.fullmatch(r"0x[0-9a-fA-F]{16}", rip_text):
            raise ValueError("entry is not a 64-bit hexadecimal address")
        rip = int(rip_text, 16)
    except (KeyError, TypeError, ValueError) as error:
        raise AuditError(f"invalid thread entry metadata: {error}") from error

    result = {
        "thread_state_status": thread_status,
        "source": entry["source"],
        "declared_rip": rip_text,
        "mapping_status": "unmapped",
    }
    if segment_result != 0:
        result.update({
            "mapping_status": "segments_unavailable",
            "segment_inspection_result": segment_result,
        })
        return result

    try:
        if not isinstance(segments, list):
            raise ValueError("segment list is missing")
        containing = []
        for segment in segments:
            if not isinstance(segment, dict):
                raise ValueError("segment metadata is malformed")
            vmaddr_text = segment["vmaddr"]
            vmsize_text = segment["vmsize"]
            fileoff_text = segment["fileoff"]
            filesize_text = segment["filesize"]
            if any(not isinstance(value, str) or not re.fullmatch(r"0x[0-9a-fA-F]{16}", value)
                   for value in (vmaddr_text, vmsize_text, fileoff_text, filesize_text)):
                raise ValueError("segment range is not 64-bit hexadecimal")
            vmaddr, vmsize, fileoff, filesize = (
                int(vmaddr_text, 16), int(vmsize_text, 16),
                int(fileoff_text, 16), int(filesize_text, 16),
            )
            if not isinstance(segment.get("initprot"), int):
                raise ValueError("segment protections are missing")
            if vmaddr <= rip < vmaddr + vmsize:
                containing.append((segment, vmaddr, vmsize, fileoff, filesize))
    except (KeyError, TypeError, ValueError) as error:
        raise AuditError(f"invalid thread entry metadata: {error}") from error

    result["candidate_segment_count"] = len(containing)
    if not containing:
        return result
    if len(containing) != 1:
        result["mapping_status"] = "ambiguous"
        return result

    segment, vmaddr, _, fileoff, filesize = containing[0]
    delta = rip - vmaddr
    try:
        name_bytes = bytes.fromhex(segment["name_bytes_hex"])
        name = name_bytes.split(b"\0", 1)[0].decode("ascii")
    except (KeyError, TypeError, ValueError, UnicodeDecodeError) as error:
        raise AuditError("entry segment has an invalid name") from error
    result.update({
        "segment": name,
        "segment_offset": f"0x{delta:016x}",
        "segment_initprot": segment["initprot"],
    })
    if delta >= filesize:
        result["mapping_status"] = "not_file_backed"
        return result
    if not segment["initprot"] & 4:
        result["mapping_status"] = "not_executable"
        result["file_offset"] = f"0x{fileoff + delta:016x}"
        return result
    result.update({
        "mapping_status": "mapped",
        "file_offset": f"0x{fileoff + delta:016x}",
    })
    return result


def inspect_kernel_entry(fileset):
    """Report the nested kernel's declared thread entry independently."""
    kernel = fileset.get("kernel")
    if not isinstance(kernel, dict):
        raise AuditError("nested kernel metadata is missing")
    return inspect_thread_entry(kernel.get("thread_entry"), kernel.get("segments"))


def inspect_fileset_entry(fileset):
    """Report the outer collection's declared thread entry independently."""
    outer = fileset.get("outer")
    if not isinstance(outer, dict):
        raise AuditError("outer fileset metadata is missing")
    segment_result = outer.get("segment_result")
    if type(segment_result) is not int:
        raise AuditError("outer segment inspection result is missing")
    return inspect_thread_entry(fileset.get("thread_entry"), outer.get("segments"),
                                segment_result)


def inspect_entry_window(image, mapping, segments, window_bytes=ENTRY_WINDOW_BYTES):
    """Fingerprint a bounded file-backed window at a mapped thread RIP."""
    if type(window_bytes) is not int or not 0 < window_bytes <= ENTRY_WINDOW_BYTES:
        raise AuditError("entry fingerprint window size must be between 1 and 32 bytes")
    mapping_status = mapping.get("mapping_status") if isinstance(mapping, dict) else None
    result = {
        "mapping_status": mapping_status,
        "requested_bytes": window_bytes,
    }
    if mapping_status != "mapped":
        result["window_status"] = "mapping_unavailable"
        return result
    try:
        offset_text = mapping["file_offset"]
        if not isinstance(offset_text, str) or not re.fullmatch(r"0x[0-9a-fA-F]{16}", offset_text):
            raise ValueError("file offset is not 64-bit hexadecimal")
        offset = int(offset_text, 16)
        segment_name = mapping["segment"]
        if not isinstance(segment_name, str):
            raise ValueError("segment name is not text")
        segment_name_bytes = segment_name.encode("ascii")
    except (KeyError, TypeError, ValueError) as error:
        raise AuditError(f"invalid mapped thread entry: {error}") from error
    if not isinstance(segments, list):
        result["window_status"] = "segment_metadata_unavailable"
        return result

    containing = []
    try:
        for segment in segments:
            if not isinstance(segment, dict):
                raise ValueError("segment metadata is malformed")
            name_bytes = bytes.fromhex(segment["name_bytes_hex"]).split(b"\0", 1)[0]
            fileoff_text = segment["fileoff"]
            filesize_text = segment["filesize"]
            if any(not isinstance(value, str) or not re.fullmatch(r"0x[0-9a-fA-F]{16}", value)
                   for value in (fileoff_text, filesize_text)):
                raise ValueError("segment file range is not 64-bit hexadecimal")
            fileoff, filesize = int(fileoff_text, 16), int(filesize_text, 16)
            if name_bytes == segment_name_bytes and fileoff <= offset < fileoff + filesize:
                containing.append(fileoff + filesize)
    except (KeyError, TypeError, ValueError, UnicodeDecodeError) as error:
        raise AuditError(f"invalid entry segment metadata: {error}") from error
    if len(containing) != 1:
        result["window_status"] = "segment_range_unavailable"
        return result
    if not 0 <= offset < len(image):
        result["window_status"] = "outside_collection"
        return result

    available = min(window_bytes, containing[0] - offset, len(image) - offset)
    if available <= 0:
        result["window_status"] = "outside_collection"
        return result
    result.update({
        "window_status": "complete" if available == window_bytes else "short",
        "segment": segment_name,
        "file_offset": f"0x{offset:016x}",
        "bytes": available,
        "sha256": hashlib.sha256(image[offset:offset + available]).hexdigest(),
    })
    return result


def require_target_entry_window(boot_report):
    """Require the documented fingerprint when checking the pinned 25G342 OTA."""
    window = boot_report.get("fileset_thread_entry_window") if isinstance(boot_report, dict) else None
    if not isinstance(window, dict):
        raise AuditError("pinned BootKC entry window is missing")
    if (window.get("mapping_status") != "mapped"
            or window.get("window_status") != "complete"
            or window.get("segment") != "__HIB"
            or window.get("file_offset") != TARGET_ENTRY_WINDOW_FILE_OFFSET
            or window.get("requested_bytes") != ENTRY_WINDOW_BYTES
            or window.get("bytes") != ENTRY_WINDOW_BYTES
            or not isinstance(window.get("sha256"), str)
            or not re.fullmatch(r"[0-9a-f]{64}", window["sha256"])):
        raise AuditError("pinned BootKC entry window does not match the complete 25G342 __HIB range")


def validate_pinned_bootkc_nlist_counts(fileset):
    """Require symbol-audit totals observed for the pinned 25G342 BootKC."""
    mismatches = []
    expected_entries = PINNED_BOOTKC_NLIST_COUNTS["fileset_entry_count"]
    if fileset.get("fileset_entry_count") != expected_entries:
        mismatches.append(
            f"fileset_entry_count={fileset.get('fileset_entry_count')!r} "
            f"(expected {expected_entries})"
        )
    audit = fileset.get("member_backing_audit")
    if not isinstance(audit, dict):
        raise AuditError("pinned BootKC has no member nlist audit totals")
    for field, expected in PINNED_BOOTKC_NLIST_COUNTS.items():
        actual = audit.get(field)
        if type(actual) is not type(expected) or actual != expected:
            mismatches.append(f"{field}={actual!r} (expected {expected!r})")
    if mismatches:
        raise AuditError(
            "pinned 25G342 BootKC nlist audit totals differ: " + ", ".join(mismatches)
        )


def parse_kernel_version(value, label):
    if not isinstance(value, str) or not re.fullmatch(r"[0-9]+\.[0-9]+\.[0-9]+", value):
        raise AuditError(f"invalid {label} kernel version")
    return tuple(int(component) for component in value.split("."))


def masked_pattern_count(data, find, mask):
    """Count overlapping masked Find matches without applying Replace bytes."""
    if not isinstance(find, bytes) or not find:
        raise AuditError("AMD patch Find must be non-empty data")
    if not isinstance(mask, bytes):
        raise AuditError("AMD patch Mask must be data")
    # OpenCore represents an omitted mask in some plist entries as empty Data;
    # this means every Find byte is compared exactly.
    if not mask:
        mask = b"\xff" * len(find)
    if len(mask) != len(find):
        raise AuditError("AMD patch Mask must match Find length")
    if not isinstance(data, bytes):
        raise AuditError("AMD patch scan input must be bytes")

    # Anchor candidates on the longest fully specified run, then check every
    # byte with OpenCore's bit-mask comparison. This keeps the scan bounded and
    # handles partial masks without treating them as wildcards.
    runs = []
    start = None
    for index, value in enumerate(mask + b"\0"):
        if value == 0xff and start is None:
            start = index
        elif value != 0xff and start is not None:
            runs.append((start, index))
            start = None
    if not runs:
        raise AuditError("AMD patch Mask has no fully specified byte to anchor the scan")
    anchor_start, anchor_end = max(runs, key=lambda run: run[1] - run[0])
    anchor = find[anchor_start:anchor_end]
    count = 0
    offset = 0
    while True:
        found = data.find(anchor, offset)
        if found < 0:
            return count
        candidate = found - anchor_start
        offset = found + 1
        if candidate < 0 or candidate + len(find) > len(data):
            continue
        if all((data[candidate + index] & mask[index]) == (find[index] & mask[index])
               for index in range(len(find))):
            count += 1


def audit_amd_vanilla_patch_signatures(collection, fileset, kernel_identity,
                                       patches_plist, verified_bootkc_sha256):
    """Census AMD_Vanilla Find signatures in the pinned kernel's __TEXT bytes.

    This intentionally does not resolve OpenCore Base symbols or apply any
    patches. It is a source-pattern compatibility observation, not a loader,
    kernel patcher, AMD execution, or boot check.
    """
    patch_path = Path(patches_plist)
    if not patch_path.is_file() or not stat.S_ISREG(patch_path.stat().st_mode):
        raise AuditError("AMD_Vanilla patches.plist must be a regular file")
    patch_data = patch_path.read_bytes()
    patch_digest = hashlib.sha256(patch_data).hexdigest()
    if patch_digest != AMD_VANILLA_PATCHES_SHA256:
        raise AuditError("AMD_Vanilla patches.plist does not match its pinned SHA-256")
    actual_bootkc_sha256 = sha256_file(collection)
    if actual_bootkc_sha256 != verified_bootkc_sha256:
        raise AuditError("BootKC changed after its pinned OTA digest was recorded")

    if not isinstance(kernel_identity, dict):
        raise AuditError("AMD_Vanilla audit requires the embedded kernel identity")
    darwin_release = kernel_identity.get("darwin_release")
    xnu_release = kernel_identity.get("xnu_release")
    target = parse_kernel_version(darwin_release, "Darwin release")
    if xnu_release != TARGET_XNU_RELEASE:
        raise AuditError("AMD_Vanilla audit requires the pinned 25G342 XNU release")

    try:
        document = plistlib.loads(patch_data)
    except (plistlib.InvalidFileException, ValueError, TypeError) as error:
        raise AuditError("unable to parse AMD_Vanilla patches.plist") from error
    kernel_config = document.get("Kernel") if isinstance(document, dict) else None
    entries = kernel_config.get("Patch") if isinstance(kernel_config, dict) else None
    if not isinstance(entries, list):
        raise AuditError("AMD_Vanilla patch list is missing")

    kernel = fileset.get("kernel") if isinstance(fileset, dict) else None
    segments = kernel.get("segments") if isinstance(kernel, dict) else None
    if not isinstance(segments, list):
        raise AuditError("BootKC inspector returned no embedded kernel segments")
    text_segments = []
    for segment in segments:
        if not isinstance(segment, dict):
            raise AuditError("embedded kernel segment metadata is malformed")
        try:
            name = bytes.fromhex(segment["name_bytes_hex"]).split(b"\0", 1)[0]
            fileoff_text, filesize_text = segment["fileoff"], segment["filesize"]
            if any(not isinstance(value, str) or not re.fullmatch(r"0x[0-9a-fA-F]{16}", value)
                   for value in (fileoff_text, filesize_text)):
                raise ValueError("segment file range is not 64-bit hexadecimal")
            fileoff, filesize = int(fileoff_text, 16), int(filesize_text, 16)
        except (KeyError, TypeError, ValueError) as error:
            raise AuditError("invalid embedded kernel segment metadata") from error
        if name != b"__TEXT":
            continue
        collection_size = Path(collection).stat().st_size
        if fileoff > collection_size or filesize > collection_size - fileoff:
            raise AuditError("embedded kernel __TEXT exceeds the BootKC")
        text_segments.append((fileoff, filesize))
    if len(text_segments) != 1 or text_segments[0][1] == 0:
        raise AuditError("BootKC must contain exactly one file-backed embedded kernel __TEXT")
    text_offset, text_size = text_segments[0]
    with Path(collection).open("rb") as source:
        source.seek(text_offset)
        text = source.read(text_size)
    if len(text) != text_size:
        raise AuditError("embedded kernel __TEXT changed during AMD patch scan")

    matches = []
    for index, entry in enumerate(entries):
        if not isinstance(entry, dict):
            raise AuditError("AMD_Vanilla patch entry is malformed")
        if (entry.get("Enabled") is not True or entry.get("Identifier") != "kernel"
                or entry.get("Arch") != "x86_64"):
            continue
        try:
            minimum = parse_kernel_version(entry.get("MinKernel"), "AMD patch minimum")
            maximum = parse_kernel_version(entry.get("MaxKernel"), "AMD patch maximum")
        except AuditError:
            raise
        if minimum > maximum:
            raise AuditError("AMD_Vanilla patch has an inverted kernel range")
        if not minimum <= target <= maximum:
            continue

        find = entry.get("Find")
        replace = entry.get("Replace")
        mask = entry.get("Mask")
        replace_mask = entry.get("ReplaceMask")
        count_limit = entry.get("Count")
        if (not isinstance(find, bytes) or not isinstance(replace, bytes)
                or not isinstance(mask, bytes) or not isinstance(replace_mask, bytes)
                or len(find) != len(replace) or len(mask) not in (0, len(find))
                or len(replace_mask) not in (0, len(find)) or type(count_limit) is not int
                or count_limit < 0):
            raise AuditError(f"invalid AMD_Vanilla patch fields at index {index}")
        comment = entry.get("Comment", "")
        base_symbol = entry.get("Base", "")
        if not isinstance(comment, str) or not isinstance(base_symbol, str):
            raise AuditError(f"invalid AMD_Vanilla patch labels at index {index}")
        matches.append({
            "index": index,
            "comment": comment,
            "base_symbol": base_symbol,
            "find_bytes": len(find),
            "configured_count": count_limit,
            "matched_in_kernel_text": masked_pattern_count(text, find, mask),
        })
    if not matches:
        raise AuditError("AMD_Vanilla has no enabled x86_64 kernel patches for this Darwin release")

    missing = [entry["index"] for entry in matches if entry["matched_in_kernel_text"] == 0]
    return {
        "status": "all_signatures_present" if not missing else "signatures_missing",
        "source_repository": "AMD-OSX/AMD_Vanilla",
        "source_commit": AMD_VANILLA_COMMIT,
        "patches_plist_sha256": patch_digest,
        "darwin_release": darwin_release,
        "xnu_release": xnu_release,
        "bootkc_sha256": actual_bootkc_sha256,
        "kernel_text_fileoff": f"0x{text_offset:016x}",
        "kernel_text_bytes": text_size,
        "patch_application_verified": False,
        "opencore_base_symbols_resolved": False,
        "provide_current_cpu_info_implemented": False,
        "execution_attempted": False,
        "boot_verified": False,
        "missing_signature_indices": missing,
        "patches": matches,
    }


def sha256_file(path):
    digest = hashlib.sha256()
    with Path(path).open("rb") as source:
        for block in iter(lambda: source.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def inspect_boot_collection(archive, inspector, report, expected_size=BOOT_MEMBER_BYTES,
                            audit_fixups=False, stage_copy=False, audit_kernel_identity=False,
                            audit_kernel_entry=False, audit_fileset_members=False,
                            require_pinned_nlist_counts=False, amd_vanilla_patches=None,
                            require_primary_file_backed_fixups=False):
    """Copy and inspect the exact OTA boot member, never a patch for the installed System."""
    if require_primary_file_backed_fixups and not audit_fixups:
        raise AuditError("primary file-backed fixup profile requires fixup audit")
    matches = [entry for entry in archive.infolist() if entry.filename == BOOT_MEMBER]
    if len(matches) != 1:
        raise AuditError("expected exactly one OTA boot collection member")
    entry = matches[0]
    mode = stat.S_IFMT(entry.external_attr >> 16) if entry.create_system == 3 else 0
    if entry.is_dir() or mode not in (0, stat.S_IFREG) or entry.file_size != expected_size:
        raise AuditError("unexpected OTA boot collection member type or length")

    with tempfile.TemporaryDirectory(prefix="lixnu-ota-bootkc-") as directory:
        collection = Path(directory) / "BootKernelExtensions.kc"
        digest = hashlib.sha256()
        legacy_digest = hashlib.sha1()
        remaining = expected_size
        with archive.open(entry) as source, collection.open("xb") as destination:
            while remaining:
                chunk = source.read(min(remaining, 1 << 20))
                if not chunk:
                    raise AuditError("truncated OTA boot collection member")
                destination.write(chunk)
                digest.update(chunk)
                legacy_digest.update(chunk)
                remaining -= len(chunk)
        report.update(path=BOOT_MEMBER, bytes=expected_size, sha256=digest.hexdigest(), sha1=legacy_digest.hexdigest())
        with collection.open("rb") as file, mmap.mmap(file.fileno(), 0, access=mmap.ACCESS_READ) as data:
            report["xnu_release_candidates"] = sorted({
                match.decode("ascii") for match in XNU_RELEASE_PATTERN.findall(data)
            })
        inspector_command = [str(inspector)]
        if audit_fileset_members:
            inspector_command.append("--audit-fileset-members")
        inspector_command.append(str(collection))
        result = subprocess.run(inspector_command, capture_output=True,
                                text=True, timeout=120, check=True)
        report["fileset"] = json.loads(result.stdout)
        fileset = report["fileset"]
        if (fileset.get("status") != "accepted" or fileset.get("parser_result") != 0
            or not fileset.get("kernel", {}).get("segments")):
            raise AuditError("fileset inspector did not accept an Intel kernel with segments")
        if audit_fileset_members:
            member_audit = fileset.get("member_backing_audit")
            if (not isinstance(member_audit, dict)
                or member_audit.get("status") != "accepted"
                or type(member_audit.get("fileset_entry_count")) is not int
                or type(member_audit.get("audited_member_count")) is not int
                or type(member_audit.get("backed_member_count")) is not int
                or member_audit["fileset_entry_count"] != fileset.get("fileset_entry_count")
                or member_audit["audited_member_count"] != member_audit["fileset_entry_count"]
                or member_audit["backed_member_count"] != member_audit["fileset_entry_count"]):
                diagnostic = []
                if isinstance(member_audit, dict):
                    stage = member_audit.get("failure_stage")
                    if isinstance(stage, str) and stage != "none":
                        diagnostic.append(f"stage={stage}")
                    ordinal = member_audit.get("failed_member_ordinal")
                    if type(ordinal) is int and ordinal > 0:
                        diagnostic.append(f"member={ordinal}")
                    if member_audit.get("failed_member_location_valid") is True:
                        for field in ("failed_member_fileoff", "failed_member_vmaddr"):
                            value = member_audit.get(field)
                            if isinstance(value, str):
                                diagnostic.append(f"{field.removeprefix('failed_member_')}={value}")
                    failure_result = member_audit.get("failure_result")
                    if type(failure_result) is int and failure_result:
                        diagnostic.append(f"result={failure_result}")
                suffix = f" ({', '.join(diagnostic)})" if diagnostic else ""
                raise AuditError(
                    "fileset member backing audit did not cover every entry" + suffix
                )
            if require_pinned_nlist_counts:
                validate_pinned_bootkc_nlist_counts(fileset)
                report["pinned_25g342_nlist_counts_verified"] = True
        if audit_kernel_identity:
            with collection.open("rb") as file, mmap.mmap(file.fileno(), 0, access=mmap.ACCESS_READ) as data:
                kernel_identity = inspect_kernel_identity(data, fileset["kernel"])
                report["embedded_kernel_identity"] = kernel_identity
        else:
            kernel_identity = None
        if amd_vanilla_patches is not None:
            census = audit_amd_vanilla_patch_signatures(
                collection, fileset, kernel_identity, amd_vanilla_patches, report["sha256"],
            )
            report["amd_vanilla_patch_signature_census"] = census
        if audit_kernel_entry:
            outer_entry = inspect_fileset_entry(fileset)
            report["fileset_thread_entry_mapping"] = outer_entry
            report["kernel_thread_entry_mapping"] = inspect_kernel_entry(fileset)
            with collection.open("rb") as file, mmap.mmap(file.fileno(), 0, access=mmap.ACCESS_READ) as data:
                report["fileset_thread_entry_window"] = inspect_entry_window(
                    data, outer_entry, fileset["outer"].get("segments"),
                )
        if audit_fixups:
            from inspect_bootkc_fixups import FixupError, inspect_outer_fixups

            extent = fileset.get("chained_fixups")
            if not extent:
                raise AuditError("fileset inspector found no outer chained fixup extent")
            try:
                with collection.open("rb") as file, mmap.mmap(file.fileno(), 0, access=mmap.ACCESS_READ) as data:
                    report["outer_chained_fixups"] = inspect_outer_fixups(
                        data, int(extent["dataoff"], 16), int(extent["datasize"], 16),
                        require_primary_file_backed=require_primary_file_backed_fixups,
                    )
            except FixupError as error:
                raise AuditError(str(error)) from error
            if require_primary_file_backed_fixups:
                report["primary_fixup_profile"] = {
                    "status": "accepted",
                    "scope": "static_primary_file_backed_target_start",
                    "runtime_verified": False,
                }
        if stage_copy:
            report["staging_rehearsal"] = rehearse_staging(collection, report)


def probe_delta_base(archive, root):
    """Compare the OTA delta's declared source digest with a local System volume."""
    matches = [entry for entry in archive.infolist() if entry.filename == SYSTEM_BOOTKC_DELTA]
    if len(matches) != 1:
        raise AuditError("expected exactly one installed-System BootKC delta")
    with archive.open(matches[0]) as delta:
        header = delta.read(DELTA_HEADER.size)
    if len(header) != DELTA_HEADER.size:
        raise AuditError("truncated OTA boot collection delta header")
    magic, version, size, control, extra, result_sha1, diff, base_sha1 = DELTA_HEADER.unpack(header)
    if magic != b"BXDIFF50" or not 0 < size <= 1 << 30:
        raise AuditError("unsupported OTA boot collection delta header")
    if control + diff + extra > matches[0].file_size - DELTA_HEADER.size:
        raise AuditError("OTA boot collection delta streams exceed the member")

    result = {"path": SYSTEM_BOOTKC_DELTA, "header_version": version,
              "declared_result_bytes": size, "declared_result_sha1": result_sha1.hex()}
    if control == 0:
        result["base_status"] = "full_replacement"
        return result
    result["declared_base_sha1"] = base_sha1.hex()
    try:
        fd = os.open(root / "System/Library/CoreServices/SystemVersion.plist", os.O_RDONLY | os.O_NONBLOCK)
        with os.fdopen(fd, "rb") as source:
            info = os.fstat(fd)
            if not stat.S_ISREG(info.st_mode) or not 0 < info.st_size <= 1 << 20:
                raise ValueError("SystemVersion.plist must be a bounded regular file")
            data = source.read(info.st_size + 1)
            if len(data) != info.st_size:
                raise ValueError("SystemVersion.plist changed during inspection")
        product = plistlib.loads(data)
        build = product.get("ProductBuildVersion") if isinstance(product, dict) else None
        if not isinstance(build, str) or not build:
            raise ValueError("SystemVersion.plist lacks a build")
        result["local_build"] = build
    except (OSError, ValueError, ExpatError, AttributeError, IndexError, TypeError, OverflowError, RecursionError):
        result["base_status"] = "build_unavailable"
        return result
    if result["local_build"] != PREREQUISITE_BUILD:
        result["base_status"] = "build_mismatch"
        return result

    try:
        fd = os.open(root / SYSTEM_BOOTKC, os.O_RDONLY | os.O_NONBLOCK)
        with os.fdopen(fd, "rb") as source:
            info = os.fstat(fd)
            if not stat.S_ISREG(info.st_mode) or not 0 < info.st_size <= 1 << 30:
                raise OSError("local BootKC is not a bounded regular file")
            digest = hashlib.sha1()
            remaining = info.st_size
            while remaining:
                chunk = source.read(min(remaining, 1 << 20))
                if not chunk:
                    raise OSError("local BootKC was truncated")
                digest.update(chunk)
                remaining -= len(chunk)
            end = os.fstat(fd)
            if (info.st_size, info.st_mtime_ns, info.st_ctime_ns) != (end.st_size, end.st_mtime_ns, end.st_ctime_ns):
                raise OSError("local BootKC changed during hashing")
    except OSError:
        result["base_status"] = "collection_unavailable"
        return result
    result["local_base_sha1"] = digest.hexdigest()
    result["base_status"] = "hash_match" if digest.digest() == base_sha1 else "hash_mismatch"
    return result


def compare_declared_delta_result(boot, delta):
    if "sha1" not in boot or "declared_result_sha1" not in delta:
        return "unavailable"
    if boot["bytes"] == delta["declared_result_bytes"] and boot["sha1"] == delta["declared_result_sha1"]:
        return "hash_and_size_match"
    return "mismatch"


def inspect(path, report, expected_size=OTA_BYTES, expected_sha256=OTA_SHA256, inspector=None,
            base_root=None, audit_fixups=False, stage_copy=False, audit_kernel_identity=False,
            audit_kernel_entry=False, require_entry_window=False, audit_fileset_members=False,
            require_pinned_nlist_counts=False, amd_vanilla_patches=None,
            require_primary_file_backed_fixups=False):
    if require_primary_file_backed_fixups and (not audit_fixups or inspector is None):
        raise AuditError("primary file-backed fixup profile requires fixup audit and inspector")
    fd = os.open(path, os.O_RDONLY | os.O_NONBLOCK)
    with os.fdopen(fd, "rb") as source:
        # Verify the pinned object before asking zipfile to read its directory.
        before = os.fstat(fd)
        if not stat.S_ISREG(before.st_mode):
            raise AuditError("OTA must be a regular file")
        report["bytes"] = before.st_size
        if before.st_size != expected_size:
            raise AuditError("unexpected OTA byte count")
        digest = hashlib.sha256()
        remaining = before.st_size
        while remaining:
            chunk = source.read(min(remaining, 1 << 20))
            if not chunk:
                raise AuditError("OTA was truncated")
            digest.update(chunk)
            remaining -= len(chunk)
        if source.read(1):
            raise AuditError("OTA grew during inspection")
        report["sha256"] = digest.hexdigest()
        if report["sha256"] != expected_sha256:
            raise AuditError("unexpected OTA SHA-256")
        source.seek(0)
        with zipfile.ZipFile(source) as archive:
            result = inventory(archive)
            if inspector is not None:
                result["ota_boot_collection"] = {}
                try:
                    inspect_boot_collection(archive, inspector, result["ota_boot_collection"],
                                            audit_fixups=audit_fixups, stage_copy=stage_copy,
                                            audit_kernel_identity=audit_kernel_identity,
                                            audit_kernel_entry=audit_kernel_entry,
                                            audit_fileset_members=audit_fileset_members,
                                            require_pinned_nlist_counts=require_pinned_nlist_counts,
                                            amd_vanilla_patches=amd_vanilla_patches,
                                            require_primary_file_backed_fixups=require_primary_file_backed_fixups)
                except (AuditError, OSError, subprocess.SubprocessError, ValueError, zipfile.BadZipFile) as error:
                    message = str(error) if isinstance(error, AuditError) else "unable to inspect the OTA boot member"
                    result["ota_boot_collection"]["error"] = message
            if base_root is not None:
                try:
                    result["installed_boot_delta"] = probe_delta_base(archive, base_root)
                except (AuditError, OSError, zipfile.BadZipFile) as error:
                    message = str(error) if isinstance(error, AuditError) else "unable to read the OTA delta header"
                    result["installed_boot_delta"] = {"base_status": "delta_unavailable", "error": message}
                if inspector is not None:
                    result["ota_boot_vs_declared_delta_result"] = compare_declared_delta_result(
                        result["ota_boot_collection"], result["installed_boot_delta"],
                    )
        after = os.fstat(fd)
        if (before.st_size, before.st_mtime_ns, before.st_ctime_ns) != (
            after.st_size, after.st_mtime_ns, after.st_ctime_ns
        ):
            raise AuditError("OTA changed during inspection")
        report["source_digest_verified"] = True
        report.update(result)
        if inspector is not None and "error" in result["ota_boot_collection"]:
            raise AuditError(result["ota_boot_collection"]["error"])
        if require_entry_window:
            require_target_entry_window(report.get("ota_boot_collection"))


def download(path):
    result = subprocess.run([
        "curl", "--fail", "--silent", "--show-error", "--location", "--max-redirs", "3",
        "--proto", "=https", "--proto-redir", "=https", "--connect-timeout", "20",
        "--max-time", "360", "--retry", "1", "--retry-max-time", "360",
        "--max-filesize", str(OTA_BYTES), "--output", str(path), OTA_URL,
    ], capture_output=True, timeout=750, check=False)
    if result.returncode:
        raise AuditError(f"OTA download failed (curl exit {result.returncode})")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("--archive", type=Path, help="inspect a local copy of the pinned ZIP")
    source.add_argument("--download", action="store_true", help="download the pinned ZIP to a temporary directory")
    parser.add_argument("--fileset-inspector", type=Path,
                        help="also inspect the OTA boot member with the compiled xnu-fileset-metadata helper")
    parser.add_argument("--audit-fixups", action="store_true",
                        help="also validate the outer fileset's chained rebases")
    parser.add_argument("--require-primary-file-backed-fixups", action="store_true",
                        help="reject chained words outside the static unauthenticated primary file-backed profile")
    parser.add_argument("--audit-kernel-identity", action="store_true",
                        help="also check the pinned release banner in the embedded kernel")
    parser.add_argument("--audit-kernel-entry", action="store_true",
                        help="also report the outer and embedded LC_UNIXTHREAD RIP mappings")
    parser.add_argument("--require-entry-window", action="store_true",
                        help="require the complete 32-byte mapped entry window in the pinned 25G342 OTA")
    parser.add_argument("--audit-fileset-members", action="store_true",
                        help="require every fileset member header and command table to be backed by an outer segment")
    parser.add_argument("--require-pinned-fileset-nlist-counts", action="store_true",
                        help="require the recorded member and nlist totals for the pinned 25G342 BootKC")
    parser.add_argument("--amd-vanilla-patches", type=Path,
                        help="census pinned AMD_Vanilla Find signatures in the 25G342 embedded kernel __TEXT")
    parser.add_argument("--rehearse-staging", action="store_true",
                        help="copy the BootKC into a private userspace buffer for readback checks")
    parser.add_argument("--base-system-root", type=Path,
                        help="compare the local System volume with the installed BootKC delta's base digest")
    args = parser.parse_args()
    inspector = args.fileset_inspector.resolve() if args.fileset_inspector is not None else None
    if args.audit_fixups and inspector is None:
        parser.error("--audit-fixups requires --fileset-inspector")
    if args.require_primary_file_backed_fixups and not args.audit_fixups:
        parser.error("--require-primary-file-backed-fixups requires --audit-fixups")
    if args.audit_kernel_identity and inspector is None:
        parser.error("--audit-kernel-identity requires --fileset-inspector")
    if args.audit_kernel_entry and inspector is None:
        parser.error("--audit-kernel-entry requires --fileset-inspector")
    if args.require_entry_window and not args.audit_kernel_entry:
        parser.error("--require-entry-window requires --audit-kernel-entry")
    if args.audit_fileset_members and inspector is None:
        parser.error("--audit-fileset-members requires --fileset-inspector")
    if args.require_pinned_fileset_nlist_counts and not args.audit_fileset_members:
        parser.error("--require-pinned-fileset-nlist-counts requires --audit-fileset-members")
    if args.amd_vanilla_patches is not None and not args.audit_kernel_identity:
        parser.error("--amd-vanilla-patches requires --audit-kernel-identity")
    if args.rehearse_staging and inspector is None:
        parser.error("--rehearse-staging requires --fileset-inspector")

    report = {
        "schema_version": 1,
        "catalog_prerequisite_build": PREREQUISITE_BUILD,
        "catalog_target_build": "25G342",
        "source_digest_verified": False,
        "installed_collection_verified": False,
        "boot_verified": False,
    }
    try:
        if args.archive is not None:
            inspect(args.archive, report, inspector=inspector, base_root=args.base_system_root,
                    audit_fixups=args.audit_fixups, stage_copy=args.rehearse_staging,
                    require_primary_file_backed_fixups=args.require_primary_file_backed_fixups,
                    audit_kernel_identity=args.audit_kernel_identity,
                    audit_kernel_entry=args.audit_kernel_entry,
                    require_entry_window=args.require_entry_window,
                    audit_fileset_members=args.audit_fileset_members,
                    require_pinned_nlist_counts=args.require_pinned_fileset_nlist_counts,
                    amd_vanilla_patches=args.amd_vanilla_patches)
        else:
            with tempfile.TemporaryDirectory(prefix="lixnu-tahoe-ota-") as directory:
                archive = Path(directory) / "intel-ota.zip"
                download(archive)
                inspect(archive, report, inspector=inspector, base_root=args.base_system_root,
                        audit_fixups=args.audit_fixups, stage_copy=args.rehearse_staging,
                        require_primary_file_backed_fixups=args.require_primary_file_backed_fixups,
                        audit_kernel_identity=args.audit_kernel_identity,
                        audit_kernel_entry=args.audit_kernel_entry,
                        require_entry_window=args.require_entry_window,
                        audit_fileset_members=args.audit_fileset_members,
                        require_pinned_nlist_counts=args.require_pinned_fileset_nlist_counts,
                        amd_vanilla_patches=args.amd_vanilla_patches)
    except AuditError as error:
        report.update(status="failed", error=str(error))
    except (OSError, subprocess.SubprocessError, zipfile.BadZipFile):
        report.update(status="failed", error="unable to obtain or read the OTA ZIP")
    else:
        report["status"] = "ota_boot_collection_inspected" if inspector is not None else "zip_directory_inventoried"
    print(json.dumps(report, indent=2, sort_keys=True))
    return 1 if report["status"] == "failed" else 0


if __name__ == "__main__":
    raise SystemExit(main())
