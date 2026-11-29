#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Validate the L4H entry/control reconciliation document."""
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[2]
DOC = ROOT / "docs/x86_64-l4h-entry-control-reconciliation.md"


def fail(message):
    print(f"L4H_ENTRY_CONTROL_RECONCILIATION_FAIL {message}")
    sys.exit(1)


def main():
    if not DOC.is_file():
        fail("reconciliation document is missing")
    text = DOC.read_text()
    for phrase in [
        "validation-only reconciliation note",
        "does not replace either document",
        "authorizes no implementation",
        "operational entry stack/handoff modeling",
        "L4H-B",
        "L4H-E",
        "architecturally unprivileged seL4 execution domain",
        "KVM inside an L4H Linux guest",
        "Physical memory ownership",
        "retained",
        "reinterpreted",
        "stock-only",
        "BootKC/collection bytes",
        "`boot_args`, EFI memory map, ADT/device-tree containers",
        "Bootstrap PML4/PDPT/PTD byte inventory",
        "Boot-table installation, CR3 write",
        "guest vCPU state",
        "CPU identity accounting",
        "CPU execution ownership",
        "TCBs, scheduling contexts, vCPUs, endpoints",
        "fault endpoints and badges",
        "VSpace/ASID ownership",
        "notifications, timers, interruption/preemption",
        "seL4 fault IPC/stops",
        "VM exits",
        "Low/high boot stack, `%edi` handoff",
        "Implementation A disposition",
        "is **deferred**",
        "narrow artifact/memory validation",
        "Exact `low_eintstack` semantics",
        "independent foreign-domain memory/VSpace ownership",
        "borrowed finite process-VSpace entries",
        "existing finite borrowed-VSpace pool",
        "create/enter/stop/resume/inspect/destroy",
        "at least two independent foreign domains",
        "repairable page fault",
        "fatal exception that cannot stop Linux",
        "no leaked ASID/root/frame/capability",
        "reviewed upstream/provider interface proposal",
        "does not implement or authorize XNU entry",
        "upstream/provider modification",
        "physical Intel/AMD validation",
    ]:
        if phrase not in text:
            fail(f"missing required reconciliation phrase: {phrase!r}")
    for phrase in ["production-ready", "stable ABI is defined", "successfully executes XNU"]:
        if phrase in text:
            fail(f"overclaims support with phrase: {phrase!r}")
    print("L4H_ENTRY_CONTROL_RECONCILIATION_PASS")
    print("scope=docs-only,no-entry,no-cr3,no-xnu,no-upstream-change")


if __name__ == "__main__":
    main()
