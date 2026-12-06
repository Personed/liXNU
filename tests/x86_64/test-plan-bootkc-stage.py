# SPDX-License-Identifier: GPL-2.0-only
import hashlib
from io import BytesIO
import json
from pathlib import Path
import runpy
import struct
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
TOOL = ROOT / "tools/dev/x86_64/plan-bootkc-stage.py"
STAGING = runpy.run_path(str(TOOL))
PLAN = STAGING["plan"]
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

    def run_rehearsal(self, report, contents):
        with tempfile.TemporaryDirectory() as directory:
            inventory_path = Path(directory) / "inventory.json"
            bootkc_path = Path(directory) / "BootKernelExtensions.kc"
            staged_image = Path(directory) / "staged.img"
            inventory_path.write_text(json.dumps(report))
            bootkc_path.write_bytes(contents)
            completed = subprocess.run([
                sys.executable, str(TOOL), str(inventory_path), "--bootkc", str(bootkc_path),
                "--staged-image", str(staged_image),
                "--slide", hex(SLIDE), "--reservation-pa", hex(SLIDE),
                "--reservation-bytes", hex(RESERVE_BYTES),
            ], text=True, capture_output=True)
            self.assertEqual(staged_image.exists(), completed.returncode == 0, completed.stderr)
            return completed

    def rehearsal_fixture(self):
        linkedit = segment("__LINKEDIT", 0x300000, 0x1000, 0x3000, 0x1000)
        segments = (self.text.copy(), self.hib.copy(), linkedit)
        # Distinct fill bytes identify the original block on copy readback.
        contents = bytearray(b"".join(bytes([i]) * 0x1000 for i in range(1, 6)))
        command_bytes = 72 * len(segments)
        struct.pack_into("<8I", contents, 0, 0xFEEDFACF, 0x01000007, 3, 12,
                         len(segments), command_bytes, 0, 0)
        for index, entry in enumerate(segments):
            geometry = (int(entry[field], 16) for field in ("vmaddr", "vmsize", "fileoff", "filesize"))
            struct.pack_into("<II16sQQQQIIII", contents, 32 + index * 72, 0x19, 72,
                             bytes.fromhex(entry["name_bytes_hex"]), *geometry, 7, 3, 0, 0)
        report = inventory(*segments)
        collection = report["ota_boot_collection"]
        collection["sha256"] = hashlib.sha256(contents).hexdigest()
        collection["fileset"].update(
            load_command_bytes=command_bytes,
            kernel={"fileoff": "0x1800", "vmaddr": hex(ALIAS + 0x100800),
                    "load_command_bytes": 0x80},
            chained_fixups={"dataoff": "0x3200", "datasize": "0x80", "linkedit": linkedit},
        )
        return report, bytes(contents)

    def test_rehearsal_reads_back_placed_bytes_and_zero_fill(self):
        report, contents = self.rehearsal_fixture()
        completed = self.run_rehearsal(report, contents)
        self.assertEqual(completed.returncode, 0, completed.stderr)
        result = json.loads(completed.stdout)["copy_rehearsal"]
        self.assertEqual(result["source_sha256"], hashlib.sha256(contents).hexdigest())
        self.assertEqual(result["copied_bytes"], 0x4000)
        self.assertEqual(result["zero_filled_bytes"], 0x1000)
        self.assertEqual(result["verified_positions"], {
            "outer_header": 0x2200000, "kernel_header": 0x2100800, "outer_fixups": 0x2300200,
        })

        planned = PLAN(report, SLIDE, SLIDE, RESERVE_BYTES)
        image = bytearray(b"\xa5" * planned["boot_args_fields"]["ksize"])
        STAGING["apply_placements"](BytesIO(contents), image, planned)
        self.assertEqual(image[:0x2000], contents[0x1000:0x3000])
        self.assertEqual(image[0x2000:0x3000], bytes(0x1000))
        self.assertEqual(image[0x3000:0x100000], b"\xa5" * (0x100000 - 0x3000))
        self.assertEqual(image[0x100000:0x101000], contents[:0x1000])
        self.assertEqual(image[0x200000:0x201000], contents[0x3000:0x4000])

    def test_rehearsal_rejects_source_or_inconsistent_metadata(self):
        report, contents = self.rehearsal_fixture()
        for changed, error in ((contents[:-1], "size"), (b"X" + contents[1:], "SHA-256")):
            with self.subTest(error=error):
                completed = self.run_rehearsal(report, changed)
                self.assertEqual(completed.returncode, 1, completed.stderr)
                self.assertIn(error, completed.stderr)
                self.assertEqual(completed.stdout, "")
        report["ota_boot_collection"]["fileset"]["kernel"]["vmaddr"] = hex(ALIAS + 0x100808)
        completed = self.run_rehearsal(report, contents)
        self.assertEqual(completed.returncode, 1, completed.stderr)
        self.assertIn("kernel_header", completed.stderr)
        self.assertEqual(completed.stdout, "")

    def test_rehearsal_rejects_segment_inventory_that_disagrees_with_source(self):
        for field, value in (("filesize", "0x1000"), ("vmsize", "0x2000")):
            with self.subTest(field=field):
                report, contents = self.rehearsal_fixture()
                report["ota_boot_collection"]["fileset"]["outer"]["segments"][1][field] = value
                completed = self.run_rehearsal(report, contents)
                self.assertEqual(completed.returncode, 1, completed.stderr)
                self.assertIn("outer segment inventory does not match", completed.stderr)
                self.assertEqual(completed.stdout, "")

        report, contents = self.rehearsal_fixture()
        report["ota_boot_collection"]["fileset"]["load_command_bytes"] += 8
        completed = self.run_rehearsal(report, contents)
        self.assertEqual(completed.returncode, 1, completed.stderr)
        self.assertIn("outer load command size does not match", completed.stderr)
        self.assertEqual(completed.stdout, "")

    def test_staged_image_is_written_only_after_verified_copy(self):
        report, contents = self.rehearsal_fixture()
        plan = PLAN(report, SLIDE, SLIDE, RESERVE_BYTES)
        with tempfile.TemporaryDirectory() as directory:
            source = Path(directory) / "source.kc"
            target = Path(directory) / "staged.img"
            source.write_bytes(contents)
            result = STAGING["rehearse_copy"](source, report["ota_boot_collection"], plan, target)
            data = target.read_bytes()
            self.assertEqual(len(data), plan["boot_args_fields"]["ksize"])
            self.assertEqual(data[:0x2000], contents[0x1000:0x3000])
            self.assertEqual(data[0x2000:0x3000], bytes(0x1000))
            self.assertEqual(data[0x100000:0x101000], contents[:0x1000])
            self.assertEqual(data[0x200000:0x201000], contents[0x3000:0x4000])
            self.assertEqual(result["staged_sha256"], hashlib.sha256(data).hexdigest())
            self.assertEqual(target.stat().st_mode & 0o777, 0o600)

            with self.assertRaises(FileExistsError):
                STAGING["rehearse_copy"](source, report["ota_boot_collection"], plan, target)
            self.assertEqual(target.read_bytes(), data)
            target.unlink()
            source.write_bytes(b"X" + contents[1:])
            with self.assertRaisesRegex(ValueError, "SHA-256"):
                STAGING["rehearse_copy"](source, report["ota_boot_collection"], plan, target)
            self.assertFalse(target.exists())


if __name__ == "__main__":
    unittest.main()
