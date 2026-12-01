#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Verify the hosted define across XNU kernel C and C++ compile commands."""
import json
import shlex
import sys
from pathlib import Path

REQUIRED = {
    "osfmk/i386/i386_init.c",
    "osfmk/i386/pal_routines.c",
    "osfmk/i386/phys.c",
    "osfmk/kdp/kdp_udp.c",
    "osfmk/prng/prng_random.c",
    "osfmk/x86_64/loose_ends.c",
    "osfmk/x86_64/copyio.c",
    "osfmk/x86_64/pmap.c",
}
DEFINE_NAME = "XNU_LINUX_HOSTED_PMAP"


def verify(objroot, source_root):
    expected = {str((source_root / name).resolve()) for name in REQUIRED}
    seen = set()
    fragments = set(objroot.rglob("*.o.json")) | set(objroot.rglob("*.cpo.json"))
    for fragment in fragments:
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
            args = item.get("arguments")
            if args is None:
                args = shlex.split(item["command"])
            is_kernel_c = "-mkernel" in args and Path(source).suffix.lower() in {
                ".c", ".cc", ".cpp", ".cxx", ".m", ".mm"
            }
            if source not in expected and not is_kernel_c:
                continue
            definitions = []
            for index, arg in enumerate(args):
                if arg in ("-D", "-U") and index + 1 < len(args):
                    definitions.append(arg + args[index + 1])
                elif arg.startswith(("-D", "-U")):
                    definitions.append(arg)
            relevant = [arg for arg in definitions
                        if arg[2:].split("=", 1)[0] == DEFINE_NAME]
            if not relevant or relevant[-1] != f"-D{DEFINE_NAME}=1":
                raise ValueError(f"hosted define missing from {source}")
            if source in expected:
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
