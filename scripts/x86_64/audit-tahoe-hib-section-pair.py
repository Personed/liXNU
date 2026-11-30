#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Compare target Tahoe __HIB,__text section bytes without loading either image."""

import argparse
import hashlib
import json
from pathlib import Path
import struct


PRODUCT_VERSION = "26.7.3"
PRODUCT_BUILD = "25G342"
XNU_RELEASE = "12377.161.15.701.48~2"

BOOTKC_BYTES = 67_600_384
BOOTKC_SHA256 = "9bb053cf695957c13ce4b5497490b1f24ab69fea1cdeed57138580a8235ba840"
KDK_KERNEL_BYTES = 28_076_512
KDK_KERNEL_SHA256 = "831681b3cb447f83d6ecf8001f0809a1c3c5130b9d76ac078ce217b1922741aa"

MH_MAGIC_64 = 0xFEEDFACF
CPU_TYPE_X86_64 = 0x01000007
MH_EXECUTE = 2
MH_FILESET = 12
LC_SEGMENT_64 = 0x19
LC_FILESET_ENTRY = 0x80000035
LC_UNIXTHREAD = 0x5
X86_THREAD_STATE64 = 4
X86_THREAD_STATE64_COUNT = 42
X86_THREAD_STATE64_RIP_INDEX = 16
SECTION_TYPE_MASK = 0xFF
S_REGULAR = 0x0
S_ATTR_SOME_INSTRUCTIONS = 0x00000400
S_ATTR_PURE_INSTRUCTIONS = 0x80000000
MACH_HEADER_64_BYTES = 32
SEGMENT_COMMAND_64_BYTES = 72
SECTION_64_BYTES = 80
ENTRY_WINDOW_BYTES = 32
MAX_LOAD_COMMANDS = 65_536
U64_MAX = (1 << 64) - 1

OTA_RELEASE_MARKER = f"xnu-{XNU_RELEASE}/RELEASE_X86_64".encode("ascii")
KDK_RELEASE_MARKER = f"xnu_development-{XNU_RELEASE}/DEVELOPMENT_X86_64".encode("ascii")


class AuditError(Exception):
    """An input was not a bounded Intel Mach-O artifact for the pinned target."""


def _cstring(data, start, end):
    if start < 0 or start >= end:
        raise AuditError("Mach-O string offset is outside its command")
    nul = data.find(b"\0", start, end)
    if nul < 0:
        raise AuditError("Mach-O command string is not NUL-terminated")
    return data[start:nul]


