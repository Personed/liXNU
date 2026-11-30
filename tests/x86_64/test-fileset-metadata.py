#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Exercise the Recovery fileset JSON helper without an Apple image."""

import hashlib
import json
import pathlib
import plistlib
import runpy
import struct
import subprocess
import sys
import tempfile
from unittest.mock import patch

MH_MAGIC_64 = 0xFEEDFACF
CPU_TYPE_X86_64 = 0x01000007
CPU_SUBTYPE_X86_64_ALL = 3
MH_EXECUTE = 2
MH_FILESET = 12
LC_SEGMENT_64 = 0x19
LC_UNIXTHREAD = 0x5
LC_UUID = 0x1B
LC_DYLD_CHAINED_FIXUPS = 0x80000034
LC_FILESET_ENTRY = 0x80000035


def make_fileset():
    member_offset = 128
    image = bytearray(member_offset + 32 + 24)
    struct.pack_into(
        "<8I", image, 0, MH_MAGIC_64, CPU_TYPE_X86_64, CPU_SUBTYPE_X86_64_ALL,
        MH_FILESET, 1, 56, 0, 0,
    )
    struct.pack_into(
        "<IIQQII", image, 32, LC_FILESET_ENTRY, 56, 0xFFFFFF8000200000,
        member_offset, 32, 0,
    )
    entry_id = b"com.apple.kernel\0"
    image[64 : 64 + len(entry_id)] = entry_id
    struct.pack_into(
        "<8I", image, member_offset, MH_MAGIC_64, CPU_TYPE_X86_64,
        CPU_SUBTYPE_X86_64_ALL, MH_EXECUTE, 1, 24, 0, 0,
    )
    struct.pack_into("<II", image, member_offset + 32, LC_UUID, 24)
    return image


def inspect(binary, image):
    with tempfile.TemporaryDirectory() as temporary:
        path = pathlib.Path(temporary) / "BootKernelExtensions.kc"
        path.write_bytes(image)
        result = subprocess.run(
            [binary, str(path)], check=True, capture_output=True, text=True, timeout=10
        )
        report = json.loads(result.stdout)
        assert result.stderr == "", result.stderr
        assert path.read_bytes() == image
        return report


def verify(binary, image, expected):
    report = inspect(binary, image)
    assert report == expected, report


def segment_report(name, va, vs, fo, fs, maxprot, initprot, flags):
    return {
        "name_bytes_hex": name.ljust(16, b"\0").hex(),
        "vmaddr": f"0x{va:016x}", "vmsize": f"0x{vs:016x}",
        "fileoff": f"0x{fo:016x}", "filesize": f"0x{fs:016x}",
        "section_count": 0,
        "maxprot": maxprot, "initprot": initprot, "flags": flags,
    }


def make_segmented_fileset():
    image = make_fileset()
    image.extend(bytes(0x120 - len(image)))
    member = 128
    command = member + 32
    struct.pack_into("<II", image, member + 16, 1, 72)
    name = b"__TEXT"
    struct.pack_into(
        "<II16sQQQQIIII", image, command, LC_SEGMENT_64, 72, name,
        0xFFFFFF8000200000, 0x1000, 0x100, 0x20, 5, 5, 0, 0,
    )
    return image


