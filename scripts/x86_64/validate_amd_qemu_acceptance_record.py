#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Validate an AMD Tahoe QEMU/KVM acceptance record without modifying it."""

from __future__ import annotations

import argparse
import json
import re
import sys
from datetime import datetime, timezone
from pathlib import Path

from jsonschema import Draft202012Validator, FormatChecker
from jsonschema.exceptions import SchemaError


REPOSITORY_ROOT = Path(__file__).resolve().parents[2]
DEFAULT_SCHEMA = REPOSITORY_ROOT / "docs/x86_64-amd-qemu-kvm-first-boot-record-v1.schema.json"
RFC3339_DATE_TIME = re.compile(
    r"^\d{4}-\d{2}-\d{2}[Tt]\d{2}:\d{2}:\d{2}(?:\.\d+)?"
    r"(?:[Zz]|[+-](?:[01][0-9]|2[0-3]):[0-5][0-9])$"
)
FORMAT_CHECKER = FormatChecker()


@FORMAT_CHECKER.checks("date-time")
def _is_rfc3339_date_time(value: object) -> bool:
    if not isinstance(value, str):
        return True
    if not RFC3339_DATE_TIME.fullmatch(value):
        return False
    if value.endswith("-00:00"):
        return False
    normalized = value[:-1] + "+00:00" if value[-1:] in {"Z", "z"} else value
    try:
        parsed = datetime.fromisoformat(normalized)
    except ValueError:
        return False
    return parsed.tzinfo is not None and parsed.utcoffset() == timezone.utc.utcoffset(parsed)


def _unique_object(pairs: list[tuple[str, object]]) -> dict[str, object]:
    result: dict[str, object] = {}
    for key, value in pairs:
        if key in result:
            raise ValueError(f"duplicate JSON key {key!r}")
        result[key] = value
    return result


def _read_json(path: Path, label: str) -> object:
    try:
        with path.open("r", encoding="utf-8") as source:
            return json.load(source, object_pairs_hook=_unique_object)
    except (OSError, ValueError) as error:
        raise ValueError(f"cannot read {label}: {path}: {error}") from error


def _parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("record", type=Path, help="completed or in-progress JSON run record")
    parser.add_argument(
        "--schema",
        type=Path,
        default=DEFAULT_SCHEMA,
        help="record JSON Schema (default: repository's versioned schema)",
    )
    return parser


def main(argv: list[str] | None = None) -> int:
    args = _parser().parse_args(argv)
    try:
        schema = _read_json(args.schema, "JSON Schema")
        record = _read_json(args.record, "run record")
        Draft202012Validator.check_schema(schema)
        validator = Draft202012Validator(
            schema,
            format_checker=FORMAT_CHECKER,
        )
        errors = sorted(
            validator.iter_errors(record),
            key=lambda error: tuple(str(part) for part in error.path),
        )
    except (ValueError, SchemaError) as error:
        print(f"AMD QEMU acceptance record: {error}", file=sys.stderr)
        return 2

    if errors:
        for error in errors:
            path = ".".join(str(part) for part in error.path) or "record"
            print(f"{path}: {error.message}", file=sys.stderr)
        return 1

    print(f"AMD QEMU acceptance record matches schema: {args.record}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
