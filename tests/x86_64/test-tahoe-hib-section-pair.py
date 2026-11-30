#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Synthetic tests for the read-only Tahoe __HIB section comparator."""

import hashlib
import importlib.util
from pathlib import Path
import struct
import unittest


SCRIPT = Path(__file__).resolve().parents[2] / "scripts/x86_64/audit-tahoe-hib-section-pair.py"
SPEC = importlib.util.spec_from_file_location("hib_pair_audit", SCRIPT)
AUDIT = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(AUDIT)


def _name(value):
    return value.encode("ascii").ljust(16, b"\0")


def _section(segment_name, address, size, offset, flags=None):
    if flags is None:
        flags = AUDIT.S_ATTR_PURE_INSTRUCTIONS
    return struct.pack(
        "<16s16sQQIIIIIIII",
        _name("__text"), _name(segment_name), address, size, offset,
        0, 0, 0, flags, 0, 0, 0,
    )


def _segment(segment_name, vmaddr, vmsize, fileoff, filesize, sections, initprot=5):
    size = AUDIT.SEGMENT_COMMAND_64_BYTES + len(sections) * AUDIT.SECTION_64_BYTES
    header = struct.pack(
        "<II16sQQQQiiII",
        AUDIT.LC_SEGMENT_64, size, _name(segment_name), vmaddr, vmsize,
        fileoff, filesize, 7, initprot, len(sections), 0,
    )
    return header + b"".join(sections)


def _fileset_entry(entry_id, fileoff, vmaddr=0xFFFFFF8000100000):
    encoded = entry_id.encode("ascii") + b"\0"
    command_size = (32 + len(encoded) + 7) & ~7
    header = struct.pack(
        "<IIQQII", AUDIT.LC_FILESET_ENTRY, command_size, vmaddr, fileoff, 32, 0,
    )
    return header + encoded + bytes(command_size - len(header) - len(encoded))


def _macho(filetype, commands, total_size):
    command_bytes = b"".join(commands)
    header = struct.pack(
        "<IiiIIIII", AUDIT.MH_MAGIC_64, AUDIT.CPU_TYPE_X86_64, 3, filetype,
        len(commands), len(command_bytes), 0, 0,
    )
    return header + command_bytes + bytes(total_size - len(header) - len(command_bytes))


def make_kdk(section_bytes=b"K" * 16, section_offset=0x400,
             segment_fileoff=0x400, flags=None, initprot=3,
             segment_vmsize=0x1000):
    vmaddr = 0xFFFFFF8000100000
    command = _segment(
        "__HIB", vmaddr, segment_vmsize, segment_fileoff, len(section_bytes),
        [_section("__HIB", vmaddr, len(section_bytes), section_offset, flags)],
        initprot=initprot,
    )
    image = bytearray(_macho(AUDIT.MH_EXECUTE, [command], 0x600))
    image[0x200:0x200 + len(AUDIT.KDK_RELEASE_MARKER)] = AUDIT.KDK_RELEASE_MARKER
    image[section_offset:section_offset + len(section_bytes)] = section_bytes
    return bytes(image)


def make_bootkc(outer_bytes=b"O" * 16, member_bytes=b"K" * 16,
                entry_id="com.apple.kernel", member_section_offset=0x1800,
                outer_flags=AUDIT.S_ATTR_SOME_INSTRUCTIONS,
                member_initprot=3, unrelated_segment=False):
    vmaddr = 0xFFFFFF8000100000
    outer_segment = _segment(
        "__HIB", vmaddr, 0x1000, 0x600, len(outer_bytes),
        [_section("__HIB", vmaddr, len(outer_bytes), 0x600, outer_flags)],
        initprot=3,
    )
    entry = _fileset_entry(entry_id, 0x1000)
    commands = [outer_segment]
    if unrelated_segment:
        commands.append(_segment("__LINKEDIT", 0x1000, 0x800, 0x3000, 0x1000, []))
    commands.append(entry)
    outer = bytearray(_macho(AUDIT.MH_FILESET, commands, 0x2000))
    nested_segment = _segment(
        "__HIB", vmaddr, 0x1000, member_section_offset, len(member_bytes),
        [_section("__HIB", vmaddr, len(member_bytes), member_section_offset)],
        initprot=member_initprot,
    )
    nested_header = _macho(AUDIT.MH_EXECUTE, [nested_segment], 0x1000)
    outer[0x1000:0x1000 + len(nested_header)] = nested_header
    outer[0x1200:0x1200 + len(AUDIT.OTA_RELEASE_MARKER)] = AUDIT.OTA_RELEASE_MARKER
    outer[0x600:0x600 + len(outer_bytes)] = outer_bytes
    outer[member_section_offset:member_section_offset + len(member_bytes)] = member_bytes
    return bytes(outer)


