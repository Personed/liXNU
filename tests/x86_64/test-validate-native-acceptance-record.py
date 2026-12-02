#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only

from __future__ import annotations

import copy
import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path


REPO_ROOT = Path(__file__).resolve().parents[2]
VALIDATOR = REPO_ROOT / "scripts/x86_64/validate_native_acceptance_record.py"
TEMPLATE = REPO_ROOT / "docs/x86_64-native-acceptance-record-v1.template.json"


class NativeAcceptanceRecordValidatorTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.template = json.loads(TEMPLATE.read_text(encoding="utf-8"))

    def run_validator(self, record: object) -> subprocess.CompletedProcess[str]:
        with tempfile.TemporaryDirectory(prefix="lixnu-native-record-") as directory:
            record_path = Path(directory) / "record.json"
            record_path.write_text(json.dumps(record), encoding="utf-8")
            original_bytes = record_path.read_bytes()
            result = subprocess.run(
                [sys.executable, str(VALIDATOR), str(record_path)],
                check=False,
                capture_output=True,
                text=True,
            )
            self.assertEqual(record_path.read_bytes(), original_bytes)
            return result

    def test_pending_template_is_valid_and_read_only(self) -> None:
        original_bytes = TEMPLATE.read_bytes()
        result = subprocess.run(
            [sys.executable, str(VALIDATOR), str(TEMPLATE)],
            check=False,
            capture_output=True,
            text=True,
        )
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("evidence authenticity is not verified", result.stdout)
        self.assertEqual(TEMPLATE.read_bytes(), original_bytes)

    def test_invalid_timestamp_is_rejected_by_format_checker(self) -> None:
        record = copy.deepcopy(self.template)
        record["host_profiles"]["before_artifact"]["captured_at_utc"] = "not-a-timestamp"

        result = self.run_validator(record)

        self.assertNotEqual(result.returncode, 0)
        self.assertIn("captured_at_utc", result.stderr)
        self.assertIn("date-time", result.stderr)

    def test_valid_rfc3339_timestamp_is_accepted(self) -> None:
        record = copy.deepcopy(self.template)
        record["host_profiles"]["before_artifact"]["captured_at_utc"] = (
            "2026-12-02T20:00:00Z"
        )

        result = self.run_validator(record)

        self.assertEqual(result.returncode, 0, result.stderr)

    def test_incomplete_overall_pass_is_rejected(self) -> None:
        record = copy.deepcopy(self.template)
        record["overall_status"] = "pass"
        record["overall_evidence"] = [
            {
                "kind": "other",
                "uri": "private-bundle/summary.json",
                "sha256": "a" * 64,
                "description": "placeholder summary for schema rejection test",
            }
        ]

        result = self.run_validator(record)

        self.assertNotEqual(result.returncode, 0)
        self.assertIn("invalid native acceptance record", result.stderr)
        self.assertTrue(
            "physical_confirmation" in result.stderr or "stages" in result.stderr,
            result.stderr,
        )


if __name__ == "__main__":
    unittest.main()
