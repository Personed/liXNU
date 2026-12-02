#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Build a pinned OpenCore 1.0.8 config for the Tahoe AMD QEMU profile."""

from __future__ import annotations

import argparse
import copy
import hashlib
import json
import os
import plistlib
import re
import stat
import sys
import tempfile
import uuid
from pathlib import Path
from typing import Any


OPENCORE_SAMPLE_SHA256 = "a58ca93ee0e2ac199469b696606ba96bfaafb0a7902e57de6d557548a0c96a58"
AMD_VANILLA_PATCHES_SHA256 = "4bc820109b3d020c3c547fa23c49e0098e4f4a2c625ed6184dd54e390e84e1ab"
APPLE_MCE_REPORTER_INFO_SHA256 = "597ee9b2c34ef29bc6b9c2774c2e0c41e2a7847e6a99bdad595072c0961f4253"
TARGET_DARWIN_VERSION = "25.6.0"
CORE_COUNT_PATCH_MARKER = "Force cpuid_cores_per_package"
ZEN4_IOPCI_PATCH_MARKER = "IOPCIIsHotplugPort"
APPLE_NVRAM_GUID = "7C436110-AB2A-4BBB-A880-FE41995C9F82"
APPLE_MCE_REPORTER_KEXT = "AppleMCEReporterDisabler.kext"
APPLE_MCE_REPORTER_BUNDLE_ID = "org.xlnc.disabler.MCEReporter"
APPLE_MCE_REPORTER_BUNDLE_VERSION = "1.2"
SAMPLE_SERIAL = "W00000000001"
SAMPLE_MLB = "M0000000000000001"
SAMPLE_ROM = "112233445566"
SAMPLE_UUID = "00000000-0000-0000-0000-000000000000"


class ConfigurationError(Exception):
    """Raised when an input cannot safely produce the pinned guest profile."""


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    try:
        with path.open("rb") as source:
            for chunk in iter(lambda: source.read(1024 * 1024), b""):
                digest.update(chunk)
    except OSError as error:
        raise ConfigurationError(f"cannot read pinned input: {path}") from error
    return digest.hexdigest()


def verify_pinned_file(path: Path, expected_sha256: str, label: str) -> None:
    actual = sha256_file(path)
    if actual != expected_sha256:
        raise ConfigurationError(
            f"{label} SHA-256 does not match the pinned source "
            f"(expected {expected_sha256}, got {actual})"
        )


def _require_dict(parent: dict[str, Any], key: str, path: str) -> dict[str, Any]:
    value = parent.get(key)
    if not isinstance(value, dict):
        raise ConfigurationError(f"{path}.{key} must be a dictionary")
    return value


def _version_tuple(value: str, field: str) -> tuple[int, int, int]:
    if not isinstance(value, str) or not re.fullmatch(r"\d+(?:\.\d+){0,2}", value):
        raise ConfigurationError(f"AMD patch {field} has an invalid Darwin version")
    parts = [int(part) for part in value.split(".")]
    return tuple((parts + [0, 0])[:3])


def _patch_supports_target(patch: dict[str, Any]) -> bool:
    minimum = patch.get("MinKernel", "")
    maximum = patch.get("MaxKernel", "")
    target = _version_tuple(TARGET_DARWIN_VERSION, "target")
    return (not minimum or _version_tuple(minimum, "MinKernel") <= target) and (
        not maximum or target <= _version_tuple(maximum, "MaxKernel")
    )


