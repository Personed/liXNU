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
from datetime import datetime, timedelta, timezone
from pathlib import Path
from typing import Any


REPO_ROOT = Path(__file__).resolve().parents[2]
SCHEMA_PATH = REPO_ROOT / "docs/x86_64-native-acceptance-record-v1.schema.json"
_RFC3339_DATE_TIME = re.compile(
    r"^(?P<year>[0-9]{4})-(?P<month>[0-9]{2})-(?P<day>[0-9]{2})T"
    r"(?P<hour>[0-9]{2}):(?P<minute>[0-9]{2}):(?P<second>[0-9]{2})"
    r"(?:\.(?P<fraction>[0-9]+))?"
    r"(?P<zone>Z|[+-][0-9]{2}:[0-9]{2})$"
)
_POSITIVE_LEAP_SECOND_UTC_DAYS = frozenset(
    {
        "1972-06-30",
        "1972-12-31",
        "1973-12-31",
        "1974-12-31",
        "1975-12-31",
        "1976-12-31",
        "1977-12-31",
        "1978-12-31",
        "1979-12-31",
        "1981-06-30",
        "1982-06-30",
        "1983-06-30",
        "1985-06-30",
        "1987-12-31",
        "1989-12-31",
        "1990-12-31",
        "1992-06-30",
        "1993-06-30",
        "1994-06-30",
        "1995-12-31",
        "1997-06-30",
        "1998-12-31",
        "2005-12-31",
        "2008-12-31",
        "2012-06-30",
        "2015-06-30",
        "2016-12-31",
    }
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
        hour = int(parts["hour"])
        minute = int(parts["minute"])
        second = int(parts["second"])
        if hour > 23 or minute > 59 or second > 60:
            return False

        zone = parts["zone"]
        if zone == "Z":
            offset = timedelta(0)
        else:
            offset_hour = int(zone[1:3])
            offset_minute = int(zone[4:6])
            if offset_hour > 23 or offset_minute > 59:
                return False
            offset = timedelta(hours=offset_hour, minutes=offset_minute)
            if zone[0] == "-":
                offset = -offset

        # datetime checks the calendar date and normal time fields. A leap
        # second is represented by checking the preceding second in UTC.
        local = datetime(
            int(parts["year"]),
            int(parts["month"]),
            int(parts["day"]),
            hour,
            minute,
            min(second, 59),
            tzinfo=timezone(offset),
        )
        if second == 60:
            utc = local.astimezone(timezone.utc)
            # RFC 3339 §5.7 reserves :60 for an announced positive leap
            # second. This list is current through 2016-12-31; update it if
            # a later leap second is announced. Offsets are normalized first.
            if (
                utc.date().isoformat() not in _POSITIVE_LEAP_SECOND_UTC_DAYS
                or (utc.hour, utc.minute, utc.second) != (23, 59, 59)
            ):
                return False
    except (OverflowError, ValueError):
        return False
    return True


def main(
    argv: list[str] | None = None,
    *,
    jsonschema_module: Any | None = None,
    force_date_time_fallback: bool = False,
) -> int:
    parser = argparse.ArgumentParser(
        description=(
            "Validate a native hosted-XNU acceptance record against the "
            "repository's Draft 2020-12 schema. This does not authenticate evidence."
        )
    )
    parser.add_argument("record", type=Path, help="record JSON to validate")
    args = parser.parse_args(argv)

    if jsonschema_module is None:
        try:
            import jsonschema as jsonschema_module
        except ImportError:
            jsonschema_module = None
    if jsonschema_module is None:
        print(
            "jsonschema is not installed; install python3-jsonschema (Debian/Ubuntu) "
            "or see the runbook for an isolated compatible version",
            file=sys.stderr,
        )
        return 2

    Draft202012Validator = getattr(jsonschema_module, "Draft202012Validator", None)
    FormatChecker = getattr(jsonschema_module, "FormatChecker", None)
    if Draft202012Validator is None or FormatChecker is None:
        version = getattr(jsonschema_module, "__version__", "unknown")
        print(
            f"jsonschema {version} is installed but does not support Draft 2020-12; "
            "install jsonschema>=4.18,<5 in an isolated virtual environment "
            "(see the native acceptance runbook)",
            file=sys.stderr,
        )
        return 2

    try:
        from jsonschema.exceptions import SchemaError
    except ImportError as error:
        print(f"cannot import jsonschema validation support: {error}", file=sys.stderr)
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
    # Keep test control isolated to this checker instance. Tests remove the
    # optional implementation to exercise the local RFC 3339 fallback.
    format_checker.checkers = format_checker.checkers.copy()
    if force_date_time_fallback:
        format_checker.checkers.pop("date-time", None)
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
