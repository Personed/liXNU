#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only

from __future__ import annotations

import importlib.util
import io
import json
import subprocess
import sys
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout
from pathlib import Path
from unittest.mock import patch


REPO_ROOT = Path(__file__).resolve().parents[2]
CAMPAIGN_VALIDATOR = REPO_ROOT / "scripts/x86_64/validate_native_acceptance_campaign.py"
RECORD_VALIDATOR = REPO_ROOT / "scripts/x86_64/validate_native_acceptance_record.py"
TEMPLATE = REPO_ROOT / "docs/x86_64-native-acceptance-record-v1.template.json"
SPEC = importlib.util.spec_from_file_location("native_campaign_validator", CAMPAIGN_VALIDATOR)
assert SPEC is not None and SPEC.loader is not None
CAMPAIGN_MODULE = importlib.util.module_from_spec(SPEC)
sys.dont_write_bytecode = True
SPEC.loader.exec_module(CAMPAIGN_MODULE)


def valid_record(vendor: str) -> dict[str, object]:
    # Synthetic field values exercise campaign logic only, not acceptance evidence.
    floor_assessments: dict[str, object] = {}
    for dimension in ("cpu", "ram", "linux_kernel"):
        comparison: dict[str, object] = {
            "resource_dimension": dimension,
            "pair_review": {
                "status": "confirmed",
                "reviewer_role": "independent reviewer",
                "independent_of_executor": True,
                "only_declared_dimension_varied": True,
                "expected_gate_matches_observed": True,
                "evidence": [{"sha256": "a" * 64}],
                "vendor": vendor,
            },
        }
        if dimension == "cpu":
            comparison["upper_measurement"] = {"vendor": vendor}
            comparison["lower_measurement"] = {"vendor": vendor}
        floor_assessments[dimension] = {
            "status": "established",
            "upper_passing_record": {
                "record_id": f"{vendor}-{dimension}-upper",
                "status": "pass",
                "vendor": vendor,
                "physical_confirmation_status": "confirmed",
            },
            "lower_rejected_record": {
                "record_id": f"{vendor}-{dimension}-lower",
                "status": "runtime_gate_rejected",
                "vendor": vendor,
                "physical_confirmation_status": "confirmed",
            },
            "comparison": comparison,
        }

    return {
        "campaign_id": "campaign-2026-12",
        "record_id": f"{vendor}-acceptance",
        "machine": {
            "asset_alias": f"physical-{vendor}",
            "vendor": vendor,
            "physical_confirmation": {
                "status": "confirmed",
                "independent_of_executor": True,
                "evidence": [{"sha256": "b" * 64}],
            },
        },
        "independent_review": {
            "status": "complete",
            "reviewer_role": "independent reviewer",
            "independent_of_executor": True,
            "evidence": [{"sha256": "c" * 64}],
        },
        "tahoe_xnu": {
            "macos_version": "26.7.3",
            "build": "25G342",
            "source_revision": "xnu-25G342-commit",
            "source_uri": "private-bundle/xnu-source.tar.gz",
            "source_tree_sha256": "d" * 64,
            "source_evidence": [{"sha256": "d" * 64}],
            "kernel_artifact_name": "xnu-25G342-kernel",
            "kernel_artifact_uri": "private-bundle/xnu-kernel",
            "kernel_artifact_sha256": "e" * 64,
            "artifact_evidence": [{"sha256": "e" * 64}],
            "pair_provenance": {
                "status": "verified",
                "owner_supplied": True,
                "source_version": "26.7.3",
                "source_build": "25G342",
                "kernel_artifact_version": "26.7.3",
                "kernel_artifact_build": "25G342",
                "kdk_version": "26.7.3",
                "kdk_build": "25G342",
                "kdk_uri": "private-bundle/kdk.dmg",
                "kdk_sha256": "f" * 64,
                "evidence": [{"sha256": "f" * 64}],
            },
        },
        "overall_status": "pass",
        "stages": {
            stage: {"status": "pass"}
            for stage in CAMPAIGN_MODULE.REQUIRED_STAGES
        },
        "floor_assessments": floor_assessments,
    }