def _validate_identity(identity: Any) -> dict[str, Any]:
    if not isinstance(identity, dict):
        raise ConfigurationError("SMBIOS input must be a JSON object")
    expected = {"SystemSerialNumber", "MLB", "SystemUUID", "ROM"}
    if set(identity) != expected:
        missing = sorted(expected - set(identity))
        extra = sorted(set(identity) - expected)
        details = []
        if missing:
            details.append("missing " + ", ".join(missing))
        if extra:
            details.append("unexpected " + ", ".join(extra))
        raise ConfigurationError("SMBIOS input keys are invalid: " + "; ".join(details))

    normalized: dict[str, Any] = {}
    for field, pattern, expected_shape in (
        ("SystemSerialNumber", r"[A-Z0-9]{12}", "12 uppercase letters or digits"),
        ("MLB", r"[A-Z0-9]{17}", "17 uppercase letters or digits"),
    ):
        value = identity[field]
        if not isinstance(value, str) or not value.strip() or value != value.strip():
            raise ConfigurationError(f"SMBIOS {field} must be a non-empty trimmed string")
        if not re.fullmatch(pattern, value):
            raise ConfigurationError(f"SMBIOS {field} must contain {expected_shape}")
        normalized[field] = value

    if normalized["SystemSerialNumber"] == SAMPLE_SERIAL:
        raise ConfigurationError("SMBIOS SystemSerialNumber still has the OpenCore sample value")
    if normalized["MLB"] == SAMPLE_MLB:
        raise ConfigurationError("SMBIOS MLB still has the OpenCore sample value")
    if normalized["SystemSerialNumber"] == normalized["MLB"]:
        raise ConfigurationError("SMBIOS SystemSerialNumber and MLB must be different values")

    system_uuid = identity["SystemUUID"]
    if not isinstance(system_uuid, str):
        raise ConfigurationError("SMBIOS SystemUUID must be a UUID string")
    try:
        parsed_uuid = uuid.UUID(system_uuid)
    except (ValueError, AttributeError) as error:
        raise ConfigurationError("SMBIOS SystemUUID must be a UUID string") from error
    if parsed_uuid.int == 0 or system_uuid.lower() == SAMPLE_UUID:
        raise ConfigurationError("SMBIOS SystemUUID must not use the OpenCore sample value")
    normalized["SystemUUID"] = str(parsed_uuid)

    rom = identity["ROM"]
    if not isinstance(rom, str) or not re.fullmatch(r"[0-9a-fA-F]{12}", rom):
        raise ConfigurationError("SMBIOS ROM must contain exactly six bytes as 12 hexadecimal characters")
    if rom.lower() == SAMPLE_ROM or bytes.fromhex(rom) == b"\x00" * 6:
        raise ConfigurationError("SMBIOS ROM must not use an OpenCore sample or all-zero value")
    normalized["ROM"] = bytes.fromhex(rom)
    return normalized


