#!/usr/bin/env python3
# SPDX-License-Identifier: APSL-2.0
"""Extract pinned XNU page-table functions for a userspace-only harness."""

from __future__ import annotations

import re
import sys
from pathlib import Path


FUNCTIONS = (
    ("linux_hosted_validate_boot_memory", r"static\s+void\s+linux_hosted_validate_boot_memory\s*\(\s*const\s+boot_args\s*\*\s*args\s*,\s*uintptr_t\s+args_pa\s*\)\s*\{"),
    ("ALLOCPAGES", r"static\s+void\s*\*\s*ALLOCPAGES\s*\(\s*int\s+npages\s*\)\s*\{"),
    ("fillkpt", r"static\s+void\s+fillkpt\s*\(\s*pt_entry_t\s*\*\s*base\s*,\s*int\s+prot\s*,\s*uintptr_t\s+src\s*,\s*int\s+index\s*,\s*int\s+count\s*\)\s*\{"),
    ("physmap_init_L2", r"static\s+int\s+physmap_init_L2\s*\(\s*uint64_t\s*\*\s*physStart\s*,\s*pt_entry_t\s*\*\s*\*\s*l2ptep\s*\)\s*\{"),
    ("physmap_init_L3", r"static\s+int\s+physmap_init_L3\s*\(\s*int\s+startIndex\s*,\s*uint64_t\s+highest_phys\s*,\s*uint64_t\s*\*\s*physStart\s*,\s*pt_entry_t\s*\*\s*\*\s*l3ptep\s*\)\s*\{"),
    ("physmap_init", r"static\s+void\s+physmap_init\s*\(\s*uint8_t\s+phys_random_L3\s*,\s*uint64_t\s*\*\s*new_physmap_base\s*,\s*uint64_t\s*\*\s*new_physmap_max\s*\)\s*\{"),
    ("Idle_PTs_init", r"static\s+void\s+Idle_PTs_init\s*\(\s*void\s*\)\s*\{"),
    ("doublemap_init", r"void\s+doublemap_init\s*\(\s*uint8_t\s+randL3\s*\)\s*\{"),
)
PATCHED_PMAP_FUNCTIONS = (
    ("PHYSMAP_PTOV_check", r"static\s+inline\s+void\s*\*\s*PHYSMAP_PTOV_check\s*\(\s*void\s*\*\s*paddr\s*\)\s*\{"),
)

PINNED_PMAP_SHA256 = "b20d8f8e277a40962d88b36e08046a3b3ba8fe04c0099fb4d3b79a63cb8e5b26"
PINNED_PMAP_CONSTANTS = {
    "NPGPTD": "4ULL",
    "PDESHIFT": "21ULL",
    "PTESHIFT": "12ULL",
    "LOW_4GB_MASK": "((vm_offset_t)0x00000000FFFFFFFFUL)",
    "PTE_PER_PAGE": "512",
    "PML4SHIFT": "39",
    "PDPTSHIFT": "30",
    "PDSHIFT": "21",
    "KERNEL_PML4_INDEX": "511",
    "KERNEL_KEXTS_INDEX": "(KERNEL_PML4_INDEX - 1)",
    "KERNEL_PHYSMAP_PML4_COUNT_MAX": "(16 - 2)",
    "KERNEL_KASAN_PML4_FIRST": "(494)",
    "KERNEL_DBLMAP_PML4_INDEX": "(KERNEL_KASAN_PML4_FIRST - 1)",
    "NKPT": "500",
    "INTEL_PTE_VALID": "0x00000001ULL",
    "INTEL_PTE_WRITE": "0x00000002ULL",
    "INTEL_PTE_REF": "0x00000020ULL",
    "INTEL_PTE_PS": "0x00000080ULL",
    "INTEL_PTE_NX": "(1ULL << 63)",
}


