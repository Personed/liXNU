#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Validate the x86 boot-table transition contract document."""
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[2]
DOC = ROOT / "docs/x86_64-boot-table-transition-contract.md"


def fail(message):
    print(f"BOOT_TABLE_TRANSITION_CONTRACT_FAIL {message}")
    sys.exit(1)


def main():
    if not DOC.is_file():
        fail("contract document is missing")
    text = DOC.read_text()
    for phrase in [
        "validation-only contract",
        "does not authorize implementation",
        "does not authorize a CR3 write",
        "construction completeness",
        "exact lease generation",
        "final post-rebase placement validation",
        "final audit of the rebased image",
        "entry stack, entry code, handoff data",
        "mutation-after-validation detection",
        "one serialized transaction",
        "TLB/PCID invalidation",
        "stale translations",
        "Entry and exit faults",
        "foreign execution has stopped",
        "aliases have been removed",
        "Callback completion",
        "not quiescence proof",
        "quarantined until reboot",
        "Rollback must occur in reverse order",
        "reuse refusal after quarantine",
        "Intel and AMD VM profiles must remain separate",
        "None of these requirements authorize implementation",
        "physical Intel/AMD claims",
        "four-level paging without LA57 or five-level paging with LA57 enabled",
        "EFER.NXE governs executable/NX interpretation",
        "CR0.WP governs supervisor write enforcement",
        "CR4.PCIDE governs whether PCID low bits are meaningful",
        "Writes to table bytes must be ordered before root publication",
        "wrong memory type, mutation without serialization",
        "because the memory was never exposed to foreign execution or a translation root",
        "No release may occur while a CPU, TLB entry, callback, alias, foreign object, or installed translation root can still reference the memory",
    ]:
        if phrase not in text:
            fail(f"missing required contract phrase: {phrase!r}")
    for phrase in ["production-ready", "stable ABI is defined", "successfully executes XNU"]:
        if phrase in text:
            fail(f"overclaims support with phrase: {phrase!r}")
    print("BOOT_TABLE_TRANSITION_CONTRACT_PASS")
    print("scope=docs-only,no-cr3,no-xnu,no-installation")


if __name__ == "__main__":
    main()