def build_config(
    sample: dict[str, Any],
    amd_patches: dict[str, Any],
    smbios: dict[str, Any],
    vcpus: int,
    enable_zen4_iopci: bool = False,
) -> dict[str, Any]:
    """Return a configured plist without mutating any input dictionaries."""
    if isinstance(vcpus, bool) or not isinstance(vcpus, int) or not 1 <= vcpus <= 32:
        raise ConfigurationError("vCPU count must be between 1 and 32")
    identity = _validate_identity(smbios)
    if not isinstance(sample, dict) or not isinstance(amd_patches, dict):
        raise ConfigurationError("OpenCore Sample.plist and AMD_Vanilla patches.plist must be dictionaries")

    kernel_source = _require_dict(amd_patches, "Kernel", "AMD_Vanilla")
    source_rows = kernel_source.get("Patch")
    if not isinstance(source_rows, list):
        raise ConfigurationError("AMD_Vanilla Kernel.Patch must be an array")

    result = copy.deepcopy(sample)
    kernel = _require_dict(result, "Kernel", "Sample.plist")
    quirks = _require_dict(kernel, "Quirks", "Sample.plist.Kernel")
    quirks["ProvideCurrentCpuInfo"] = True

    selected: list[dict[str, Any]] = []
    core_count_entries: list[dict[str, Any]] = []
    zen4_entries: list[dict[str, Any]] = []
    for row in source_rows:
        if not isinstance(row, dict) or not isinstance(row.get("Comment"), str):
            raise ConfigurationError("AMD_Vanilla contains a malformed kernel patch")
        comment = row["Comment"]
        is_core_count = CORE_COUNT_PATCH_MARKER in comment
        is_zen4_iopci = ZEN4_IOPCI_PATCH_MARKER in comment
        if not _patch_supports_target(row):
            continue
        if not row.get("Enabled", False) and not (enable_zen4_iopci and is_zen4_iopci):
            continue

        configured = copy.deepcopy(row)
        if is_core_count:
            original = configured.get("Replace")
            if not isinstance(original, bytes) or len(original) != 5:
                raise ConfigurationError("AMD_Vanilla Darwin 25 core-count patch has an unexpected replacement")
            configured["Replace"] = bytes((0xBA, vcpus, 0, 0, 0))
            core_count_entries.append(configured)
        if is_zen4_iopci:
            configured["Enabled"] = True
            zen4_entries.append(configured)
        selected.append(configured)

    if len(core_count_entries) != 1:
        raise ConfigurationError("pinned AMD_Vanilla source must contain one enabled Darwin 25 core-count patch")
    if enable_zen4_iopci and len(zen4_entries) != 1:
        raise ConfigurationError("pinned AMD_Vanilla source does not contain the expected Zen 4 IOPCI patch")
    kernel["Patch"] = selected

    kernel_add = kernel.get("Add")
    if not isinstance(kernel_add, list):
        raise ConfigurationError("Sample.plist Kernel.Add must be an array")
    mce_reporter_entries = [
        entry
        for entry in kernel_add
        if isinstance(entry, dict) and entry.get("BundlePath") == APPLE_MCE_REPORTER_KEXT
    ]
    if len(mce_reporter_entries) != 1:
        raise ConfigurationError(
            "Sample.plist must contain exactly one AppleMCEReporterDisabler.kext entry"
        )
    mce_reporter_entries[0]["Enabled"] = True

    nvram = _require_dict(result, "NVRAM", "Sample.plist")
    nvram_add = _require_dict(nvram, "Add", "Sample.plist.NVRAM")
    apple_nvram = _require_dict(nvram_add, APPLE_NVRAM_GUID, "Sample.plist.NVRAM.Add")
    apple_nvram["prev-lang:kbd"] = b""

    platform_info = _require_dict(result, "PlatformInfo", "Sample.plist")
    generic = _require_dict(platform_info, "Generic", "Sample.plist.PlatformInfo")
    generic.update(
        {
            "SystemProductName": "MacPro7,1",
            "SystemSerialNumber": identity["SystemSerialNumber"],
            "MLB": identity["MLB"],
            "SystemUUID": identity["SystemUUID"],
            "ROM": identity["ROM"],
        }
    )

    misc = _require_dict(result, "Misc", "Sample.plist")
    boot = _require_dict(misc, "Boot", "Sample.plist.Misc")
    boot["ShowPicker"] = True
    boot["Timeout"] = 5
    security = _require_dict(misc, "Security", "Sample.plist.Misc")
    security["ScanPolicy"] = 0
    security["Vault"] = "Optional"

    uefi = _require_dict(result, "UEFI", "Sample.plist")
    drivers = uefi.get("Drivers")
    if not isinstance(drivers, list):
        raise ConfigurationError("Sample.plist UEFI.Drivers must be an array")
    open_runtime = [driver for driver in drivers if isinstance(driver, dict) and driver.get("Path") == "OpenRuntime.efi"]
    hfs = [
        driver
        for driver in drivers
        if isinstance(driver, dict) and driver.get("Path") in {"HfsPlus.efi", "OpenHfsPlus.efi"}
    ]
    if len(open_runtime) != 1 or len(hfs) != 1:
        raise ConfigurationError("Sample.plist must contain one OpenRuntime and one HFS+ driver entry")
    open_runtime[0]["Enabled"] = True
    hfs[0]["Path"] = "OpenHfsPlus.efi"
    hfs[0]["Enabled"] = True

    return result


def _load_plist(path: Path, label: str) -> dict[str, Any]:
    try:
        with path.open("rb") as source:
            result = plistlib.load(source)
    except (OSError, plistlib.InvalidFileException, ValueError) as error:
        raise ConfigurationError(f"cannot parse {label}: {path}") from error
    if not isinstance(result, dict):
        raise ConfigurationError(f"{label} must contain a plist dictionary")
    return result


def _verify_apple_mce_reporter_kext(path: Path) -> None:
    label = "AppleMCEReporterDisabler.kext Contents/Info.plist"
    verify_pinned_file(path, APPLE_MCE_REPORTER_INFO_SHA256, label)
    bundle = _load_plist(path, label)
    if (
        bundle.get("CFBundleIdentifier") != APPLE_MCE_REPORTER_BUNDLE_ID
        or bundle.get("CFBundleVersion") != APPLE_MCE_REPORTER_BUNDLE_VERSION
    ):
        raise ConfigurationError(f"{label} has an unexpected bundle identity or version")


