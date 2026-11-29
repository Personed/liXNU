#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Validate the L4H VSpace/ASID lease contract."""
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[2]
DOC = ROOT / "docs/x86_64-l4h-vspace-asid-lease-contract.md"


def fail(message):
    print(f"L4H_VSPACE_ASID_LEASE_CONTRACT_FAIL {message}")
    sys.exit(1)


def main():
    if not DOC.is_file():
        fail("contract document is missing")
    text = DOC.read_text()
    required = [
        "validation-only contract",
        "authorizes no implementation",
        "upstream/provider/host change",
        "no retypeable VSpace/PML4 root object type",
        "L4H_SLOT_VSPACE_POOL",
        "l4h_vspace_get()",
        "l4h_vspace_put()",
        "sufficient only for a bounded prototype lease",
        "not sufficient",
        "upstream-reviewed host/vmmgr-mediated interface",
        "{lease_id, generation, owner_token, revoke_token, quota_class}",
        "downstream prototype lease manager",
        "future upstream provider wrapper",
        "must not be conflated",
        "future upstream/provider design the raw root cptr is provider-private",
        "scoped non-security reference",
        "use of the scoped root after teardown",
        "not capability security against a malicious guest-kernel module",
        "lease_create(request) -> handle",
        "lease_enter(handle, enter_spec)",
        "lease_stop(handle, stop_spec)",
        "lease_resume(handle)",
        "lease_inspect(handle) -> state",
        "lease_destroy(handle, revoke_token)",
        "map, unmap, protect, flush",
        "EMPTY -> RESERVED -> CONFIGURED -> ENTERABLE -> RUNNING -> STOPPED -> TEARDOWN -> RELEASED",
        "aggregate lease state, not proof that the domain has only one execution context",
        "Each execution context must have its own state",
        "active_execution_contexts` to one per lease",
        "Production multi-vCPU or multi-thread domains require per-context quorum rules",
        "depend externally on execution scheduling/notification/fault/timer ownership",
        "production scheduling/priority control, production event multiplexing",
        "scheduling-context binding, notification routing, fault-endpoint ownership, timer multiplexing/deadline ownership",
        "FAULTED` is a stop substate",
        "maximum VSpace roots, page-table objects, frames, mappings",
        "never starve the per-vCPU Linux reserve",
        "Capacity exhaustion is a first-class negative result",
        "Synchronous-proof teardown",
        "Hierarchical revoke",
        "production/upstream-wrapper mode",
        "bounded prototype must use synchronous-proof teardown",
        "Revoking capabilities is not proof",
        "double destroy",
        "bounded fault mediation",
        "post-fault completion marker",
        "fatal synchronous exception must stop the domain without stopping Linux",
        "Two independent domains",
        "Repeated create/enter/stop/destroy cycles",
        "Failure injection at each bounded stage",
        "Stale generation, wrong owner token, wrong revoke token",
        "TLB/VSpace flush behavior",
        "No leaked root/ASID/frame/page-table/capability/slot",
        "does not define a stable public ABI",
        "does not authorize implementation in this lane",
    ]
    for phrase in required:
        if phrase not in text:
            fail(f"missing required contract phrase: {phrase!r}")
    forbidden = ["production-ready", "stable ABI is defined", "successfully executes XNU"]
    for phrase in forbidden:
        if phrase in text:
            fail(f"overclaims support with phrase: {phrase!r}")
    print("L4H_VSPACE_ASID_LEASE_CONTRACT_PASS")
    print("scope=docs-only,no-implementation,no-upstream-change,no-xnu")


if __name__ == "__main__":
    main()
