#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Check whether two native acceptance records form a reviewable Intel/AMD pair.

The check validates each record with the versioned record validator and then
checks campaign-level relationships. It does not authenticate referenced
evidence or authorize native x86_64 support.
"""

from __future__ import annotations

import argparse
import json
import subprocess
import sys
from pathlib import Path
from typing import Any


REPO_ROOT = Path(__file__).resolve().parents[2]
RECORD_VALIDATOR = REPO_ROOT / "scripts/x86_64/validate_native_acceptance_record.py"
TARGET_VERSION = "26.7.3"
TARGET_BUILD = "25G342"
REQUIRED_STAGES = (
    "preflight",
    "hosted_xnu_boot_marker",
    "guest_initiated_shutdown",
    "module_unload",
    "post_run_linux_host_integrity",
)
FLOOR_DIMENSIONS = ("cpu", "ram", "linux_kernel")


def _object(value: Any) -> dict[str, Any]:
    return value if isinstance(value, dict) else {}


def _nonempty(value: Any) -> bool:
    return isinstance(value, str) and bool(value.strip())


def _has_evidence(value: Any) -> bool:
    return isinstance(value, list) and bool(value)


def campaign_errors(records: list[Any]) -> list[str]:
    """Return campaign-level errors for records already checked against schema."""
    if len(records) != 2:
        return ["provide exactly two physical acceptance records"]

    errors: list[str] = []
    campaign_ids: list[str] = []
    record_ids: list[str] = []
    asset_aliases: list[str] = []
    vendors: list[str] = []
    provenance_identities: list[dict[str, str]] = []

    for index, raw_record in enumerate(records, start=1):
        label = f"record {index}"
        if not isinstance(raw_record, dict):
            errors.append(f"{label}: JSON value must be an object")
            continue

        campaign_id = raw_record.get("campaign_id")
        record_id = raw_record.get("record_id")
        if _nonempty(campaign_id):
            campaign_ids.append(campaign_id)
        else:
            errors.append(f"{label}: campaign_id must be non-empty")
        if _nonempty(record_id):
            record_ids.append(record_id)
        else:
            errors.append(f"{label}: record_id must be non-empty")

        machine = _object(raw_record.get("machine"))
        vendor = machine.get("vendor")
        asset_alias = machine.get("asset_alias")
        if vendor in ("intel", "amd"):
            vendors.append(vendor)
        else:
            errors.append(f"{label}: machine.vendor must be intel or amd")
        if _nonempty(asset_alias):
            asset_aliases.append(asset_alias)
        else:
            errors.append(f"{label}: machine.asset_alias must be non-empty")

        physical = _object(machine.get("physical_confirmation"))
        if physical.get("status") != "confirmed":
            errors.append(f"{label}: physical_confirmation.status must be confirmed")
        if physical.get("independent_of_executor") is not True:
            errors.append(f"{label}: physical confirmation must be independent of the executor")
        if not _has_evidence(physical.get("evidence")):
            errors.append(f"{label}: physical confirmation needs evidence")

        review = _object(raw_record.get("independent_review"))
        if review.get("status") != "complete":
            errors.append(f"{label}: independent_review.status must be complete")
        if review.get("independent_of_executor") is not True:
            errors.append(f"{label}: independent review must be independent of the executor")
        if not _nonempty(review.get("reviewer_role")):
            errors.append(f"{label}: independent review needs a reviewer_role")
        if not _has_evidence(review.get("evidence")):
            errors.append(f"{label}: independent review needs evidence")

        tahoe = _object(raw_record.get("tahoe_xnu"))
        if tahoe.get("macos_version") != TARGET_VERSION or tahoe.get("build") != TARGET_BUILD:
            errors.append(f"{label}: target must be macOS {TARGET_VERSION} build {TARGET_BUILD}")
        provenance = _object(tahoe.get("pair_provenance"))
        if provenance.get("status") != "verified" or provenance.get("owner_supplied") is not True:
            errors.append(f"{label}: owner-supplied Tahoe source/KDK provenance must be verified")
        for field, expected in (
            ("source_version", TARGET_VERSION),
            ("source_build", TARGET_BUILD),
            ("kernel_artifact_version", TARGET_VERSION),
            ("kernel_artifact_build", TARGET_BUILD),
            ("kdk_version", TARGET_VERSION),
            ("kdk_build", TARGET_BUILD),
        ):
            if provenance.get(field) != expected:
                errors.append(f"{label}: tahoe_xnu.pair_provenance.{field} must be {expected}")

        source_identity: dict[str, str] = {}
        for field, value in (
            ("source_revision", tahoe.get("source_revision")),
            ("source_tree_sha256", tahoe.get("source_tree_sha256")),
            ("kernel_artifact_sha256", tahoe.get("kernel_artifact_sha256")),
            ("kdk_sha256", provenance.get("kdk_sha256")),
        ):
            if not _nonempty(value):
                errors.append(f"{label}: exact source/KDK provenance needs {field}")
            else:
                source_identity[field] = value.lower() if field.endswith("_sha256") else value
        provenance_identities.append(source_identity)
        if not _nonempty(tahoe.get("kernel_artifact_name")) or not _nonempty(
            tahoe.get("kernel_artifact_uri")
        ):
            errors.append(f"{label}: verified kernel artifact needs a name and URI")
        if not _nonempty(tahoe.get("source_uri")):
            errors.append(f"{label}: verified XNU source provenance needs a URI")
        if not _nonempty(provenance.get("kdk_uri")):
            errors.append(f"{label}: verified KDK provenance needs a URI")
        if not _has_evidence(tahoe.get("source_evidence")):
            errors.append(f"{label}: verified XNU source provenance needs evidence")
        if not _has_evidence(tahoe.get("artifact_evidence")):
            errors.append(f"{label}: verified kernel artifact provenance needs evidence")
        if not _has_evidence(provenance.get("evidence")):
            errors.append(f"{label}: verified KDK provenance needs evidence")

        if raw_record.get("overall_status") != "pass":
            errors.append(f"{label}: overall_status must be pass")
        stages = _object(raw_record.get("stages"))
        for stage_name in REQUIRED_STAGES:
            if _object(stages.get(stage_name)).get("status") != "pass":
                errors.append(f"{label}: stages.{stage_name}.status must be pass")

        floor_assessments = _object(raw_record.get("floor_assessments"))
        for dimension in FLOOR_DIMENSIONS:
            floor = _object(floor_assessments.get(dimension))
            floor_path = f"{label}: floor_assessments.{dimension}"
            if floor.get("status") != "established":
                errors.append(f"{floor_path}.status must be established")

            comparison = _object(floor.get("comparison"))
            if comparison.get("resource_dimension") != dimension:
                errors.append(f"{floor_path}.comparison.resource_dimension must be {dimension}")

            for field, expected_status in (
                ("upper_passing_record", "pass"),
                ("lower_rejected_record", "runtime_gate_rejected"),
            ):
                reference = _object(floor.get(field))
                if reference.get("status") != expected_status:
                    errors.append(f"{floor_path}.{field}.status must be {expected_status}")
                if reference.get("vendor") != vendor:
                    errors.append(f"{floor_path}.{field}.vendor must match machine.vendor")
                if reference.get("physical_confirmation_status") != "confirmed":
                    errors.append(f"{floor_path}.{field} must reference confirmed physical hardware")

            upper_ref = _object(floor.get("upper_passing_record"))
            lower_ref = _object(floor.get("lower_rejected_record"))
            if (
                _nonempty(upper_ref.get("record_id"))
                and upper_ref.get("record_id") == lower_ref.get("record_id")
            ):
                errors.append(f"{floor_path}: upper and lower references must be distinct runs")

            pair_review = _object(comparison.get("pair_review"))
            if pair_review.get("status") != "confirmed":
                errors.append(f"{floor_path}.comparison.pair_review.status must be confirmed")
            if pair_review.get("vendor") != vendor:
                errors.append(f"{floor_path}.comparison.pair_review.vendor must match machine.vendor")
            if pair_review.get("independent_of_executor") is not True:
                errors.append(f"{floor_path}.comparison.pair_review must be independent of the executor")
            if pair_review.get("only_declared_dimension_varied") is not True:
                errors.append(f"{floor_path}.comparison.pair_review must confirm only the declared dimension varied")
            if pair_review.get("expected_gate_matches_observed") is not True:
                errors.append(f"{floor_path}.comparison.pair_review must confirm the expected gate matches")
            if not _has_evidence(pair_review.get("evidence")):
                errors.append(f"{floor_path}.comparison.pair_review needs evidence")

            if dimension == "cpu":
                for measurement_field in ("upper_measurement", "lower_measurement"):
                    measurement = _object(comparison.get(measurement_field))
                    if measurement.get("vendor") != vendor:
                        errors.append(
                            f"{floor_path}.comparison.{measurement_field}.vendor must match machine.vendor"
                        )

    if len(campaign_ids) == 2 and campaign_ids[0] != campaign_ids[1]:
        errors.append("both records must have the same campaign_id")
    if len(provenance_identities) == 2:
        for field in (
            "source_revision",
            "source_tree_sha256",
            "kernel_artifact_sha256",
            "kdk_sha256",
        ):
            left = provenance_identities[0].get(field)
            right = provenance_identities[1].get(field)
            if left is not None and right is not None and left != right:
                errors.append(f"both records must use the same verified {field}")
    if len(record_ids) == 2 and record_ids[0] == record_ids[1]:
        errors.append("record_id values must be distinct")
    if len(asset_aliases) == 2 and asset_aliases[0] == asset_aliases[1]:
        errors.append("machine.asset_alias values must be distinct physical machines")
    if len(vendors) == 2 and set(vendors) != {"intel", "amd"}:
        errors.append("the campaign must contain exactly one Intel and one AMD record")
    elif len(vendors) != 2:
        errors.append("the campaign must contain exactly one Intel and one AMD record")

    return errors


def _validate_record(path: Path) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [sys.executable, str(RECORD_VALIDATOR), str(path)],
        check=False,
        capture_output=True,
        text=True,
    )


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description=(
            "Check two schema-valid physical acceptance records as one Intel/AMD campaign. "
            "This does not authenticate evidence or authorize support."
        )
    )
    parser.add_argument(
        "records",
        nargs=2,
        metavar=("RECORD_1", "RECORD_2"),
        type=Path,
        help="record JSON files; order is not significant",
    )
    args = parser.parse_args(argv)

    records: list[Any] = []
    for path in args.records:
        try:
            result = _validate_record(path)
        except OSError as error:
            print(f"cannot run the per-record validator for {path}: {error}", file=sys.stderr)
            return 2
        if result.returncode != 0:
            print(f"individual record validation failed for {path}", file=sys.stderr)
            if result.stderr:
                sys.stderr.write(result.stderr)
            return result.returncode if result.returncode in (1, 2) else 2
        try:
            with path.open("r", encoding="utf-8") as source:
                records.append(json.load(source))
        except OSError as error:
            print(f"cannot read record {path}: {error}", file=sys.stderr)
            return 2
        except json.JSONDecodeError as error:
            print(f"invalid JSON in {path}: {error}", file=sys.stderr)
            return 1

    errors = campaign_errors(records)
    if errors:
        for error in errors:
            print(f"campaign gate blocked: {error}", file=sys.stderr)
        return 1

    print("PAIR_METADATA_READY_FOR_INDEPENDENT_REVIEW")
    print(
        "This structural check does not authenticate evidence, independently verify hardware, "
        "or authorize native x86_64 support."
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