def _load_smbios(path: Path) -> dict[str, Any]:
    try:
        permissions = stat.S_IMODE(path.stat().st_mode)
        if permissions & 0o077:
            raise ConfigurationError("local SMBIOS JSON must not be group/world-readable; run chmod 600")
        with path.open("r", encoding="utf-8") as source:
            return json.load(source)
    except ConfigurationError:
        raise
    except (OSError, json.JSONDecodeError, UnicodeDecodeError) as error:
        raise ConfigurationError(f"cannot parse local SMBIOS JSON: {path}") from error


def _write_plist(path: Path, config: dict[str, Any], force: bool) -> None:
    if not path.parent.is_dir():
        raise ConfigurationError(f"output directory does not exist: {path.parent}")
    if path.exists() and not force:
        raise ConfigurationError(f"output already exists: {path}; use --force to replace it")
    descriptor, temp_name = tempfile.mkstemp(prefix=f".{path.name}.", dir=path.parent)
    try:
        with os.fdopen(descriptor, "wb") as output:
            plistlib.dump(config, output, fmt=plistlib.FMT_XML, sort_keys=False)
            output.flush()
            os.fsync(output.fileno())
        os.replace(temp_name, path)
    except Exception:
        try:
            os.unlink(temp_name)
        except FileNotFoundError:
            pass
        raise


def _parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description=(
            "Generate a Tahoe 26.7.3 / Darwin 25.6.0 AMD OpenCore config "
            "from the pinned OpenCore 1.0.8 sample and AMD_Vanilla patches."
        )
    )
    parser.add_argument("--sample", required=True, type=Path, help="OpenCore 1.0.8 Docs/Sample.plist")
    parser.add_argument("--amd-patches", required=True, type=Path, help="pinned AMD_Vanilla patches.plist")
    parser.add_argument("--smbios-json", required=True, type=Path, help="local JSON file containing this VM's SMBIOS values")
    parser.add_argument("--output", required=True, type=Path, help="destination EFI/OC/config.plist")
    parser.add_argument("--vcpus", type=int, default=4, help="guest vCPU count (1-32; default: 4)")
    parser.add_argument(
        "--enable-zen4-iopci",
        action="store_true",
        help="enable AMD_Vanilla's optional AM5/Zen 4 IOPCIFamily patch",
    )
    parser.add_argument("--force", action="store_true", help="replace an existing output config")
    return parser


def main(argv: list[str] | None = None) -> int:
    args = _parser().parse_args(argv)
    try:
        verify_pinned_file(args.sample, OPENCORE_SAMPLE_SHA256, "OpenCore 1.0.8 Sample.plist")
        verify_pinned_file(args.amd_patches, AMD_VANILLA_PATCHES_SHA256, "AMD_Vanilla patches.plist")
        for driver in ("OpenRuntime.efi", "OpenHfsPlus.efi"):
            driver_path = args.output.parent / "Drivers" / driver
            if not driver_path.is_file() or driver_path.stat().st_size == 0:
                raise ConfigurationError(f"EFI/OC/Drivers/{driver} is missing or empty")
        mce_reporter_info = (
            args.output.parent / "Kexts" / APPLE_MCE_REPORTER_KEXT / "Contents" / "Info.plist"
        )
        _verify_apple_mce_reporter_kext(mce_reporter_info)
        config = build_config(
            _load_plist(args.sample, "OpenCore Sample.plist"),
            _load_plist(args.amd_patches, "AMD_Vanilla patches.plist"),
            _load_smbios(args.smbios_json),
            vcpus=args.vcpus,
            enable_zen4_iopci=args.enable_zen4_iopci,
        )
        _write_plist(args.output, config, force=args.force)
    except ConfigurationError as error:
        print(f"OpenCore AMD config: {error}", file=sys.stderr)
        return 2
    except OSError as error:
        print(f"OpenCore AMD config: cannot write output: {error}", file=sys.stderr)
        return 2

    patch_count = len(config["Kernel"]["Patch"])
    zen4_state = "enabled" if args.enable_zen4_iopci else "disabled"
    print(
        f"Wrote {args.output}: MacPro7,1, Darwin {TARGET_DARWIN_VERSION}, "
        f"{patch_count} AMD patches, {args.vcpus} vCPU(s), Zen 4 IOPCI patch {zen4_state}. "
        "SMBIOS values were not printed."
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