def parse_macho(data, header_offset, expected_filetype):
    """Read bounded commands; section file offsets stay relative to artifact data."""
    if header_offset < 0 or header_offset > len(data) - MACH_HEADER_64_BYTES:
        raise AuditError("Mach-O header is outside the artifact")
    fields = struct.unpack_from("<IiiIIIII", data, header_offset)
    magic, cputype, cpusubtype, filetype, ncmds, sizeofcmds, _flags, _reserved = fields
    if magic != MH_MAGIC_64 or cputype != CPU_TYPE_X86_64:
        raise AuditError("artifact member is not a little-endian x86_64 Mach-O")
    if filetype != expected_filetype:
        raise AuditError("Mach-O file type does not match its target role")
    if cpusubtype not in (3, 8):
        raise AuditError("Mach-O CPU subtype is outside the accepted Intel profile")
    if not ncmds or ncmds > MAX_LOAD_COMMANDS:
        raise AuditError("Mach-O load-command count is invalid")
    command_start = header_offset + MACH_HEADER_64_BYTES
    command_end = command_start + sizeofcmds
    if command_end < command_start or command_end > len(data):
        raise AuditError("Mach-O load-command table exceeds the artifact")

    segments = []
    fileset_entries = []
    thread_entry = {"status": "absent"}
    cursor = command_start
    for _ in range(ncmds):
        if cursor > command_end - 8:
            raise AuditError("Mach-O load-command header exceeds sizeofcmds")
        command, command_size = struct.unpack_from("<II", data, cursor)
        if command_size < 8 or command_size > command_end - cursor:
            raise AuditError("Mach-O load-command size is invalid")

        if command == LC_SEGMENT_64:
            if command_size < SEGMENT_COMMAND_64_BYTES:
                raise AuditError("LC_SEGMENT_64 is shorter than its fixed structure")
            raw_name = data[cursor + 8:cursor + 24]
            vmaddr, vmsize, fileoff, filesize = struct.unpack_from("<QQQQ", data, cursor + 24)
            maxprot, initprot, nsects, _segment_flags = struct.unpack_from("<iiII", data, cursor + 56)
            expected_size = SEGMENT_COMMAND_64_BYTES + nsects * SECTION_64_BYTES
            if expected_size != command_size:
                raise AuditError("LC_SEGMENT_64 section array does not fill cmdsize")
            # Segment extents outside the selected __HIB,__text section are not
            # part of this byte-comparison evidence. find_hib_text() validates
            # that section against its own virtual, file-backed, and artifact ranges.
            sections = []
            section_cursor = cursor + SEGMENT_COMMAND_64_BYTES
            for _section_index in range(nsects):
                sectname = data[section_cursor:section_cursor + 16]
                section_segname = data[section_cursor + 16:section_cursor + 32]
                addr, size, offset, _align, _reloff, _nreloc, flags, *_reserved = struct.unpack_from(
                    "<QQIIIIIIII", data, section_cursor + 32
                )
                sections.append({
                    "sectname": sectname.split(b"\0", 1)[0],
                    "segname": section_segname.split(b"\0", 1)[0],
                    "addr": addr,
                    "size": size,
                    "offset": offset,
                    "flags": flags,
                })
                section_cursor += SECTION_64_BYTES
            segments.append({
                "name": raw_name.split(b"\0", 1)[0],
                "vmaddr": vmaddr,
                "vmsize": vmsize,
                "fileoff": fileoff,
                "filesize": filesize,
                "maxprot": maxprot,
                "initprot": initprot,
                "sections": sections,
            })
        elif command == LC_FILESET_ENTRY:
            if command_size < 32:
                raise AuditError("LC_FILESET_ENTRY is shorter than its fixed structure")
            vmaddr, fileoff, entry_id_offset, _entry_reserved = struct.unpack_from("<QQII", data, cursor + 8)
            if entry_id_offset < 32 or entry_id_offset >= command_size:
                raise AuditError("LC_FILESET_ENTRY string offset overlaps its fixed structure")
            entry_id = _cstring(data, cursor + entry_id_offset, cursor + command_size)
            if fileoff > len(data) - MACH_HEADER_64_BYTES:
                raise AuditError("LC_FILESET_ENTRY file offset is outside the artifact")
            fileset_entries.append({"id": entry_id, "vmaddr": vmaddr, "fileoff": fileoff})
        elif command == LC_UNIXTHREAD:
            if thread_entry["status"] != "absent":
                thread_entry = {"status": "duplicate"}
            elif command_size < 16:
                thread_entry = {"status": "malformed"}
            else:
                flavor, count = struct.unpack_from("<II", data, cursor + 8)
                if flavor != X86_THREAD_STATE64:
                    thread_entry = {"status": "unsupported"}
                elif (count != X86_THREAD_STATE64_COUNT
                      or command_size != 16 + count * 4):
                    thread_entry = {"status": "malformed"}
                else:
                    rip = struct.unpack_from(
                        "<Q", data,
                        cursor + 16 + X86_THREAD_STATE64_RIP_INDEX * 8,
                    )[0]
                    thread_entry = {
                        "status": "valid",
                        "source": "LC_UNIXTHREAD.x86_THREAD_STATE64.RIP",
                        "declared_rip": f"0x{rip:016x}",
                    }
        cursor += command_size

    if cursor != command_end:
        raise AuditError("Mach-O load commands do not exactly fill sizeofcmds")
    return {
        "cpusubtype": cpusubtype,
        "filetype": filetype,
        "segments": segments,
        "fileset_entries": fileset_entries,
        "thread_entry": thread_entry,
    }


def find_hib_text(data, image):
    candidates = []
    for segment in image["segments"]:
        for section in segment["sections"]:
            if segment["name"] == b"__HIB" and section["segname"] == b"__HIB" and section["sectname"] == b"__text":
                candidates.append((segment, section))
    if len(candidates) != 1:
        raise AuditError("Mach-O image must contain exactly one __HIB,__text section")

    segment, section = candidates[0]
    delta = section["addr"] - segment["vmaddr"]
    if delta < 0 or delta > segment["vmsize"] or section["size"] > segment["vmsize"] - delta:
        raise AuditError("__HIB,__text virtual range exceeds its segment")
    if delta > segment["filesize"] or section["size"] > segment["filesize"] - delta:
        raise AuditError("__HIB,__text is not fully file-backed by its segment")
    if section["offset"] != segment["fileoff"] + delta:
        raise AuditError("__HIB,__text file offset does not match its segment delta")
    if section["size"] == 0 or section["offset"] > len(data) or section["size"] > len(data) - section["offset"]:
        raise AuditError("__HIB,__text file range is empty or exceeds the artifact")
    if (section["flags"] & SECTION_TYPE_MASK) != S_REGULAR:
        raise AuditError("__HIB,__text is not a regular file-backed section")
    if not (section["flags"] & (S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS)):
        raise AuditError("__HIB,__text is not marked as instruction bytes")
    # This report hashes file-backed bytes; a static audit does not execute them.
    content = data[section["offset"]:section["offset"] + section["size"]]
    return {
        "section": "__HIB,__text",
        "section_flags": f"0x{section['flags']:08x}",
        "vmaddr": f"0x{section['addr']:016x}",
        "segment_vmaddr": f"0x{segment['vmaddr']:016x}",
        "segment_maxprot": segment["maxprot"],
        "segment_initprot": segment["initprot"],
        "file_offset": f"0x{section['offset']:016x}",
        "size_bytes": section["size"],
        "sha256": hashlib.sha256(content).hexdigest(),
        "_content": content,
    }