def make_threaded_segmented_fileset():
    image = bytearray(0x720)
    member = 0x200
    outer_segment = 32
    outer_thread = outer_segment + 72
    entry = outer_thread + 184
    struct.pack_into(
        "<8I", image, 0, MH_MAGIC_64, CPU_TYPE_X86_64, CPU_SUBTYPE_X86_64_ALL,
        MH_FILESET, 3, 72 + 184 + 56, 0, 0,
    )
    struct.pack_into(
        "<II16sQQQQIIII", image, outer_segment, LC_SEGMENT_64, 72, b"__HIB",
        0xFFFFFF8000100000, 0x1000, 0x400, 0x20, 5, 5, 0, 0,
    )
    struct.pack_into("<II", image, outer_thread, LC_UNIXTHREAD, 184)
    struct.pack_into("<II", image, outer_thread + 8, 4, 42)
    struct.pack_into(
        "<Q", image, outer_thread + 16 + 16 * 8, 0xFFFFFF8000100000,
    )
    struct.pack_into(
        "<IIQQII", image, entry, LC_FILESET_ENTRY, 56,
        0xFFFFFF80002E8000, member, 32, 0,
    )
    image[entry + 32 : entry + 32 + len(b"com.apple.kernel\0")] = b"com.apple.kernel\0"
    struct.pack_into(
        "<8I", image, member, MH_MAGIC_64, CPU_TYPE_X86_64,
        CPU_SUBTYPE_X86_64_ALL, MH_EXECUTE, 2, 72 + 184, 0, 0,
    )
    command = member + 32
    thread = command + 72
    struct.pack_into(
        "<II16sQQQQIIII", image, command, LC_SEGMENT_64, 72, b"__TEXT",
        0xFFFFFF80002E8000, 0x1000, 0x600, 0x20, 5, 5, 0, 0,
    )
    struct.pack_into("<II", image, thread, LC_UNIXTHREAD, 184)
    struct.pack_into("<II", image, thread + 8, 4, 42)
    struct.pack_into("<Q", image, thread + 16 + 16 * 8, 0xFFFFFF00003E8000)
    return image


def verify_segment_bounds(binary):
    image = make_segmented_fileset()
    member = 128
    command = member + 32
    name = b"__TEXT"
    expected = {
        "status": "accepted",
        "parser_result": 0,
        "file_type": 12,
        "cpu_subtype": 3,
        "load_command_count": 1,
        "load_command_bytes": 56,
        "fileset_entry_count": 1,
        "chained_fixups": None,
        "thread_entry": {"status": "absent"},
        "outer": {"segment_result": 0, "segments": []},
        "kernel": {
            "file_type": 2,
            "cpu_subtype": 3,
            "load_command_count": 1,
            "load_command_bytes": 72,
            "fileoff": "0x0000000000000080",
            "vmaddr": "0xffffff8000200000",
            "chained_fixups": None,
            "thread_entry": {"status": "absent"},
            "segments": [{
                "name_bytes_hex": name.ljust(16, b"\0").hex(),
                "vmaddr": "0xffffff8000200000",
                "vmsize": "0x0000000000001000",
                "fileoff": "0x0000000000000100",
                "filesize": "0x0000000000000020",
                "section_count": 0,
                "maxprot": 5,
                "initprot": 5,
                "flags": 0,
            }],
        },
    }
    # This range ends exactly at EOF only with container-relative fileoff.
    verify(binary, image, expected)

    # Insert one section_64 record before the original segment bytes.
    sectioned = bytearray(image)
    section_offset = command + 72
    sectioned[section_offset:section_offset] = bytes(80)
    struct.pack_into("<I", sectioned, member + 20, 152)
    struct.pack_into("<I", sectioned, command + 4, 152)
    struct.pack_into("<Q", sectioned, command + 40, 0x150)
    struct.pack_into("<I", sectioned, command + 64, 1)
    struct.pack_into(
        "<16s16sQQIIIIIIII", sectioned, section_offset,
        b"__text", name, 0xFFFFFF8000200000, 0x20, 0x150, 0, 0, 0, 0, 0, 0, 0,
    )
    kernel = expected["kernel"]
    kernel["load_command_bytes"] = 152
    kernel["segments"][0].update(fileoff="0x0000000000000150", section_count=1)
    verify(binary, sectioned, expected)

    rejected = {"status": "parser_rejected", "parser_result": -8}
    verify(binary, image[:-1], rejected)
    invalid = bytearray(image)
    struct.pack_into("<I", invalid, command + 64, 1)  # missing section record
    verify(binary, invalid, rejected)
    invalid = bytearray(image)
    struct.pack_into("<Q", invalid, command + 24, 0xFFFFFFFFFFFFFFF0)
    verify(binary, invalid, rejected)

    count = 25  # Above the fixed descriptor table capacity.
    expanded = image[:command] + image[command : command + 72] * count
    struct.pack_into("<II", expanded, member + 16, count, 72 * count)
    verify(binary, expanded, {"status": "parser_rejected", "parser_result": -95})


