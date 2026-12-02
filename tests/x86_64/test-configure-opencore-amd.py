#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Tests for the pinned Tahoe AMD OpenCore config generator."""

import subprocess
import sys
import tempfile
from pathlib import Path
import unittest
import importlib.util
import json


ROOT = Path(__file__).resolve().parents[2]
GENERATOR = ROOT / "scripts/x86_64/configure_opencore_amd.py"


def load_generator(test_case):
    test_case.assertTrue(GENERATOR.is_file(), "OpenCore AMD config generator is missing")
    sys.dont_write_bytecode = True
    spec = importlib.util.spec_from_file_location("configure_opencore_amd", GENERATOR)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def patch(comment, *, enabled=True, minimum="22.4.0", maximum="25.99.99", replace=b"\xba\x00\x00\x00\x00"):
    return {
        "Arch": "x86_64",
        "Base": "_cpuid_set_info",
        "Comment": comment,
        "Count": 1,
        "Enabled": enabled,
        "Find": b"\xc1\xe8\x1a\x00\x00",
        "Identifier": "kernel",
        "Limit": 0,
        "MaxKernel": maximum,
        "MinKernel": minimum,
        "Replace": replace,
        "Skip": 0,
    }


def fixtures():
    apple_nvram_guid = "7C436110-AB2A-4BBB-A880-FE41995C9F82"
    sample = {
        "Kernel": {
            "Add": [
                {
                    "BundlePath": "AppleMCEReporterDisabler.kext",
                    "Enabled": False,
                    "ExecutablePath": "",
                    "PlistPath": "Contents/Info.plist",
                }
            ],
            "Patch": [{"Comment": "OpenCore sample placeholder", "Enabled": False}],
            "Quirks": {"ProvideCurrentCpuInfo": False},
        },
        "Misc": {
            "Boot": {"ShowPicker": False, "Timeout": 0},
            "Security": {"ScanPolicy": 17760515, "Vault": "Secure"},
        },
        "PlatformInfo": {
            "Generic": {
                "MLB": "M0000000000000001",
                "ROM": bytes.fromhex("112233445566"),
                "SystemProductName": "iMac19,1",
                "SystemSerialNumber": "W00000000001",
                "SystemUUID": "00000000-0000-0000-0000-000000000000",
            }
        },
        "NVRAM": {
            "Add": {apple_nvram_guid: {"prev-lang:kbd": b"ru-RU:252"}},
            "Delete": {apple_nvram_guid: ["boot-args"]},
        },
        "UEFI": {
            "Drivers": [
                {"Enabled": True, "Path": "OpenRuntime.efi"},
                {"Enabled": True, "Path": "HfsPlus.efi"},
            ]
        },
    }
    patches = {
        "Kernel": {
            "Patch": [
                patch("algrey | Force cpuid_cores_per_package | 13.3+"),
                patch("algrey | Darwin 25 shared CPU patch", minimum="17.0.0"),
                patch("old Darwin patch", minimum="17.0.0", maximum="20.99.99"),
                patch("CaseySJ | IOPCIIsHotplugPort | Fix PCI bus enumeration on AM5", enabled=False),
                patch("disabled unrelated patch", enabled=False),
            ]
        }
    }
    smbios = {
        "SystemSerialNumber": "C07TEST00001",
        "MLB": "C07TEST0000000001",
        "SystemUUID": "b598c402-31f6-4e9d-8db7-6f6df19c3566",
        "ROM": "020000000001",
    }
    return sample, patches, smbios


class GeneratorEntryPointTests(unittest.TestCase):
    def test_help_is_available(self):
        result = subprocess.run(
            [sys.executable, str(GENERATOR), "--help"],
            text=True,
            capture_output=True,
            check=False,
        )
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("OpenCore", result.stdout)