def _public_section(section):
    return {key: value for key, value in section.items() if not key.startswith("_")}


def inspect_thread_entry(data, image):
    """Map a declared thread RIP to its exact file-backed section bytes."""
    thread = image.get("thread_entry")
    status = thread.get("status") if isinstance(thread, dict) else None
    result = {
        "thread_state_status": status if status in (
            "absent", "valid", "unsupported", "malformed", "duplicate",
        ) else "unknown",
        "mapping_status": "thread_state_unavailable",
    }
    if result["thread_state_status"] != "valid":
        return result

    rip_text = thread.get("declared_rip")
    if not isinstance(rip_text, str) or len(rip_text) != 18 or not rip_text.startswith("0x"):
        raise AuditError("LC_UNIXTHREAD RIP is malformed")
    try:
        rip = int(rip_text, 16)
    except ValueError as error:
        raise AuditError("LC_UNIXTHREAD RIP is malformed") from error
    result.update({
        "source": thread["source"],
        "declared_rip": f"0x{rip:016x}",
        "candidate_segment_count": 0,
    })

    containing = []
    segments = image.get("segments")
    if not isinstance(segments, list):
        result["mapping_status"] = "segments_unavailable"
        return result
    for segment in segments:
        if not isinstance(segment, dict):
            raise AuditError("segment metadata is malformed")
        try:
            vmaddr, vmsize = segment["vmaddr"], segment["vmsize"]
            fileoff, filesize = segment["fileoff"], segment["filesize"]
            if any(type(value) is not int for value in (vmaddr, vmsize, fileoff, filesize)):
                raise ValueError("segment ranges are not integers")
            if (vmaddr < 0 or vmsize < 0 or vmaddr > U64_MAX
                    or vmsize > U64_MAX - vmaddr):
                raise ValueError("segment VM range overflows")
            if vmaddr <= rip < vmaddr + vmsize:
                if (fileoff < 0 or filesize < 0 or fileoff > len(data)
                        or filesize > len(data) - fileoff):
                    raise ValueError("segment file range exceeds the artifact")
                containing.append(segment)
        except (KeyError, TypeError, ValueError) as error:
            raise AuditError(f"invalid segment metadata for thread RIP: {error}") from error

    result["candidate_segment_count"] = len(containing)
    if not containing:
        result["mapping_status"] = "unmapped"
        return result
    if len(containing) != 1:
        result["mapping_status"] = "ambiguous"
        return result

    segment = containing[0]
    delta = rip - segment["vmaddr"]
    try:
        segment_name = segment["name"].decode("ascii")
    except (KeyError, TypeError, UnicodeDecodeError) as error:
        raise AuditError("thread RIP segment name is malformed") from error
    result.update({
        "mapping_status": "mapped",
        "segment": segment_name,
        "segment_initprot": segment["initprot"],
        "segment_executable": bool(segment["initprot"] & 4),
    })
    if delta >= segment["filesize"]:
        result["mapping_status"] = "not_file_backed"
        return result

    file_offset = segment["fileoff"] + delta
    sections = segment.get("sections")
    if not isinstance(sections, list):
        raise AuditError("segment section metadata is malformed")
    section_candidates = []
    for section in sections:
        if not isinstance(section, dict):
            raise AuditError("section metadata is malformed")
        try:
            addr, size, offset = section["addr"], section["size"], section["offset"]
            segname, sectname = section["segname"], section["sectname"]
            if any(type(value) is not int for value in (addr, size, offset)):
                raise ValueError("section ranges are not integers")
            if (addr < 0 or size < 0 or addr > U64_MAX
                    or size > U64_MAX - addr):
                raise ValueError("section VM range overflows")
            if (offset < 0 or offset > len(data) or size > len(data) - offset):
                raise ValueError("section file range exceeds the artifact")
            if addr <= rip < addr + size:
                if not isinstance(segname, bytes) or segname != segment["name"]:
                    raise ValueError("section segname does not match its segment")
                section_candidates.append((section, segname, sectname))
        except (KeyError, TypeError, ValueError) as error:
            raise AuditError(f"invalid section metadata for thread RIP: {error}") from error

    if len(section_candidates) == 1:
        section, segname, sectname = section_candidates[0]
        section_delta = rip - section["addr"]
        if section["offset"] + section_delta != file_offset:
            raise AuditError("thread RIP section and segment VM/file deltas differ")
        section_file_end = section["offset"] + section["size"]
        if (section["offset"] < segment["fileoff"]
                or section_file_end > segment["fileoff"] + segment["filesize"]):
            raise AuditError("thread RIP section file range exceeds its segment")
        try:
            result["section"] = f"{segname.decode('ascii')},{sectname.decode('ascii')}"
        except UnicodeDecodeError as error:
            raise AuditError("thread RIP section name is malformed") from error
        result["section_mapping_status"] = "mapped"
    elif len(section_candidates) > 1:
        result["mapping_status"] = "ambiguous_section"
        result["section_mapping_status"] = "ambiguous"
        return result
    else:
        result["mapping_status"] = "not_in_section"
        result["section_mapping_status"] = "not_in_section"
        return result

    segment_file_end = segment["fileoff"] + segment["filesize"]
    window_end = min(segment_file_end, section_file_end, len(data))
    available = min(ENTRY_WINDOW_BYTES, window_end - file_offset)
    if available <= 0:
        result["window_status"] = "unavailable"
        return result
    window = data[file_offset:file_offset + available]
    result.update({
        "file_offset": f"0x{file_offset:016x}",
        "window_status": "complete" if available == ENTRY_WINDOW_BYTES else "short",
        "window_bytes": available,
        "window_sha256": hashlib.sha256(window).hexdigest(),
        "_window": window,
    })
    return result


