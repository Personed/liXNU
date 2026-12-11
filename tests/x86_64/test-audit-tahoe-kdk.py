#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
import hashlib
import json
import os
import pathlib
import plistlib
import runpy
import shlex
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = pathlib.Path(__file__).resolve().parents[2]
SCRIPT = ROOT / "scripts/x86_64/audit-tahoe-kdk.py"
AUDIT = runpy.run_path(str(SCRIPT))
FIXTURES = runpy.run_path(str(ROOT / "tests/x86_64/test-macho-inspect.py"))
make_hib_image = FIXTURES["make_hib_image"]
HIB_WINDOW_OFFSET = 0x310
HIB_WINDOW = bytes(range(32))
HIB_SECTION_SIZE = 0x40
HIB_SECTION_OFFSET = FIXTURES["SECTION_OFF"]
IDENTITY = (
    b"Darwin Kernel Version 25.6.0: build time; "
    b"root:xnu_development-12377.161.15.701.48~2/DEVELOPMENT_X86_64\x00"
)

BOOT_ARGS_DWARF = """
0x00000010: DW_TAG_structure_type
              DW_AT_name ("boot_args")
              DW_AT_byte_size (0x1000)
0x00000020:   DW_TAG_member
                DW_AT_name ("Revision")
                DW_AT_data_member_location (0x00)
0x00000030:   DW_TAG_member
                DW_AT_name ("Version")
                DW_AT_data_member_location (0x02)
0x00000040:   DW_TAG_member
                DW_AT_name ("CommandLine")
                DW_AT_data_member_location (0x08)
0x00000050:   NULL
0x00000060: DW_TAG_typedef
              DW_AT_name ("boot_args")
"""


