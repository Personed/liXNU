#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only

from pathlib import Path
import runpy
import struct
import unittest


ROOT = Path(__file__).resolve().parents[2]
INSPECTOR = runpy.run_path(str(ROOT / "scripts/x86_64/inspect_bootkc_fixups.py"))
INSPECT = INSPECTOR["inspect_outer_fixups"]
ERROR = INSPECTOR["FixupError"]
TEXT_VM = 0xFFFFFF8000000000
DATA_FILE = 0x2000
FIXUPS_FILE = 0x3000
STARTS_FILE = FIXUPS_FILE + 28
RECORD_FILE = STARTS_FILE + 16
FIXUPS_SIZE = 68


def fixture():
    image = bytearray(0x4000)
    segments = (
        (b"__TEXT", TEXT_VM, 0),
        (b"__DATA", TEXT_VM + 0x1000, DATA_FILE),
        (b"__LINKEDIT", TEXT_VM + 0x2000, FIXUPS_FILE),
    )
    struct.pack_into("<8I", image, 0, 0xFEEDFACF, 0x01000007, 3, 12, len(segments), 72 * len(segments), 0, 0)
    for index, (name, address, offset) in enumerate(segments):
        struct.pack_into("<II16sQQQQIIII", image, 32 + index * 72,
                         0x19, 72, name, address, 0x1000, offset, 0x1000, 7, 3, 0, 0)
    struct.pack_into("<7I", image, FIXUPS_FILE, 0, 28, FIXUPS_SIZE, FIXUPS_SIZE, 0, 1, 0)
    struct.pack_into("<4I", image, STARTS_FILE, len(segments), 0, 16, 0)
    struct.pack_into("<IHHQIHH", image, RECORD_FILE, 24, 4096, 11, 0x1000, 0, 1, 3)
    # The start and second word are unaligned. The next field counts bytes.
    struct.pack_into("<Q", image, DATA_FILE + 3, (9 << 51) | 0x123)
    struct.pack_into("<Q", image, DATA_FILE + 12, (2 << 30) | 0x456)
    return image


class OuterFixupTests(unittest.TestCase):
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
            "max_words_per_chain": 2,
            "cache_level_words": {0: 1, 2: 1},
            "authenticated_words": 0,
        })
        self.assertEqual(image, original)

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
            ("<H", RECORD_FILE + 20, 2, "page starts exceed"),
        ):
            with self.subTest(message=message):
                image = fixture()
                struct.pack_into(fmt, image, offset, value)
                with self.assertRaisesRegex(ERROR, message):
                    INSPECT(image, FIXUPS_FILE, FIXUPS_SIZE)

    def test_rejects_page_wrap_overlap_and_zero_fill(self):
        for fmt, offset, value, message in (
            ("<H", RECORD_FILE + 22, 4090, "file-backed page or segment"),
            ("<H", RECORD_FILE + 22, 0x8000, "multiple outer chains"),
            ("<Q", DATA_FILE + 3, 7 << 51, "overlapping words"),
            ("<Q", DATA_FILE + 3, 4095 << 51, "file-backed page or segment"),
            ("<Q", 32 + 72 + 48, 16, "file-backed page or segment"),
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


if __name__ == "__main__":
    unittest.main()
