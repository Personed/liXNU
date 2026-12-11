#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Exercise the real-collection chain tool with a generated synthetic source."""
from pathlib import Path
import runpy
import struct
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
H = runpy.run_path(str(ROOT / "tests/x86_64/test-bootkc-planner-preflight.py"))


class RealChainToolTest(unittest.TestCase):
    def test_synthetic_chain_and_refusals(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            fixture, binary, collection = root / "fixture", root / "chains", root / "collection"
            H["compile_preflight"](fixture)
            subprocess.run([str(fixture), "--dump-collection", str(collection)], check=True)
            sources = ["macho_parse_x86_64.c", "x86_64_boot_args.c", "x86_64_boot_layout.c",
                       "x86_64_boot_kc.c", "x86_64_boot_ptd.c", "x86_64_page_table_audit.c"]
            subprocess.run(["cc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
                            "-Wstrict-prototypes", "-I", str(ROOT / "xnu-ko"),
                            str(ROOT / "tests/x86_64/verify-real-bootkc-chains.c"),
                            *(str(ROOT / "xnu-ko" / name) for name in sources),
                            "-o", str(binary)], check=True)
            with collection.open("r+b") as f:
                payload = bytearray(80)
                struct.pack_into("<7I", payload, 0, 0, 28, 0x8caa, 0x8caa, 0, 1, 0)
                struct.pack_into("<6I", payload, 28, 5, 0, 0, 0, 24, 0)
                struct.pack_into("<IHHQIHH", payload, 52, 24, 4096, 11,
                                 (1 << 64) - 0x100000, 0, 1, 0)
                f.seek(0x0406b928)
                f.write(payload)
                f.seek(0x1000)
                f.write(struct.pack("<Q", 0x30))
            cmd = [str(binary), str(collection), "0x2200000", "0x2000000", "0x2100000", "0x4300000"]
            result = subprocess.run(cmd, text=True, capture_output=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertEqual(result.stdout.rstrip("\n"),
                             "BOOTKC_PRIMARY_CHAINS_VALIDATED_SYNTHETIC_ROOT=1")
            with collection.open("r+b") as f:
                f.seek(0x1000)
                f.write(struct.pack("<Q", 1 << 63))
            result = subprocess.run(cmd, text=True, capture_output=True)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("preflight failed: -95", result.stderr)

            # Exercise a full-scale walk without downloading an OTA. Keep the
            # first two DATA pages intact because they contain the kernel header.
            page_count = 1002
            record_size = 22 + 2 * page_count
            payload = bytearray(28 + 24 + record_size)
            struct.pack_into("<7I", payload, 0, 0, 28, 0x8caa, 0x8caa, 0, 1, 0)
            struct.pack_into("<6I", payload, 28, 5, 0, 0, 24, 0, 0)
            struct.pack_into("<IHHQI", payload, 52, record_size, 4096, 11, 0xe8000, 0)
            struct.pack_into("<H", payload, 72, page_count)
            struct.pack_into("<" + "H" * page_count, payload, 74,
                             0xffff, 0xffff, *([0] * 1000))
            chain_page = struct.pack("<Q", (8 << 51) | 0x30) * 399
            chain_page += struct.pack("<Q", 0x30)
            with collection.open("r+b") as f:
                f.seek(0x0406b928)
                f.write(payload)
                for page in range(2, page_count):
                    f.seek(0xe8000 + page * 4096)
                    f.write(chain_page)
            result = subprocess.run(cmd, text=True, capture_output=True, timeout=180)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertEqual(result.stdout.rstrip("\n"),
                             "BOOTKC_PRIMARY_CHAINS_VALIDATED_SYNTHETIC_ROOT=400000")
            with collection.open("r+b") as f:
                f.seek(0xe8000 + (page_count - 1) * 4096 + 399 * 8)
                f.write(struct.pack("<Q", 1 << 63))
            result = subprocess.run(cmd, text=True, capture_output=True, timeout=180)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("preflight failed: -95", result.stderr)


if __name__ == "__main__":
    unittest.main()