class TahoeHibSectionPairTests(unittest.TestCase):
    def inspect(self, bootkc=None, kdk=None):
        return AUDIT.inspect_pair(
            bootkc if bootkc is not None else make_bootkc(),
            kdk if kdk is not None else make_kdk(),
            require_pinned_inputs=False,
        )

    def test_reports_exact_section_matches_without_claiming_handoff(self):
        report = self.inspect()
        self.assertTrue(report["comparisons"]["ota_com_apple_kernel_hib_vs_kdk_hib"]["exact_section_bytes_match"])
        self.assertFalse(report["comparisons"]["ota_outer_hib_vs_kdk_hib"]["exact_section_bytes_match"])
        self.assertFalse(report["boot_verified"])
        self.assertFalse(report["handoff_verified"])
        self.assertFalse(report["execution_attempted"])
        self.assertEqual(report["evidence_scope"], "artifact_section_bytes_only")

    def test_accepts_some_instructions_and_non_executable_hib_segments(self):
        report = self.inspect(bootkc=make_bootkc(), kdk=make_kdk(initprot=3))
        outer = report["artifacts"]["ota_bootkc_release"]["outer_hib_text"]
        member = report["artifacts"]["ota_bootkc_release"]["com_apple_kernel_hib_text"]
        kdk = report["artifacts"]["kdk_kernel_development"]["hib_text"]
        self.assertEqual(outer["section_flags"], "0x00000400")
        self.assertEqual(outer["segment_initprot"], 3)
        self.assertEqual(member["segment_initprot"], 3)
        self.assertEqual(kdk["segment_initprot"], 3)

    def test_reports_common_prefix_separately_from_exact_section_equality(self):
        report = self.inspect(
            bootkc=make_bootkc(outer_bytes=b"O" * 32),
            kdk=make_kdk(section_bytes=b"K" * 16),
        )
        comparison = report["comparisons"]["ota_outer_hib_vs_kdk_hib"]
        self.assertFalse(comparison["same_size"])
        self.assertFalse(comparison["exact_section_bytes_match"])
        self.assertFalse(comparison["same_common_prefix"])
        self.assertEqual(comparison["common_prefix_bytes"], 16)
        self.assertNotEqual(
            comparison["first_section_prefix_sha256"],
            comparison["second_section_prefix_sha256"],
        )

    def test_reports_equal_prefix_for_sections_with_different_sizes(self):
        common = b"K" * 16
        report = self.inspect(
            bootkc=make_bootkc(outer_bytes=common + b"O" * 16),
            kdk=make_kdk(section_bytes=common),
        )
        comparison = report["comparisons"]["ota_outer_hib_vs_kdk_hib"]
        expected_prefix_sha256 = hashlib.sha256(common).hexdigest()
        self.assertFalse(comparison["same_size"])
        self.assertFalse(comparison["exact_section_bytes_match"])
        self.assertEqual(comparison["common_prefix_bytes"], len(common))
        self.assertTrue(comparison["same_common_prefix"])
        self.assertEqual(comparison["first_section_prefix_sha256"], expected_prefix_sha256)
        self.assertEqual(comparison["second_section_prefix_sha256"], expected_prefix_sha256)

    def test_ignores_unrelated_segment_extent_when_target_section_is_bounded(self):
        report = self.inspect(bootkc=make_bootkc(unrelated_segment=True))
        self.assertEqual(
            report["artifacts"]["ota_bootkc_release"]["outer_hib_text"]["size_bytes"],
            16,
        )

    def test_rejects_hib_section_outside_its_virtual_segment(self):
        with self.assertRaisesRegex(AUDIT.AuditError, "virtual range exceeds its segment"):
            self.inspect(kdk=make_kdk(segment_vmsize=8))

    def test_rejects_missing_com_apple_kernel_member(self):
        with self.assertRaisesRegex(AUDIT.AuditError, "exactly one com.apple.kernel"):
            self.inspect(bootkc=make_bootkc(entry_id="com.apple.other"))

    def test_rejects_section_outside_its_file_backed_segment(self):
        with self.assertRaisesRegex(AUDIT.AuditError, "file offset does not match"):
            self.inspect(kdk=make_kdk(section_offset=0x410, segment_fileoff=0x400))

    def test_rejects_non_instruction_hib_section(self):
        with self.assertRaisesRegex(AUDIT.AuditError, "not marked as instruction bytes"):
            self.inspect(kdk=make_kdk(flags=0))

    def test_rejects_non_regular_hib_section(self):
        with self.assertRaisesRegex(AUDIT.AuditError, "not a regular file-backed section"):
            self.inspect(kdk=make_kdk(flags=AUDIT.S_ATTR_PURE_INSTRUCTIONS | 1))

    def test_rejects_unexpected_xnu_release_marker(self):
        bootkc = bytearray(make_bootkc())
        start = bootkc.index(AUDIT.OTA_RELEASE_MARKER)
        bootkc[start:start + len(AUDIT.OTA_RELEASE_MARKER)] = b"X" * len(AUDIT.OTA_RELEASE_MARKER)
        with self.assertRaisesRegex(AUDIT.AuditError, "pinned XNU Release identity"):
            self.inspect(bootkc=bytes(bootkc))

    def test_rejects_artifact_that_does_not_match_pinned_hashes(self):
        with self.assertRaisesRegex(AUDIT.AuditError, "BootKC size or SHA-256"):
            AUDIT.inspect_pair(make_bootkc(), make_kdk(), require_pinned_inputs=True)


if __name__ == "__main__":
    unittest.main()
