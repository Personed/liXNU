#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Validate the synthetic x86 page-table validation contract document."""
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[2]
DOC = ROOT / "docs/x86_64-synthetic-pte-validation-contract.md"


def fail(message):
    print(f"SYNTHETIC_PTE_CONTRACT_FAIL {message}")
    sys.exit(1)


def main():
    if not DOC.is_file():
        fail("contract document is missing")
    text = DOC.read_text()
    for phrase in [
        "validation-only contract",
        "tests/x86_64/test-x86-boot-kc.c",
        "xnu-ko/x86_64_boot_ptd.c",
        "xnu-ko/x86_64_page_table_audit.c",
        "does not implement or authorize boot-table installation",
        "not installed in CR3",
        "not evidence that XNU or any foreign kernel can execute",
        "must place the table bytes and described leaves inside the actual owned or leased physical extent",
        "Userspace must not inspect or mutate the extent through `/dev/mem`",
        "validate the pinned BootKC layout and aperture for the actual base before constructing tables",
        "exact lease generation",
        "final rebased image must be audited",
        "one page-aligned planned early-table region",
        "wholly contained in that planned region",
        "outside the planned early-table region is invalid",
        "validation-only pre-image metadata region or an artifact-compatible bootstrap/early-tables region",
        "validation storage in this lane",
        "bytes must be separate from the BootKC image bytes",
        "exact assigned span of post-image pinned early tables represented by the synthetic image",
        "No identity exception in this section permits overlap with the BootKC image span",
        "disjoint validation memory with evidence that it cannot collide",
        "must not overlap any of the following physical spans",
        "boot arguments, MemoryMap, ADT/device-tree",
        "entry code, entry stack, handoff data, outer/kernel headers, fixup blob",
        "copy destinations, zero-fill destinations",
        "Overlap checking must use final physical addresses after the single rebase",
        "must complete successfully before the first table-image write",
        "rejected without overwriting those bytes",
        "table/image overlap, table/boot-args overlap",
        "outside the planned early-table region",
        "every reachable table page fit inside the audited snapshot",
        "every present 4 KiB or 2 MiB leaf is contained in the same owned extent",
        "bounded visit limit, while understanding that the limit is not cycle detection",
        "must reject reuse of a table page already encountered on the same top-down walk path",
        "Sharing a table page across independent low/high bootstrap paths may be valid",
        "partial overlap between physical leaf extents",
        "exact same physical leaf may appear under more than one virtual address",
        "intended low and high aliases are both audited",
        "does not prove that the pointed-to bytes contain the correct collection",
        "outer Mach-O header and load commands, supervisor-writable",
        "embedded kernel header and load commands, supervisor-writable",
        "outer chained-fixup blob, supervisor-readable",
        "effective permissions derived through all ancestor entries",
        "write, execute/NX, and user bits",
        "flat-copy guess",
        "wrong write permission, wrong NX/execute permission, wrong user permission",
        "partially overlapping or out-of-owned leaves",
        "unintended virtual-object overlap",
        "same-path table-cycle and work-limit behavior",
        "stale lease generation",
        "mutation after validation",
        "does not prove the pinned runtime aperture is correct",
        "unowned low-memory leaves are absent",
        "does not model or prove CR0.WP enforcement, EFER.NXE enablement",
        "1 GiB leaves are unsupported",
        "synthetic permission evidence, not a real memory-protection guarantee",
        "does not prove memory-use quiescence",
        "must remain owned, leased, or otherwise quarantined until reboot",
        "wrong bytes versus wrong permissions",
        "positive placement inside the planned early-table region",
        "non-vacuous table/image, table/boot-args, and outside-planned-region negatives after final rebase",
        "same physical base, size, provider kind, and lease generation",
        "no CR3 write, XNU execution, real boot page-table use, or production claim",
        "does not execute XNU, install synthetic tables in CR3",
        "validate physical Intel or AMD hardware",
    ]:
        if phrase not in text:
            fail(f"missing required contract phrase: {phrase!r}")

    for phrase in [
        "production-ready",
        "stable ABI is defined",
        "successfully executes XNU",
    ]:
        if phrase in text:
            fail(f"overclaims support with phrase: {phrase!r}")

    print("SYNTHETIC_PTE_CONTRACT_PASS")
    print("scope=vm-validation-only,no-cr3,no-xnu,no-production")


if __name__ == "__main__":
    main()