class GeneratedConfigurationTests(unittest.TestCase):
    def test_build_config_applies_darwin25_amd_baseline(self):
        module = load_generator(self)
        sample, patches, smbios = fixtures()

        result = module.build_config(sample, patches, smbios, vcpus=4)

        self.assertEqual(result["Kernel"]["Quirks"]["ProvideCurrentCpuInfo"], True)
        self.assertEqual(
            [entry["Comment"] for entry in result["Kernel"]["Patch"]],
            [
                "algrey | Force cpuid_cores_per_package | 13.3+",
                "algrey | Darwin 25 shared CPU patch",
            ],
        )
        self.assertEqual(result["Kernel"]["Patch"][0]["Replace"], bytes.fromhex("ba04000000"))
        self.assertEqual(result["Misc"]["Boot"]["ShowPicker"], True)
        self.assertEqual(result["Misc"]["Boot"]["Timeout"], 5)
        self.assertEqual(result["Misc"]["Security"]["ScanPolicy"], 0)
        self.assertEqual(result["Misc"]["Security"]["Vault"], "Optional")
        self.assertEqual(result["PlatformInfo"]["Generic"]["SystemProductName"], "MacPro7,1")
        self.assertEqual(result["PlatformInfo"]["Generic"]["ROM"], bytes.fromhex("020000000001"))
        mce = next(
            entry
            for entry in result["Kernel"]["Add"]
            if entry["BundlePath"] == "AppleMCEReporterDisabler.kext"
        )
        self.assertTrue(mce["Enabled"])
        apple_nvram = result["NVRAM"]["Add"]["7C436110-AB2A-4BBB-A880-FE41995C9F82"]
        self.assertEqual(apple_nvram["prev-lang:kbd"], b"")
        self.assertNotIn(
            "prev-lang:kbd",
            result["NVRAM"]["Delete"]["7C436110-AB2A-4BBB-A880-FE41995C9F82"],
        )
        self.assertEqual(result["UEFI"]["Drivers"][1]["Path"], "OpenHfsPlus.efi")
        self.assertEqual(sample["Kernel"]["Patch"][0]["Comment"], "OpenCore sample placeholder")

    def test_zen4_iopci_patch_requires_explicit_opt_in(self):
        module = load_generator(self)
        sample, patches, smbios = fixtures()

        baseline = module.build_config(sample, patches, smbios, vcpus=4)
        zen4 = module.build_config(sample, patches, smbios, vcpus=4, enable_zen4_iopci=True)

        baseline_comments = [entry["Comment"] for entry in baseline["Kernel"]["Patch"]]
        zen4_patch = next(entry for entry in zen4["Kernel"]["Patch"] if "IOPCIIsHotplugPort" in entry["Comment"])
        self.assertNotIn("IOPCIIsHotplugPort", " ".join(baseline_comments))
        self.assertTrue(zen4_patch["Enabled"])

    def test_rejects_invalid_vcpu_count_or_sample_smbios_identity(self):
        module = load_generator(self)
        sample, patches, smbios = fixtures()

        for count in (0, 33):
            with self.subTest(count=count), self.assertRaises(module.ConfigurationError):
                module.build_config(sample, patches, smbios, vcpus=count)
        smbios["SystemSerialNumber"] = "W00000000001"
        with self.assertRaises(module.ConfigurationError):
            module.build_config(sample, patches, smbios, vcpus=4)

    def test_rejects_invalid_smbios_uuid_and_rom(self):
        module = load_generator(self)
        sample, patches, smbios = fixtures()
        for field, value in (
            ("SystemUUID", "not-a-uuid"),
            ("ROM", "0011"),
            ("SystemSerialNumber", "C07TEST0001"),
            ("MLB", "C07TEST00000000001"),
        ):
            invalid = dict(smbios)
            invalid[field] = value
            with self.subTest(field=field), self.assertRaises(module.ConfigurationError):
                module.build_config(sample, patches, invalid, vcpus=4)

    def test_smbios_input_file_must_be_private(self):
        module = load_generator(self)
        _, _, smbios = fixtures()
        with tempfile.TemporaryDirectory() as directory:
            identity_file = Path(directory) / "smbios.json"
            identity_file.write_text(json.dumps(smbios), encoding="utf-8")
            identity_file.chmod(0o644)
            with self.assertRaises(module.ConfigurationError):
                module._load_smbios(identity_file)
            identity_file.chmod(0o600)
            self.assertEqual(module._load_smbios(identity_file), smbios)

    def test_pinned_input_verification_rejects_changed_source(self):
        module = load_generator(self)
        with tempfile.TemporaryDirectory() as directory:
            source = Path(directory) / "source.plist"
            source.write_bytes(b"synthetic pinned source")
            digest = module.sha256_file(source)
            module.verify_pinned_file(source, digest, "test fixture")
            with self.assertRaises(module.ConfigurationError):
                module.verify_pinned_file(source, "0" * 64, "test fixture")


if __name__ == "__main__":
    unittest.main()
