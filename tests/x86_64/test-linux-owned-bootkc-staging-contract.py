#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Validate the bounded Linux-owned BootKC staging contract document."""
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[2]
DOC = ROOT / "docs/x86_64-linux-owned-bootkc-staging-contract.md"


def fail(message):
    print(f"LINUX_OWNED_BOOTKC_STAGING_CONTRACT_FAIL {message}")
    sys.exit(1)


def main():
    if not DOC.is_file():
        fail("contract document is missing")
    text = DOC.read_text()
    for phrase in [
        "validation-only contract",
        "#278 plans physical placements",
        "#281 materializes the synthetic collection",
        "#282 proves acquisition and release",
        "The bridge is implemented and validated by `tests/x86_64/test-boot-reserve-staging-vm.sh`",
        "`docs/x86_64-bounded-boot-reservation-probe.md` records that disposable-VM evidence",
        "does not authorize duplicate reimplementation, chained-fixup execution, entry/control work",
        "real boot-table installation, XNU execution, production use, physical-host claims, or a stable ABI",
        "validation-only contract satisfied by the existing disposable-VM harness",
        "whose evidence is documented in `docs/x86_64-bounded-boot-reservation-probe.md`",
        "The allocation belongs to Linux for the entire staging transaction",
        "userspace planners and test harnesses are clients, not owners",
        "Userspace must not write the allocation through `/dev/mem`",
        "validate alignment, physical bounds, DMA32 containment",
        "every chunk must have a generation",
        "misc-device interface with copy-in/copy-out operations",
        "A misc-device interface is not required for this isolated proof",
        "does not yet prove placement application, owner-generated zero-fill, a client-controlled placement protocol",
        "zero bytes in the firmware image are copied input data",
        "Three input profiles must remain distinct",
        "firmware+manifest placement-aware profile",
        "immutable firmware blobs before the transaction begins",
        "does not require a misc-device interface",
        "must not be treated as the whole-image firmware-direct proof",
        "fixed-size versioned header and bounded entries",
        "must not carry final reservation base, slide, or absolute destination addresses",
        "offsets relative to the staged image base",
        "acquired allocation base plus the manifest image offset",
        "image extent is aligned and contained in the owned extent",
        "rebases each offset exactly once",
        "zero-length copy, file-backed, or zero-fill ranges",
        "retains both firmware references",
        "unknown manifest versions, truncated entries, trailing bytes, unknown operation types",
        "malformed manifests, and unexpected mutations after close",
        "For profiles with a live mutation channel, writes after close",
        "copy or zero-fill operation",
        "coverage bitmap or equivalent complete-range accounting",
        "does not become a client-controlled placement protocol",
        "writes after close",
        "Close writes** seals the generation without releasing the allocation",
        "byte length, SHA-256, the exact input blob",
        "actual base, slide, `kaddr`, and absolute placements are derived after allocation",
        "placement-plan version",
        "planner-materialized image",
        "poison the staging image range with a nonzero pattern",
        "values known to differ from the corresponding source bytes",
        "Close must reject incomplete byte coverage of any planned copy or zero-fill range",
        "every zero-fill range must be written explicitly",
        "readback must compare copied bytes and zero-fill independently",
        "nonzero end markers",
        "truncated input, moved destinations, corrupted outer/kernel/fixup bytes",
        "A refusal before any write must release the allocation",
        "must not report a partial image as usable",
        "keep it quarantined and must not open another transaction on it",
        "Repeated success after a failure is required cleanup evidence",
        "does not execute XNU, apply chained fixups, create or install real boot page tables",
        "does not prove final ownership of memory used by a real XNU boot",
    ]:
        if phrase not in text:
            fail(f"missing required contract phrase: {phrase!r}")

    forbidden = [
        "missing bridge",
        "later disposable-VM harness",
        "does not implement that harness",
        "next disposable-VM harness",
        "production-ready",
        "stable ABI is defined",
        "validates physical hardware",
        "successfully executes XNU",
    ]
    if text.count("placement-plan version") < 2:
        fail("placement-plan version is not required in both open and source identity")

    for phrase in forbidden:
        if phrase in text:
            fail(f"overclaims support with phrase: {phrase!r}")

    print("LINUX_OWNED_BOOTKC_STAGING_CONTRACT_PASS")
    print("scope=docs-only,existing-validation-harness,no-duplicate-harness,no-xnu,no-fixups,no-real-pagetables,no-production")


if __name__ == "__main__":
    main()
