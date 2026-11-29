#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Validate host evidence from the lease-backed BootKC staging VM."""
import argparse
import re
import sys
from pathlib import Path

FIELD_RE = re.compile(r"LIXNU_BOOT_STAGE (lease_acquired|layout_validated|zero_init|staged|stage_failed|scrubbed|lease_released|validation_failed|lease_failed|small_control|alignment_negative)\b(.*)")
NEGATIVE_RE = re.compile(r"LIXNU_BOOT_STAGE negative_case name=([a-z0-9-]+)")
EXPECTED_NEGATIVES = [
    "bad-version", "overlap-destination", "overlap-source", "truncated",
    "digest-empty", "digest-short", "digest-wrong",
]


def fields(text):
    result = {}
    for item in text.split():
        if "=" in item:
            key, value = item.split("=", 1)
            result[key] = value
    return result


def fail(message):
    print(f"boot-reserve staging evidence invalid: {message}", file=sys.stderr)
    raise SystemExit(1)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path)
    parser.add_argument("mode", choices=["valid", "lease_failed", "validation_failed"])
    args = parser.parse_args()
    events = []
    small = []
    negative_markers = []
    unload_markers = []
    alignment_negative = False
    for index, line in enumerate(args.log.read_text(errors="replace").splitlines()):
        match = FIELD_RE.search(line)
        if match:
            kind, rest = match.groups()
            data = fields(rest)
            if kind == "small_control":
                small.append(data)
            elif kind == "alignment_negative":
                alignment_negative = True
            else:
                events.append((index, kind, data))
            continue
        marker = NEGATIVE_RE.search(line)
        if marker:
            negative_markers.append((index, marker.group(1)))
        if "LIXNU_BOOT_STAGE unload_ordered" in line:
            unload_markers.append(index)

    if args.mode == "lease_failed":
        if len(events) not in (1, 2) or any(kind != "lease_failed" or data.get("error") != "-19" for _, kind, data in events):
            fail("missing distinct -ENODEV lease failure")
        return

    if args.mode == "validation_failed":
        kinds = [kind for _, kind, _ in events]
        unit = ["lease_acquired", "validation_failed", "lease_released"]
        if kinds not in (unit, unit + unit):
            fail(f"unexpected validation-failure sequence {kinds}")
        for offset in range(0, len(events), 3):
            lease = events[offset][2]
            failure = events[offset + 1][2]
            release = events[offset + 2][2]
            if failure.get("error") != "-34" or failure.get("pa") != lease.get("pa") or failure.get("generation") != lease.get("generation"):
                fail("validation failure is not tied to the acquired lease")
            if release.get("pa") != lease.get("pa") or release.get("generation") != lease.get("generation"):
                fail("release after validation failure does not match generation")
        return

    if len(small) != 1 or small[0].get("result") != "pass":
        fail("missing small-allocation control")
    if not alignment_negative:
        fail("missing synthetic misaligned-lease refusal")
    if [name for _, name in negative_markers] != EXPECTED_NEGATIVES:
        fail("missing or misordered negative-case markers")

    transactions = []
    current = None
    for index, kind, data in events:
        if kind == "lease_acquired":
            if current is not None:
                fail("lease acquisition before prior release")
            current = {"index": index, "lease": data, "events": []}
        elif current is None:
            fail(f"{kind} without an active lease")
        elif kind == "lease_released":
            current["events"].append((index, kind, data))
            transactions.append(current)
            current = None
        else:
            current["events"].append((index, kind, data))
    if current is not None:
        fail("lease without release")

    positive_whole = positive_manifest = 0
    negative_counts = {name: 0 for name in EXPECTED_NEGATIVES}
    generations = []
    pas = set()
    for txn in transactions:
        lease = txn["lease"]
        pa, generation = lease.get("pa"), lease.get("generation")
        if not pa or not generation:
            fail("transaction missing physical address or generation")
        generations.append(int(generation))
        pas.add(pa)
        kinds = [kind for _, kind, _ in txn["events"]]
        for _, kind, data in txn["events"]:
            if data.get("pa") != pa or data.get("generation") != generation:
                fail(f"{kind} is not tied to pa={pa} generation={generation}")
        if txn["events"][0][1] != "layout_validated" or txn["events"][1][2].get("state") != "zeroed":
            fail("layout was not validated before explicit zero-initialization")
        if kinds == ["layout_validated", "zero_init", "staged", "scrubbed", "lease_released"]:
            staged = txn["events"][2][2]
            if staged.get("mode") == "whole":
                positive_whole += 1
            elif staged.get("mode") == "manifest" and int(staged.get("entries", "0")) > 0:
                positive_manifest += 1
            else:
                fail("unknown positive staging mode")
        elif kinds == ["layout_validated", "zero_init", "stage_failed", "lease_released"]:
            failed = txn["events"][2][2]
            if failed.get("written") != "0" or failed.get("error") != "-22":
                fail("negative staging case was not pre-write/fail-closed")
            marker = None
            for marker_index, marker_name in negative_markers:
                if marker_index < txn["index"]:
                    marker = marker_name
                else:
                    break
            if marker not in negative_counts:
                fail("negative transaction is not associated with a case marker")
            negative_counts[marker] += 1
        else:
            fail(f"unexpected transaction sequence {kinds}")
    negative = sum(negative_counts.values())
    if positive_whole != 1 or positive_manifest != 2 or negative < len(EXPECTED_NEGATIVES):
        fail(f"unexpected counts whole={positive_whole} manifest={positive_manifest} negative={negative}")
    for name, count in negative_counts.items():
        if count not in (1, 2):
            fail(f"negative case {name} has unsupported attempt count {count}")
    if len(set(generations)) != len(generations) or generations != sorted(generations):
        fail("lease generations are not unique and monotonic")
    if len(pas) != 1:
        fail("transactions do not use the same reserved extent")
    if len(unload_markers) != 4:
        fail("missing unload ordering markers for four successful module loads")
    print(f"BOOT_RESERVE_STAGING_EVIDENCE pa={pas.pop()} transactions={len(transactions)} whole=1 manifest=2 negative_cases=7 attempts={negative}")


if __name__ == "__main__":
    main()
