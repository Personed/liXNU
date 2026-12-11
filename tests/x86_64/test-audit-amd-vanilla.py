#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only

import hashlib
import json
from pathlib import Path
import plistlib
import runpy
import struct
import tempfile
import unittest
import zipfile
from unittest import mock


ROOT = Path(__file__).resolve().parents[2]
AUDIT = runpy.run_path(str(ROOT / "scripts/x86_64/audit-tahoe-ota.py"))
AUDIT_GLOBALS = AUDIT["audit_amd_vanilla_patch_signatures"].__globals__


def patch_entry(find, *, minimum="25.0.0", maximum="25.99.99", enabled=True,
                architecture="x86_64", mask=b"", replace_mask=b"", base_symbol="",
                skip=0, count=0, replace=None):
    return {
        "Arch": architecture,
        "Base": base_symbol,
        "Comment": "synthetic test signature",
        "Count": count,
        "Enabled": enabled,
        "Find": find,
        "Identifier": "kernel",
        "Mask": mask,
        "MaxKernel": maximum,
        "MinKernel": minimum,
        "Replace": b"\x90" * len(find) if replace is None else replace,
        "ReplaceMask": replace_mask,
        "Skip": skip,
    }


class AmdVanillaSignatureAuditTests(unittest.TestCase):
    def test_masked_pattern_counter_matches_opencore_masks_and_overlaps(self):
        count = AUDIT["masked_pattern_count"]
        self.assertEqual(count(b"ababa", b"aba", b""), 2)
        self.assertEqual(count(b"\xaf\xbc\x9f\xbc", b"\xa0\xbc", b"\xf0\xff"), 1)
        self.assertEqual(count(b"\xaf\xbc\x9f\xbc", b"\xaa\xbc", b"\xf0\xff"), 0)
        self.assertEqual(count(b"\xaf\xbb\xa1\xbb", b"\x0f\x00", b"\x0f\x00"), 1)
        offsets = AUDIT["masked_pattern_offsets"](
            b"ababa", b"aba", b"", non_overlapping=True,
        )
        self.assertEqual(list(offsets), [0])

    def test_generic_patch_honors_skip_count_and_replace_mask(self):
        image = bytearray(b"\xaf\xbb|\xa1\xbb|\xa2\xbb")
        reference = image[:]
        result = AUDIT["apply_opencore_generic_patch"](image, {
            "index": 23,
            "find": b"\xa0\xbb",
            "mask": b"\xf0\xff",
            "replace": b"\x05\xcc",
            "replace_mask": b"\x0f\x0f",
            "skip": 1,
            "configured_count": 1,
        }, 0, len(image))
        reference_offsets = AUDIT["apply_opencore_reference_patch"](reference, {
            "index": 23,
            "find": b"\xa0\xbb",
            "mask": b"\xf0\xff",
            "replace": b"\x05\xcc",
            "replace_mask": b"\x0f\x0f",
            "skip": 1,
            "configured_count": 1,
        }, 0, len(reference))
        self.assertEqual(result["matched_non_overlapping_count"], 3)
        self.assertEqual(result["skipped_count"], 1)
        self.assertEqual(result["applied_offsets"], [3])
        self.assertEqual(reference_offsets, result["applied_offsets"])
        self.assertEqual(reference, image)
        self.assertEqual(image, bytearray(b"\xaf\xbb|\xa5\xbc|\xa2\xbb"))

    def test_opencore_reference_handles_masks_without_fully_specified_bytes(self):
        image = bytearray(b"\xaf\xbb\xa1\xbb")
        reference = image[:]
        patch = {
            "index": 24,
            "find": b"\x0f\x00",
            "mask": b"\x0f\x00",
            "replace": b"\x90\x90",
            "replace_mask": b"",
            "skip": 0,
            "configured_count": 1,
        }
        result = AUDIT["apply_opencore_generic_patch"](image, patch, 0, len(image))
        offsets = AUDIT["apply_opencore_reference_patch"](reference, patch, 0, len(reference))
        self.assertEqual(offsets, result["applied_offsets"])
        self.assertEqual(reference, image)

    def test_generic_patch_rejects_short_configured_count_before_mutating(self):
        image = bytearray(b"\xaf\xbb|\xa2\xbb")
        original = image[:]
        with self.assertRaisesRegex(AUDIT["AuditError"], "fewer matches"):
            AUDIT["apply_opencore_generic_patch"](image, {
                "index": 15,
                "find": b"\xa0\xbb",
                "mask": b"\xf0\xff",
                "replace": b"\x90\x90",
                "skip": 0,
                "configured_count": 3,
            }, 0, len(image))
        self.assertEqual(image, original)

    def census(self, patches, kernel_text=b"prefix target-signature suffix",
               apply_private_copy=False):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        root = Path(temporary.name)
        collection_path = root / "BootKernelExtensions.kc"
        collection = b"KC!" + kernel_text
        collection_path.write_bytes(collection)
        plist_path = root / "patches.plist"
        plist_path.write_bytes(plistlib.dumps({"Kernel": {"Patch": patches}}))
        segment_name = b"__TEXT".ljust(16, b"\0").hex()
        fileset = {"kernel": {"segments": [{
            "name_bytes_hex": segment_name,
            "fileoff": f"0x{3:016x}",
            "filesize": f"0x{len(kernel_text):016x}",
        }]}}
        identity = {"darwin_release": "25.6.0", "xnu_release": AUDIT["TARGET_XNU_RELEASE"]}
        digest = hashlib.sha256(collection).hexdigest()
        with mock.patch.dict(AUDIT_GLOBALS, {
            "AMD_VANILLA_PATCHES_SHA256": hashlib.sha256(plist_path.read_bytes()).hexdigest(),
        }):
            return AUDIT["audit_amd_vanilla_patch_signatures"](
                collection_path, fileset, identity, plist_path, digest,
                apply_private_copy=apply_private_copy,
            )

    def test_census_uses_darwin_range_and_reports_scope(self):
        patches = [
            patch_entry(b"target-signature"),
            patch_entry(b"not-present", minimum="24.0.0", maximum="24.99.99"),
            patch_entry(b"not-present", architecture="ARM64"),
            patch_entry(b"not-present", enabled=False),
        ]
        report = self.census(patches)
        self.assertEqual(report["status"], "all_signatures_present")
        self.assertEqual([entry["index"] for entry in report["patches"]], [0])
        self.assertEqual(report["patches"][0]["matched_in_kernel_text"], 1)
        self.assertEqual(report["patches"][0]["opencore_scan_window"], 1)
        self.assertEqual(report["opencore_generic_patch_audit"]["patches"][0]["matched_in_opencore_scan_window"], 1)
        self.assertFalse(report["patch_application_verified"])
        self.assertFalse(report["opencore_base_symbols_resolved"])
        self.assertFalse(report["provide_current_cpu_info_implemented"])
        self.assertFalse(report["execution_attempted"])
        self.assertFalse(report["boot_verified"])

    def test_private_copy_application_reports_hashes_and_preserves_source(self):
        report = self.census([patch_entry(b"target-signature")], apply_private_copy=True)
        application = report["private_copy_patch_application"]
        self.assertTrue(report["patch_application_verified"])
        self.assertEqual(report["patch_application_scope"], "private_copy_only")
        self.assertEqual(application["status"], "all_configured_counts_applied")
        self.assertTrue(application["source_unchanged"])
        self.assertTrue(application["private_copy_discarded"])
        self.assertEqual(application["source_sha256_before"], application["source_sha256_after"])
        self.assertNotEqual(application["source_sha256_before"], application["private_copy_sha256_after"])
        self.assertTrue(application["opencore_reference_matches_private_copy"])
        self.assertTrue(application["private_copy_changed"])
        self.assertEqual(application["patches"][0]["applied_count"], 1)
        self.assertEqual(report["execution_attempted"], False)
        self.assertEqual(report["boot_verified"], False)

    def test_missing_signatures_are_reported_without_failing_the_census(self):
        report = self.census([patch_entry(b"not-present")])
        self.assertEqual(report["status"], "signatures_missing")
        self.assertEqual(report["missing_signature_indices"], [0])
        self.assertEqual(report["patches"][0]["matched_in_kernel_text"], 0)

    def test_malformed_signature_metadata_fails_closed(self):
        invalid = patch_entry(b"target-signature", minimum="25.0")
        with self.assertRaisesRegex(AUDIT["AuditError"], "invalid AMD patch minimum"):
            self.census([invalid])

    def test_boot_collection_inspection_embeds_the_signature_census(self):
        banner = (
            b"Darwin Kernel Version 25.6.0: Mon Nov 30 00:00:00 UTC 2026; "
            b"root:xnu-12377.161.15.701.48~2/RELEASE_X86_64\0"
        )
        kernel = banner + b"target-signature"
        segment = {
            "name_bytes_hex": b"__TEXT".ljust(16, b"\0").hex(),
            "fileoff": "0x0000000000000000",
            "filesize": f"0x{len(kernel):016x}",
            "vmsize": f"0x{len(kernel):016x}",
        }
        fileset = {
            "status": "accepted",
            "parser_result": 0,
            "kernel": {"segments": [segment]},
        }
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            archive_path = root / "fixture.zip"
            with zipfile.ZipFile(archive_path, "w") as archive:
                archive.writestr(AUDIT["BOOT_MEMBER"], kernel)
            patches = root / "patches.plist"
            patches.write_bytes(plistlib.dumps({
                "Kernel": {"Patch": [patch_entry(b"target-signature")]},
            }))
            with zipfile.ZipFile(archive_path) as archive, \
                 mock.patch.dict(AUDIT_GLOBALS, {
                     "AMD_VANILLA_PATCHES_SHA256": hashlib.sha256(patches.read_bytes()).hexdigest(),
                 }), \
                 mock.patch("subprocess.run", return_value=mock.Mock(stdout=json.dumps(fileset))):
                report = {}
                AUDIT["inspect_boot_collection"](
                    archive, Path("synthetic-inspector"), report,
                    expected_size=len(kernel), audit_kernel_identity=True,
                    amd_vanilla_patches=patches,
                )

        self.assertEqual(report["embedded_kernel_identity"]["darwin_release"], "25.6.0")
        census = report["amd_vanilla_patch_signature_census"]
        self.assertEqual(census["status"], "all_signatures_present")
        self.assertEqual(census["bootkc_sha256"], report["sha256"])

    def synthetic_fileset(self, base_name=b"_cpuid_set_info", invalid_prefix_symbol=False,
                          outer_symtab=False, outer_symtab_empty_strings=False,
                          outer_text=True):
        image = bytearray(0x1000)
        header = AUDIT["MACHO_HEADER_64"]
        segment = AUDIT["MACHO_SEGMENT_64"]
        fileset_command = AUDIT["LC_FILESET_ENTRY"]
        segment_outer_text = segment.pack(
            AUDIT["LC_SEGMENT_64"], segment.size, b"__TEXT".ljust(16, b"\0"),
            0xFFFFFF8000000000, 0x100, 0, 0x100, 7, 5, 0, 0,
        )
        segment_text = segment.pack(
            AUDIT["LC_SEGMENT_64"], segment.size, b"__TEXT_EXEC".ljust(16, b"\0"),
            0x100000, 0x500, 0x200, 0x500, 7, 5, 0, 0,
        )
        segment_linkedit = segment.pack(
            AUDIT["LC_SEGMENT_64"], segment.size, b"__LINKEDIT".ljust(16, b"\0"),
            0x100800, 0x200, 0x800, 0x200, 7, 1, 0, 0,
        )
        entry_name = b"com.apple.kernel\0"
        entry_size = (32 + len(entry_name) + 7) & ~7
        entry = bytearray(entry_size)
        struct.pack_into("<IIQQII", entry, 0, fileset_command, entry_size, 0x100000, 0x200, 32, 0)
        entry[32:32 + len(entry_name)] = entry_name
        outer_commands = (segment_outer_text if outer_text else b"") + segment_text + segment_linkedit + entry
        outer_strings = b"" if outer_symtab_empty_strings else b"\0" + base_name + b"\0"
        if outer_symtab:
            outer_commands += struct.pack(
                "<6I", AUDIT["LC_SYMTAB"], 24, 0x860, 1, 0x880, len(outer_strings),
            )
        outer_command_count = (4 if outer_text else 3) + (1 if outer_symtab else 0)
        header.pack_into(image, 0, 0xFEEDFACF, 0x01000007, 3, AUDIT["MH_FILESET"],
                         outer_command_count, len(outer_commands), 0, 0)
        image[header.size:header.size + len(outer_commands)] = outer_commands
        if outer_symtab:
            struct.pack_into("<IBBHQ", image, 0x860, 1, 0x0F, 1, 0, 0x100180)
            image[0x880:0x880 + len(outer_strings)] = outer_strings

        strings = b"\0" + base_name + b"\0"
        symbol_count = 2 if invalid_prefix_symbol else 1
        kernel_commands = (
            segment.pack(AUDIT["LC_SEGMENT_64"], segment.size, b"__TEXT".ljust(16, b"\0"),
                         0x100000, 0x500, 0x200, 0x500, 7, 5, 0, 0)
            + segment.pack(AUDIT["LC_SEGMENT_64"], segment.size, b"__LINKEDIT".ljust(16, b"\0"),
                           0x100800, 0x200, 0x800, 0x200, 7, 1, 0, 0)
            + struct.pack("<6I", AUDIT["LC_SYMTAB"], 24, 0x820, symbol_count, 0x840, len(strings))
        )
        header.pack_into(image, 0x200, 0xFEEDFACF, 0x01000007, 3, 2, 3, len(kernel_commands), 0, 0)
        image[0x200 + header.size:0x200 + header.size + len(kernel_commands)] = kernel_commands
        if invalid_prefix_symbol:
            struct.pack_into("<IBBHQ", image, 0x820, len(strings), 0x0F, 1, 0, 0x100080)
            struct.pack_into("<IBBHQ", image, 0x830, 1, 0x0F, 1, 0, 0x100100)
        else:
            struct.pack_into("<IBBHQ", image, 0x820, 1, 0x0F, 1, 0, 0x100100)
        image[0x840:0x840 + len(strings)] = strings
        image[0x2F0:0x2F4] = b"SIG!"  # before the Base address
        image[0x310:0x314] = b"SIG!"  # in the Base scan window
        fileset = {"kernel": {
            "fileoff": "0x0000000000000200",
            "load_command_count": 3,
            "load_command_bytes": len(kernel_commands),
            "segments": [{
                "name_bytes_hex": b"__TEXT".ljust(16, b"\0").hex(),
                "fileoff": "0x0000000000000200",
                "filesize": "0x0000000000000500",
            }],
        }}
        return bytes(image), fileset

    def test_opencore_base_resolves_symbol_and_counts_from_its_file_offset(self):
        image, fileset = self.synthetic_fileset()
        report = AUDIT["audit_opencore_scan_windows"](image, fileset, [{
            "index": 3, "base_symbol": "_cpuid_set_info", "limit": 0,
            "configured_count": 1, "find": b"SIG!", "mask": b"",
        }])
        patch = report["patches"][0]
        self.assertEqual(report["status"], "complete")
        self.assertEqual(report["symbol_table_source"], "nested_kernel")
        self.assertEqual(patch["base_resolution"]["status"], "resolved")
        self.assertEqual(patch["base_resolution"]["file_offset"], "0x0000000000000300")
        self.assertEqual(patch["matched_in_opencore_scan_window"], 1)
        self.assertEqual(patch["effective_scan_bytes"], len(image) - 0x300)

    def test_private_copy_application_resolves_base_and_reports_exact_offsets(self):
        image, fileset = self.synthetic_fileset()
        with tempfile.TemporaryDirectory() as temporary:
            collection = Path(temporary) / "BootKernelExtensions.kc"
            collection.write_bytes(image)
            original_sha256 = hashlib.sha256(image).hexdigest()
            result = AUDIT["apply_opencore_patches_to_private_copy"](
                collection, fileset, [{
                    "index": 15,
                    "base_symbol": "_cpuid_set_info",
                    "limit": 0,
                    "skip": 0,
                    "configured_count": 1,
                    "find": b"SIG!",
                    "mask": b"",
                    "replace": b"NEW!",
                    "replace_mask": b"",
                }],
                original_sha256,
            )
            self.assertEqual(collection.read_bytes(), image)

        self.assertTrue(result["source_unchanged"])
        self.assertEqual(result["source_sha256_before"], original_sha256)
        self.assertEqual(result["source_sha256_after"], original_sha256)
        patch = result["patches"][0]
        self.assertEqual(patch["base_resolution"], "resolved")
        self.assertEqual(patch["applied_count"], 1)
        self.assertEqual(patch["applied_offsets"], ["0x0000000000000310"])
        self.assertEqual(patch["opencore_reference_offsets"], patch["applied_offsets"])
        self.assertTrue(patch["opencore_reference_match"])

    def test_resolve_opencore_windows_skips_match_counting(self):
        image, fileset = self.synthetic_fileset()
        with mock.patch.dict(AUDIT_GLOBALS, {
            "masked_pattern_count": mock.Mock(side_effect=AssertionError("unexpected scan")),
        }):
            report = AUDIT["resolve_opencore_scan_windows"](image, fileset, [{
                "index": 3, "base_symbol": "_cpuid_set_info", "limit": 0,
                "configured_count": 1, "find": b"SIG!", "mask": b"",
            }])
        patch = report["patches"][0]
        self.assertEqual(patch["scan_status"], "window_resolved")
        self.assertEqual(patch["scan_start_fileoff"], "0x0000000000000300")
        self.assertEqual(patch["effective_scan_bytes"], len(image) - 0x300)

    def test_opencore_uses_outer_symtab_initialized_before_nested_symtab(self):
        image, fileset = self.synthetic_fileset(outer_symtab=True)
        image = bytearray(image)
        image[0x390:0x394] = b"SIG!"
        report = AUDIT["audit_opencore_scan_windows"](bytes(image), fileset, [{
            "index": 3, "base_symbol": "_cpuid_set_info", "limit": 0,
            "configured_count": 1, "find": b"SIG!", "mask": b"",
        }])
        patch = report["patches"][0]
        self.assertEqual(report["symbol_table_source"], "outer_kernel_collection")
        self.assertEqual(patch["base_resolution"]["file_offset"], "0x0000000000000380")
        self.assertEqual(patch["matched_in_opencore_scan_window"], 1)

    def test_opencore_falls_back_to_nested_symtab_when_outer_strings_are_empty(self):
        image, fileset = self.synthetic_fileset(
            outer_symtab=True, outer_symtab_empty_strings=True,
        )
        report = AUDIT["audit_opencore_scan_windows"](image, fileset, [{
            "index": 14, "base_symbol": "_cpuid_set_info", "limit": 0,
            "configured_count": 1, "find": b"SIG!", "mask": b"",
        }])
        patch = report["patches"][0]
        self.assertEqual(report["symbol_table_source"], "nested_kernel")
        self.assertEqual(patch["base_resolution"]["status"], "resolved")
        self.assertEqual(patch["base_resolution"]["file_offset"], "0x0000000000000300")
        self.assertEqual(patch["matched_in_opencore_scan_window"], 1)

    def test_audit_trims_base_xml_whitespace_like_opencore(self):
        image, fileset = self.synthetic_fileset()
        raw_base = " \t_cpuid_set_info \r\n"
        plist_data = plistlib.dumps({"Kernel": {"Patch": [
            patch_entry(b"SIG!", base_symbol=raw_base),
        ]}})
        plist_base = plistlib.loads(plist_data)["Kernel"]["Patch"][0]["Base"]
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            collection_path = root / "BootKernelExtensions.kc"
            collection_path.write_bytes(image)
            patches_path = root / "patches.plist"
            patches_path.write_bytes(plist_data)
            with mock.patch.dict(AUDIT_GLOBALS, {
                "AMD_VANILLA_PATCHES_SHA256": hashlib.sha256(plist_data).hexdigest(),
            }):
                report = AUDIT["audit_amd_vanilla_patch_signatures"](
                    collection_path,
                    fileset,
                    {"darwin_release": "25.6.0", "xnu_release": AUDIT["TARGET_XNU_RELEASE"]},
                    patches_path,
                    hashlib.sha256(image).hexdigest(),
                )
        self.assertEqual(report["patches"][0]["base_symbol"], plist_base)
        self.assertEqual(report["patches"][0]["opencore_base_symbol"], "_cpuid_set_info")
        self.assertEqual(report["patches"][0]["opencore_base_resolution"], "resolved")
        self.assertEqual(report["patches"][0]["opencore_scan_window"], 1)

    def test_invalid_symbol_name_index_stops_opencore_base_lookup(self):
        image, fileset = self.synthetic_fileset(invalid_prefix_symbol=True)
        patch = AUDIT["audit_opencore_scan_windows"](image, fileset, [{
            "index": 3, "base_symbol": "_cpuid_set_info", "limit": 0,
            "configured_count": 1, "find": b"SIG!", "mask": b"",
        }])["patches"][0]
        self.assertEqual(patch["base_resolution"]["status"], "symbol_not_found")
        self.assertEqual(patch["scan_status"], "base_unresolved")

    def test_opencore_requires_outer_text_before_context(self):
        image, fileset = self.synthetic_fileset(outer_text=False)
        with self.assertRaisesRegex(AUDIT["AuditError"], "outer __TEXT"):
            AUDIT["audit_opencore_scan_windows"](image, fileset, [{
                "index": 3, "base_symbol": "_cpuid_set_info", "limit": 0,
                "configured_count": 1, "find": b"SIG!", "mask": b"",
            }])

    def test_opencore_text_exec_member_offset_must_match_kernel_entry(self):
        image, fileset = self.synthetic_fileset()
        image = bytearray(image)
        # The outer __TEXT_EXEC segment follows outer __TEXT in this fixture;
        # its fileoff is at header + one segment + the field offset.
        text_exec_fileoff_field = (AUDIT["MACHO_HEADER_64"].size +
                                   AUDIT["MACHO_SEGMENT_64"].size + 40)
        struct.pack_into("<Q", image, text_exec_fileoff_field, 0x101)
        with self.assertRaisesRegex(AUDIT["AuditError"], "__TEXT_EXEC offset"):
            AUDIT["audit_opencore_scan_windows"](bytes(image), fileset, [{
                "index": 3, "base_symbol": "_cpuid_set_info", "limit": 0,
                "configured_count": 1, "find": b"SIG!", "mask": b"",
            }])

    def test_opencore_limit_truncates_the_scan_and_base_names_are_exact(self):
        image, fileset = self.synthetic_fileset()
        limited = AUDIT["audit_opencore_scan_windows"](image, fileset, [{
            "index": 3, "base_symbol": "_cpuid_set_info", "limit": 8,
            "configured_count": 1, "find": b"SIG!", "mask": b"",
        }])["patches"][0]
        missing = AUDIT["audit_opencore_scan_windows"](image, fileset, [{
            "index": 14, "base_symbol": "_cpuid_set_info ", "limit": 0,
            "configured_count": 1, "find": b"SIG!", "mask": b"",
        }])["patches"][0]
        self.assertEqual(limited["effective_scan_bytes"], 8)
        self.assertEqual(limited["matched_in_opencore_scan_window"], 0)
        self.assertEqual(missing["base_resolution"]["status"], "symbol_not_found")
        self.assertIsNone(missing["matched_in_opencore_scan_window"])

    def test_malformed_patch_container_fails_closed(self):
        with tempfile.TemporaryDirectory() as temporary:
            collection = Path(temporary) / "BootKernelExtensions.kc"
            collection.write_bytes(b"BootKC")
            patches = Path(temporary) / "patches.plist"
            patches.write_bytes(plistlib.dumps({"Kernel": "unexpected"}))
            with mock.patch.dict(AUDIT_GLOBALS, {
                "AMD_VANILLA_PATCHES_SHA256": hashlib.sha256(patches.read_bytes()).hexdigest(),
            }):
                with self.assertRaisesRegex(AUDIT["AuditError"], "patch list is missing"):
                    AUDIT["audit_amd_vanilla_patch_signatures"](
                        collection, {"kernel": {"segments": []}},
                        {"darwin_release": "25.6.0", "xnu_release": AUDIT["TARGET_XNU_RELEASE"]},
                        patches, hashlib.sha256(b"BootKC").hexdigest(),
                    )

    def test_wrong_bootkc_digest_is_rejected(self):
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "BootKernelExtensions.kc"
            path.write_bytes(b"not the pinned BootKC")
            patches = Path(temporary) / "patches.plist"
            patches.write_bytes(plistlib.dumps({"Kernel": {"Patch": []}}))
            expected_plist_digest = hashlib.sha256(patches.read_bytes()).hexdigest()
            with mock.patch.dict(AUDIT_GLOBALS, {"AMD_VANILLA_PATCHES_SHA256": expected_plist_digest}):
                with self.assertRaisesRegex(AUDIT["AuditError"], "BootKC changed"):
                    AUDIT["audit_amd_vanilla_patch_signatures"](
                        path, {"kernel": {"segments": []}},
                        {"darwin_release": "25.6.0", "xnu_release": AUDIT["TARGET_XNU_RELEASE"]},
                        patches, "0" * 64,
                    )


if __name__ == "__main__":
    unittest.main()