def extract_function(source: str, name: str, signature: str) -> str:
    matches = list(re.finditer(signature, source, re.MULTILINE))
    if len(matches) != 1:
        raise ValueError(f"expected one {name} definition, found {len(matches)}")

    opening = matches[0].end() - 1
    depth = 0
    state = "code"
    escaped = False
    i = opening
    while i < len(source):
        char = source[i]
        next_char = source[i + 1] if i + 1 < len(source) else ""
        if state == "line_comment":
            if char == "\n":
                state = "code"
        elif state == "block_comment":
            if char == "*" and next_char == "/":
                state = "code"
                i += 1
        elif state in ("string", "character"):
            if escaped:
                escaped = False
            elif char == "\\":
                escaped = True
            elif (state == "string" and char == '"') or (state == "character" and char == "'"):
                state = "code"
        elif char == "/" and next_char == "/":
            state = "line_comment"
            i += 1
        elif char == "/" and next_char == "*":
            state = "block_comment"
            i += 1
        elif char == '"':
            state = "string"
        elif char == "'":
            state = "character"
        elif char == "{":
            depth += 1
        elif char == "}":
            depth -= 1
            if depth == 0:
                return source[matches[0].start() : i + 1]
        i += 1
    raise ValueError(f"unterminated {name} definition")


def verify_pinned_pmap(path: Path) -> None:
    import hashlib

    contents = path.read_bytes()
    actual = hashlib.sha256(contents).hexdigest()
    if actual != PINNED_PMAP_SHA256:
        raise ValueError(f"pmap.h SHA-256 mismatch: {actual}")
    text = contents.decode("utf-8")
    for name, expected in PINNED_PMAP_CONSTANTS.items():
        pattern = re.compile(rf"^\s*#define\s+{re.escape(name)}\s+(.+?)\s*$", re.MULTILINE)
        values = [re.sub(r"/\*.*?\*/", "", m.group(1)).strip() for m in pattern.finditer(text)]
        if expected not in values:
            raise ValueError(f"pinned pmap.h no longer defines {name} as {expected!r}")
    if not re.search(
        r"#define\s+ID_MAP_VTOP\(x\)\s+\(\(void\s*\*\)\(\(\(uint64_t\)\(x\)\)\s*&\s*LOW_4GB_MASK\)\)",
        text,
    ):
        raise ValueError("pinned ID_MAP_VTOP() no longer masks to LOW_4GB_MASK")


def main() -> int:
    if len(sys.argv) != 5:
        print("usage: extract-xnu-owned-idle-pmap-functions.py I386_INIT_C PINNED_PMAP_H PATCHED_PMAP_H OUTPUT", file=sys.stderr)
        return 2
    source_path, pinned_pmap_path, patched_pmap_path, output_path = map(Path, sys.argv[1:])
    source = source_path.read_text()
    patched_pmap = patched_pmap_path.read_text()
    verify_pinned_pmap(pinned_pmap_path)
    vstart = extract_function(
        source, "vstart", r"void\s+vstart\s*\(\s*vm_offset_t\s+boot_args_start\s*\)\s*\{"
    )
    guard = vstart.find("linux_hosted_validate_boot_memory(")
    rebase = vstart.find("i386_slide_and_rebase_image(")
    idle = vstart.find("Idle_PTs_init();")
    if not 0 <= guard < rebase < idle:
        raise ValueError("vstart must validate hosted boot memory before rebase and idle table construction")
    source_functions = [extract_function(source, name, signature) for name, signature in FUNCTIONS]
    pmap_functions = [
        extract_function(patched_pmap, name, signature)
        for name, signature in PATCHED_PMAP_FUNCTIONS
    ]
    extracted = source_functions + pmap_functions
    by_name = dict(zip((name for name, _ in FUNCTIONS), source_functions, strict=True))
    required_guards = {
        "linux_hosted_validate_boot_memory": "linux_hosted_boot_memory_init",
        "ALLOCPAGES": "linux_hosted_boot_allocate",
        "physmap_init_L2": "linux_hosted_boot_contains",
        "doublemap_init": "linux_hosted_boot_contains",
    }
    for name, guard in required_guards.items():
        if guard not in by_name[name]:
            raise ValueError(f"{name} is missing expected hosted guard {guard}")
    output_path.write_text(
        "/* Generated from SHA-256-pinned XNU ac9718fb i386_init.c and patched pmap.h. */\n\n"
        + "\n\n".join(extracted)
        + "\n"
    )
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (OSError, UnicodeError, ValueError) as error:
        print(f"extract-xnu-owned-idle-pmap-functions: {error}", file=sys.stderr)
        raise SystemExit(1)