class NativeAcceptanceCampaignValidatorTests(unittest.TestCase):
    def setUp(self) -> None:
        self.intel = valid_record("intel")
        self.amd = valid_record("amd")

    def test_complete_pair_has_no_campaign_errors(self) -> None:
        self.assertEqual(CAMPAIGN_MODULE.campaign_errors([self.intel, self.amd]), [])

    def test_campaign_requires_exactly_two_records(self) -> None:
        self.assertIn(
            "provide exactly two physical acceptance records",
            CAMPAIGN_MODULE.campaign_errors([self.intel]),
        )

    def test_campaign_requires_one_record_per_vendor(self) -> None:
        errors = CAMPAIGN_MODULE.campaign_errors(
            [self.intel, valid_record("intel")]
        )
        self.assertIn(
            "the campaign must contain exactly one Intel and one AMD record",
            errors,
        )

    def test_campaign_ids_must_match(self) -> None:
        self.amd["campaign_id"] = "another-campaign"
        self.assertIn(
            "both records must have the same campaign_id",
            CAMPAIGN_MODULE.campaign_errors([self.intel, self.amd]),
        )

    def test_record_ids_and_machine_aliases_must_be_distinct(self) -> None:
        self.amd["record_id"] = self.intel["record_id"]
        self.amd["machine"]["asset_alias"] = self.intel["machine"]["asset_alias"]
        errors = CAMPAIGN_MODULE.campaign_errors([self.intel, self.amd])
        self.assertIn("record_id values must be distinct", errors)
        self.assertIn(
            "machine.asset_alias values must be distinct physical machines",
            errors,
        )

    def test_unverified_owner_supplied_source_pair_blocks_campaign(self) -> None:
        self.amd["tahoe_xnu"]["pair_provenance"]["status"] = "pending"
        self.assertTrue(
            any(
                "owner-supplied Tahoe source/KDK provenance must be verified" in error
                for error in CAMPAIGN_MODULE.campaign_errors([self.intel, self.amd])
            )
        )

    def test_verified_source_and_kdk_hashes_must_match_across_vendors(self) -> None:
        self.amd["tahoe_xnu"]["pair_provenance"]["kdk_sha256"] = "1" * 64
        self.assertIn(
            "both records must use the same verified kdk_sha256",
            CAMPAIGN_MODULE.campaign_errors([self.intel, self.amd]),
        )

    def test_verified_provenance_requires_exact_hash_references(self) -> None:
        self.amd["tahoe_xnu"]["kernel_artifact_sha256"] = None
        self.assertIn(
            "record 2: exact source/KDK provenance needs kernel_artifact_sha256",
            CAMPAIGN_MODULE.campaign_errors([self.intel, self.amd]),
        )

    def test_each_resource_floor_must_be_established(self) -> None:
        self.amd["floor_assessments"]["ram"]["status"] = "pending"
        self.assertIn(
            "record 2: floor_assessments.ram.status must be established",
            CAMPAIGN_MODULE.campaign_errors([self.intel, self.amd]),
        )

    def test_each_acceptance_stage_must_pass(self) -> None:
        self.intel["stages"]["guest_initiated_shutdown"]["status"] = "pending"
        self.assertIn(
            "record 1: stages.guest_initiated_shutdown.status must be pass",
            CAMPAIGN_MODULE.campaign_errors([self.intel, self.amd]),
        )

    def test_floor_review_vendor_must_match_machine_vendor(self) -> None:
        review = self.amd["floor_assessments"]["linux_kernel"]["comparison"]["pair_review"]
        review["vendor"] = "intel"
        self.assertIn(
            "record 2: floor_assessments.linux_kernel.comparison.pair_review.vendor must match machine.vendor",
            CAMPAIGN_MODULE.campaign_errors([self.intel, self.amd]),
        )

    def test_cpu_measurements_must_match_machine_vendor(self) -> None:
        comparison = self.amd["floor_assessments"]["cpu"]["comparison"]
        comparison["upper_measurement"]["vendor"] = "intel"
        self.assertIn(
            "record 2: floor_assessments.cpu.comparison.upper_measurement.vendor must match machine.vendor",
            CAMPAIGN_MODULE.campaign_errors([self.intel, self.amd]),
        )

    def test_campaign_cli_runs_record_schema_validation_first(self) -> None:
        with tempfile.TemporaryDirectory(prefix="lixnu-campaign-invalid-") as directory:
            invalid = Path(directory) / "invalid.json"
            valid = Path(directory) / "pending.json"
            invalid.write_text("{}", encoding="utf-8")
            valid.write_bytes(TEMPLATE.read_bytes())
            original = valid.read_bytes()
            result = subprocess.run(
                [
                    sys.executable,
                    str(CAMPAIGN_VALIDATOR),
                    str(invalid),
                    str(valid),
                ],
                check=False,
                capture_output=True,
                text=True,
            )
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("individual record validation failed", result.stderr)
            self.assertIn("invalid native acceptance record", result.stderr)
            self.assertEqual(valid.read_bytes(), original)

    def test_campaign_cli_never_treats_pending_templates_as_ready(self) -> None:
        with tempfile.TemporaryDirectory(prefix="lixnu-campaign-pending-") as directory:
            first = Path(directory) / "intel.json"
            second = Path(directory) / "amd.json"
            first.write_bytes(TEMPLATE.read_bytes())
            second.write_bytes(TEMPLATE.read_bytes())
            original_first = first.read_bytes()
            original_second = second.read_bytes()
            stdout = io.StringIO()
            stderr = io.StringIO()
            with redirect_stdout(stdout), redirect_stderr(stderr):
                status = CAMPAIGN_MODULE.main([str(first), str(second)])
            self.assertEqual(status, 1)
            self.assertIn("exactly one Intel and one AMD", stderr.getvalue())
            self.assertIn("overall_status must be pass", stderr.getvalue())
            self.assertNotIn("PAIR_METADATA_READY_FOR_INDEPENDENT_REVIEW", stdout.getvalue())
            self.assertEqual(first.read_bytes(), original_first)
            self.assertEqual(second.read_bytes(), original_second)

    def test_structural_success_message_is_not_a_support_claim(self) -> None:
        with tempfile.TemporaryDirectory(prefix="lixnu-campaign-pair-") as directory:
            intel = Path(directory) / "intel.json"
            amd = Path(directory) / "amd.json"
            intel.write_text(json.dumps(self.intel), encoding="utf-8")
            amd.write_text(json.dumps(self.amd), encoding="utf-8")
            result = subprocess.CompletedProcess(
                [sys.executable, str(RECORD_VALIDATOR), str(intel)], 0, "", ""
            )
            stdout = io.StringIO()
            stderr = io.StringIO()
            with patch.object(CAMPAIGN_MODULE, "_validate_record", return_value=result):
                with redirect_stdout(stdout), redirect_stderr(stderr):
                    status = CAMPAIGN_MODULE.main([str(intel), str(amd)])
            self.assertEqual(status, 0, stderr.getvalue())
            self.assertIn("PAIR_METADATA_READY_FOR_INDEPENDENT_REVIEW", stdout.getvalue())
            self.assertIn("does not authenticate evidence", stdout.getvalue())
            self.assertNotIn("support approved", stdout.getvalue().lower())


if __name__ == "__main__":
    unittest.main()
