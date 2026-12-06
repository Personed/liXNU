#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only

from __future__ import annotations

import copy
import hashlib
import importlib.util
import io
import json
import os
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
        self,
        record: object,
        *,
        force_date_time_fallback: bool = False,
        evidence_root: Path | None = None,
    ) -> subprocess.CompletedProcess[str]:
        with tempfile.TemporaryDirectory(prefix="lixnu-native-record-") as directory:
            record_path = Path(directory) / "record.json"
            record_path.write_text(json.dumps(record), encoding="utf-8")
            original_bytes = record_path.read_bytes()
            args = [str(record_path)]
            if evidence_root is not None:
                args += ["--evidence-root", str(evidence_root)]
            command = [sys.executable, str(VALIDATOR), *args]
            if force_date_time_fallback:
                stdout = io.StringIO()
                stderr = io.StringIO()
                with redirect_stdout(stdout), redirect_stderr(stderr):
                    returncode = VALIDATOR_MODULE.main(args, force_date_time_fallback=True)
                result = subprocess.CompletedProcess(
                    command, returncode, stdout.getvalue(), stderr.getvalue()
                )
            else:
                result = subprocess.run(
                    command,
                    check=False,
                    capture_output=True,
                    text=True,
                    timeout=15,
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

    def test_bundle_verifies_local_file_references_and_counts_external_evidence(self) -> None:
        record = copy.deepcopy(self.template)
        contents = b"\0" * (1024 * 1024) + b"synthetic acceptance evidence\n"
        digest = hashlib.sha256(contents).hexdigest().upper()
        local_uri = "logs/host profile.tsv"
        colon_path = "boot:serial.log"
        external_uri = "https://private.example/run-evidence"
        record["host_profiles"]["before_artifact"].update(uri=local_uri, sha256=digest)
        record["build_artifacts"]["fki"].update(artifact_uri=local_uri, artifact_sha256=digest)
        record["tahoe_xnu"].update(
            source_uri=local_uri,
            source_tree_sha256=digest,
            kernel_artifact_uri=local_uri,
            kernel_artifact_sha256=digest,
        )
        record["tahoe_xnu"]["pair_provenance"].update(kdk_uri=local_uri, kdk_sha256=digest)
        record["floor_assessments"]["cpu"]["upper_passing_record"].update(
            uri=local_uri, sha256=digest
        )
        record["stages"]["preflight"]["evidence"] = [
            {"kind": "stage_log", "uri": uri, "sha256": digest, "description": "fixture"}
            for uri in (local_uri, colon_path, external_uri)
        ]

        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            evidence = root / local_uri
            evidence.parent.mkdir()
            evidence.write_bytes(contents)
            (root / colon_path).write_bytes(contents)
            result = self.run_validator(record, evidence_root=root)
            self.assertEqual(evidence.read_bytes(), contents)

        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("Bundle file references with matching SHA-256: 8", result.stdout)
        self.assertIn("External evidence references for manual review: 1", result.stdout)
        self.assertNotIn(external_uri, result.stdout + result.stderr)

    def test_bundle_rejects_missing_changed_and_nonlocal_files(self) -> None:
        record = copy.deepcopy(self.template)
        profile = record["host_profiles"]["before_artifact"]
        profile["sha256"] = hashlib.sha256(b"original\n").hexdigest()

        with tempfile.TemporaryDirectory() as directory:
            parent = Path(directory)
            outside = parent / "outside.tsv"
            outside.write_bytes(b"original\n")
            root = parent / "bundle"
            root.mkdir()
            (root / "changed.tsv").write_bytes(b"changed\n")
            (root / "boot:serial.log").write_bytes(b"changed\n")
            (root / "valid.tsv").write_bytes(b"original\n")
            (root / "link.tsv").symlink_to(outside)
            (root / "directory-link").symlink_to(parent, target_is_directory=True)
            (root / "directory").mkdir()
            os.mkfifo(root / "pipe")

            for uri, error in (
                ("missing.tsv", "cannot read bundle file"),
                ("changed.tsv", "SHA-256 does not match"),
                ("boot:serial.log", "SHA-256 does not match"),
                ("valid.tsv/", "regular file"),
                ("valid.tsv/.", "regular file"),
                ("../outside.tsv", "bundle-relative path"),
                (str(outside), "bundle-relative path"),
                (outside.as_uri(), "bundle-relative path"),
                ("C:/outside.tsv", "bundle-relative path"),
                ("link.tsv", "cannot read bundle file"),
                ("directory-link/outside.tsv", "cannot read bundle file"),
                ("directory", "regular file"),
                ("pipe", "regular file"),
            ):
                with self.subTest(uri=uri):
                    profile["uri"] = uri
                    result = self.run_validator(record, evidence_root=root)
                    self.assertEqual(result.returncode, 1, result.stderr)
                    self.assertIn("/host_profiles/before_artifact/uri", result.stderr)
                    self.assertIn(error, result.stderr)

    def test_bundle_requires_a_digest_for_a_supplied_local_reference(self) -> None:
        record = copy.deepcopy(self.template)
        record["host_profiles"]["before_artifact"]["uri"] = "profile.tsv"
        schema_only = self.run_validator(record)
        self.assertEqual(schema_only.returncode, 0, schema_only.stderr)

        with tempfile.TemporaryDirectory() as directory:
            result = self.run_validator(record, evidence_root=Path(directory))

        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn("local evidence requires a SHA-256 digest", result.stderr)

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
