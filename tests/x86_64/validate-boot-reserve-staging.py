#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Validate host evidence from the lease-backed BootKC staging VM."""
import argparse
import re
import sys
from pathlib import Path

FIELD_RE = re.compile(r"LIXNU_BOOT_STAGE (lease_acquired|layout_validated|zero_init|zero_init_failed|staged|stage_failed|refusal_checked|scrubbed|lease_released|validation_failed|lease_failed|small_control|alignment_negative|scrub_failed|lease_quarantined)\b(.*)")
NEGATIVE_RE = re.compile(r"LIXNU_BOOT_STAGE negative_case name=([a-z0-9-]+)")
PTE_REUSE_RE = re.compile(r"LIXNU_BOOT_STAGE pte_reuse_case name=after-quarantine")
ZERO_INIT_CASE_RE = re.compile(r"LIXNU_BOOT_STAGE zero_init_case name=readback-failure")
ZERO_INIT_REUSE_RE = re.compile(r"LIXNU_BOOT_STAGE zero_init_reuse_case name=after-quarantine")
PTE_RE = re.compile(r"LIXNU_BOOT_PTE (placement_validated|placement_negative|stale_generation|cleanup_fault|audit_pass|mappings_pass|byte_identity|mapping_negative|audit_negative|mutation_checked)\b(.*)")
SEED_RE = re.compile(r"LIXNU_BOOT_STAGE seed_prepared\b(.*)")
EXPECTED_PLACEMENT_NEGATIVES = [
    "boot-args", "memory-map", "handoff", "copy", "bootkc-image", "bootstrap", "outside-region",
]
EXPECTED_PLACEMENT_CONFLICTS = {
    "boot-args": "10", "memory-map": "11", "handoff": "3", "copy": "5",
    "bootkc-image": "9", "bootstrap": "8", "outside-region": "4294967295",
}
EXPECTED_MAPPING_NEGATIVES = [
    "wrong-write", "wrong-user", "wrong-nx", "wrong-pa", "absent", "noncanonical",
]
EXPECTED_AUDIT_NEGATIVES = [
    "malformed", "out-of-width", "out-of-owned", "unowned-low", "same-path-cycle", "partial-leaf-overlap", "work-limit",
]
EXPECTED_NEGATIVES = [
    "whole-digest-wrong", "bad-version", "overlap-destination", "overlap-source", "truncated",
    "digest-empty", "digest-short", "digest-wrong", "dirty-refusal",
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
    parser.add_argument("mode", choices=["valid", "lease_failed", "validation_failed", "zero_init_quarantine"])
    args = parser.parse_args()
    events = []
    small = []
    negative_markers = []
    unload_markers = []
    seed_unloads = []
    pte_events = []
    seed_events = []
    pte_reuse_marker = None
    zero_init_cases = []
    zero_init_reuse = []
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
        if PTE_REUSE_RE.search(line):
            pte_reuse_marker = index
        if ZERO_INIT_CASE_RE.search(line):
            zero_init_cases.append(index)
        if ZERO_INIT_REUSE_RE.search(line):
            zero_init_reuse.append(index)
        pte = PTE_RE.search(line)
        if pte:
            pte_events.append((index, pte.group(1), fields(pte.group(2))))
        seed = SEED_RE.search(line)
        if seed:
            seed_events.append((index, fields(seed.group(1))))
        if "LIXNU_BOOT_STAGE unload_ordered" in line:
            unload_markers.append(index)
            if "LIXNU_BOOT_STAGE unload_ordered mode=seed" in line:
                seed_unloads.append(index)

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

    if args.mode == "zero_init_quarantine":
        kinds = [kind for _, kind, _ in events]
        if kinds[:4] != ["lease_acquired", "layout_validated", "zero_init_failed", "lease_quarantined"]:
            fail(f"unexpected zero-initialization quarantine sequence {kinds}")
        pa = events[0][2].get("pa")
        generation = events[0][2].get("generation")
        if not pa or not generation or any(data.get("pa") != pa or data.get("generation") != generation
                                          for _, _, data in events[:4]):
            fail("zero-initialization failure and quarantine must identify the acquired lease")
        if events[2][2].get("error") != "-5" or events[3][2].get("reason") != "zero-init":
            fail("quarantine must follow an initial zero readback failure")
        if not (len(zero_init_cases) == len(zero_init_reuse) == 1
                and zero_init_cases[0] < events[0][0] < events[3][0] < zero_init_reuse[0]):
            fail("missing ordered zero-initialization failure and explicit reuse attempt markers")
        if any(kind != "lease_failed" or data.get("error") != "-16" for _, kind, data in events[4:]):
            fail("unexpected event after zero-initialization quarantine")
        if not any(index > zero_init_reuse[0] for index, _, _ in events[4:]):
            fail("missing -EBUSY after the explicit zero-initialization quarantine reuse attempt")
        print(f"BOOT_RESERVE_ZERO_INIT_QUARANTINE pa={pa} generation={generation} reuse=busy")
        return

    if len(small) != 1 or small[0].get("result") != "pass":
        fail("missing small-allocation control")
    if not alignment_negative:
        fail("missing synthetic misaligned-lease refusal")
    if [name for _, name in negative_markers] != EXPECTED_NEGATIVES:
        fail("missing or misordered negative-case markers")

    transactions = []
    current = None
    busy_lease_failure_indices = []
    for index, kind, data in events:
        if kind == "lease_acquired":
            if current is not None:
                fail("lease acquisition before prior release")
            current = {"index": index, "lease": data, "events": []}
        elif kind == "lease_failed":
            if data.get("error") != "-16":
                fail("unexpected lease failure inside the valid VM profile")
            busy_lease_failure_indices.append(index)
        elif current is None:
            fail(f"{kind} without an active lease")
        elif kind == "lease_released":
            current["events"].append((index, kind, data))
            transactions.append(current)
            current = None
        else:
            current["events"].append((index, kind, data))
    if current is not None:
        kinds = [kind for _, kind, _ in current["events"]]
        if kinds != ["layout_validated", "zero_init", "stage_failed", "scrub_failed", "lease_quarantined"]:
            fail("lease without release")
        current["quarantined"] = True
        transactions.append(current)

    positive_whole = positive_manifest = positive_pte = positive_seed = 0
    seed_cleanup_failures = 0
    seed_transactions = []
    seed_release = None
    pte_cleanup_failures = 0
    pte_transaction = None
    pte_cleanup_transactions = []
    negative_counts = {name: 0 for name in EXPECTED_NEGATIVES}
    last_negative_release = {}
    last_successful_acquire = {}
    pte_quarantine_transactions = []
    pte_quarantines = 0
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
        if kinds[:2] != ["layout_validated", "zero_init"] or txn["events"][1][2].get("state") != "zeroed":
            fail("layout was not validated before explicit zero-initialization")
        if txn.get("quarantined"):
            if kinds != ["layout_validated", "zero_init", "stage_failed", "scrub_failed", "lease_quarantined"]:
                fail("unexpected quarantined-transaction sequence")
            failed = txn["events"][2][2]
            scrub_failed = txn["events"][3][2]
            quarantined = txn["events"][4][2]
            if failed.get("mode") != "pte" or failed.get("written") != "1" or failed.get("error") != "-5":
                fail("quarantined PTE transaction has wrong stage failure")
            if scrub_failed.get("error") != "-5" or quarantined.get("reason") != "scrub":
                fail("quarantined PTE transaction is not tied to scrub verification failure")
            pte_quarantines += 1
            pte_quarantine_transactions.append(txn)
        elif kinds == ["layout_validated", "zero_init", "staged", "scrubbed", "lease_released"]:
            staged = txn["events"][2][2]
            if staged.get("mode") == "whole":
                positive_whole += 1
                last_successful_acquire["whole"] = txn["index"]
            elif staged.get("mode") == "manifest" and int(staged.get("entries", "0")) > 0:
                positive_manifest += 1
                last_successful_acquire["manifest"] = txn["index"]
            elif staged.get("mode") == "pte":
                positive_pte += 1
                pte_transaction = txn
            elif staged.get("mode") == "seed":
                positive_seed += 1
                seed_transactions.append(txn)
                last_successful_acquire["seed"] = txn["index"]
                seed_release = txn["events"][-1][0]
            else:
                fail("unknown positive staging mode")
        elif kinds == ["layout_validated", "zero_init", "stage_failed", "scrubbed", "lease_released"]:
            failed = txn["events"][2][2]
            if failed.get("written") != "1" or failed.get("error") != "-5":
                fail("post-write cleanup failure has wrong error or write state")
            if failed.get("mode") == "pte":
                pte_cleanup_failures += 1
                pte_cleanup_transactions.append(txn)
            elif failed.get("mode") == "seed":
                seed_cleanup_failures += 1
                seed_transactions.append(txn)
                last_negative_release["seed"] = txn["events"][-1][0]
            else:
                fail("unexpected post-write cleanup mode")
        elif kinds[:4] == ["layout_validated", "zero_init", "stage_failed", "refusal_checked"]:
            failed = txn["events"][2][2]
            checked = txn["events"][3][2]
            marker = None
            for marker_index, marker_name in negative_markers:
                if marker_index < txn["index"]:
                    marker = marker_name
                else:
                    break
            if marker not in negative_counts:
                fail("negative transaction is not associated with a case marker")
            mode = "whole" if marker == "whole-digest-wrong" else "manifest"
            if failed.get("written") != "0" or failed.get("mode") != mode:
                fail(f"wrong stage mode or write state for refusal {marker}")
            if marker == "dirty-refusal":
                if (failed.get("error") != "-5" or checked.get("state") != "dirty"
                        or kinds[4:] != ["scrubbed", "lease_released"]):
                    fail("injected dirty refusal was not detected and scrubbed before release")
            elif (failed.get("error") != "-22" or checked.get("state") != "unchanged"
                    or kinds[4:] != ["lease_released"]):
                fail(f"refusal {marker} lacks proof the lease stayed zero before release")
            negative_counts[marker] += 1
            last_negative_release[mode] = txn["events"][-1][0]
        else:
            fail(f"unexpected transaction sequence {kinds}")
    negative = sum(negative_counts.values())
    if positive_whole != 1 or positive_manifest != 2 or positive_pte != 1 or pte_cleanup_failures not in (1, 2) or pte_quarantines != 1 or negative < len(EXPECTED_NEGATIVES):
        fail(f"unexpected counts whole={positive_whole} manifest={positive_manifest} pte={positive_pte} pte_cleanup={pte_cleanup_failures} quarantined={pte_quarantines} negative={negative}")
    if positive_seed != 1 or seed_cleanup_failures not in (1, 2) or len(seed_events) != len(seed_transactions):
        fail("missing hosted seed preparation or post-write cleanup transaction")
    for (index, prepared), txn in zip(seed_events, seed_transactions):
        lease = txn["lease"]
        if (not txn["events"][1][0] < index < txn["events"][2][0]
                or prepared.get("bytes") != "256"
                or prepared.get("rng_draws") != "1"
                or any(prepared.get(key) != lease[key] for key in ("pa", "generation"))):
            fail("expected one 256-byte RNG draw on the active, initialized lease")
    for name, count in negative_counts.items():
        if count not in (1, 2):
            fail(f"negative case {name} has unsupported attempt count {count}")
    for mode, release in last_negative_release.items():
        if last_successful_acquire.get(mode, -1) <= release:
            fail(f"missing successful {mode} retry after refusal and release")
    if len(set(generations)) != len(generations) or generations != sorted(generations):
        fail("lease generations are not unique and monotonic")
    if len(pas) != 1:
        fail("transactions do not use the same reserved extent")
    if len(unload_markers) != 6:
        fail("missing unload ordering markers for six successful module loads")
    if len(seed_unloads) != 1 or seed_release is None or seed_unloads[0] <= seed_release:
        fail("seed module unload did not follow the positive lease release")
    if pte_reuse_marker is None or not any(index > pte_reuse_marker for index in busy_lease_failure_indices):
        fail("missing explicit post-quarantine lease reuse refusal")
    pte_ranges = []
    if pte_transaction is None or not pte_cleanup_transactions:
        fail("missing synthetic-PTE positive or cleanup transaction")
    for txn in [pte_transaction] + pte_cleanup_transactions + pte_quarantine_transactions:
        pte_ranges.append((txn["index"], txn["events"][-1][0], txn))
    scoped_by_transaction = {}
    for index, kind, data in pte_events:
        owner = None
        for start_index, end_index, txn in pte_ranges:
            if start_index < index < end_index:
                owner = txn
                break
        if owner is None:
            fail("synthetic-PTE evidence is outside its lease transactions")
        if data.get("pa") and data.get("pa") != owner["lease"].get("pa"):
            fail(f"PTE {kind} is not tied to the lease physical address")
        if data.get("generation") and data.get("generation") != owner["lease"].get("generation"):
            fail(f"PTE {kind} is not tied to the lease generation")
        scoped_by_transaction.setdefault(id(owner), []).append((kind, data))

    def by_kind(events, kind):
        return [data for event_kind, data in events if event_kind == kind]

    positive_events = scoped_by_transaction.get(id(pte_transaction), [])
    if len(by_kind(positive_events, "placement_validated")) != 1 or len(by_kind(positive_events, "audit_pass")) != 1:
        fail("positive PTE transaction missing placement/audit evidence")
    if len(by_kind(positive_events, "stale_generation")) != 1 or by_kind(positive_events, "stale_generation")[0].get("result") != "refused":
        fail("positive PTE transaction missing exact-generation stale-release refusal")
    if len(by_kind(positive_events, "mappings_pass")) != 1:
        fail("positive PTE transaction missing mapping evidence")
    if len(by_kind(positive_events, "byte_identity")) != 1 or by_kind(positive_events, "byte_identity")[0].get("wrong_bytes") != "distinct_from_permissions":
        fail("missing byte-identity versus permission separation")
    if len(by_kind(positive_events, "mutation_checked")) != 1 or by_kind(positive_events, "mutation_checked")[0].get("final_audit") != "pass":
        fail("missing final mutation/re-audit evidence")
    placement_negatives = by_kind(positive_events, "placement_negative")
    if [item.get("name") for item in placement_negatives] != EXPECTED_PLACEMENT_NEGATIVES:
        fail("missing or misordered positive PTE placement negatives")
    for item in placement_negatives:
        if item.get("conflict") != EXPECTED_PLACEMENT_CONFLICTS[item["name"]]:
            fail(f"wrong placement conflict object for {item['name']}")
    if [item.get("name") for item in by_kind(positive_events, "mapping_negative")] != EXPECTED_MAPPING_NEGATIVES:
        fail("missing or misordered PTE mapping negatives")
    if [item.get("name") for item in by_kind(positive_events, "audit_negative")] != EXPECTED_AUDIT_NEGATIVES:
        fail("missing or misordered PTE audit negatives")

    for cleanup_txn in pte_cleanup_transactions + pte_quarantine_transactions:
        cleanup_events = scoped_by_transaction.get(id(cleanup_txn), [])
        if len(by_kind(cleanup_events, "placement_validated")) != 1 or len(by_kind(cleanup_events, "audit_pass")) != 1:
            fail("cleanup PTE transaction missing placement/audit evidence")
        if len(by_kind(cleanup_events, "stale_generation")) != 1 or by_kind(cleanup_events, "stale_generation")[0].get("result") != "refused":
            fail("cleanup PTE transaction missing exact-generation stale-release refusal")
        if len(by_kind(cleanup_events, "cleanup_fault")) != 1 or by_kind(cleanup_events, "cleanup_fault")[0].get("stage") != "after-table-write":
            fail("missing deterministic post-write cleanup fault")
        cleanup_placement = by_kind(cleanup_events, "placement_negative")
        if [item.get("name") for item in cleanup_placement] != EXPECTED_PLACEMENT_NEGATIVES:
            fail("missing or misordered cleanup PTE placement negatives")
        for item in cleanup_placement:
            if item.get("conflict") != EXPECTED_PLACEMENT_CONFLICTS[item["name"]]:
                fail(f"wrong cleanup placement conflict object for {item['name']}")
        for kind in ("mappings_pass", "byte_identity", "mapping_negative", "audit_negative", "mutation_checked"):
            if by_kind(cleanup_events, kind):
                fail(f"cleanup PTE transaction unexpectedly contains {kind}")
    print(f"BOOT_RESERVE_STAGING_EVIDENCE pa={pas.pop()} transactions={len(transactions)} whole=1 pte=1 manifest=2 seed=1 seed_cleanup={seed_cleanup_failures} negative_cases={len(EXPECTED_NEGATIVES)} attempts={negative} quarantined={pte_quarantines}")


if __name__ == "__main__":
    main()
