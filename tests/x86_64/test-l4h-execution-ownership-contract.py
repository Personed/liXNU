#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Validate the L4H execution ownership contract."""
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[2]
DOC = ROOT / "docs/x86_64-l4h-execution-ownership-contract.md"


def fail(message):
    print(f"L4H_EXECUTION_OWNERSHIP_CONTRACT_FAIL {message}")
    sys.exit(1)


def main():
    if not DOC.is_file():
        fail("contract document is missing")
    text = DOC.read_text()
    required = [
        "docs-only contract and implementation-ready proposal",
        "69c0a8d24d2c0e6d830ff515b79f71c28baac9a9",
        "authorizes no implementation upstream",
        "does not authorize a prototype now",
        "Finite harness badges",
        "Upstream-only ownership",
        "Future provider kernel-mediated ownership",
        "Downstream supervisor/harness ownership",
        "never receives raw scheduling primitives",
        "l4h_user_run()",
        "l4h_user_deschedule()",
        "Raw `l4h_tcb_sched()`, `l4h_tcb_bind_notification()`",
        "not exported as a production supervisor interface",
        "L4H_BADGE_TIMER",
        "L4H_BADGE_IPI",
        "L4H_BADGE_EVENT",
        "Bits 32..39",
        "cooperative, finite, and not capability security",
        "l4h_timer_arm()",
        "one shared per-vCPU deadline",
        "L4H_EP_BADGE_TASK",
        "exec_domain_handle",
        "exec_context_handle",
        "event_handle",
        "sched_handle",
        "fault_handle",
        "foreign_event_register",
        "foreign_event_signal",
        "foreign_event_collect",
        "foreign_event_wait_or_arm_wakeup",
        "foreign_event_drain",
        "poll/inspect-only retention",
        "provider-mediated wakeup",
        "foreign_event_unregister",
        "Linux scheduler IPIs remain distinct",
        "must not overwrite `ipi_pending`",
        "preserve foreign ownership",
        "bit coalescing is not loss",
        "inactive domain/supervisor",
        "Cross-vCPU interruption",
        "drain before unregister",
        "foreign_sched_create",
        "foreign_sched_attach",
        "foreign_sched_deactivate",
        "foreign_sched_detach",
        "foreign_sched_destroy",
        "No raw `l4h_tcb_sched`",
        "pinned vCPU execution only",
        "Migration is prohibited unless provider-owned",
        "Destroy cannot continue to memory revocation",
        "foreign_fault_bind",
        "foreign_fault_inspect",
        "foreign_fault_reply_or_resume",
        "foreign_fault_cancel",
        "foreign_fault_unbind",
        "new endpoint epoch/generation",
        "repairable page fault",
        "fatal synchronous exception",
        "late fault after stop/cancel",
        "ABSENT -> CREATED -> CONFIGURED -> ENTERABLE -> RUNNING",
        "any active state -> CANCELING -> QUIESCED -> TEARDOWN -> RELEASED",
        "EMPTY -> PREPARED -> ACTIVE -> STOPPING -> STOPPED -> TEARDOWN -> RELEASED",
        "activation quorum",
        "stop quorum",
        "quiescence quorum",
        "failure quorum",
        "hostcall/callback",
        "Timeout is failure, never assumed quiescence",
        "close the generation to new enter/resume/event/timer operations",
        "prove each context non-runnable",
        "drain/classify pending notification and fault IPC",
        "only then unmap/protect/revoke memory",
        "stale domain/context/event/sched/fault generation",
        "lost, duplicated, coalesced, or out-of-order events",
        "concurrent stop/resume/destroy",
        "late fault after preemption, cancel, or destroy start",
        "timer/notification crossing the same preemption window",
        "does not implement or solve timer multiplexing",
        "fixed-priority, pinned-vCPU synthetic execution contexts",
        "finite foreign-event bits 32..39",
        "cannot prove production scheduling policy",
        "hard upstream/provider gap and downstream code must fail closed",
        "exact markers",
        "QEMU/L4H",
        "never revokes memory before quiescence",
        "No result from this contract",
    ]
    for phrase in required:
        if phrase not in text:
            fail(f"missing required contract phrase: {phrase!r}")
    forbidden = [
        "production-ready",
        "stable ABI is defined",
        "successfully executes XNU",
        "finite bits are production ownership",
        "raw scheduling primitive is exposed",
    ]
    for phrase in forbidden:
        if phrase in text:
            fail(f"overclaims support with phrase: {phrase!r}")
    print("L4H_EXECUTION_OWNERSHIP_CONTRACT_PASS")
    print("scope=docs-only,no-implementation,no-upstream-change,no-xnu")


if __name__ == "__main__":
    main()