def verify_fixup_extents(binary):
    image = make_fileset()
    image.extend(bytes(768 - len(image)))
    outer = 88
    member = 256
    nested = member + 32
    outer_va = 0xFFFFFF8000300000
    nested_va = 0xFFFFFF8000500000
    struct.pack_into("<II", image, 16, 3, 56 + 72 + 16)
    struct.pack_into("<Q", image, 48, member)
    struct.pack_into(
        "<8I", image, member, MH_MAGIC_64, CPU_TYPE_X86_64, CPU_SUBTYPE_X86_64_ALL,
        MH_EXECUTE, 2, 16 + 72, 0, 0,
    )
    # Reverse command order for the inner member. Both extents exactly end
    # at their own file and VM limit; the inner extent also reaches EOF.
    struct.pack_into("<II16sQQQQIIII", image, outer, LC_SEGMENT_64, 72,
                     b"__LINKEDIT", outer_va, 64, 512, 64, 1, 1, 0, 0)
    outer_fixups = outer + 72
    struct.pack_into("<4I", image, outer_fixups, LC_DYLD_CHAINED_FIXUPS, 16, 544, 32)
    struct.pack_into("<4I", image, nested, LC_DYLD_CHAINED_FIXUPS, 16, 736, 32)
    nested_linkedit = nested + 16
    struct.pack_into("<II16sQQQQIIII", image, nested_linkedit, LC_SEGMENT_64, 72,
                     b"__LINKEDIT", nested_va, 64, 704, 64, 1, 1, 0, 0)

    def hex_value(value):
        return f"0x{value:016x}"

    def fixup_report(vmaddr, fileoff, dataoff):
        return {
            "dataoff": hex_value(dataoff),
            "datasize": hex_value(32),
            "linkedit_relative_offset": hex_value(dataoff - fileoff),
            "linkedit": {
                "vmaddr": hex_value(vmaddr), "vmsize": hex_value(64),
                "fileoff": hex_value(fileoff), "filesize": hex_value(64),
            },
        }

    inner_report = fixup_report(nested_va, 704, 736)
    outer_segment = segment_report(b"__LINKEDIT", outer_va, 64, 512, 64, 1, 1, 0)
    expected = {
        "status": "accepted",
        "parser_result": 0,
        "file_type": 12,
        "cpu_subtype": 3,
        "load_command_count": 3,
        "load_command_bytes": 144,
        "fileset_entry_count": 1,
        "chained_fixups": fixup_report(outer_va, 512, 544),
        "thread_entry": {"status": "absent"},
        "outer": {"segment_result": 0, "segments": [outer_segment]},
        "kernel": {
            "file_type": 2, "cpu_subtype": 3,
            "load_command_count": 2, "load_command_bytes": 88,
            "fileoff": hex_value(member), "vmaddr": hex_value(0xFFFFFF8000200000),
            "chained_fixups": inner_report,
            "thread_entry": {"status": "absent"},
            "segments": [{
                **inner_report["linkedit"],
                "name_bytes_hex": b"__LINKEDIT".ljust(16, b"\0").hex(),
                "section_count": 0,
                "maxprot": 1,
                "initprot": 1,
                "flags": 0,
            }],
        },
    }
    verify(binary, image, expected)

    # Match the pinned XNU's name comparison through the first NUL.
    padded_linkedit = bytearray(image)
    struct.pack_into("<16s", padded_linkedit, outer + 8, b"__LINKEDIT\0tail")
    verify(binary, padded_linkedit, {
        **expected,
        "outer": {"segment_result": 0, "segments": [
            {**outer_segment, "name_bytes_hex": b"__LINKEDIT\0tail\0".hex()},
        ]},
    })

    # An unrelated outer segment is outside this metadata check, even when
    # the collection has a valid fixup command. Its framing still has to fit.
    unrelated_outer = bytearray(image)
    struct.pack_into("<II", unrelated_outer, 16, 4, 144 + 72)
    struct.pack_into("<II16sQQQQIIII", unrelated_outer, outer_fixups + 16,
                     LC_SEGMENT_64, 72, b"__DATA", outer_va, 64, 9999, 64, 1, 1, 0, 0)
    verify(binary, unrelated_outer, {
        **expected, "load_command_count": 4, "load_command_bytes": 216,
        "outer": {"segment_result": -8, "segments": []},
    })

    # With no outer fixups, don't read the outer __LINKEDIT extent.
    no_outer_fixups = bytearray(image)
    struct.pack_into("<II", no_outer_fixups, 16, 2, 128)
    struct.pack_into("<Q", no_outer_fixups, outer + 40, 9999)
    verify(binary, no_outer_fixups, {
        **expected, "load_command_count": 2, "load_command_bytes": 128,
        "chained_fixups": None,
        "outer": {"segment_result": -8, "segments": []},
    })

    # Bounded outer metadata keeps command order even when VM order differs.
    two_segments = bytearray(unrelated_outer)
    lower_va = outer_va - 0x2000
    struct.pack_into("<II16sQQQQIIII", two_segments, outer_fixups + 16,
                     LC_SEGMENT_64, 72, b"__TEXT", lower_va, 256, 0, 248, 7, 5, 0, 4)
    verify(binary, two_segments, {
        **expected, "load_command_count": 4, "load_command_bytes": 216,
        "outer": {"segment_result": 0, "segments": [
            outer_segment, segment_report(b"__TEXT", lower_va, 256, 0, 248, 7, 5, 4),
        ]},
    })

    rejected = {"status": "parser_rejected", "parser_result": -8}
    for fmt, offset, value in (
        ("<I", outer_fixups + 8, 511),  # Before __LINKEDIT.
        ("<I", outer_fixups + 8, 736),  # Within the other header's __LINKEDIT.
        ("<Q", outer + 48, 63),  # File extent alone is one byte too short.
        ("<I", outer_fixups + 12, 27),  # Fixups header would be truncated.
        ("<Q", outer + 32, 63),  # VM extent is one byte too short.
        ("<I", outer + 64, 1),  # Section record is missing from outer __LINKEDIT.
        ("<16s", outer + 8, b"__LINKEDITX"),  # Shared prefix without NUL is not a match.
        ("<I", nested + 12, 33),  # Fixups extend past the containing file.
        ("<16s", nested_linkedit + 8, b"__DATA"),  # Missing matching __LINKEDIT.
    ):
        invalid = bytearray(image)
        struct.pack_into(fmt, invalid, offset, value)
        verify(binary, invalid, rejected)

    duplicate_fixups = bytearray(image)
    struct.pack_into("<II", duplicate_fixups, 16, 4, 144 + 16)
    duplicate_fixups[outer_fixups + 16 : outer_fixups + 32] = image[outer_fixups : outer_fixups + 16]
    verify(binary, duplicate_fixups, rejected)

    duplicate_linkedit = bytearray(image)
    struct.pack_into("<II", duplicate_linkedit, member + 16, 3, 88 + 72)
    duplicate_linkedit[nested_linkedit + 72 : nested_linkedit + 144] = image[nested_linkedit : nested_linkedit + 72]
    verify(binary, duplicate_linkedit, rejected)

    mixed_padding = bytearray(duplicate_linkedit)
    struct.pack_into("<16s", mixed_padding, nested_linkedit + 72 + 8, b"__LINKEDIT\0tail")
    verify(binary, mixed_padding, rejected)


