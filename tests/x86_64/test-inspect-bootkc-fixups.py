#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only

from pathlib import Path
import hashlib
import runpy
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch
import zipfile


ROOT = Path(__file__).resolve().parents[2]
INSPECTOR = runpy.run_path(str(ROOT / "scripts/x86_64/inspect_bootkc_fixups.py"))
INSPECT = INSPECTOR["inspect_outer_fixups"]
ERROR = INSPECTOR["FixupError"]
TEXT_VM = 0xFFFFFF8000000000
DATA_FILE = 0x1800
FIXUPS_FILE = 0x3000
STARTS_FILE = FIXUPS_FILE + 28
RECORD_FILE = STARTS_FILE + 18
FIXUPS_SIZE = 72


def fixture():
    image = bytearray(0x4000)
    segments = (
        (b"__TEXT", TEXT_VM, 0),
        (b"__DATA", TEXT_VM + 0x1000, DATA_FILE),
        (b"__LINKEDIT", TEXT_VM + 0x3000, FIXUPS_FILE),
    )
    struct.pack_into("<8I", image, 0, 0xFEEDFACF, 0x01000007, 3, 12, 5, 3 * 72 + 16 + 56, 0, 0)
    for index, (name, address, offset) in enumerate(segments):
        struct.pack_into("<II16sQQQQIIII", image, 32 + index * 72,
                         0x19, 72, name, address, 0x1000, offset, 0x1000, 7, 3, 0, 0)
    struct.pack_into("<4I", image, 32 + 3 * 72, 0x80000034, 16, FIXUPS_FILE, FIXUPS_SIZE)
    struct.pack_into("<IIQQII16s", image, 32 + 3 * 72 + 16, 0x80000035, 56,
                     TEXT_VM + 0x800, 0x800, 32, 0, b"com.apple.kernel")
    struct.pack_into("<8I", image, 0x800, 0xFEEDFACF, 0x01000007, 3, 2, 1, 72, 0, 0)
    struct.pack_into("<II16sQQQQIIII", image, 0x820, 0x19, 72, b"__TEXT",
                     TEXT_VM + 0x800, 0x800, 0x800, 0x800, 5, 5, 0, 0)
    struct.pack_into("<7I", image, FIXUPS_FILE, 0, 28, FIXUPS_SIZE, FIXUPS_SIZE, 0, 1, 0)
    struct.pack_into("<4I", image, STARTS_FILE, len(segments), 0, 18, 0)
    struct.pack_into("<IHHQIHH", image, RECORD_FILE, 26, 4096, 11, 0x1000, 0, 1, 3)
    # The start and second word are unaligned. The next field counts bytes.
    struct.pack_into("<Q", image, DATA_FILE + 3, (9 << 51) | 0x123)
    struct.pack_into("<Q", image, DATA_FILE + 12, (2 << 30) | 0x456)
    return image


