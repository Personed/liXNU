#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""CLI tests for the physical AMD QEMU acceptance record validator."""

import json
import subprocess
import sys
import tempfile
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


def main() -> int:
    with tempfile.TemporaryDirectory() as temporary_directory:
        record = Path(temporary_directory) / "record.json"
        record_data = json.loads(TEMPLATE.read_text(encoding="utf-8"))

        record.write_text(json.dumps(record_data), encoding="utf-8")
        valid = run(record)
        if valid.returncode != 0:
            raise AssertionError(f"pending template should validate: {valid.stderr}")
        original_bytes = record.read_bytes()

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

    print("PASS: acceptance record validates UTC timestamps, rejects local/non-UTC/invalid offsets, and remains unchanged")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