def verify_outer_segment_limit(binary):
    minimal = make_fileset()
    va = 0xFFFFFF8000200000
    member = 0x13000
    template_segment = struct.pack("<II16sQQQQIIII", LC_SEGMENT_64, 72, b"__TEXT",
                                   va, 4096, 0, 4096, 5, 5, 0, 0)
    expected = {
        "status": "accepted",
        "parser_result": 0,
        "file_type": 12,
        "cpu_subtype": 3,
        "fileset_entry_count": 1,
        "chained_fixups": None,
        "thread_entry": {"status": "absent"},
        "kernel": {
            "file_type": 2,
            "cpu_subtype": 3,
            "load_command_count": 1,
            "load_command_bytes": 24,
            "fileoff": f"0x{member:016x}",
            "vmaddr": "0xffffff8000200000",
            "chained_fixups": None,
            "thread_entry": {"status": "absent"},
            "segments": [],
        },
    }
    # Accept a userspace fileset beyond the kernel parser's limit of 24.
    segment = segment_report(b"__TEXT", va, 4096, 0, 4096, 5, 5, 0)
    for count, result in ((25, 0), (1024, 0), (1025, -95)):
        image = bytearray(member + len(minimal) - 128)
        image[:88] = minimal[:88]
        image[member:] = minimal[128:]
        image[88 : 88 + len(template_segment) * count] = template_segment * count
        command_bytes = 56 + len(template_segment) * count
        struct.pack_into("<II", image, 16, 1 + count, command_bytes)
        struct.pack_into("<Q", image, 48, member)
        verify(binary, image, {
            **expected, "load_command_count": 1 + count, "load_command_bytes": command_bytes,
            "outer": {"segment_result": result, "segments": [] if result else [segment] * count},
        })


