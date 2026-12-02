#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Validate host evidence from the lease-backed FKI fallback VM."""
import re
import sys
from pathlib import Path


def fail(message):
    print(f"fki lease fallback evidence invalid: {message}", file=sys.stderr)
    raise SystemExit(1)


def fields(text):
    return dict(item.split("=", 1) for item in text.split() if "=" in item)


def main():
    lines = Path(sys.argv[1]).read_text(errors="replace").splitlines()
    events = []
    for index, line in enumerate(lines):
        for marker in ("LIXNU_FKI_LEASE_PROBE", "LIXNU_FKI_LEASE",
                       "LIXNU_FKI_BOOT_METADATA_PREFLIGHT"):
            if marker in line:
                events.append((index, line[line.index(marker):]))
    small = rounded = writeback = post = preflight = None
    acquired = released = None
    unload_probe = unload_fki = None
    for index, line in events:
        if "small_control result=pass" in line:
            small = index
        elif "rounded_control result=pass" in line:
            rounded = index
        elif "writeback" in line:
            writeback = (index, fields(line))
        elif "LIXNU_FKI_BOOT_METADATA_PREFLIGHT pass" in line:
            if preflight is not None:
                fail("duplicate boot-metadata preflight")
            preflight = (index, fields(line))
        elif "post_release" in line:
            post = (index, fields(line))
        elif "LIXNU_FKI_LEASE acquired" in line:
            if acquired is not None:
                fail("duplicate fallback acquisition")
            acquired = (index, fields(line))
        elif "LIXNU_FKI_LEASE released" in line:
            if released is not None:
                fail("duplicate fallback release")
            released = (index, fields(line))
    for index, line in enumerate(lines):
        if "LIXNU_FKI_LEASE_PROBE unload_ordered module=probe" in line:
            unload_probe = index
        elif "LIXNU_FKI_LEASE_PROBE unload_ordered module=fki" in line:
            unload_fki = index
    if small is None or rounded is None or writeback is None or post is None or preflight is None or acquired is None or released is None:
        fail("missing fallback events")
    if not (small < rounded < acquired[0] < preflight[0] < writeback[0] < released[0] < post[0] < unload_probe < unload_fki):
        fail("fallback events or unload ordering are out of order")
    pa = acquired[1].get("pa")
    if acquired[1].get("generation") != "1":
        fail("small allocations consumed or retried the boot lease")
    if released[1].get("pa") != pa or released[1].get("generation") != "1" or released[1].get("scrub") != "verified":
        fail("release is not exact-generation with verified scrub")
    if writeback[1].get("pa") != pa or post[1].get("pa") != pa:
        fail("events are not tied to the same physical extent")
    if (preflight[1].get("base") != pa or
            int(preflight[1].get("bytes", "0"), 0) != 128 * 1024 * 1024 or
            preflight[1].get("bootargs_layout_map_source") != "xnu-12377.121.6" or
            preflight[1].get("bootargs_layout_map_commit") != "ac9718fb1af618d5ce8678d0dc6e8a58f252216f" or
            preflight[1].get("map_descriptors") != "2" or
            preflight[1].get("lease_ptd_fixture") != "bounded" or
            preflight[1].get("mapped_entries") != "64" or
            preflight[1].get("entries_checked") != "2048" or
            preflight[1].get("actual_bootptd") != "not_validated" or
            preflight[1].get("entry") != "not_attempted"):
        fail("BootArgs/layout/map source pin or bounded lease PTD fixture does not match")
    if post[1].get("generation") != "2":
        fail("post-free reacquisition did not receive the next generation")
    print(f"FKI_LEASE_FALLBACK_EVIDENCE pa={pa} generations=1,2 small_controls=2 rounded_control=1")


if __name__ == "__main__":
    main()
