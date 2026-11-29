#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Validate the upstream-facing L4H design-review package."""
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[2]
DOC = ROOT / "docs/x86_64-l4h-upstream-design-review-package.md"


def fail(message):
    print(f"L4H_UPSTREAM_DESIGN_REVIEW_PACKAGE_FAIL {message}")
    sys.exit(1)


def need(text, phrase, message):
    if phrase not in text:
        fail(message)


def main():
    if not DOC.is_file():
        fail("design-review package document is missing")
    text = DOC.read_text()
    required = [
        "docs-only upstream-facing package",
        "Package status: draft for design review, revision 1, dated 2026-11-29",
        "Recommended destination, based on the 2026-11-29 readiness snapshot below: a **new GitHub design issue**",
        "GitHub Discussions was observed disabled on that date",
        "## Upstream-facing draft (copyable text)",
        "Draft for design review, revision 1, 2026-11-29",
        "reported an M1 proof of concept in which source-built aarch64 XNU code executed inside a stock Linux kernel",
        "`completed` in #200/#201 is only the GitHub issue state",
        "liXNU, the downstream Linux-hosted XNU compatibility project",
        "design decisions in separate follow-up areas",
        "test-harness controller",
        "## LiXNU-local submission readiness snapshot (2026-11-29)",
        "default `main` still resolves to pinned commit `69c0a8d24d2c0e6d830ff515b79f71c28baac9a9`",
        "GitHub Issues are enabled and GitHub Discussions are disabled",
        "no `CONTRIBUTING`, issue-template directory, or pull-request template was observed",
        "must be revalidated immediately before any public submission",
        "## LiXNU-local submission record (2026-11-29)",
        "https://github.com/losfair/l4h/issues/272",
        "The channel used was a new GitHub design issue",
        "read-only check after submission found the issue open with zero comments",
        "duplicate `### Title` and `### Status` labels were removed",
        "Markdown headings were promoted one level",
        "downstream validation-only references were added",
        "bounded validation PRs #302, #305, and #308",
        "no operation semantics, payload layout, ownership rule, acceptance criterion, evidence limitation, or technical design content was changed",
        "Monitoring rule: check upstream issue #272",
        "must first become read-only analysis inside liXNU",
        "Do not reply publicly or implement based on upstream comments",
        "separately approved by the owner",
        "does not authorize public replies, additional external submissions, or implementation",
        "## LiXNU-local submission checklist (not part of the upstream submission)",
        "new GitHub design issue preferred from the 2026-11-29 snapshot",
        "69c0a8d24d2c0e6d830ff515b79f71c28baac9a9",
        "no implementation upstream",
        "no stable ABI",
        "request-for-design-review draft",
        "Relationship to existing upstream design issues",
        "https://github.com/losfair/l4h/issues/200",
        "https://github.com/losfair/l4h/issues/201",
        "https://github.com/losfair/l4h/issues/134",
        "Design: macOS (vma2) guests on aarch64 l4h without EL2",
        "Design: XNU as a rump kernel inside Linux",
        "Design: pluggable network drivers outside the TCB",
        "The relationship is therefore contextual and stylistic",
        "should not be posted as an implementation PR",
        "Upstream-facing draft",
        "Design: dynamic foreign-domain VSpace/ASID leases",
        "Evidence and review posture",
        "design-first: decide ownership, transport, state, capacity, and rollback semantics",
        "Problem and objective",
        "finite set of process VSpaces",
        "must not become a production mechanism",
        "Scheduling, notifications, fault endpoints, and timer multiplexing are dependencies",
        "not being bundled into one diffuse implementation request",
        "struct l4h_ctl_req",
        "L4H_CTL_RESP_OFF` (2048)",
        "L4H_CTL_SYNC_OFF` (2040)",
        "L4H_CTL_TAKEN_OFF` is 4088",
        "unknown operations return `-ENOSYS`",
        "single kernel-mediated transport owner",
        "lease operations are non-replaceable once written",
        "if the host never publishes `done`",
        "transport-fatal upstream defect, not a terminal result",
        "must not reuse the `seq`",
        "terminal result",
        "mutating lease operations (`CREATE`, `REVOKE`, `RELEASE`) are not caller-cancellable",
        "provider lease registry",
        "`/dev/l4hctl` userspace becomes a frontend",
        "`VSPACE_LEASE_INFO`",
        "`VSPACE_LEASE_CREATE`",
        "`VSPACE_LEASE_INSPECT`",
        "`VSPACE_LEASE_REVOKE`",
        "`VSPACE_LEASE_RELEASE`",
        "capability discovery",
        "quota class",
        "`lease_id`",
        "`generation`",
        "`owner_token`",
        "`revoke_token`",
        "maximum frames or bytes",
        "maximum simultaneous mappings",
        "maximum page-table objects",
        "payload layout version, exactly 1",
        "payload size in bytes, exactly 80",
        "root reference kind",
        "provider-private root copy authorized",
        "upstream extension offset",
        "upstream extension length",
        "fixed-format `REVOKE` and `RELEASE` cleanup",
        "Capacity accounting must be independent of the finite Linux process-VSpace pool",
        "one usable process VSpace per vCPU",
        "ASID allocation authority is not delegated to the guest",
        "reuse is allowed only after `RELEASED`",
        "ABSENT -> RESERVED -> REVOKING -> REVOKED -> RELEASING -> RELEASED",
        "REVOKING -> FAILED -> REVOKING",
        "retry path for a failed revocation attempt",
        "`CONFIGURED` and `ACTIVE` are provider-local execution states",
        "release-stores the next `seq`",
        "writes `taken`",
        "release-stores `done = seq`",
        "Explicit upstream design questions",
        "synchronous-empty-only, hierarchical-verified, or both",
        "raw root capability always remain host-private",
        "rollback for every partial failure",
        "numeric operation assignment and ABI status are upstream decisions",
        "Execution/event/fault/timer dependencies, deliberately separated",
        "provider-mediated TCB/scheduling-context/vCPU binding",
        "inactive-domain wakeup",
        "late-fault drain",
        "foreign timer state",
        "memory revoke/release must not happen before execution quiescence",
        "Downstream validation-only evidence and limitations",
        "finite borrowed Linux process VSpaces are not dynamic production capacity",
        "not secure production event ownership",
        "does not provide production inactive-domain wakeup",
        "not a production multi-context scheduler",
        "not a production hostcall ABI",
        "not proof of every late-fault race",
        "not production concurrent scheduling",
        "not foreign timer multiplexing",
        "no XNU execution, stable ABI, production readiness, or physical-host support is established",
        "`L4H_REAL_RUNTIME_PROBE_PASS`",
        "`FDRT: aggregate multi-context quorum PASS`",
        "`FDRT: inactive foreign retention/coalescing PASS`",
        "`FDRT: hostcall cancel callback-before-cleanup PASS`",
        "`FDRT: queued fault cancel/destroy PASS`",
        "`FDRT: concurrent stop/resume/destroy PASS`",
        "Minimum acceptance criteria before implementation",
        "assigned operation numbers or an explicit alternate transport",
        "experimental/stable ABI status",
        "Required evidence for any later implementation",
        "stale generation, wrong owner token, wrong revoke token",
        "interrupted waiters for mutating operations",
        "LiXNU-local submission checklist",
        "revalidate the exact titles, open/closed state, URLs, and continued relevance",
        "coordinator approval of the exact upstream-facing text",
        "choose or reconfirm one channel",
        "obtain separate explicit approval before posting publicly",
    ]
    for phrase in required:
        need(text, phrase, f"package missing required phrase: {phrase}")

    forbidden = [
        "safe for production",
        "production-ready",
        "submit this now",
        "finite pool is production capacity",
    ]
    for phrase in forbidden:
        if phrase in text:
            fail(f"overclaiming phrase present: {phrase}")

    if text.count("```") % 2:
        fail("unbalanced fenced code blocks")
    headings = [
        "## Upstream-facing draft (copyable text)",
        "## LiXNU-local submission readiness snapshot (2026-11-29)",
        "## LiXNU-local submission record (2026-11-29)",
        "## LiXNU-local submission checklist (not part of the upstream submission)",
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
    record = text[positions[2]:positions[3]]
    record_phrases = [
        "https://github.com/losfair/l4h/issues/272",
        "The channel used was a new GitHub design issue",
        "read-only check after submission found the issue open with zero comments",
        "duplicate `### Title` and `### Status` labels were removed",
        "Markdown headings were promoted one level",
        "downstream validation-only references were added",
        "bounded validation PRs #302, #305, and #308",
        "no operation semantics, payload layout, ownership rule, acceptance criterion, evidence limitation, or technical design content was changed",
        "Monitoring rule: check upstream issue #272",
        "must first become read-only analysis inside liXNU",
        "Do not reply publicly or implement based on upstream comments",
    ]
    for phrase in record_phrases:
        need(record, phrase, f"submission record missing required phrase: {phrase}")
        if phrase in copyable:
            fail(f"submission record content is inside the copyable upstream draft: {phrase}")
    need(copyable, "Design: dynamic foreign-domain VSpace/ASID leases", "copyable draft lost the upstream proposal title")
    need(copyable, "### Minimum acceptance criteria before implementation", "copyable draft lost acceptance criteria")
    for local in headings[1:]:
        if local in copyable:
            fail("local submission material is inside the copyable upstream draft")
    for phrase in [
        "finite borrowed Linux process VSpaces are not dynamic production capacity",
        "does not provide production inactive-domain wakeup",
        "not a production multi-context scheduler",
        "not a production hostcall ABI",
        "not proof of every late-fault race",
        "not production concurrent scheduling",
        "not foreign timer multiplexing",
        "no XNU execution, stable ABI, production readiness, or physical-host support is established",
    ]:
        need(copyable, phrase, f"copyable upstream draft missing limitation: {phrase}")

    print("L4H_UPSTREAM_DESIGN_REVIEW_PACKAGE_PASS")
    print("scope=docs-only,upstream-submission-record,no-public-response,no-implementation,no-xnu")


if __name__ == "__main__":
    main()
