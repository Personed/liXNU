#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Validate host evidence from the lease-backed BootKC staging VM."""
import argparse
import re
import sys
from pathlib import Path

LEASE_RE = re.compile(r"LIXNU_BOOT_STAGE lease_acquired pa=(0x[0-9a-f]+) generation=(\d+)")
FIELD_RE = re.compile(r"LIXNU_BOOT_STAGE (lease_acquired|zero_init|staged|stage_failed|scrubbed|lease_released|validation_failed|lease_failed|small_control|alignment_negative)\b(.*)")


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
    alignment_negative = False
    unload_markers = []
    for line in args.log.read_text(errors="replace").splitlines():
        match = FIELD_RE.search(line)
        if match:
            kind, rest = match.groups()
            data = fields(rest)
            if kind == "small_control":
                small.append(data)
            elif kind == "alignment_negative":
                alignment_negative = True
            else:
                events.append((kind, data))
        if "LIXNU_BOOT_STAGE unload_ordered" in line:
            unload_markers.append(line)

    if args.mode == "lease_failed":
        if len(events) != 1 or events[0][0] != "lease_failed" or events[0][1].get("error") != "-19":
            fail("missing distinct -ENODEV lease failure")
        return

    if args.mode == "validation_failed":
        kinds = [kind for kind, _ in events]
        if kinds != ["lease_acquired", "validation_failed", "lease_released"]:
            fail(f"unexpected validation-failure sequence {kinds}")
        lease = events[0][1]
        if events[1][1].get("error") != "-34" or events[1][1].get("pa") != lease.get("pa") or events[1][1].get("generation") != lease.get("generation"):
            fail("validation failure is not tied to the acquired lease")
        if events[2][1].get("pa") != lease.get("pa") or events[2][1].get("generation") != lease.get("generation"):
            fail("release after validation failure does not match generation")
        return

    if len(small) != 1 or small[0].get("result") != "pass":
        fail("missing small-allocation control")
    if not alignment_negative:
        fail("missing synthetic misaligned-lease refusal")

    transactions = []
    current = None
    for kind, data in events:
        if kind == "lease_acquired":
            if current is not None:
                fail("lease acquisition before prior release")
            current = {"lease": data, "events": []}
        elif current is None:
            fail(f"{kind} without an active lease")
        elif kind == "lease_released":
            current["events"].append((kind, data))
            transactions.append(current)
            current = None
        else:
            current["events"].append((kind, data))
    if current is not None:
        fail("lease without release")

    positive_whole = positive_manifest = negative = 0
    generations = []
    pas = set()
    for txn in transactions:
        lease = txn["lease"]
        pa, generation = lease.get("pa"), lease.get("generation")
        if not pa or not generation:
            fail("transaction missing physical address or generation")
        generations.append(int(generation))
        pas.add(pa)
        kinds = [kind for kind, _ in txn["events"]]
        for kind, data in txn["events"]:
            if data.get("pa") != pa or data.get("generation") != generation:
                fail(f"{kind} is not tied to pa={pa} generation={generation}")
        if kinds == ["zero_init", "staged", "scrubbed", "lease_released"]:
            staged = txn["events"][1][1]
            if staged.get("mode") == "whole":
                positive_whole += 1
            elif staged.get("mode") == "manifest" and int(staged.get("entries", "0")) > 0:
                positive_manifest += 1
            else:
                fail("unknown positive staging mode")
        elif kinds == ["zero_init", "stage_failed", "lease_released"]:
            failed = txn["events"][1][1]
            if failed.get("written") != "0" or failed.get("error") != "-22":
                fail("negative staging case was not pre-write/fail-closed")
            negative += 1
        else:
            fail(f"unexpected transaction sequence {kinds}")
    if positive_whole != 1 or positive_manifest != 2 or negative != 7:
        fail(f"unexpected counts whole={positive_whole} manifest={positive_manifest} negative={negative}")
    if len(set(generations)) != len(generations) or generations != sorted(generations):
        fail("lease generations are not unique and monotonic")
    if len(pas) != 1:
        fail("transactions do not use the same reserved extent")
    if len(unload_markers) != 4:
        fail("missing unload ordering markers for four successful module loads")
    print(f"BOOT_RESERVE_STAGING_EVIDENCE pa={pas.pop()} transactions={len(transactions)} whole=1 manifest=2 negatives=7")


if __name__ == "__main__":
    main()
