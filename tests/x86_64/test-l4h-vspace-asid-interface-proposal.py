#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Validate the L4H dynamic VSpace/ASID interface proposal."""
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[2]
DOC = ROOT / "docs/x86_64-l4h-vspace-asid-interface-proposal.md"


def fail(message):
    print(f"L4H_VSPACE_ASID_INTERFACE_PROPOSAL_FAIL {message}")
    sys.exit(1)


def main():
    if not DOC.is_file():
        fail("proposal document is missing")
    text = DOC.read_text()
    required = [
        "docs-only, implementation-ready interface proposal",
        "69c0a8d24d2c0e6d830ff515b79f71c28baac9a9",
        "authorizes no implementation upstream",
        "does not change `CtlReq`",
        "does not freeze a stable ABI",
        "finite Linux process-VSpace pool remains prototype-only",
        "Upstream host/vmmgr interface",
        "Downstream provider wrapper",
        "not a valid ownership solution",
        "userspace-oriented",
        "struct l4h_ctl_req",
        "L4H_CTL_RESP_OFF` (2048)",
        "L4H_CTL_SYNC_OFF` (2040)",
        "L4H_CTL_TAKEN_OFF` is 4088",
        "newer request can take the place",
        "never arbitrary dom0 RAM",
        "unknown operations return `-ENOSYS`",
        "VSPACE_LEASE_INFO",
        "VSPACE_LEASE_CREATE",
        "VSPACE_LEASE_INSPECT",
        "VSPACE_LEASE_REVOKE",
        "VSPACE_LEASE_RELEASE",
        "capability discovery",
        "quota class",
        "`lease_id`",
        "`generation`",
        "owner_token",
        "revoke_token",
        "maximum frames or bytes",
        "maximum simultaneous mappings",
        "maximum page-table objects",
        "Capacity exhaustion returns `-ENOSPC`",
        "A stale generation",
        "exactly-once",
        "single kernel-mediated control transport owner",
        "`/dev/l4hctl` becomes a userspace frontend",
        "one global submission queue",
        "lease operations are non-replaceable once written",
        "existing non-lease operations must be classified",
        "legacy replaceable operation",
        "replaced request will never later write a response",
        "Replacement is never a valid way to cancel a lease operation",
        "mutating lease operations (`CREATE`, `REVOKE`, and `RELEASE`) are not caller-cancellable",
        "provider lease registry, not the thread",
        "ownerless lease",
        "no downstream fallback",
        "l4h_vspace_lease_create_resp_v1",
        "payload layout version, exactly 1",
        "payload size in bytes, exactly 80",
        "host-generated nonzero full 64-bit `owner_token`",
        "host-generated nonzero full 64-bit `revoke_token`",
        "fixed `vals` carry the identifiers and cleanup tokens",
        "fixed-token cleanup path",
        "root reference kind",
        "upstream extension offset",
        "upstream extension length",
        "revocation attempt number starting at 1",
        "same `(lease_id,generation,revoke_token,attempt)` repeats",
        "next monotonically increasing attempt number",
        "validates fixed `vals`",
        "ABSENT -> RESERVED -> REVOKING -> REVOKED -> RELEASING -> RELEASED",
        "`CONFIGURED` and `ACTIVE` are **provider-local execution states**",
        "must not report them as host facts",
        "not security against a malicious guest kernel module",
        "provider-private",
        "release-stores the next `seq`",
        "writes `taken`",
        "release-stores `done = seq`",
        "little-endian",
        "one usable process VSpace per vCPU",
        "neither an ASID pool nor raw ASID allocation authority is delegated",
        "fresh generation",
        "synchronous-empty-only revocation",
        "provider-assisted hierarchical verified revoke",
        "Transport replacement coexistence",
        "Completion ordering for long revoke",
        "Rollback partial failure ownership",
        "lease_create(request)",
        "lease_enter(handle, enter_spec)",
        "lease_stop(handle, stop_spec)",
        "lease_resume(handle)",
        "lease_inspect(handle)",
        "lease_destroy(handle, revoke_token)",
        "helper userspace process must not become the ownership boundary",
        "unknown-op `-ENOSYS` negative",
        "userspace `/dev/l4hctl` traffic and non-lease host operations queue through the same transport",
        "wait-cancellation/interruption safety",
        "acceptance of the single kernel-mediated control transport owner",
        "capacity exhaustion",
        "stale generation, wrong owner token, wrong revoke token",
        "no-starvation evidence",
        "quiescence evidence before memory withdrawal",
        "hard upstream gap and must fail closed",
        "No evidence may claim production readiness",
    ]
    for phrase in required:
        if phrase not in text:
            fail(f"missing required proposal phrase: {phrase!r}")
    forbidden = [
        "finite pool is sufficient for production",
        "production-ready",
        "stable ABI is frozen",
        "successfully executes XNU",
        "userspace helper owns the lease",
    ]
    for phrase in forbidden:
        if phrase in text:
            fail(f"overclaims support with phrase: {phrase!r}")
    print("L4H_VSPACE_ASID_INTERFACE_PROPOSAL_PASS")
    print("scope=docs-only,no-implementation,no-upstream-change,no-xnu")


if __name__ == "__main__":
    main()
