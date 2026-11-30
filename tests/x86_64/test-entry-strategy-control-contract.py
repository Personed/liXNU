#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Validate the integrated x86 entry-strategy/control-memory contract."""
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[2]
DOC = ROOT / "docs/x86_64-entry-strategy-control-memory-contract.md"


def fail(message):
    print(f"ENTRY_STRATEGY_CONTROL_CONTRACT_FAIL {message}")
    sys.exit(1)


def main():
    if not DOC.is_file():
        fail("contract document is missing")
    text = DOC.read_text()
    for phrase in [
        "validation-only integration contract",
        "does not authorize entry into XNU",
        "additional CR3 use beyond the existing disposable probe",
        "XNU_PREBOOT_LONG` remains rejected",
        "`_start+0x5c` remains only a structural anchor",
        "32-bit protected mode, paging disabled, flat segments",
        "unpinned incoming interrupt/NMI/debug state",
        "controlled test-only #PF/#GP recovery evidence",
        "not sufficient production-safe CPU ownership or quiescence mechanisms",
        "exact lease generation",
        "positive QEMU TCG runs use the",
        "Each requires one possible CPU, 4 KiB",
        "two test-owned copies of the active Linux root",
        "same unused lower-half VA to a distinct owned sentinel page",
        "second through the same VA after changing CR3 again",
        "PCID disabled, kernel page-table isolation disabled",
        "LA57/LAM/LASS-clear CR4, EFER.NX enabled",
        "4 KiB `PAGE_SIZE`",
        "memory encryption absent",
        "CPU identity and CPU execution ownership are distinct obligations",
        "CPU execution ownership or mediation is strategy-dependent",
        "`vstart_idt_init(TRUE)` installs boot IDT state",
        "`EARLY_GSBASE_MAGIC` to `MSR_IA32_GS_BASE` before the memory guard",
        "memory guard is therefore not the first side effect",
        "missing or misclassified rollback for `vstart_idt_init(TRUE)`/`EARLY_GSBASE_MAGIC`",
        "does not evidence foreign-root safety",
        "Protected-mode reproduction",
        "Direct long-mode anchor reuse",
        "Cooperative patched long-mode handoff",
        "No route is selected",
        "not viability claims",
        "CR0, CR3 root/PCID, CR4 including LA57/PCIDE",
        "Host memory outside the owned reservation remains forbidden",
        "not execution or TLB quiescence proof",
        "BootKC bytes, segment copies, zero-fill",
        "`boot_args`, EFI memory map, ADT/device tree",
        "Bootstrap PML4/PDPT/PTD inventory",
        "Low boot stack backing in `__HIB`",
        "High boot-stack alias",
        "XNU entry code bytes",
        "Host or patch shim entry code, entry stack, and handoff block",
        "strategy-dependent",
        "must not be hard-coded into a route-neutral ABI",
        "exact artifact/source/config identity",
        "KPTI user/kernel transition mappings",
        "production exception and syscall ownership design",
        "no C callback while foreign state is active",
        "scrub, exact-generation release, or reboot-scoped quarantine",
        "unmodified XNU code resumes its own canary and `_vstart` setup",
        "wrong bootstrap-table rebase state",
        "wrong paging depth or LA57 state",
        "fault before installation, fault after possible foreign execution",
        "release before quiescence, scrub failure, stale-generation release",
        "restore host control state in reverse dependency order",
        "may differ",
        "does not implement or authorize XNU entry",
        "physical Intel/AMD validation",
    ]:
        if phrase not in text:
            fail(f"missing required contract phrase: {phrase!r}")
    for phrase in ["production-ready", "stable ABI is defined", "successfully executes XNU"]:
        if phrase in text:
            fail(f"overclaims support with phrase: {phrase!r}")
    print("ENTRY_STRATEGY_CONTROL_CONTRACT_PASS")
    print("scope=docs-only,no-entry,no-cr3-change,no-xnu,no-patch,no-production")


if __name__ == "__main__":
    main()