class OuterFixupTests(unittest.TestCase):
    def test_rebases_only_the_staged_words_using_the_slid_primary_base(self):
        source = fixture()
        struct.pack_into("<Q", source, DATA_FILE + 12, 0x456)
        staged = source[:0x1000] + source[DATA_FILE:DATA_FILE + 0x1000] + source[0x2000:]
        original = bytes(staged)
        slide = 0x02000000
        expected = bytearray(staged)
        struct.pack_into("<Q", expected, 0x1003, TEXT_VM + slide + 0x123)
        struct.pack_into("<Q", expected, 0x100c, TEXT_VM + slide + 0x456)

        output, count = INSPECTOR["rehearse_primary_fixups"](
            source, staged, FIXUPS_FILE, FIXUPS_SIZE, slide=slide, staged_vm_base=TEXT_VM + slide,
        )
        self.assertEqual(count, 2)
        self.assertEqual(output, expected)
        self.assertEqual(staged, original)

        staged[0x100c] ^= 1
        corrupted = bytes(staged)
        with self.assertRaisesRegex(ERROR, "staged chain word differs"):
            INSPECTOR["rehearse_primary_fixups"](
                source, staged, FIXUPS_FILE, FIXUPS_SIZE, slide=slide, staged_vm_base=TEXT_VM + slide,
            )
        self.assertEqual(staged, corrupted)

        struct.pack_into("<I", source, 32 + 72 + 60, 5)
        with self.assertRaisesRegex(ERROR, "non-executable"):
            INSPECTOR["rehearse_primary_fixups"](
                source, original, FIXUPS_FILE, FIXUPS_SIZE, slide=slide, staged_vm_base=TEXT_VM + slide,
            )

    def test_inspects_unaligned_words_in_the_segment_file_range(self):
        image = fixture()
        original = bytes(image)
        report = INSPECT(image, FIXUPS_FILE, FIXUPS_SIZE)
        self.assertEqual(report, {
            "pointer_format": 11,
            "segment_count": 3,
            "segments_with_starts": 1,
            "page_size_segments": {4096: 1},
            "chains": 1,
            "chain_words": 2,
            "destination_words_by_initprot": {"0x3": 2},
            "page_split_terminal_words": 0,
            "max_words_per_chain": 2,
            "cache_level_words": {0: 1, 2: 1},
            "authenticated_words": 0,
            "primary_base_unslid": "0xffffff8000000000",
            "target_words": {"file_backed": 1, "other_cache": 1},
        })
        self.assertEqual(image, original)

    def test_destination_protection_is_from_chain_segment_not_target(self):
        image = fixture()
        # The first word points into outer __TEXT, but both writes land in
        # the independently tagged __DATA segment.
        struct.pack_into("<I", image, 32 + 72 + 60, 5)
        report = INSPECT(image, FIXUPS_FILE, FIXUPS_SIZE)
        self.assertEqual(report["destination_words_by_initprot"], {"0x5": 2})
        self.assertEqual(report["target_words"], {"file_backed": 1, "other_cache": 1})

    def test_chain_word_and_c_target_use_the_same_collection(self):
        harness = runpy.run_path(str(ROOT / "tests/x86_64/test-bootkc-planner-preflight.py"))
        with tempfile.TemporaryDirectory() as directory:
            binary = Path(directory) / "bootkc-preflight"
            collection = Path(directory) / "fixture.kc"
            harness["compile_preflight"](binary)
            subprocess.run([str(binary), "--dump-collection", str(collection)], check=True)
            image = bytearray(collection.read_bytes())
            fixups, data, hib = 0x0406b928, 0x8caa, 0x1000
            starts, record = fixups + 28, fixups + 52
            struct.pack_into("<7I", image, fixups, 0, 28, data, data, 0, 1, 0)
            # The dumped outer Mach-O has five segment commands. The chain
            # word lives in __HIB (command index 3), so its starts record
            # follows the complete six-word segment-offset table.
            struct.pack_into("<6I", image, starts, 5, 0, 0, 0, 24, 0)
            struct.pack_into("<IHHQIHH", image, record, 24, 4096, 11,
                             (1 << 64) - 0x100000, 0, 1, 0)
            struct.pack_into("<Q", image, hib, 0x30)
            report = INSPECT(image, fixups, data)
            self.assertEqual(report["target_words"], {"file_backed": 1})
            word, = struct.unpack_from("<Q", image, hib)
            result = subprocess.run([str(binary), "--check-primary-target", str(word)],
                                    text=True, capture_output=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn("primary_target_result=0", result.stdout)
            unsupported = subprocess.run([str(binary), "--check-primary-target", str(word | (1 << 30))],
                                         text=True, capture_output=True)
            self.assertNotEqual(unsupported.returncode, 0)
            self.assertIn("primary_target_result=-95", unsupported.stdout)

    def test_primary_file_backed_profile_rejects_unsupported_targets(self):
        image = fixture()
        struct.pack_into("<Q", image, DATA_FILE + 12, 0x456)
        report = INSPECT(image, FIXUPS_FILE, FIXUPS_SIZE, require_primary_file_backed=True)
        self.assertEqual(report["target_words"], {"file_backed": 2})
        for word, expected in ((1 << 63, "authenticated"), (2 << 30, "other_cache"),
                               (0x2100, "unmapped"), (0x2000, "at_segment_end")):
            with self.subTest(expected=expected):
                invalid = bytearray(image)
                struct.pack_into("<Q", invalid, DATA_FILE + 12, word)
                # The reporting-only mode keeps its existing classification.
                self.assertIn(expected, INSPECT(invalid, FIXUPS_FILE, FIXUPS_SIZE)["target_words"])
                with self.assertRaisesRegex(ERROR, expected):
                    INSPECT(invalid, FIXUPS_FILE, FIXUPS_SIZE, require_primary_file_backed=True)
        zero_fill = bytearray(image)
        struct.pack_into("<Q", zero_fill, 32 + 72 + 48, 0x100)
        struct.pack_into("<Q", zero_fill, DATA_FILE + 12, 0x1100)
        with self.assertRaisesRegex(ERROR, "zero_fill"):
            INSPECT(zero_fill, FIXUPS_FILE, FIXUPS_SIZE, require_primary_file_backed=True)
        overlap = bytearray(image)
        struct.pack_into("<Q", overlap, 32 + 32, 0x1001)
        struct.pack_into("<Q", overlap, DATA_FILE + 12, 0x1000)
        with self.assertRaisesRegex(ERROR, "overlapping_segments"):
            INSPECT(overlap, FIXUPS_FILE, FIXUPS_SIZE, require_primary_file_backed=True)
        empty = bytearray(image)
        struct.pack_into("<H", empty, RECORD_FILE + 22, 0xffff)
        with self.assertRaisesRegex(ERROR, "at least one word"):
            INSPECT(empty, FIXUPS_FILE, FIXUPS_SIZE, require_primary_file_backed=True)

    def test_strict_cli_requires_fixup_audit(self):
        result = subprocess.run([
            sys.executable, str(ROOT / "scripts/x86_64/audit-tahoe-ota.py"),
            "--archive", "/unused", "--require-primary-file-backed-fixups",
        ], text=True, capture_output=True)
        self.assertEqual(result.returncode, 2)
        self.assertIn("requires --audit-fixups", result.stderr)

    def test_target_base_is_the_lowest_segment_and_classifies_gaps(self):
        image = fixture()
        primary_base = TEXT_VM - 0x2000
        data_command = 32 + 72
        struct.pack_into("<16sQQQQ", image, data_command + 8, b"__HIB", primary_base,
                         0x1000, DATA_FILE, 0x100)
        struct.pack_into("<Q", image, RECORD_FILE + 8, (1 << 64) - 0x2000)
        targets = (0x2, 0x100, 0x1000, 0x1100, 0x2000, (2 << 30) | 0x1100, 1 << 63)
        for index, target in enumerate(targets):
            step = 9 if index < len(targets) - 1 else 0
            struct.pack_into("<Q", image, DATA_FILE + 3 + 9 * index, (step << 51) | target)
        original = bytes(image)
        report = INSPECT(image, FIXUPS_FILE, FIXUPS_SIZE)
        self.assertEqual(report["primary_base_unslid"], f"0x{primary_base:016x}")
        self.assertEqual(report["target_words"], {
            "file_backed": 2, "zero_fill": 1, "at_segment_end": 1, "unmapped": 1,
            "other_cache": 1, "authenticated": 1,
        })
        self.assertEqual(sum(report["target_words"].values()), report["chain_words"])
        self.assertEqual(image, original)

    def test_target_range_boundaries_and_overflow(self):
        image = fixture()
        base = (1 << 64) - 0x4000
        for index, offset in enumerate((0, 0x1000, 0x3000)):
            struct.pack_into("<Q", image, 32 + index * 72 + 24, base + offset)
        # End of __TEXT is the start of __DATA, so it is still covered.
        struct.pack_into("<Q", image, DATA_FILE + 3, (9 << 51) | 0x1000)
        struct.pack_into("<Q", image, DATA_FILE + 12, 0x4000)
        report = INSPECT(image, FIXUPS_FILE, FIXUPS_SIZE)
        self.assertEqual(report["target_words"], {"file_backed": 1, "overflow": 1})
        with self.assertRaisesRegex(ERROR, "overflow"):
            INSPECT(image, FIXUPS_FILE, FIXUPS_SIZE, require_primary_file_backed=True)

    def test_empty_segment_can_define_base_without_covering_targets(self):
        image = fixture()
        base = TEXT_VM - 0x2000
        # The outer __LINKEDIT record contributes a base but no coverage.
        struct.pack_into("<QQQQ", image, 32 + 2 * 72 + 24, base, 0, FIXUPS_FILE, 0)
        struct.pack_into("<Q", image, DATA_FILE + 3, (9 << 51) | 0x2000)
        struct.pack_into("<Q", image, DATA_FILE + 12, 0)
        report = INSPECT(image, FIXUPS_FILE, FIXUPS_SIZE)
        self.assertEqual(report["primary_base_unslid"], f"0x{base:016x}")
        self.assertEqual(report["target_words"], {"file_backed": 1, "unmapped": 1})

    def test_overlapping_target_ranges_are_reported(self):
        image = fixture()
        struct.pack_into("<Q", image, 32 + 32, 0x1008)  # __TEXT overlaps __DATA by 8 bytes.
        struct.pack_into("<Q", image, DATA_FILE + 3, (9 << 51) | 0x1000)
        report = INSPECT(image, FIXUPS_FILE, FIXUPS_SIZE)
        self.assertEqual(report["target_words"], {"other_cache": 1, "overlapping_segments": 1})

    def test_accepts_wrapped_segment_offset_and_checks_split_terminal_overlap(self):
        image = fixture()
        data_command = 32 + 72
        struct.pack_into("<16sQQQQ", image, data_command + 8, b"__HIB", TEXT_VM - 0x1000,
                         0x1010, DATA_FILE, 0x1010)
        struct.pack_into("<Q", image, RECORD_FILE + 8, (1 << 64) - 0x1000)
        struct.pack_into("<HHH", image, RECORD_FILE + 20, 2, 4092, 0)
        struct.pack_into("<Q", image, DATA_FILE + 4092, 0x123)
        with self.assertRaisesRegex(ERROR, "overlapping words"):
            INSPECT(image, FIXUPS_FILE, FIXUPS_SIZE)
        struct.pack_into("<H", image, RECORD_FILE + 24, 4)
        report = INSPECT(image, FIXUPS_FILE, FIXUPS_SIZE)
        self.assertEqual(report["chain_words"], 2)
        self.assertEqual(report["chains"], 2)
        self.assertEqual(report["page_split_terminal_words"], 1)
        strict = INSPECT(image, FIXUPS_FILE, FIXUPS_SIZE, require_primary_file_backed=True)
        self.assertEqual(strict["page_split_terminal_words"], 1)
        self.assertEqual(strict["target_words"], {"file_backed": 2})

    def test_rejects_malformed_header_and_records(self):
        for fmt, offset, value, message in (
            ("<I", FIXUPS_FILE, 1, "header version"),
            ("<I", FIXUPS_FILE + 8, 27, "header offsets"),
            ("<I", FIXUPS_FILE + 16, 1, "imports"),
            ("<I", STARTS_FILE, 4, "starts table"),
            ("<I", STARTS_FILE + 8, 4, "starts record is out of bounds"),
            ("<I", RECORD_FILE, 22, "page starts exceed"),
            ("<H", RECORD_FILE + 6, 8, "pointer format 8"),
            ("<Q", RECORD_FILE + 8, 0x2000, "segment's VM extent"),
            ("<H", RECORD_FILE + 20, 3, "page starts exceed"),
        ):
            with self.subTest(message=message):
                image = fixture()
                struct.pack_into(fmt, image, offset, value)
                with self.assertRaisesRegex(ERROR, message):
                    INSPECT(image, FIXUPS_FILE, FIXUPS_SIZE)

    def test_rejects_page_wrap_overlap_and_zero_fill(self):
        for fmt, offset, value, message in (
            ("<H", RECORD_FILE + 22, 4090, "file-backed segment"),
            ("<H", RECORD_FILE + 22, 0x8000, "multiple outer chains"),
            ("<Q", DATA_FILE + 3, 7 << 51, "overlapping words"),
            ("<Q", DATA_FILE + 3, 4095 << 51, "starting page"),
            ("<Q", 32 + 72 + 48, 16, "file-backed segment"),
        ):
            with self.subTest(value=value, message=message):
                image = fixture()
                struct.pack_into(fmt, image, offset, value)
                with self.assertRaisesRegex(ERROR, message):
                    INSPECT(image, FIXUPS_FILE, FIXUPS_SIZE)

    def test_rejects_truncated_payload_and_segment_commands(self):
        image = fixture()
        with self.assertRaisesRegex(ERROR, "payload exceeds"):
            INSPECT(image[:FIXUPS_FILE + FIXUPS_SIZE - 1], FIXUPS_FILE, FIXUPS_SIZE)
        struct.pack_into("<I", image, 36, 16)
        with self.assertRaisesRegex(ERROR, "truncated outer segment command"):
            INSPECT(image, FIXUPS_FILE, FIXUPS_SIZE)

    def test_ota_option_uses_the_extent_from_the_c_inspector(self):
        scripts = ROOT / "scripts/x86_64"
        ota = runpy.run_path(str(scripts / "audit-tahoe-ota.py"))
        image = fixture()
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            helper = directory / "xnu-fileset-metadata"
            subprocess.run([
                "cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                str(ROOT / "tools/dev/x86_64/xnu-fileset-metadata.c"),
                str(ROOT / "xnu-ko/macho_parse_x86_64.c"), "-o", str(helper),
            ], check=True)
            path = directory / "fixture.zip"
            with zipfile.ZipFile(path, "x") as archive:
                archive.writestr(ota["BOOT_MEMBER"], image)
            report = {}
            with zipfile.ZipFile(path) as archive, patch.object(sys, "path", [str(scripts), *sys.path]):
                ota["inspect_boot_collection"](archive, helper, report, len(image), audit_fixups=True)
            self.assertEqual(report["fileset"]["chained_fixups"]["dataoff"], "0x0000000000003000")
            self.assertEqual(report["outer_chained_fixups"], INSPECT(image, FIXUPS_FILE, FIXUPS_SIZE))

            with zipfile.ZipFile(path) as archive, patch.object(sys, "path", [str(scripts), *sys.path]):
                with self.assertRaisesRegex(ota["AuditError"], "other_cache"):
                    ota["inspect_boot_collection"](archive, helper, {}, len(image), audit_fixups=True,
                                                   require_primary_file_backed_fixups=True)
            struct.pack_into("<Q", image, DATA_FILE + 12, 0x456)
            with zipfile.ZipFile(path, "w") as archive:
                archive.writestr(ota["BOOT_MEMBER"], image)
            strict_report = {}
            with zipfile.ZipFile(path) as archive, patch.object(sys, "path", [str(scripts), *sys.path]):
                ota["inspect_boot_collection"](archive, helper, strict_report, len(image), audit_fixups=True,
                                               require_primary_file_backed_fixups=True)
            self.assertEqual(strict_report["outer_chained_fixups"]["target_words"], {"file_backed": 2})
            self.assertEqual(strict_report["primary_fixup_profile"], {
                "status": "accepted", "scope": "static_primary_file_backed_target_start",
                "runtime_verified": False,
            })
            with zipfile.ZipFile(path) as archive:
                with self.assertRaisesRegex(ota["AuditError"], "requires fixup audit"):
                    ota["inspect_boot_collection"](archive, helper, {}, len(image),
                                                   require_primary_file_backed_fixups=True)

            # Exercise propagation through the complete archive audit using the
            # small fixture member rather than the pinned multi-gigabyte OTA.
            original = ota["inspect_boot_collection"]
            def inspect_small(archive, inspector, report, **options):
                return original(archive, inspector, report, expected_size=len(image), **options)
            archive_bytes = path.read_bytes()
            full_report = {}
            with patch.dict(ota["inspect"].__globals__, {"inspect_boot_collection": inspect_small}), \
                 patch.object(sys, "path", [str(scripts), *sys.path]):
                ota["inspect"](path, full_report, expected_size=len(archive_bytes),
                               expected_sha256=hashlib.sha256(archive_bytes).hexdigest(),
                               inspector=helper, audit_fixups=True,
                               require_primary_file_backed_fixups=True)
            self.assertTrue(full_report["source_digest_verified"])
            self.assertEqual(full_report["ota_boot_collection"]["primary_fixup_profile"]["status"], "accepted")
            with zipfile.ZipFile(path, "w") as archive:
                archive.writestr(ota["BOOT_MEMBER"], fixture())
            archive_bytes = path.read_bytes()
            with patch.dict(ota["inspect"].__globals__, {"inspect_boot_collection": inspect_small}), \
                 patch.object(sys, "path", [str(scripts), *sys.path]):
                with self.assertRaisesRegex(ota["AuditError"], "other_cache"):
                    ota["inspect"](path, {}, expected_size=len(archive_bytes),
                                   expected_sha256=hashlib.sha256(archive_bytes).hexdigest(),
                                   inspector=helper, audit_fixups=True,
                                   require_primary_file_backed_fixups=True)


if __name__ == "__main__":
    unittest.main()
