#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Synthetic tests for the read-only Tahoe __HIB section comparator."""

import hashlib
import importlib.util
from pathlib import Path
import struct
import unittest
from unittest.mock import patch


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


def _thread_command(rip, flavor=AUDIT.X86_THREAD_STATE64,
                    count=AUDIT.X86_THREAD_STATE64_COUNT):
    state = bytearray(count * 4)
    if flavor == AUDIT.X86_THREAD_STATE64 and count > AUDIT.X86_THREAD_STATE64_RIP_INDEX * 2 + 1:
        struct.pack_into("<Q", state, AUDIT.X86_THREAD_STATE64_RIP_INDEX * 8, rip)
    return struct.pack("<II", AUDIT.LC_UNIXTHREAD, 16 + len(state)) + struct.pack(
        "<II", flavor, count,
    ) + state


def _macho(filetype, commands, total_size):
    command_bytes = b"".join(commands)
    header = struct.pack(
        "<IiiIIIII", AUDIT.MH_MAGIC_64, AUDIT.CPU_TYPE_X86_64, 3, filetype,
        len(commands), len(command_bytes), 0, 0,
    )
    return header + command_bytes + bytes(total_size - len(header) - len(command_bytes))


def make_kdk(section_bytes=b"K" * 16, section_offset=0x400,
             segment_fileoff=0x400, flags=None, initprot=3,
             segment_vmsize=0x1000, thread_rip=None, thread_commands=None):
    vmaddr = 0xFFFFFF8000100000
    if thread_rip is None:
        thread_rip = vmaddr
    command = _segment(
        "__HIB", vmaddr, segment_vmsize, segment_fileoff, len(section_bytes),
        [_section("__HIB", vmaddr, len(section_bytes), section_offset, flags)],
        initprot=initprot,
    )
    if thread_commands is None:
        thread_commands = [_thread_command(thread_rip)]
    image = bytearray(_macho(AUDIT.MH_EXECUTE, [command, *thread_commands], 0x600))
    image[0x200:0x200 + len(AUDIT.KDK_RELEASE_MARKER)] = AUDIT.KDK_RELEASE_MARKER
    image[section_offset:section_offset + len(section_bytes)] = section_bytes
    return bytes(image)