def verify_thread_entry(binary):
    image = make_threaded_segmented_fileset()
    expected = {
        "status": "accepted",
        "parser_result": 0,
        "file_type": 12,
        "cpu_subtype": 3,
        "load_command_count": 3,
        "load_command_bytes": 312,
        "fileset_entry_count": 1,
        "chained_fixups": None,
        "thread_entry": {
            "status": "valid",
            "source": "LC_UNIXTHREAD.x86_THREAD_STATE64.RIP",
            "flavor": 4,
            "count": 42,
            "declared_rip": "0xffffff8000100000",
        },
        "outer": {
            "segment_result": 0,
            "segments": [{
                "name_bytes_hex": b"__HIB".ljust(16, b"\0").hex(),
                "vmaddr": "0xffffff8000100000",
                "vmsize": "0x0000000000001000",
                "fileoff": "0x0000000000000400",
                "filesize": "0x0000000000000020",
                "section_count": 0,
                "maxprot": 5,
                "initprot": 5,
                "flags": 0,
            }],
        },
        "kernel": {
            "file_type": 2,
            "cpu_subtype": 3,
            "load_command_count": 2,
            "load_command_bytes": 256,
            "fileoff": "0x0000000000000200",
            "vmaddr": "0xffffff80002e8000",
            "chained_fixups": None,
            "thread_entry": {
                "status": "valid",
                "source": "LC_UNIXTHREAD.x86_THREAD_STATE64.RIP",
                "flavor": 4,
                "count": 42,
                "declared_rip": "0xffffff00003e8000",
            },
            "segments": [{
                "name_bytes_hex": b"__TEXT".ljust(16, b"\0").hex(),
                "vmaddr": "0xffffff80002e8000",
                "vmsize": "0x0000000000001000",
                "fileoff": "0x0000000000000600",
                "filesize": "0x0000000000000020",
                "section_count": 0,
                "maxprot": 5,
                "initprot": 5,
                "flags": 0,
            }],
        },
    }
    verify(binary, image, expected)

    command = 0x200 + 32 + 72
    for offset, value, status in ((command + 8, 5, "unsupported"),
                                  (command + 12, 41, "malformed")):
        malformed = bytearray(image)
        struct.pack_into("<I", malformed, offset, value)
        report = inspect(binary, malformed)
        assert report["status"] == "accepted", report
        assert report["kernel"]["thread_entry"] == {"status": status}, report

    short_thread_state = bytearray(image)
    struct.pack_into("<I", short_thread_state, command + 4, 16)
    struct.pack_into("<I", short_thread_state, 0x200 + 20, 72 + 16)
    report = inspect(binary, short_thread_state)
    assert report["status"] == "accepted", report
    assert report["kernel"]["thread_entry"] == {"status": "malformed"}, report

    duplicate = bytearray(image)
    duplicate.extend(bytes(184))
    struct.pack_into("<II", duplicate, 0x200 + 16, 3, 72 + 2 * 184)
    duplicate_thread = 0x200 + 32 + 72 + 184
    struct.pack_into("<II", duplicate, duplicate_thread, LC_UNIXTHREAD, 184)
    struct.pack_into("<II", duplicate, duplicate_thread + 8, 4, 42)
    report = inspect(binary, duplicate)
    assert report["status"] == "accepted", report
    assert report["kernel"]["thread_entry"] == {"status": "duplicate"}, report


