#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Verify the hosted define on the XNU source files changed by the patch."""
import json
import shlex
import sys
from pathlib import Path

REQUIRED = {
    "osfmk/i386/i386_init.c",
    "osfmk/i386/pal_routines.c",
    "osfmk/kdp/kdp_udp.c",
}
DEFINE = "-DXNU_LINUX_HOSTED_PMAP=1"


def verify(objroot, source_root):
    expected = {str((source_root / name).resolve()) for name in REQUIRED}
    seen = set()
    for fragment in objroot.rglob("*.o.json"):
        text = fragment.read_text(encoding="utf-8").strip()
        try:
            entry = json.loads(text.rstrip(","))
        except json.JSONDecodeError:
            entry = json.loads("[" + text.rstrip(",") + "]")
        entries = entry if isinstance(entry, list) else [entry]
        for item in entries:
            directory = Path(item.get("directory", fragment.parent))
            source = Path(item.get("file", ""))
            if not source.is_absolute():
                source = directory / source
            source = str(source.resolve())
            if source not in expected:
                continue
            args = item.get("arguments")
            if args is None:
                args = shlex.split(item["command"])
            if DEFINE not in args:
                raise ValueError(f"hosted define missing from {source}")
            seen.add(source)
    missing = expected - seen
    if missing:
        raise ValueError(f"hosted compile commands missing: {sorted(missing)}")


if __name__ == "__main__":
    if len(sys.argv) != 3:
        raise SystemExit("usage: verify-xnu-hosted-compile.py OBJROOT SOURCE_ROOT")
    try:
        verify(Path(sys.argv[1]), Path(sys.argv[2]))
    except (OSError, ValueError, KeyError, TypeError) as error:
        raise SystemExit(str(error))
    print("XNU_HOSTED_PMAP_COMPILE_COMMANDS_PASS")