class BootArgsDebugTest(unittest.TestCase):
    def test_duplicate_layouts_are_deduplicated(self):
        self.assertEqual(AUDIT["boot_args_layout"](BOOT_ARGS_DWARF * 2), {
            "status": "observed",
            "byte_size": 4096,
            "member_offsets": {"Revision": 0, "Version": 2, "CommandLine": 8},
        })

    def test_conflicting_definitions_remain_unresolved(self):
        conflict = BOOT_ARGS_DWARF.replace("(0x02)", "(0x04)")
        self.assertEqual(AUDIT["boot_args_layout"](BOOT_ARGS_DWARF + conflict),
                         {"status": "ambiguous"})

    def test_missing_member_location_is_not_partial_success(self):
        incomplete = BOOT_ARGS_DWARF.replace("DW_AT_data_member_location (0x02)", "")
        self.assertEqual(AUDIT["boot_args_layout"](incomplete), {"status": "incomplete"})

    def test_uuid_mismatch_prevents_type_lookup(self):
        with tempfile.TemporaryDirectory() as temporary:
            kernel = pathlib.Path(temporary) / "kernel.development"
            debug = kernel.with_name(kernel.name + ".dSYM") / "Contents/Resources/DWARF" / kernel.name
            debug.parent.mkdir(parents=True)
            debug.touch()
            outputs = [
                "UUID: 00112233-4455-6677-8899-AABBCCDDEEFF (x86_64) kernel",
                "UUID: 10112233-4455-6677-8899-AABBCCDDEEFF (x86_64) symbols",
                "",
            ]
            with patch("subprocess.check_output", side_effect=outputs) as dump:
                report = AUDIT["inspect_boot_args_debug"]("dwarfdump", kernel, kernel.parent)
            self.assertEqual(report["status"], "not_found")
            self.assertEqual(report["debug_candidates"], 1)
            self.assertEqual(report["matching_debug_candidates"], 0)
            self.assertEqual(dump.call_args.args[0][-1], str(kernel))

    def test_matches_nonadjacent_symbols_without_following_symlinks(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = pathlib.Path(temporary)
            kernel = root / "Payload/System/Library/Kernels/kernel.development"
            debug = root / "Symbols/kernel.dSYM/Contents/Resources/DWARF/kernel"
            debug.parent.mkdir(parents=True)
            debug.touch()
            debug.with_name("kernel.alias").symlink_to(debug)
            (root / "alias").symlink_to(root / "Symbols", target_is_directory=True)
            uuid = "UUID: 00112233-4455-6677-8899-AABBCCDDEEFF (x86_64) input"
            with patch("subprocess.check_output", side_effect=[
                uuid, uuid, "", BOOT_ARGS_DWARF,
            ]) as dump:
                report = AUDIT["inspect_boot_args_debug"]("dwarfdump", kernel, root)
            self.assertEqual(report["status"], "observed")
            self.assertEqual(report["byte_size"], 4096)
            self.assertEqual(report["debug_candidates"], 1)
            self.assertEqual(report["matching_debug_candidates"], 1)
            self.assertEqual(dump.call_args.args[0][-1], str(debug))

    def test_uuid_inventory_can_exceed_the_dwarf_read_limit(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = pathlib.Path(temporary)
            kernel = root / "kernel.development"
            for index in range(17):
                (root / f"kernel-{index:02}.dwarf").touch()
            matching = "UUID: 00112233-4455-6677-8899-AABBCCDDEEFF (x86_64) input"
            other = "UUID: 10112233-4455-6677-8899-AABBCCDDEEFF (x86_64) input"
            with patch("subprocess.check_output", side_effect=[
                matching, *([other] * 16), matching, "", BOOT_ARGS_DWARF,
            ]) as dump:
                report = AUDIT["inspect_boot_args_debug"]("dwarfdump", kernel, root)
            self.assertEqual(report["status"], "observed")
            self.assertEqual(report["debug_candidates"], 17)
            self.assertEqual(report["matching_debug_candidates"], 1)
            self.assertEqual(dump.call_args.args[0][-1], str(root / "kernel-16.dwarf"))


class AuditTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.build_dir = tempfile.TemporaryDirectory(prefix="tahoe-kdk-audit-")
        cls.inspector = pathlib.Path(cls.build_dir.name) / "xnu-macho-inspect"
        compiler = shlex.split(os.environ.get("CC", "cc"))
        subprocess.run(
            compiler + [
                "-std=c11", "-Wall", "-Wextra", "-Werror",
                str(ROOT / "tools/dev/x86_64/xnu-macho-inspect.c"),
                str(ROOT / "xnu-ko/macho_parse_x86_64.c"),
                "-o", str(cls.inspector),
            ],
            check=True,
        )

    @classmethod
    def tearDownClass(cls):
        cls.build_dir.cleanup()

    def run_audit(self, cpu=0x01000007, file_type=2, build="25G342",
                  identity=IDENTITY, package_build="25G342",
                  hib_section_size=HIB_SECTION_SIZE):
        with tempfile.TemporaryDirectory() as temporary:
            root = pathlib.Path(temporary)
            package = root / "KDK.pkg"
            package.mkdir()
            (package / "PackageInfo").write_text(
                f'<pkg-info identifier="com.apple.pkg.KDK.{package_build}" '
                'install-location="/Library/Developer/KDKs/KDK_26.7.3_25G342.kdk"/>',
                encoding="utf-8",
            )
            library = package / "Payload/System/Library"
            plist = library / "CoreServices/SystemVersion.plist"
            plist.parent.mkdir(parents=True)
            plist.write_bytes(plistlib.dumps({
                "ProductVersion": "26.7.3",
                "ProductBuildVersion": build,
            }))
            kernel = library / "Kernels/kernel.development"
            kernel.parent.mkdir()
            data = make_hib_image()
            struct.pack_into("<I", data, 4, cpu)
            struct.pack_into("<I", data, 12, file_type)
            struct.pack_into("<Q", data, HIB_SECTION_OFFSET + 40, hib_section_size)
            data[HIB_WINDOW_OFFSET:HIB_WINDOW_OFFSET + len(HIB_WINDOW)] = HIB_WINDOW
            data.extend(identity)
            kernel.write_bytes(data)
            report = root / "report.json"
            result = subprocess.run(
                [sys.executable, SCRIPT, package, report,
                 "--hib-inspector", self.inspector],
                capture_output=True, text=True,
            )
            if result.returncode:
                self.assertFalse(report.exists())
                return result.stderr
            metadata = json.loads(report.read_text())
            self.assertEqual(metadata["kernel_sha256"], hashlib.sha256(data).hexdigest())
            return metadata

    def test_target_identity(self):
        self.assertEqual(self.run_audit()["xnu_version"], "12377.161.15.701.48~2")

    def test_hib_entry_window_fingerprint(self):
        report = self.run_audit()
        self.assertEqual(report["load_status"], "not_loaded")
        self.assertFalse(report["execution_attempted"])
        self.assertFalse(report["boot_verified"])
        self.assertFalse(report["handoff_verified"])
        self.assertEqual(report["evidence_scope"], "artifact_metadata_only")
        self.assertEqual(report["hib_entry"], {
            "declared_entry_unslid": "0x0000000000001110",
            "section": "__HIB,__text",
            "file_offset": "0x0000000000000310",
            "section_bytes_remaining": "0x0000000000000030",
            "window_bytes": len(HIB_WINDOW),
            "window_sha256": hashlib.sha256(HIB_WINDOW).hexdigest(),
        })
        self.assertNotIn(HIB_WINDOW.hex(), json.dumps(report))

    def test_short_hib_section_window_is_rejected(self):
        self.assertIn("extends beyond __HIB,__text", self.run_audit(hib_section_size=0x20))

    def test_wrong_target(self):
        self.assertIn("KDK PackageInfo", self.run_audit(package_build="25G83"))
        self.assertIn("SystemVersion.plist", self.run_audit(build="25G83"))
        self.assertIn("thin x86_64 Mach-O", self.run_audit(cpu=0x0100000C))
        self.assertIn("not MH_EXECUTE", self.run_audit(file_type=12))
        self.assertIn("expected Intel XNU identity", self.run_audit(
            identity=IDENTITY + IDENTITY.replace(b"~2", b"~3")
        ))


if __name__ == "__main__":
    unittest.main()
