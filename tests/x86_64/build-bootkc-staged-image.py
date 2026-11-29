#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Materialize the synthetic BootKC collection into the test whole-image blob."""
import argparse
from io import BytesIO
import runpy
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
H = runpy.run_path(str(ROOT / "tests/x86_64/test-bootkc-planner-preflight.py"))
STAGING = runpy.run_path(str(ROOT / "tools/dev/x86_64/plan-bootkc-stage.py"))


def read_metadata(path):
    return {key: int(value, 16) for key, value in
            (line.split("=", 1) for line in path.read_text().splitlines())}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--metadata", type=Path, required=True)
    parser.add_argument("--collection", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()

    meta = read_metadata(args.metadata)
    collection = args.collection.read_bytes()
    if len(collection) != meta["fileset_bytes"]:
        parser.error("collection size does not match fixture metadata")
    plan = H["PLAN"](H["inventory"](meta), H["SLIDE"], H["SLIDE"], H["RESERVE"])
    image = bytearray(plan["boot_args_fields"]["ksize"])
    STAGING["apply_placements"](BytesIO(collection), image, plan)
    args.output.write_bytes(image)
    print(f"BOOTKC_STAGED_IMAGE bytes={len(image)}")


if __name__ == "__main__":
    main()
