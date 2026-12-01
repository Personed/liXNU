#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Synthetic consistency checks between the BootKC planner and preflight profile."""

from pathlib import Path
import runpy
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
PLAN = runpy.run_path(str(ROOT / "tools/dev/x86_64/plan-bootkc-stage.py"))["plan"]
ALIAS = 0xFFFFFF8000000000
SLIDE = 0x02000000
RESERVE = 0x05000000
IMAGE_BASE = 0x100000


def segment(name, unslid_pa, vmsize, fileoff, filesize):
    return {
        "name_bytes_hex": name.encode().ljust(16, b"\0").hex(),
        "vmaddr": hex(ALIAS + unslid_pa),
        "vmsize": hex(vmsize),
        "fileoff": hex(fileoff),
        "filesize": hex(filesize),
    }


def inventory(metadata):
    return {"ota_boot_collection": {"bytes": metadata["fileset_bytes"], "fileset": {
        "status": "accepted", "file_type": 12,
        "load_command_bytes": metadata["load_command_bytes"],
        "outer": {"segment_result": 0, "segments": [
            segment("__TEXT", metadata["text_unslid"], metadata["text_vmsize"],
                    metadata["text_fileoff"], metadata["text_bytes"]),
            segment("__PRELINK_INFO", metadata["prelink_info_unslid"],
                    metadata["prelink_info_vmsize"], metadata["prelink_info_fileoff"],
                    metadata["prelink_info_bytes"]),
            segment("__DATA", metadata["data_unslid"], metadata["data_vmsize"],
                    metadata["data_fileoff"], metadata["data_filesize"]),
            segment("__HIB", metadata["hib_unslid"], metadata["hib_vmsize"],
                    metadata["hib_fileoff"], metadata["hib_bytes"]),
            segment("__LINKEDIT", metadata["linkedit_unslid"], metadata["linkedit_vmsize"],
                    metadata["linkedit_fileoff"], metadata["linkedit_bytes"]),
        ]},
    }}}


def placement_by_name(plan, wanted):
    for placement in plan["placements"]:
        name = bytes.fromhex(placement["name_bytes_hex"]).split(b"\0", 1)[0]
        if name == wanted:
            return placement
    raise AssertionError(f"missing placement for {wanted}")


def actual_positions(plan, metadata):
    data = placement_by_name(plan, b"__DATA")
    linkedit = placement_by_name(plan, b"__LINKEDIT")
    return {
        "kernel": data["destination_pa"],
        "fixups": linkedit["destination_pa"] +
                  metadata["fixups_fileoff"] - metadata["linkedit_fileoff"],
    }


def expected_positions(metadata, slide):
    return {
        "kernel": metadata["data_unslid"] + slide,
        "fixups": metadata["linkedit_unslid"] +
                  metadata["fixups_fileoff"] - metadata["linkedit_fileoff"] + slide,
    }


def preflight_values(boot, plan, metadata):
    positions = actual_positions(plan, metadata)
    text = placement_by_name(plan, b"__TEXT")
    return [hex(boot["kslide"]), hex(boot["KC_hdrs_vaddr"]),
            hex(boot["kaddr"]), hex(boot["ksize"]),
            hex(text["destination_pa"]), hex(positions["kernel"]),
            hex(positions["fixups"])]


def segment_expectations(metadata):
    return {
        b"__TEXT": (metadata["text_fileoff"], metadata["text_bytes"], metadata["text_vmsize"]),
        b"__PRELINK_INFO": (metadata["prelink_info_fileoff"], metadata["prelink_info_bytes"],
                            metadata["prelink_info_vmsize"]),
        b"__DATA": (metadata["data_fileoff"], metadata["data_filesize"],
                    metadata["data_vmsize"]),
        b"__HIB": (metadata["hib_fileoff"], metadata["hib_bytes"], metadata["hib_vmsize"]),
        b"__LINKEDIT": (metadata["linkedit_fileoff"], metadata["linkedit_bytes"],
                        metadata["linkedit_vmsize"]),
    }


def compile_preflight(binary):
    subprocess.run([
        "cc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", "-Wstrict-prototypes",
        "-I", str(ROOT / "xnu-ko"), str(ROOT / "tests/x86_64/test-x86-boot-kc.c"),
        str(ROOT / "xnu-ko/macho_parse_x86_64.c"), str(ROOT / "xnu-ko/x86_64_boot_args.c"),
        str(ROOT / "xnu-ko/x86_64_boot_layout.c"), str(ROOT / "xnu-ko/x86_64_boot_kc.c"),
        str(ROOT / "xnu-ko/x86_64_boot_ptd.c"), str(ROOT / "xnu-ko/x86_64_page_table_audit.c"),
        str(ROOT / "xnu-ko/x86_64_pte_placement.c"),
        "-o", str(binary),
    ], cwd=ROOT, check=True)


class PlannerPreflightConsistencyTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temporary = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.temporary.cleanup)
        cls.binary = Path(cls.temporary.name) / "test-x86-boot-kc"
        compile_preflight(cls.binary)
        result = subprocess.run([str(cls.binary), "--metadata"], text=True,
                                capture_output=True, check=True)
        cls.metadata = {}
        for line in result.stdout.splitlines():
            key, value = line.split("=", 1)
            cls.metadata[key] = int(value, 16)

    def test_positive_planner_outputs_match_preflight_contract(self):
        metadata = self.metadata
        result = PLAN(inventory(metadata), SLIDE, SLIDE, RESERVE)
        boot = result["boot_args_fields"]
        self.assertEqual(boot["Revision"], 1)
        self.assertEqual(boot["kslide"], SLIDE)
        self.assertEqual(boot["kaddr"], IMAGE_BASE + SLIDE)
        self.assertEqual(boot["KC_hdrs_vaddr"], metadata["text_unslid"] + SLIDE)

        text = placement_by_name(result, b"__TEXT")
        self.assertEqual(text["destination_pa"], boot["KC_hdrs_vaddr"])
        self.assertEqual(result["placement_count"], 5)
        self.assertEqual(actual_positions(result, metadata), expected_positions(metadata, SLIDE))
        image_end = boot["kaddr"] + boot["ksize"]
        physical_ends = []
        for name, (fileoff, filesize, vmsize) in segment_expectations(metadata).items():
            placement = placement_by_name(result, name)
            self.assertEqual(placement["source_file_offset"], fileoff)
            self.assertEqual(placement["copy_bytes"], filesize)
            self.assertEqual(placement["zero_fill_bytes"], vmsize - filesize)
            self.assertGreaterEqual(placement["destination_pa"], boot["kaddr"])
            self.assertLessEqual(placement["destination_pa"] + vmsize, image_end)
            physical_ends.append(placement["destination_pa"] + vmsize)
        self.assertEqual(image_end, max(physical_ends))
        linkedit = placement_by_name(result, b"__LINKEDIT")
        fixups_pa = actual_positions(result, metadata)["fixups"]
        self.assertLessEqual(fixups_pa + metadata["fixups_bytes"],
                             linkedit["destination_pa"] + linkedit["copy_bytes"])

        completed = subprocess.run([str(self.binary), *preflight_values(boot, result, metadata)],
                                   text=True, capture_output=True)
        self.assertEqual(completed.returncode, 0, completed.stderr + completed.stdout)
        self.assertIn("revision1_prepare_result=0", completed.stdout)
        self.assertIn("entry_preflight_result=0", completed.stdout)

    def test_independent_planner_negative_cases(self):
        cases = []
        bad = inventory(self.metadata)
        bad["ota_boot_collection"]["fileset"]["outer"]["segments"][0]["filesize"] = "0x100"
        cases.append((bad, "cover the header", "incomplete outer header span"))
        bad = inventory(self.metadata)
        bad["ota_boot_collection"]["fileset"]["outer"]["segments"][0]["fileoff"] = "0x10"
        cases.append((bad, "unique outer", "outer header not at file offset zero"))
        bad = inventory(self.metadata)
        bad["ota_boot_collection"]["fileset"]["outer"]["segments"].append(
            segment("__DATA", self.metadata["text_unslid"], 0x1000, 0x4000, 0x1000))
        cases.append((bad, "overlapping slid physical", "physical overlap"))
        bad = inventory(self.metadata)
        bad["ota_boot_collection"]["fileset"]["outer"]["segments"].append(
            segment("__DATA", 0xd00000, 0x1000, 0x800, 0x1000))
        cases.append((bad, "overlapping file", "file span overlap"))
        for bad_inventory, expected, description in cases:
            with self.subTest(description=description):
                with self.assertRaisesRegex(ValueError, expected):
                    PLAN(bad_inventory, SLIDE, SLIDE, RESERVE)

    def test_moved_kernel_or_linkedit_breaks_preflight_positions(self):
        for name, unslid_key in ((b"__DATA", "data_unslid"), (b"__LINKEDIT", "linkedit_unslid")):
            with self.subTest(name=name):
                moved = inventory(self.metadata)
                segments = moved["ota_boot_collection"]["fileset"]["outer"]["segments"]
                target = next(item for item in segments
                              if bytes.fromhex(item["name_bytes_hex"]).split(b"\0", 1)[0] == name)
                target["vmaddr"] = hex(int(target["vmaddr"], 16) + 0x1000)
                result = PLAN(moved, SLIDE, SLIDE, RESERVE)
                key = "kernel" if name == b"__DATA" else "fixups"
                self.assertNotEqual(actual_positions(result, self.metadata)[key],
                                    expected_positions(self.metadata, SLIDE)[key])
                failed = subprocess.run(
                    [str(self.binary), *preflight_values(result["boot_args_fields"], result,
                                                         self.metadata)],
                    text=True, capture_output=True)
                self.assertEqual(failed.returncode, 34, failed.stderr + failed.stdout)
                self.assertIn("preflight_result=-34", failed.stdout)

    def test_planner_fixup_position_divergence_returns_erange(self):
        metadata = self.metadata
        result = PLAN(inventory(metadata), SLIDE, SLIDE, RESERVE)
        values = preflight_values(result["boot_args_fields"], result, metadata)
        diverged = values.copy()
        diverged[6] = hex(int(values[6], 16) + 8)
        failed = subprocess.run([str(self.binary), *diverged], text=True, capture_output=True)
        self.assertEqual(failed.returncode, 34, failed.stderr + failed.stdout)
        self.assertIn("preflight_result=-34", failed.stdout)

    def test_wrong_slide_breaks_preflight_consistency(self):
        result = PLAN(inventory(self.metadata), SLIDE, SLIDE, RESERVE)
        boot = result["boot_args_fields"]
        values = preflight_values(boot, result, self.metadata)
        wrong = values.copy()
        wrong[0] = hex(boot["kslide"] + 0x1000)
        self.assertNotEqual(wrong, values)
        failed = subprocess.run([str(self.binary), *wrong], text=True, capture_output=True)
        self.assertEqual(failed.returncode, 34, failed.stderr + failed.stdout)
        self.assertIn("revision1_prepare_result=-34", failed.stdout)
        self.assertIn("preflight_result=-34", failed.stdout)


if __name__ == "__main__":
    unittest.main()