def verify_system_volume_audit():
    repo_root = pathlib.Path(__file__).resolve().parents[2]
    script = repo_root / "scripts/x86_64/audit-tahoe-system-volume.py"
    audit_module = runpy.run_path(str(script))
    evidence = json.loads((repo_root / "docs/evidence/tahoe-intel-ota-25g342.json").read_text(encoding="utf-8"))
    reference = evidence["ota_boot_collection"]
    assert reference["bytes"] == audit_module["PINNED_INTEL_OTA_BOOTKC_BYTES"], reference
    assert reference["sha256"] == audit_module["PINNED_INTEL_OTA_BOOTKC_SHA256"], reference
    with tempfile.TemporaryDirectory() as temporary:
        root = pathlib.Path(temporary) / "System volume"
        version = root / "System/Library/CoreServices/SystemVersion.plist"
        collection = root / "System/Library/KernelCollections/BootKernelExtensions.kc"
        version.parent.mkdir(parents=True)
        collection.parent.mkdir(parents=True)

        def run_audit(exit_status):
            result = subprocess.run([sys.executable, str(script), "--system-root", str(root)],
                                    capture_output=True, text=True, timeout=20)
            assert result.returncode == exit_status, result
            assert result.stderr == "", result.stderr
            assert temporary not in result.stdout, result.stdout
            return json.loads(result.stdout)

        version.write_bytes(plistlib.dumps({"ProductVersion": "26.6.2", "ProductBuildVersion": "25G83"}))
        mismatch = run_audit(1)
        assert mismatch["ProductBuildVersion"] == "25G83", mismatch
        assert "boot_kernel_collection" not in mismatch, mismatch

        product = {"ProductVersion": "26.7.3", "ProductBuildVersion": "25G342"}
        plist = plistlib.dumps(product)
        for invalid in (
            b"<?xml version='1.0'?><plist><dict></plist>",
            b"<?xml version='1.0'?><plist><key>ProductVersion</key></plist>",
            b"<?xml version='1.0'?><plist><dict><key>date</key><date>invalid</date></dict></plist>",
            plist.replace(b'<plist version="1.0">', b'<plist version="1.0"><string>extra</string>'),
            plist.replace(b"</dict>", b"<extra/></dict>"),
            plist.replace(b"</dict>", b"<key>a</key><array><extra/></array></dict>"),
            plist.replace(b"</dict>", b"<key>ProductVersion</key><string>26.7.3</string></dict>"),
        ):
            version.write_bytes(invalid)
            rejected = run_audit(1)
            assert rejected["error"] == "invalid SystemVersion.plist", rejected
            assert "boot_kernel_collection" not in rejected, rejected

        version.write_bytes(plist)
        collection.write_bytes(b"not a fileset")
        assert run_audit(1)["fileset"]["status"] == "not_fileset"

        image = make_fileset()
        collection.write_bytes(image)
        assert run_audit(1)["error"] == "the fileset inspector found no nested kernel segments"

        image = make_segmented_fileset()
        image_sha256 = hashlib.sha256(image).hexdigest()
        collection.write_bytes(image)
        report = run_audit(0)
        assert report["audit_status"] == "accepted", report
        assert report["system_version_plist"]["sha256"] == hashlib.sha256(plist).hexdigest(), report
        assert report["boot_kernel_collection"]["sha256"] == image_sha256, report
        assert report["boot_kernel_collection"]["bytes"] == len(image), report
        assert report["boot_kernel_collection"]["matches_pinned_intel_ota"] is False, report
        assert report["fileset"]["parser_result"] == 0, report
        assert report["fileset"]["kernel"]["segments"], report
        assert report["apple_provenance_verified"] is False and report["boot_verified"] is False, report
        assert collection.read_bytes() == image and version.read_bytes() == plist

        audit = audit_module["audit"]
        for reference_bytes, reference_sha256, matches in (
            (len(image), image_sha256, True),
            (len(image), "0" * 64, False),
            (len(image) + 1, image_sha256, False),
        ):
            with patch.dict(audit.__globals__, PINNED_INTEL_OTA_BOOTKC_BYTES=reference_bytes,
                            PINNED_INTEL_OTA_BOOTKC_SHA256=reference_sha256):
                comparison = {}
                audit(root, comparison)
                assert comparison["boot_kernel_collection"]["matches_pinned_intel_ota"] is matches, comparison

        plist = plistlib.dumps(product, fmt=plistlib.FMT_BINARY)
        version.write_bytes(plist)
        report = run_audit(0)
        assert report["system_version_plist"]["sha256"] == hashlib.sha256(plist).hexdigest(), report

        outside = pathlib.Path(temporary) / "external"
        collection.parent.rename(outside)
        collection.parent.symlink_to(outside, target_is_directory=True)
        assert "outside the System volume" in run_audit(1)["error"]


