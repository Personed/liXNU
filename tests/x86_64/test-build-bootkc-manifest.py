#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
import hashlib
import struct
import subprocess
import tempfile
import unittest
from pathlib import Path
import runpy

ROOT = Path(__file__).resolve().parents[2]
HELPER = runpy.run_path(str(ROOT / "tests/x86_64/test-bootkc-planner-preflight.py"))
TOOL = ROOT / "tests/x86_64/build-bootkc-manifest.py"


class BuildBootKCManifestTest(unittest.TestCase):
    def test_valid_manifest_and_mutations(self):
        with tempfile.TemporaryDirectory() as directory:
            directory = Path(directory)
            binary = directory / "fixture"
            HELPER["compile_preflight"](binary)
            collection = directory / "collection.bin"
            metadata = directory / "metadata.txt"
            subprocess.run([binary, "--dump-collection", collection], check=True)
            metadata.write_text(subprocess.check_output([binary, "--metadata"], text=True))

            def build(name, mutation="valid"):
                out = directory / name
                subprocess.run([
                    "python3", TOOL, "--metadata", metadata, "--collection", collection,
                    "--output", out, "--mutate", mutation,
                ], check=True, capture_output=True)
                return out.read_bytes()

            valid = build("valid.bin")
            self.assertEqual(len(valid), 128 + 5 * 32)
            self.assertEqual(valid[:8], b"LIXNUBM1")
            self.assertEqual(struct.unpack_from("<IIII", valid, 8), (1, 128, 32, 5))
            self.assertEqual(struct.unpack_from("<QQ", valid, 32), (0x08000000, 0x200000))
            self.assertEqual(valid[64:96], hashlib.sha256(collection.read_bytes()).digest())
            self.assertEqual(struct.unpack_from("<QQQ", valid, 104),
                             (0x100000, 0x1e8000, 0x406b928))
            entries = [struct.unpack_from("<IIQQQ", valid, 128 + i * 32) for i in range(5)]
            self.assertEqual([entry[0] for entry in entries], [1, 1, 1, 2, 1])
            self.assertTrue(all(entry[3] for entry in entries))
            self.assertEqual(entries[3][1:], (0, 0xbe7128, 0xed8, 0))

            self.assertNotEqual(struct.unpack_from("<I", build("bad.bin", "bad-version"), 8)[0], 1)
            self.assertEqual(len(build("trailing.bin", "trailing")), len(valid) + 1)
            self.assertEqual(struct.unpack_from("<Q", build("zero.bin", "zero-length"), 128 + 16)[0], 0)
            moved = build("moved.bin", "moved-destination")
            self.assertEqual(struct.unpack_from("<Q", moved, 128 + 32 + 8)[0], 0x101000)
            overlap_dest = build("overlap-dest.bin", "overlap-destination")
            self.assertEqual(struct.unpack_from("<Q", overlap_dest, 128 + 8)[0],
                             struct.unpack_from("<Q", overlap_dest, 128 + 32 + 8)[0])
            overlap_source = build("overlap-source.bin", "overlap-source")
            self.assertEqual(struct.unpack_from("<Q", overlap_source, 128 + 24)[0],
                             struct.unpack_from("<Q", overlap_source, 128 + 32 + 24)[0])
            self.assertEqual(len(build("short.bin", "truncated")), len(valid) - 1)


if __name__ == "__main__":
    unittest.main()