def _public_entry(entry):
    return {key: value for key, value in entry.items() if not key.startswith("_")}


def _entry_comparison(first, second):
    first_window = first.get("_window", b"")
    second_window = second.get("_window", b"")
    first_rip = first.get("declared_rip")
    second_rip = second.get("declared_rip")
    first_section = first.get("section")
    second_section = second.get("section")
    common = min(len(first_window), len(second_window))
    compared = bool(first_window) and bool(second_window)
    return {
        "comparison_status": "compared" if compared else "unavailable",
        "same_declared_rip": (
            first_rip == second_rip
            if first_rip is not None and second_rip is not None else None
        ),
        "same_section": (
            first_section == second_section
            if first_section is not None and second_section is not None else None
        ),
        "first_window_status": first.get("window_status", "unavailable"),
        "second_window_status": second.get("window_status", "unavailable"),
        "first_window_bytes": len(first_window),
        "second_window_bytes": len(second_window),
        "common_prefix_bytes": common,
        "same_common_prefix": first_window[:common] == second_window[:common] if compared else None,
        "exact_window_bytes_match": first_window == second_window if compared else None,
    }


def _comparison(first, second):
    common_prefix_bytes = min(first["size_bytes"], second["size_bytes"])
    first_prefix = first["_content"][:common_prefix_bytes]
    second_prefix = second["_content"][:common_prefix_bytes]
    return {
        "same_vmaddr": first["vmaddr"] == second["vmaddr"],
        "same_size": first["size_bytes"] == second["size_bytes"],
        "same_sha256": first["sha256"] == second["sha256"],
        "exact_section_bytes_match": first["_content"] == second["_content"],
        "common_prefix_bytes": common_prefix_bytes,
        "first_section_prefix_sha256": hashlib.sha256(first_prefix).hexdigest(),
        "second_section_prefix_sha256": hashlib.sha256(second_prefix).hexdigest(),
        "same_common_prefix": first_prefix == second_prefix,
    }


