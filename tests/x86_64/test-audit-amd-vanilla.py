#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only

import hashlib
from pathlib import Path
import plistlib
import runpy
import tempfile
import unittest
from unittest import mock


ROOT = Path(__file__).resolve().parents[2]
AUDIT = runpy.run_path(str(ROOT / "scripts/x86_64/audit-tahoe-ota.py"))
AUDIT_GLOBALS = AUDIT["audit_amd_vanilla_patch_signatures"].__globals__


def patch_entry(find, *, minimum="25.0.0", maximum="25.99.99", enabled=True,
                architecture="x86_64", mask=b"", replace_mask=b""):
    return {
        "Arch": architecture,
        "Base": "_cpuid_set_info",
        "Comment": "synthetic test signature",
        "Count": 0,
        "Enabled": enabled,
        "Find": find,
        "Identifier": "kernel",
        "Mask": mask,
        "MaxKernel": maximum,
        "MinKernel": minimum,
        "Replace": b"\x90" * len(find),
        "ReplaceMask": replace_mask,
    }


class AmdVanillaSignatureAuditTests(unittest.TestCase):
    def test_masked_pattern_counter_supports_empty_masks_and_overlaps(self):
        count = AUDIT["masked_pattern_count"]
        self.assertEqual(count(b"ababa", b"aba", b""), 2)
        self.assertEqual(count(b"\xaf\xbc\x9f\xbc", b"\xaa\xbc", b"\xf0\xff"), 1)

    def census(self, patches, kernel_text=b"prefix target-signature suffix"):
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
        identity = {"darwin_release": "25.7.3", "xnu_release": AUDIT["TARGET_XNU_RELEASE"]}
        digest = hashlib.sha256(collection).hexdigest()
        with mock.patch.dict(AUDIT_GLOBALS, {
            "AMD_VANILLA_PATCHES_SHA256": hashlib.sha256(plist_path.read_bytes()).hexdigest(),
        }):
            return AUDIT["audit_amd_vanilla_patch_signatures"](
                collection_path, fileset, identity, plist_path, digest,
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
        self.assertFalse(report["patch_application_verified"])
        self.assertFalse(report["opencore_base_symbols_resolved"])
        self.assertFalse(report["provide_current_cpu_info_implemented"])
        self.assertFalse(report["execution_attempted"])
        self.assertFalse(report["boot_verified"])

    def test_missing_signatures_are_reported_without_failing_the_census(self):
        report = self.census([patch_entry(b"not-present")])
        self.assertEqual(report["status"], "signatures_missing")
        self.assertEqual(report["missing_signature_indices"], [0])
        self.assertEqual(report["patches"][0]["matched_in_kernel_text"], 0)

    def test_malformed_signature_metadata_fails_closed(self):
        invalid = patch_entry(b"target-signature", minimum="25.0")
        with self.assertRaisesRegex(AUDIT["AuditError"], "invalid AMD patch minimum"):
            self.census([invalid])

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
                        {"darwin_release": "25.7.3", "xnu_release": AUDIT["TARGET_XNU_RELEASE"]},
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
                        {"darwin_release": "25.7.3", "xnu_release": AUDIT["TARGET_XNU_RELEASE"]},
                        patches, "0" * 64,
                    )


if __name__ == "__main__":
    unittest.main()
