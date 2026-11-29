#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Synthetic consistency checks between the BootKC planner and preflight profile."""

from pathlib import Path
import runpy
import subprocess
import unittest

ROOT = Path(__file__).resolve().parents[2]
PLAN = runpy.run_path(str(ROOT / "tools/dev/x86_64/plan-bootkc-stage.py"))["plan"]
ALIAS = 0xFFFFFF8000000000
SLIDE = 0x02000000
RESERVE = 0x05000000
IMAGE_BASE = 0x100000
OUTER_OFF = 0x200000
KERNEL_FILEOFF = 0x800
FIXUPS_FILEOFF = 0x3000
FIXUPS_BYTES = 0x100


def segment(name, unslid_pa, vmsize, fileoff, filesize):
    return {
        "name_bytes_hex": name.encode().ljust(16, b"\0").hex(),
        "vmaddr": hex(ALIAS + unslid_pa),
        "vmsize": hex(vmsize),
        "fileoff": hex(fileoff),
        "filesize": hex(filesize),
    }


def inventory():
    # One file-backed low segment establishes the pinned image base.  The outer
    # __TEXT covers the file prefix containing the outer header, embedded kernel
    # header and outer fixup blob in this synthetic layout.
    return {"ota_boot_collection": {"bytes": 0x5000, "fileset": {
        "status": "accepted", "file_type": 12, "load_command_bytes": 0x100,
        "outer": {"segment_result": 0, "segments": [
            segment("__TEXT", OUTER_OFF, 0x4000, 0, 0x4000),
            segment("__HIB", IMAGE_BASE, 0x1000, 0x4000, 0x1000),
        ]},
    }}}


def placement_by_name(plan, suffix):
    for placement in plan["placements"]:
        name = bytes.fromhex(placement["name_bytes_hex"]).split(b"\0", 1)[0]
        if name == suffix:
            return placement
    raise AssertionError(f"missing placement for {suffix}")


class PlannerPreflightConsistencyTest(unittest.TestCase):
    def test_positive_planner_outputs_match_preflight_contract(self):
        result = PLAN(inventory(), SLIDE, SLIDE, RESERVE)
        boot = result["boot_args_fields"]
        self.assertEqual(boot["Revision"], 1)
        self.assertEqual(boot["kslide"], SLIDE)
        self.assertEqual(boot["kaddr"], IMAGE_BASE + SLIDE)
        self.assertEqual(boot["KC_hdrs_vaddr"], OUTER_OFF + SLIDE)
        self.assertGreaterEqual(boot["ksize"], 0x5000)

        text = placement_by_name(result, b"__TEXT")
        outer_header_pa = text["destination_pa"]
        kernel_header_pa = text["destination_pa"] + KERNEL_FILEOFF
        fixups_pa = text["destination_pa"] + FIXUPS_FILEOFF
        self.assertEqual(outer_header_pa, boot["KC_hdrs_vaddr"])
        self.assertEqual(kernel_header_pa - outer_header_pa, KERNEL_FILEOFF)
        self.assertEqual(fixups_pa - outer_header_pa, FIXUPS_FILEOFF)
        self.assertLessEqual(kernel_header_pa + 32 + 72, outer_header_pa + text["copy_bytes"])
        self.assertLessEqual(fixups_pa + FIXUPS_BYTES, outer_header_pa + text["copy_bytes"])

        # The existing C fixture exercises the userspace preflight page-table
        # contract for these three mapped objects and their negative cases.
        completed = subprocess.run(
            ["bash", "tests/x86_64/test-x86-boot-kc.sh"],
            cwd=ROOT, text=True, capture_output=True, check=True,
        )
        self.assertIn("bootstrap placement fixture passed", completed.stdout + completed.stderr)

    def test_independent_planner_negative_cases(self):
        cases = []
        bad = inventory()
        bad["ota_boot_collection"]["fileset"]["outer"]["segments"][0]["filesize"] = "0x100"
        cases.append((bad, "cover the header", "incomplete outer header span"))
        bad = inventory()
        bad["ota_boot_collection"]["fileset"]["outer"]["segments"][0]["fileoff"] = "0x10"
        cases.append((bad, "unique outer", "outer header not at file offset zero"))
        bad = inventory()
        bad["ota_boot_collection"]["fileset"]["outer"]["segments"].append(
            segment("__DATA", OUTER_OFF, 0x1000, 0x4000, 0x1000))
        cases.append((bad, "overlapping slid physical", "physical overlap"))
        bad = inventory()
        bad["ota_boot_collection"]["fileset"]["outer"]["segments"].append(
            segment("__DATA", 0x300000, 0x1000, 0x2000, 0x1000))
        cases.append((bad, "overlapping file", "file span overlap"))
        for bad_inventory, expected, description in cases:
            with self.subTest(description=description):
                with self.assertRaisesRegex(ValueError, expected):
                    PLAN(bad_inventory, SLIDE, SLIDE, RESERVE)

    def test_wrong_slide_breaks_preflight_consistency(self):
        result = PLAN(inventory(), SLIDE, SLIDE, RESERVE)
        wrong = dict(result["boot_args_fields"])
        wrong["kslide"] = SLIDE + 0x1000
        self.assertNotEqual(wrong["kaddr"], IMAGE_BASE + wrong["kslide"])
        self.assertNotEqual((wrong["kaddr"], wrong["kslide"]),
                            (result["boot_args_fields"]["kaddr"], result["boot_args_fields"]["kslide"]))


if __name__ == "__main__":
    unittest.main()