def make_bootkc(outer_bytes=b"O" * 16, member_bytes=b"K" * 16,
                entry_id="com.apple.kernel", member_section_offset=0x1800,
                outer_flags=AUDIT.S_ATTR_SOME_INSTRUCTIONS,
                member_initprot=3, unrelated_segment=False, outer_rip=None,
                inner_rip=0xFFFFFF00003E8000, outer_initprot=3):
    vmaddr = 0xFFFFFF8000100000
    if outer_rip is None:
        outer_rip = vmaddr
    outer_segment = _segment(
        "__HIB", vmaddr, 0x1000, 0x600, len(outer_bytes),
        [_section("__HIB", vmaddr, len(outer_bytes), 0x600, outer_flags)],
        initprot=outer_initprot,
    )
    entry = _fileset_entry(entry_id, 0x1000)
    commands = [outer_segment]
    if unrelated_segment:
        commands.append(_segment("__LINKEDIT", 0x1000, 0x800, 0x3000, 0x1000, []))
    commands.extend([entry, _thread_command(outer_rip)])
    outer = bytearray(_macho(AUDIT.MH_FILESET, commands, 0x2000))
    nested_segment = _segment(
        "__HIB", vmaddr, 0x1000, member_section_offset, len(member_bytes),
        [_section("__HIB", vmaddr, len(member_bytes), member_section_offset)],
        initprot=member_initprot,
    )
    nested_header = _macho(
        AUDIT.MH_EXECUTE,
        [nested_segment, _thread_command(inner_rip)],
        0x1000,
    )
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
        self.assertEqual(report["evidence_scope"], "artifact_section_and_entry_bytes_only")
        self.assertTrue(report["entry_comparison"]["same_declared_rip"])
        self.assertFalse(report["entry_comparison"]["exact_window_bytes_match"])
        self.assertFalse(report["entry_comparison"]["same_common_prefix"])
        outer = report["entry_points"]["ota_outer_fileset"]
        inner = report["entry_points"]["ota_com_apple_kernel"]
        kdk = report["entry_points"]["kdk_kernel_development"]
        self.assertEqual(outer["section"], "__HIB,__text")
        self.assertEqual(outer["file_offset"], "0x0000000000000600")
        self.assertEqual(inner["mapping_status"], "unmapped")
        self.assertNotIn("window_sha256", inner)
        self.assertEqual(kdk["section"], "__HIB,__text")
        self.assertEqual(kdk["file_offset"], "0x0000000000000400")

    def test_keeps_outer_inner_and_kdk_rips_separate(self):
        report = self.inspect(bootkc=make_bootkc(
            outer_rip=0xFFFFFF8000100000,
            inner_rip=0xFFFFFF00003E8000,
        ), kdk=make_kdk(thread_rip=0xFFFFFF8000100000))
        entries = report["entry_points"]
        self.assertEqual(entries["ota_outer_fileset"]["declared_rip"], "0xffffff8000100000")
        self.assertEqual(entries["kdk_kernel_development"]["declared_rip"], "0xffffff8000100000")
        self.assertEqual(entries["ota_com_apple_kernel"]["declared_rip"], "0xffffff00003e8000")
        self.assertEqual(entries["ota_com_apple_kernel"]["mapping_status"], "unmapped")

    def test_reports_unmapped_outer_rip_without_fingerprinting_bytes(self):
        report = self.inspect(bootkc=make_bootkc(outer_rip=0xFFFFFF8000102000))
        entry = report["entry_points"]["ota_outer_fileset"]
        self.assertEqual(entry["mapping_status"], "unmapped")
        self.assertNotIn("file_offset", entry)
        self.assertNotIn("window_sha256", entry)
        self.assertEqual(report["entry_comparison"]["common_prefix_bytes"], 0)

    def test_missing_entry_metadata_is_not_reported_as_equal(self):
        comparison = AUDIT._entry_comparison({}, {})
        self.assertIsNone(comparison["same_declared_rip"])
        self.assertIsNone(comparison["same_section"])
        self.assertIsNone(comparison["same_common_prefix"])
        self.assertIsNone(comparison["exact_window_bytes_match"])

        one_sided = AUDIT._entry_comparison(
            {"declared_rip": "0xffffff8000100000", "section": "__HIB,__text"},
            {},
        )
        self.assertIsNone(one_sided["same_declared_rip"])
        self.assertIsNone(one_sided["same_section"])

    def test_does_not_fingerprint_segment_bytes_outside_a_section(self):
        image = make_bootkc(outer_bytes=b"O" * 64, outer_rip=0xFFFFFF8000100020)
        parsed = AUDIT.parse_macho(image, 0, AUDIT.MH_FILESET)
        parsed["segments"][0]["sections"][0]["size"] = 16
        entry = AUDIT.inspect_thread_entry(image, parsed)
        self.assertEqual(entry["mapping_status"], "not_in_section")
        self.assertEqual(entry["section_mapping_status"], "not_in_section")
        self.assertNotIn("file_offset", entry)
        self.assertNotIn("window_sha256", entry)

    def test_reports_unsupported_malformed_and_duplicate_thread_state(self):
        cases = [
            ([_thread_command(0, flavor=99)], "unsupported"),
            ([_thread_command(0, count=AUDIT.X86_THREAD_STATE64_COUNT - 1)], "malformed"),
            ([_thread_command(0), _thread_command(0)], "duplicate"),
        ]
        for commands, expected in cases:
            with self.subTest(expected=expected):
                image = make_kdk(thread_commands=commands)
                parsed = AUDIT.parse_macho(image, 0, AUDIT.MH_EXECUTE)
                entry = AUDIT.inspect_thread_entry(image, parsed)
                self.assertEqual(entry["thread_state_status"], expected)
                self.assertEqual(entry["mapping_status"], "thread_state_unavailable")

    def test_pinned_profile_requires_complete_executable_entry_windows(self):
        bootkc = make_bootkc(outer_bytes=b"O" * 64, outer_initprot=5)
        kdk = make_kdk(section_bytes=b"K" * 64, initprot=3)
        with patch.object(AUDIT, "BOOTKC_BYTES", len(bootkc)), \
             patch.object(AUDIT, "BOOTKC_SHA256", hashlib.sha256(bootkc).hexdigest()), \
             patch.object(AUDIT, "KDK_KERNEL_BYTES", len(kdk)), \
             patch.object(AUDIT, "KDK_KERNEL_SHA256", hashlib.sha256(kdk).hexdigest()):
            report = AUDIT.inspect_pair(bootkc, kdk, require_pinned_inputs=True)
            self.assertEqual(
                report["entry_points"]["ota_outer_fileset"]["window_status"],
                "complete",
            )
            self.assertEqual(
                report["entry_points"]["kdk_kernel_development"]["window_status"],
                "complete",
            )
            self.assertEqual(
                report["entry_points"]["kdk_kernel_development"]["segment_initprot"],
                3,
            )
            self.assertFalse(
                report["entry_points"]["kdk_kernel_development"]["segment_executable"]
            )

            short_bootkc = make_bootkc(outer_bytes=b"O" * 16, outer_initprot=5)
            with patch.object(AUDIT, "BOOTKC_BYTES", len(short_bootkc)), \
                 patch.object(AUDIT, "BOOTKC_SHA256", hashlib.sha256(short_bootkc).hexdigest()):
                with self.assertRaisesRegex(AUDIT.AuditError, "no complete executable __HIB window"):
                    AUDIT.inspect_pair(short_bootkc, kdk, require_pinned_inputs=True)

            non_executable_bootkc = make_bootkc(
                outer_bytes=b"O" * 64,
                outer_initprot=3,
            )
            with patch.object(AUDIT, "BOOTKC_BYTES", len(non_executable_bootkc)), \
                 patch.object(
                     AUDIT,
                     "BOOTKC_SHA256",
                     hashlib.sha256(non_executable_bootkc).hexdigest(),
                 ):
                with self.assertRaisesRegex(
                    AUDIT.AuditError,
                    "outer BootKC LC_UNIXTHREAD RIP has no complete executable __HIB window",
                ):
                    AUDIT.inspect_pair(non_executable_bootkc, kdk, require_pinned_inputs=True)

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
