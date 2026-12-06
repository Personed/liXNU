#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""CLI tests for the physical AMD QEMU acceptance record validator."""

import json
import subprocess
import sys
import tempfile
from copy import deepcopy
from pathlib import Path


ROOT = Path(__file__).resolve().parents[2]
VALIDATOR = ROOT / "scripts/x86_64/validate_amd_qemu_acceptance_record.py"
TEMPLATE = ROOT / "docs/x86_64-amd-qemu-kvm-first-boot-record-v1.template.json"


def run(record: Path) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [sys.executable, str(VALIDATOR), str(record)],
        text=True,
        capture_output=True,
        check=False,
    )


def accepted_record_fixture() -> dict:
    """Build a synthetic schema-valid AMD bare-metal acceptance record."""
    data = json.loads(TEMPLATE.read_text(encoding="utf-8"))
    evidence = {
        "description": "synthetic schema-test evidence",
        "uri": "urn:lixnu:test:amd-guest-evidence",
        "sha256": "a" * 64,
    }
    data["record_id"] = "schema-test-only"
    data["reported_at_utc"] = "2026-12-02T20:22:00Z"
    data["host"].update(
        {
            "physical_status": "confirmed",
            "physical_evidence_summary": "Synthetic fixture; no physical run is claimed.",
            "physical_evidence": [evidence],
            "host_virtualized": False,
            "cpu_vendor": "AuthenticAMD",
            "cpu_family": "25",
            "cpu_model": "AMD Ryzen 9 7950X",
            "cpu_features": [
                "sse4_2",
                "avx",
                "fma",
                "movbe",
                "popcnt",
                "bmi1",
                "avx2",
                "bmi2",
                "lzcnt",
                "svm",
            ],
            "amd_v_enabled": True,
            "linux_distribution": "Synthetic Linux test fixture",
            "kernel_release": "6.12.0-test",
            "available_ram_mib": 32768,
            "kvm_device": {"path": "/dev/kvm", "readable": True, "writable": True},
            "qemu_version": "10.2.1",
            "qemu_version_major": 10,
        }
    )
    data["software"].update(
        {
            "ocvalidate_status": "passed",
            "provide_current_cpu_info": True,
            "amd_darwin25_patches_present": True,
            "core_count_patch_matches_vcpus": True,
            "recovery_dmg_sha256": "b" * 64,
            "recovery_chunklist_sha256": "c" * 64,
            "recovery_disk_sha256": "d" * 64,
        }
    )
    data["guest"].update(
        {
            "accelerator": "kvm",
            "cpu_model": "host",
            "vcpu_count": 4,
            "ram_mib": 8192,
            "product_version": "26.7.3",
            "build_version": "25G342",
        }
    )
    for stage in data["stages"].values():
        stage.update(
            {
                "status": "passed",
                "summary": "Synthetic schema-test stage; no boot is claimed.",
                "evidence": [evidence],
            }
        )
    data["acceptance"].update(
        {
            "status": "accepted",
            "summary": "Synthetic schema-test fixture only.",
        }
    )
    return data


def assert_rejected(record_path: Path, data: dict, label: str, field: str) -> None:
    record_path.write_text(json.dumps(data), encoding="utf-8")
    result = run(record_path)
    if result.returncode != 1 or field not in result.stderr:
        raise AssertionError(
            f"{label} was accepted or rejected without the {field} path: "
            f"stdout={result.stdout!r}, stderr={result.stderr!r}"
        )


def main() -> int:
    with tempfile.TemporaryDirectory() as temporary_directory:
        record = Path(temporary_directory) / "record.json"
        record_data = json.loads(TEMPLATE.read_text(encoding="utf-8"))

        record.write_text(json.dumps(record_data), encoding="utf-8")
        valid = run(record)
        if valid.returncode != 0:
            raise AssertionError(f"pending template should validate: {valid.stderr}")
        original_bytes = record.read_bytes()

        record.write_text(
            '{"record_id": "duplicate-fixture", ' + json.dumps(record_data)[1:],
            encoding="utf-8",
        )
        result = run(record)
        if result.returncode != 2 or "duplicate JSON key 'record_id'" not in result.stderr:
            raise AssertionError(f"duplicate record_id was accepted or reported incorrectly: {result}")

        record_data["reported_at_utc"] = "2026-12-02T20:22:00Z"
        record.write_text(json.dumps(record_data), encoding="utf-8")
        valid_timestamp = run(record)
        if valid_timestamp.returncode != 0:
            raise AssertionError(f"RFC 3339 timestamp should validate: {valid_timestamp.stderr}")

        record_data["reported_at_utc"] = "2026-12-02T20:22:00+00:00"
        record.write_text(json.dumps(record_data), encoding="utf-8")
        valid_offset = run(record)
        if valid_offset.returncode != 0:
            raise AssertionError(f"UTC RFC 3339 offset should validate: {valid_offset.stderr}")

        for invalid_value in (
            "02/12/2026 20:22",
            "2026-12-02T20:22:00+01:30",
            "2026-12-02T20:22:00+01:60",
            "2026-12-02T20:22:00-00:00",
        ):
            record_data["reported_at_utc"] = invalid_value
            record.write_text(json.dumps(record_data), encoding="utf-8")
            invalid_timestamp_bytes = record.read_bytes()
            invalid_timestamp = run(record)
            if invalid_timestamp.returncode != 1 or "reported_at_utc" not in invalid_timestamp.stderr:
                raise AssertionError(
                    f"invalid timestamp {invalid_value!r} was accepted or reported without its field path: "
                    f"stdout={invalid_timestamp.stdout!r}, stderr={invalid_timestamp.stderr!r}"
                )
            if record.read_bytes() != invalid_timestamp_bytes:
                raise AssertionError("validator modified the run record while checking it")

        if original_bytes == invalid_timestamp_bytes:
            raise AssertionError("invalid timestamp fixture did not change the record")

        accepted = accepted_record_fixture()
        record.write_text(json.dumps(accepted), encoding="utf-8")
        valid_accepted = run(record)
        if valid_accepted.returncode != 0:
            raise AssertionError(f"synthetic accepted AMD record should validate: {valid_accepted.stderr}")

        invalid_profiles = (
            ("TCG guest", "guest.accelerator", lambda data: data["guest"].update(accelerator="tcg")),
            ("nested KVM host", "host.host_virtualized", lambda data: data["host"].update(host_virtualized=True)),
            (
                "cloud VM without physical evidence",
                "host.physical_status",
                lambda data: data["host"].update(physical_status="not_confirmed", host_virtualized=True),
            ),
            ("wrong Tahoe build", "guest.build_version", lambda data: data["guest"].update(build_version="25G343")),
        )
        for label, field, mutate in invalid_profiles:
            invalid_profile = deepcopy(accepted)
            mutate(invalid_profile)
            assert_rejected(record, invalid_profile, label, field)

    print(
        "PASS: acceptance record enforces UTC timestamps, rejects TCG/nested/cloud and wrong-build acceptance, "
        "and remains unchanged"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
