# SPDX-License-Identifier: GPL-2.0-only
from pathlib import Path
import runpy
import unittest

ROOT = Path(__file__).resolve().parents[2]
PLAN = runpy.run_path(str(ROOT / "tools/dev/x86_64/plan-bootkc-stage.py"))["plan"]
ALIAS = 0xFFFFFF8000000000
SLIDE = 0x02000000
RESERVE_BYTES = 0x00800000


def segment(name, unslid_pa, vmsize, fileoff, filesize):
    return {
        "name_bytes_hex": name.encode().ljust(16, b"\0").hex(),
        "vmaddr": hex(ALIAS + unslid_pa),
        "vmsize": hex(vmsize),
        "fileoff": hex(fileoff),
        "filesize": hex(filesize),
    }


def inventory(*segments):
    return {"ota_boot_collection": {"bytes": 0x5000, "fileset": {
        "status": "accepted",
        "file_type": 12,
        "load_command_bytes": 0x100,
        "outer": {"segment_result": 0, "segments": segments},
    }}}


class BootKCStagePlanTest(unittest.TestCase):
    def setUp(self):
        self.text = segment("__TEXT", 0x200000, 0x1000, 0, 0x1000)
        self.hib = segment("__HIB", 0x100000, 0x3000, 0x1000, 0x2000)

    def test_file_order_differs_from_vm_order(self):
        placeholder = segment("__PRELINK_TEXT", 0x110000, 0, 0x3000, 0)
        plan = PLAN(inventory(self.text, self.hib, placeholder), SLIDE, SLIDE, RESERVE_BYTES)
        self.assertEqual(plan["placement_count"], 2)
        self.assertEqual(plan["boot_args_fields"], {
            "Version": 2, "Revision": 1, "KC_hdrs_vaddr": 0x2200000,
            "kaddr": 0x2100000, "ksize": 0x101000, "kslide": SLIDE,
        })
        self.assertEqual(plan["first_free_pa"], 0x2201000)
        first, second = plan["placements"]
        self.assertEqual(first["source_file_offset"], 0)
        self.assertEqual(first["destination_pa"], 0x2200000)
        self.assertEqual(second["source_file_offset"], 0x1000)
        self.assertEqual(second["destination_pa"], 0x2100000)
        self.assertEqual(second["copy_bytes"], 0x2000)
        self.assertEqual(second["zero_fill_bytes"], 0x1000)

    def test_rejects_overlap_and_invalid_ranges(self):
        for bad, expected in (
            (segment("__DATA", 0x100000, 0x1000, 0x3000, 0x1000), "overlapping slid physical"),
            (segment("__DATA", 0x300000, 0x1000, 0x2000, 0x1000), "overlapping file"),
            (segment("__DATA", 0x300000, 0x1000, 0x5000, 1), "file range"),
            (segment("__DATA", 0x300000, 0x1000, 0x3000, 0x1001), "file range"),
            (segment("__DATA", 0x800000, 0x1000, 0x3000, 0x1000), "outside the reservation"),
            (segment("__TEXT", 0x300000, 0x1000, 0x3000, 0x1000), "unique outer"),
            (segment("__DATA", 0x080000, 0x1000, 0x3000, 0x1000), "pinned x86 image base"),
        ):
            with self.subTest(bad=bad):
                with self.assertRaisesRegex(ValueError, expected):
                    PLAN(inventory(self.text, self.hib, bad), SLIDE, SLIDE, RESERVE_BYTES)

    def test_rejects_incomplete_header_or_reservation(self):
        incomplete = segment("__TEXT", 0x200000, 0x1000, 0, 0x100)
        with self.assertRaisesRegex(ValueError, "cover the header"):
            PLAN(inventory(incomplete, self.hib), SLIDE, SLIDE, RESERVE_BYTES)
        with self.assertRaisesRegex(ValueError, "2 MiB aligned"):
            PLAN(inventory(self.text, self.hib), SLIDE, SLIDE + 1, RESERVE_BYTES)


if __name__ == "__main__":
    unittest.main()
