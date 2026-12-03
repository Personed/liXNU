#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only

from __future__ import annotations

import copy
import importlib.util
import io
import json
import subprocess
import sys
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch


REPO_ROOT = Path(__file__).resolve().parents[2]
VALIDATOR = REPO_ROOT / "scripts/x86_64/validate_native_acceptance_record.py"
TEMPLATE = REPO_ROOT / "docs/x86_64-native-acceptance-record-v1.template.json"
SPEC = importlib.util.spec_from_file_location("native_record_validator", VALIDATOR)
assert SPEC is not None and SPEC.loader is not None
VALIDATOR_MODULE = importlib.util.module_from_spec(SPEC)
sys.dont_write_bytecode = True
SPEC.loader.exec_module(VALIDATOR_MODULE)


class NativeAcceptanceRecordValidatorTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.template = json.loads(TEMPLATE.read_text(encoding="utf-8"))

    def run_validator(
        self, record: object, *, force_date_time_fallback: bool = False
    ) -> subprocess.CompletedProcess[str]:
        with tempfile.TemporaryDirectory(prefix="lixnu-native-record-") as directory:
            record_path = Path(directory) / "record.json"
            record_path.write_text(json.dumps(record), encoding="utf-8")
            original_bytes = record_path.read_bytes()
            if force_date_time_fallback:
                stdout = io.StringIO()
                stderr = io.StringIO()
                with redirect_stdout(stdout), redirect_stderr(stderr):
                    returncode = VALIDATOR_MODULE.main(
                        [str(record_path)], force_date_time_fallback=True
                    )
                result = subprocess.CompletedProcess(
                    [sys.executable, str(VALIDATOR), str(record_path)],
                    returncode,
                    stdout.getvalue(),
                    stderr.getvalue(),
                )
            else:
                result = subprocess.run(
                    [sys.executable, str(VALIDATOR), str(record_path)],
                    check=False,
                    capture_output=True,
                    text=True,
                )
            self.assertEqual(record_path.read_bytes(), original_bytes)
            return result

    def run_validator_with_module(
        self, module: object
    ) -> subprocess.CompletedProcess[str]:
        stdout = io.StringIO()
        stderr = io.StringIO()
        with redirect_stdout(stdout), redirect_stderr(stderr):
            returncode = VALIDATOR_MODULE.main(
                [str(TEMPLATE)], jsonschema_module=module
            )
        return subprocess.CompletedProcess(
            [sys.executable, str(VALIDATOR), str(TEMPLATE)],
            returncode,
            stdout.getvalue(),
            stderr.getvalue(),
        )

    def run_validator_without_jsonschema(self) -> subprocess.CompletedProcess[str]:
        stdout = io.StringIO()
        stderr = io.StringIO()
        with patch.dict(sys.modules, {"jsonschema": None}):
            with redirect_stdout(stdout), redirect_stderr(stderr):
                returncode = VALIDATOR_MODULE.main([str(TEMPLATE)])
        return subprocess.CompletedProcess(
            [sys.executable, str(VALIDATOR), str(TEMPLATE)],
            returncode,
            stdout.getvalue(),
            stderr.getvalue(),
        )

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

        result = self.run_validator(record, force_date_time_fallback=True)

        self.assertNotEqual(result.returncode, 0)
        self.assertIn("captured_at_utc", result.stderr)
        self.assertIn("date-time", result.stderr)

    def test_valid_rfc3339_timestamp_is_accepted(self) -> None:
        record = copy.deepcopy(self.template)
        record["host_profiles"]["before_artifact"]["captured_at_utc"] = (
            "2026-12-02T20:00:00Z"
        )

        result = self.run_validator(record, force_date_time_fallback=True)

        self.assertEqual(result.returncode, 0, result.stderr)

    def test_fallback_rejects_unicode_digits(self) -> None:
        record = copy.deepcopy(self.template)
        record["host_profiles"]["before_artifact"]["captured_at_utc"] = (
            "２０２６-１２-０２T２０:００:００Z"
        )

        result = self.run_validator(record, force_date_time_fallback=True)

        self.assertNotEqual(result.returncode, 0)
        self.assertIn("date-time", result.stderr)

    def test_fallback_rejects_leap_second_outside_utc_day_end(self) -> None:
        record = copy.deepcopy(self.template)
        record["host_profiles"]["before_artifact"]["captured_at_utc"] = (
            "2016-12-31T20:00:60Z"
        )

        result = self.run_validator(record, force_date_time_fallback=True)

        self.assertNotEqual(result.returncode, 0)
        self.assertIn("date-time", result.stderr)

    def test_fallback_rejects_unannounced_leap_second_date(self) -> None:
        record = copy.deepcopy(self.template)
        record["host_profiles"]["before_artifact"]["captured_at_utc"] = (
            "2026-12-31T23:59:60Z"
        )

        result = self.run_validator(record, force_date_time_fallback=True)

        self.assertNotEqual(result.returncode, 0)
        self.assertIn("date-time", result.stderr)

    def test_fallback_accepts_rfc3339_leap_second_at_utc_day_end(self) -> None:
        record = copy.deepcopy(self.template)
        record["host_profiles"]["before_artifact"]["captured_at_utc"] = (
            "2016-12-31T23:59:60Z"
        )

        result = self.run_validator(record, force_date_time_fallback=True)

        self.assertEqual(result.returncode, 0, result.stderr)

    def test_fallback_normalizes_offset_before_checking_leap_second(self) -> None:
        self.assertTrue(
            VALIDATOR_MODULE._is_rfc3339_date_time(
                "2017-01-01T00:59:60+01:00"
            )
        )
        self.assertFalse(
            VALIDATOR_MODULE._is_rfc3339_date_time(
                "2017-01-01T00:59:60Z"
            )
        )

    def test_old_jsonschema_reports_incompatible_version(self) -> None:
        old_jsonschema = SimpleNamespace(
            __version__="3.2.0",
            Draft202012Validator=None,
            FormatChecker=object,
        )

        result = self.run_validator_with_module(old_jsonschema)

        self.assertEqual(result.returncode, 2)
        self.assertIn("3.2.0 is installed", result.stderr)
        self.assertIn("does not support Draft 2020-12", result.stderr)
        self.assertIn("jsonschema>=4.18,<5", result.stderr)
        self.assertNotIn("jsonschema is not installed", result.stderr)

    def test_missing_jsonschema_reports_missing_dependency(self) -> None:
        result = self.run_validator_without_jsonschema()

        self.assertEqual(result.returncode, 2)
        self.assertIn("jsonschema is not installed", result.stderr)
        self.assertNotIn("does not support Draft 2020-12", result.stderr)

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