def inspect_pair(bootkc, kdk_kernel, require_pinned_inputs=True):
    bootkc_sha256 = hashlib.sha256(bootkc).hexdigest()
    kdk_sha256 = hashlib.sha256(kdk_kernel).hexdigest()
    if require_pinned_inputs and (len(bootkc), bootkc_sha256) != (BOOTKC_BYTES, BOOTKC_SHA256):
        raise AuditError("BootKC size or SHA-256 does not match the pinned 25G342 OTA object")
    if require_pinned_inputs and (len(kdk_kernel), kdk_sha256) != (KDK_KERNEL_BYTES, KDK_KERNEL_SHA256):
        raise AuditError("KDK kernel size or SHA-256 does not match the pinned 25G342 artifact")
    if OTA_RELEASE_MARKER not in bootkc:
        raise AuditError("BootKC does not contain the pinned XNU Release identity")
    if KDK_RELEASE_MARKER not in kdk_kernel:
        raise AuditError("KDK kernel does not contain the pinned XNU Development identity")

    outer = parse_macho(bootkc, 0, MH_FILESET)
    kernels = [entry for entry in outer["fileset_entries"] if entry["id"] == b"com.apple.kernel"]
    if len(kernels) != 1:
        raise AuditError("BootKC must contain exactly one com.apple.kernel fileset entry")
    member = parse_macho(bootkc, kernels[0]["fileoff"], MH_EXECUTE)
    kdk = parse_macho(kdk_kernel, 0, MH_EXECUTE)

    outer_hib = find_hib_text(bootkc, outer)
    member_hib = find_hib_text(bootkc, member)
    kdk_hib = find_hib_text(kdk_kernel, kdk)
    outer_entry = inspect_thread_entry(bootkc, outer)
    member_entry = inspect_thread_entry(bootkc, member)
    kdk_entry = inspect_thread_entry(kdk_kernel, kdk)
    if require_pinned_inputs:
        for name, entry, require_executable in (
            ("outer BootKC", outer_entry, True),
            ("KDK", kdk_entry, False),
        ):
            if (entry.get("thread_state_status") != "valid"
                    or entry.get("mapping_status") != "mapped"
                    or entry.get("section") != "__HIB,__text"
                    or entry.get("section_mapping_status") != "mapped"
                    or (require_executable and entry.get("segment_executable") is not True)
                    or entry.get("window_status") != "complete"
                    or entry.get("window_bytes") != ENTRY_WINDOW_BYTES):
                executable = " executable" if require_executable else " file-backed"
                raise AuditError(
                    f"{name} LC_UNIXTHREAD RIP has no complete{executable} __HIB window"
                )
    return {
        "schema_version": 2,
        "target": {
            "product_version": PRODUCT_VERSION,
            "product_build": PRODUCT_BUILD,
            "xnu_release": XNU_RELEASE,
        },
        "evidence_scope": "artifact_section_and_entry_bytes_only",
        "load_status": "not_loaded",
        "execution_attempted": False,
        "boot_verified": False,
        "handoff_verified": False,
        "artifacts": {
            "ota_bootkc_release": {
                "role": "MH_FILESET Release BootKernelExtensions.kc",
                "bytes": len(bootkc),
                "sha256": bootkc_sha256,
                "outer_hib_text": _public_section(outer_hib),
                "com_apple_kernel_hib_text": _public_section(member_hib),
            },
            "kdk_kernel_development": {
                "role": "MH_EXECUTE DEVELOPMENT_X86_64 kernel.development",
                "bytes": len(kdk_kernel),
                "sha256": kdk_sha256,
                "hib_text": _public_section(kdk_hib),
            },
        },
        "entry_points": {
            "ota_outer_fileset": _public_entry(outer_entry),
            "ota_com_apple_kernel": _public_entry(member_entry),
            "kdk_kernel_development": _public_entry(kdk_entry),
        },
        "entry_comparison": _entry_comparison(outer_entry, kdk_entry),
        "comparisons": {
            "ota_outer_hib_vs_kdk_hib": _comparison(outer_hib, kdk_hib),
            "ota_com_apple_kernel_hib_vs_kdk_hib": _comparison(member_hib, kdk_hib),
        },
        "interpretation": (
            "Entry RIPs are reported separately for the outer BootKC, its nested "
            "com.apple.kernel member, and the standalone KDK kernel. Entry fingerprints "
            "compare only bounded file-backed bytes at the outer BootKC and KDK RIPs; "
            "the nested member RIP is not substituted for either. Exact byte equality "
            "applies only to the reported windows and compared __HIB,__text ranges. "
            "It does not establish matching build configuration, full-image identity, "
            "entry ABI, loader eligibility, handoff, or boot."
        ),
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bootkc", type=Path, required=True)
    parser.add_argument("--kdk-kernel", type=Path, required=True)
    parser.add_argument("--report", type=Path, required=True)
    args = parser.parse_args()
    try:
        report = inspect_pair(args.bootkc.read_bytes(), args.kdk_kernel.read_bytes())
        args.report.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    except (OSError, AuditError) as error:
        parser.exit(1, f"Tahoe __HIB section audit: {error}\n")


if __name__ == "__main__":
    main()