def main():
    binary = sys.argv[1]
    image = make_fileset()
    verify(
        binary, image,
        {
            "status": "accepted",
            "parser_result": 0,
            "file_type": 12,
            "cpu_subtype": 3,
            "load_command_count": 1,
            "load_command_bytes": 56,
            "fileset_entry_count": 1,
            "chained_fixups": None,
            "thread_entry": {"status": "absent"},
            "outer": {"segment_result": 0, "segments": []},
            "kernel": {
                "file_type": 2,
                "cpu_subtype": 3,
                "load_command_count": 1,
                "load_command_bytes": 24,
                "fileoff": "0x0000000000000080",
                "vmaddr": "0xffffff8000200000",
                "chained_fixups": None,
                "thread_entry": {"status": "absent"},
                "segments": [],
            },
        },
    )
    verify(binary, image[:-1], {"status": "parser_rejected", "parser_result": -8})

    wrong_cpu = bytearray(image)
    struct.pack_into("<I", wrong_cpu, 4, 0x0100000C)  # unsupported ARM64 container
    verify(binary, wrong_cpu, {"status": "parser_rejected", "parser_result": -95})

    struct.pack_into("<I", image, 12, MH_EXECUTE)
    verify(binary, image, {"status": "not_fileset", "parser_result": None})
    verify_segment_bounds(binary)
    verify_fixup_extents(binary)
    verify_outer_segment_limit(binary)
    verify_thread_entry(binary)
    verify_system_volume_audit()
    print("Recovery fileset metadata fixtures passed")


if __name__ == "__main__":
    main()
