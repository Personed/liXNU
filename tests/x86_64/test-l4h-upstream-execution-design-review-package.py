#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Validate the future upstream-facing L4H execution design-review package."""
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[2]
DOC = ROOT / "docs/x86_64-l4h-upstream-execution-design-review-package.md"


def fail(message):
    print(f"L4H_UPSTREAM_EXECUTION_REVIEW_PACKAGE_FAIL {message}")
    sys.exit(1)


def need(text, phrase, message):
    if phrase not in text:
        fail(message)


def main():
    if not DOC.is_file():
        fail("execution design-review package document is missing")
    text = DOC.read_text()
    required = [
        "docs-only internal package",
        "Package status: draft for design review preparation, revision 1, dated 2026-11-29",
        "contingent on the outcome of [`losfair/l4h#272`](https://github.com/losfair/l4h/issues/272)",
        "does not presume acceptance",
        "is not a public follow-up",
        "has not been submitted externally",
        "must not be posted as part of #272",
        "## Future upstream-facing draft (copyable text)",
        "Design: foreign-domain execution, event, fault, and timer ownership boundaries",
        "Operation names and state names here are semantic sketches, not a proposed stable ABI",
        "intentionally separate from the dynamic foreign-domain VSpace/ASID lease design review",
        "lease design review in [`losfair/l4h#272`](https://github.com/losfair/l4h/issues/272)",
        "treated as pre-approved",
        "`l4h_user_run()`/`l4h_user_run_ex()`",
        "finite foreign-event mask and cooperative owner bytes exist only in the downstream experimental overlay",
        "`l4h_timer_arm()` programs one shared per-vCPU deadline",
        "**Upstream-only ownership**",
        "**Future provider kernel-mediated ownership**",
        "**Downstream supervisor/harness ownership**",
        "must not receive raw scheduling, endpoint, notification, or TCB authority",
        "Foreign-event ownership design questions",
        "distinguished from Linux scheduler IPIs",
        "loss, coalescing, ordering, and overflow rules",
        "no domain consumer is active",
        "cross-vCPU signaling",
        "drain-before-unregister",
        "Scheduling ownership design questions",
        "TCB/scheduling-context/vCPU binding",
        "priority, budget, policy, migration",
        "no raw scheduling primitive exposed",
        "Fault-endpoint ownership design questions",
        "endpoint badges/epochs scoped to exactly one execution-context generation",
        "reply/resume",
        "late fault after stop/cancel/destroy",
        "Enter/stop/resume/quiescence and memory ordering",
        "ABSENT -> CREATED -> CONFIGURED -> ENTERABLE -> RUNNING",
        "activation, stop, quiescence, and failure quorum",
        "close the generation to new enter/resume/event/timer operations",
        "only then unmap, protect, revoke, or release memory",
        "Timer dependency boundary",
        "does not propose or resolve timer multiplexing",
        "must not treat the shared per-vCPU `l4h_timer_arm()` deadline as private foreign timer ownership",
        "Downstream validation-only evidence and limitations",
        "liXNU, the downstream Linux-hosted XNU compatibility project",
        "`xapic-nopcid` harness kernel variant, three dom0 vCPUs, and QEMU TCG",
        "aggregate activation rollback",
        "aggregate multi-context quorum",
        "inactive foreign-event retention/coalescing",
        "hostcall cancel callback-before-cleanup ordering",
        "queued fault cancel/destroy",
        "concurrent stop/resume/destroy serialization",
        "finite foreign notification bits and cooperative owner bytes are not secure production event ownership",
        "That overlay is not an upstream interface or upstream acceptance",
        "Downstream references (all validation-only, not production evidence)",
        "https://github.com/Personed/liXNU/blob/main/docs/x86_64-l4h-execution-ownership-contract.md",
        "https://github.com/Personed/liXNU/blob/main/docs/x86_64-l4h-execution-ownership-hardening.md",
        "https://github.com/Personed/liXNU/blob/main/docs/x86_64-l4h-foreign-domain-probe.md",
        "does not provide production inactive-domain wakeup",
        "not a production multi-context scheduler",
        "not a production hostcall ABI",
        "not proof of every late-fault race",
        "not production concurrent scheduling",
        "not foreign timer multiplexing",
        "no XNU execution, stable ABI, production readiness, or physical-host support is established",
        "Minimum acceptance criteria before implementation",
        "production event representation, attribution, capacity",
        "scheduling policy classes",
        "fault endpoint/reply lifecycle",
        "exact ordering that proves quiescence before memory revoke/release",
        "separate timer-multiplexing design",
        "Required evidence for any later implementation",
        "no leaked TCB/SC/endpoint/reply/notification/event/timer/capability/slot",
        "## LiXNU-local readiness snapshot (2026-11-29)",
        "`losfair/l4h#272` was open with zero comments",
        "must not be treated as a public follow-up",
        "## LiXNU-local use checklist",
        "read and analyze every upstream response to `losfair/l4h#272`",
        "obtain separate explicit owner approval before posting publicly",
        "## LiXNU-local boundary",
        "does not authorize public replies or external submission",
    ]
    for phrase in required:
        need(text, phrase, f"package missing required phrase: {phrase}")

    forbidden = [
        "safe for production",
        "production-ready",
        "submit this now",
        "upstream accepted #272",
        "public follow-up has been submitted",
    ]
    for phrase in forbidden:
        if phrase in text:
            fail(f"overclaiming phrase present: {phrase}")

    if text.count("```") % 2:
        fail("unbalanced fenced code blocks")
    headings = [
        "## Future upstream-facing draft (copyable text)",
        "## LiXNU-local readiness snapshot (2026-11-29)",
        "## LiXNU-local use checklist",
        "## LiXNU-local boundary",
    ]
    lines = text.splitlines(keepends=True)
    line_offsets = []
    offset = 0
    for line in lines:
        line_offsets.append(offset)
        offset += len(line)
    positions = []
    for heading in headings:
        matches = [n for n, line in enumerate(lines) if line.rstrip("\n") == heading]
        if len(matches) != 1:
            fail(f"structural heading must appear exactly once ({len(matches)} occurrences): {heading}")
        positions.append(line_offsets[matches[0]])
    if positions != sorted(positions):
        fail("copyable draft, readiness snapshot, checklist, and boundary are out of order")
    copyable = text[positions[0]:positions[1]]
    checklist = text[positions[2]:positions[3]]
    checklist_phrases = [
        "read and analyze every upstream response to `losfair/l4h#272`",
        "decide whether execution/events/fault/timer ownership remains relevant",
        "split or narrow this draft if upstream asks for a smaller first design question",
        "keep VSpace/ASID memory ownership and execution ownership as separate review requests",
        "obtain separate explicit owner approval before posting publicly",
        "do not reply publicly to upstream comments from this package alone",
    ]
    for phrase in checklist_phrases:
        need(checklist, phrase, f"local use checklist missing required phrase: {phrase}")
        if phrase in copyable:
            fail(f"local checklist content is inside the copyable upstream draft: {phrase}")
    need(copyable, "Design: foreign-domain execution, event, fault, and timer ownership boundaries", "copyable draft lost the future proposal title")
    need(copyable, "### Minimum acceptance criteria before implementation", "copyable draft lost acceptance criteria")
    for local in headings[1:]:
        if local in copyable:
            fail("local submission material is inside the copyable upstream draft")
    for phrase in [
        "finite foreign notification bits and cooperative owner bytes are not secure production event ownership",
        "does not provide production inactive-domain wakeup",
        "not a production multi-context scheduler",
        "not a production hostcall ABI",
        "not proof of every late-fault race",
        "not production concurrent scheduling",
        "not foreign timer multiplexing",
        "no XNU execution, stable ABI, production readiness, or physical-host support is established",
    ]:
        need(copyable, phrase, f"copyable future upstream draft missing limitation: {phrase}")

    print("L4H_UPSTREAM_EXECUTION_REVIEW_PACKAGE_PASS")
    print("scope=docs-only,future-upstream-execution-review,no-external-submission,no-implementation,no-xnu")


if __name__ == "__main__":
    main()
