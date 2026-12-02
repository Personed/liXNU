#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Validate the structure and declared formats of a native XNU run record.

This command is read-only. A successful schema check does not authenticate the
machine, artifacts, evidence files, or events described by the record.
"""

from __future__ import annotations

import argparse
import json
import re
import sys
from datetime import date
from pathlib import Path
from typing import Any


REPO_ROOT = Path(__file__).resolve().parents[2]
SCHEMA_PATH = REPO_ROOT / "docs/x86_64-native-acceptance-record-v1.schema.json"
_RFC3339_DATE_TIME = re.compile(
    r"^(?P<year>\d{4})-(?P<month>\d{2})-(?P<day>\d{2})T"
    r"(?P<hour>\d{2}):(?P<minute>\d{2}):(?P<second>\d{2})"
    r"(?:\.(?P<fraction>\d+))?"
    r"(?P<zone>Z|[+-]\d{2}:\d{2})$"
)


def _json_pointer(path: Any) -> str:
    parts = [str(part).replace("~", "~0").replace("/", "~1") for part in path]
    return "/" + "/".join(parts) if parts else "/"


def _load_json(path: Path) -> Any:
    with path.open("r", encoding="utf-8") as source:
        return json.load(source)


def _is_rfc3339_date_time(value: Any) -> bool:
    """Validate RFC 3339 date-time syntax without optional jsonschema extras."""
    if not isinstance(value, str):
        return True
    match = _RFC3339_DATE_TIME.fullmatch(value)
    if match is None:
        return False

    parts = match.groupdict()
    try:
        date(int(parts["year"]), int(parts["month"]), int(parts["day"]))
    except ValueError:
        return False

    if int(parts["hour"]) > 23 or int(parts["minute"]) > 59:
        return False
    # RFC 3339 permits second 60 for a leap second.
    if int(parts["second"]) > 60:
        return False

    zone = parts["zone"]
    if zone != "Z":
        offset_hour = int(zone[1:3])
        offset_minute = int(zone[4:6])
        if offset_hour > 23 or offset_minute > 59:
            return False
    return True


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description=(
            "Validate a native hosted-XNU acceptance record against the "
            "repository's Draft 2020-12 schema. This does not authenticate evidence."
        )
    )
    parser.add_argument("record", type=Path, help="record JSON to validate")
    args = parser.parse_args(argv)

    try:
        from jsonschema import Draft202012Validator, FormatChecker
        from jsonschema.exceptions import SchemaError
    except ImportError:
        print(
            "jsonschema is required; install python3-jsonschema (Debian/Ubuntu)",
            file=sys.stderr,
        )
        return 2

    try:
        schema = _load_json(SCHEMA_PATH)
        record = _load_json(args.record)
    except OSError as error:
        print(f"cannot read JSON input: {error}", file=sys.stderr)
        return 2
    except json.JSONDecodeError as error:
        print(f"invalid JSON: {error}", file=sys.stderr)
        return 2
    try:
        Draft202012Validator.check_schema(schema)
    except SchemaError as error:
        print(f"cannot validate with the native acceptance schema: {error}", file=sys.stderr)
        return 2

    format_checker = FormatChecker()
    # jsonschema intentionally treats format support as optional. Its base
    # install can omit the date-time checker, so register an RFC 3339 checker
    # when that optional implementation is unavailable.
    if "date-time" not in format_checker.checkers:
        format_checker.checks("date-time", raises=())(_is_rfc3339_date_time)
    validator = Draft202012Validator(schema, format_checker=format_checker)
    errors = sorted(
        validator.iter_errors(record),
        key=lambda error: (_json_pointer(error.absolute_path), error.message),
    )
    if errors:
        print(f"{args.record}: invalid native acceptance record:", file=sys.stderr)
        for error in errors:
            print(f"  {_json_pointer(error.absolute_path)}: {error.message}", file=sys.stderr)
        return 1

    print(
        "Record structure and JSON Schema formats are valid; "
        "evidence authenticity is not verified."
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
