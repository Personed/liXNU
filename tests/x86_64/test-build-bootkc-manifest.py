#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
import copy
import hashlib
import json
import os
import struct
import subprocess
import tempfile
import unittest
from pathlib import Path
import runpy
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
HELPER = runpy.run_path(str(ROOT / "tests/x86_64/test-bootkc-planner-preflight.py"))
TOOL = ROOT / "tests/x86_64/build-bootkc-manifest.py"
GENERATOR = runpy.run_path(str(TOOL))
BUILD_REAL = GENERATOR["build_real_manifest"]
PAGE_BYTES = 4096
SEGMENTS = 620
SEGMENT_COMMAND = struct.Struct("<II16sQQQQIIII")
OUTER_COMMAND_BYTES = SEGMENTS * SEGMENT_COMMAND.size
OUTER_HEADER_BYTES = 32 + OUTER_COMMAND_BYTES
TEXT_EXTRA_BYTES = (OUTER_HEADER_BYTES - 1) // PAGE_BYTES * PAGE_BYTES
GAP_OFFSET = 310 * PAGE_BYTES + TEXT_EXTRA_BYTES
GAP_BYTES = 3 * PAGE_BYTES


def real_scale_fixture(tail_bytes=0):
    source = bytearray(b"".join(
        bytes([index % 251]) * (PAGE_BYTES - 1) + b"\0" for index in range(SEGMENTS)
    ))
    # Give __TEXT enough file-backed space for every outer segment command.
    source[PAGE_BYTES:PAGE_BYTES] = bytes(TEXT_EXTRA_BYTES)
    struct.pack_into("<8I", source, 0, 0xFEEDFACF, 0x01000007, 3, 12,
                     SEGMENTS, OUTER_COMMAND_BYTES, 0, 0)
    expected = bytearray(len(source) + GAP_BYTES)
    segments = []
    image_base = GENERATOR["ALIAS"] + 0x100000
    for index in range(SEGMENTS):
        name = {0: "__HIB", 1: "__TEXT", 2: "__DATA", SEGMENTS - 1: "__LINKEDIT"}.get(index, "__DATA")
        destination = index * PAGE_BYTES + (TEXT_EXTRA_BYTES if index >= 2 else 0)
        if destination >= GAP_OFFSET:
            destination += GAP_BYTES
        file_index = {0: 1, 1: 0}.get(index, index)
        source_offset = file_index * PAGE_BYTES + (TEXT_EXTRA_BYTES if file_index else 0)
        vm_bytes = PAGE_BYTES + (TEXT_EXTRA_BYTES if index == 1 else 0)
        size = vm_bytes - (tail_bytes if index == SEGMENTS - 2 else 0)
        expected[destination:destination + size] = source[source_offset:source_offset + size]
        segments.append(GENERATOR["segment"](name, 0x100000 + destination, vm_bytes, source_offset, size))
        SEGMENT_COMMAND.pack_into(source, 32 + index * SEGMENT_COMMAND.size,
                                  0x19, SEGMENT_COMMAND.size, name.encode(), image_base + destination,
                                  vm_bytes, source_offset, size, 7, 3, 0, 0)
    expected[PAGE_BYTES:PAGE_BYTES + OUTER_HEADER_BYTES] = source[:OUTER_HEADER_BYTES]

    zip_bytes, zip_sha256 = GENERATOR["PINNED_OTA"]
    linkedit_offset = len(source) - PAGE_BYTES
    kernel_offset = 2 * PAGE_BYTES + TEXT_EXTRA_BYTES + 0x20
    report = {
        "schema_version": 1, "status": "ota_boot_collection_inspected",
        "source_digest_verified": True,
        "catalog_target_build": GENERATOR["SYSTEM_AUDIT"]["TARGET_BUILD"],
        "bytes": zip_bytes, "sha256": zip_sha256,
        "ota_boot_collection": {
            "path": GENERATOR["OTA_AUDIT"]["BOOT_MEMBER"],
            "bytes": len(source), "sha256": hashlib.sha256(source).hexdigest(),
            "fileset": {
                "status": "accepted", "file_type": 12, "load_command_bytes": OUTER_COMMAND_BYTES,
                "outer": {"segment_result": 0, "segments": segments},
                "kernel": {"fileoff": hex(kernel_offset), "load_command_bytes": 32,
                           "vmaddr": hex(image_base + kernel_offset)},
                "chained_fixups": {"dataoff": hex(linkedit_offset + 0x120), "datasize": "0x40",
                                    "linkedit": {"vmaddr": hex(image_base + linkedit_offset + GAP_BYTES),
                                                 "fileoff": hex(linkedit_offset)}},
            },
        },
    }
    return report, bytes(source), expected


class BuildBootKCManifestTest(unittest.TestCase):
    def test_output_cannot_replace_input_or_alias(self):
        with tempfile.TemporaryDirectory() as directory:
            directory = Path(directory)
            collection = directory / "collection.bin"
            metadata = directory / "metadata.txt"
            collection.write_bytes(b"collection must survive")
            metadata.write_text("metadata must survive")
            hardlink = directory / "hardlink"
            os.link(collection, hardlink)
            symlink = directory / "symlink"
            symlink.symlink_to(metadata)

            for option, input_path, output in (
                ("--metadata", metadata, collection),
                ("--metadata", metadata, metadata),
                ("--metadata", metadata, hardlink),
                ("--metadata", metadata, symlink),
                ("--inventory", metadata, metadata),
            ):
                with self.subTest(option=option, output=output):
                    result = subprocess.run([
                        "python3", TOOL, option, input_path,
                        "--collection", collection, "--output", output,
                    ], capture_output=True, text=True)
                    self.assertEqual(result.returncode, 2)
                    self.assertIn("output must be different", result.stderr)
                    self.assertEqual(collection.read_bytes(), b"collection must survive")
                    self.assertEqual(metadata.read_text(), "metadata must survive")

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
            self.assertEqual(len(valid), 128 + 6 * 32)
            self.assertEqual(valid[:8], b"LIXNUBM1")
            self.assertEqual(struct.unpack_from("<IIII", valid, 8), (1, 128, 32, 6))
            self.assertEqual(struct.unpack_from("<QQ", valid, 32), (0x08000000, 0x200000))
            collection_bytes = collection.read_bytes()
            self.assertEqual(valid[64:96], hashlib.sha256(collection_bytes).digest())
            self.assertEqual(struct.unpack_from("<QQQ", valid, 104),
                             (0x100000, 0x1e8000, 0x406b928))
            entries = [struct.unpack_from("<IIQQQ", valid, 128 + i * 32) for i in range(6)]
            self.assertEqual([entry[0] for entry in entries], [1, 1, 1, 2, 1, 1])
            self.assertTrue(all(entry[3] for entry in entries))
            for index, (kind, _, _, length, source_offset) in enumerate(entries):
                if kind == 1:
                    with self.subTest(copy_entry=index):
                        self.assertNotEqual(collection_bytes[source_offset + length - 1], 0)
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

    def test_real_manifest_has_full_coverage_and_rehearsed_image_digest(self):
        report, source, expected = real_scale_fixture(tail_bytes=8)
        source_digest = hashlib.sha256(source).hexdigest()
        with tempfile.TemporaryDirectory() as directory, patch.dict(
            BUILD_REAL.__globals__, {"PINNED_COLLECTION": (len(source), source_digest)}
        ):
            collection = Path(directory) / "collection.bin"
            collection.write_bytes(source)
            manifest, count, image_bytes, digest = BUILD_REAL(report, collection)

        self.assertEqual(count, SEGMENTS + 2)
        self.assertEqual(image_bytes, len(expected))
        self.assertEqual(digest, source_digest)
        self.assertEqual(len(manifest), 184 + count * 32)
        self.assertEqual(manifest[:8], b"LIXNUBM1")
        self.assertEqual(struct.unpack_from("<IIII", manifest, 8), (2, 184, 32, count))
        self.assertEqual(manifest[64:96], bytes.fromhex(source_digest))
        self.assertEqual(struct.unpack_from("<QQQ", manifest, 104),
                         (PAGE_BYTES, 2 * PAGE_BYTES + TEXT_EXTRA_BYTES + 0x20,
                          len(expected) - PAGE_BYTES + 0x120))
        self.assertEqual(struct.unpack_from("<QQQ", manifest, 128), (OUTER_HEADER_BYTES, 64, 64))
        self.assertEqual(manifest[152:184], hashlib.sha256(expected).digest())

        entries = list(struct.iter_unpack("<IIQQQ", manifest[184:]))
        self.assertEqual(sum(kind == 1 for kind, *_ in entries), SEGMENTS)
        self.assertIn((2, 0, GAP_OFFSET, GAP_BYTES, 0), entries)
        self.assertIn((2, 0, len(expected) - PAGE_BYTES - 8, 8, 0), entries)
        actual = bytearray()
        for kind, flags, offset, size, file_offset in entries:
            self.assertEqual((flags, offset), (0, len(actual)))
            self.assertGreater(size, 0)
            self.assertIn(kind, (1, 2))
            actual.extend(source[file_offset:file_offset + size] if kind == 1 else bytes(size))
        self.assertEqual(actual, expected)

    def test_inventory_profile_rejects_unverified_or_inconsistent_input(self):
        report, source, _ = real_scale_fixture()
        source_digest = hashlib.sha256(source).hexdigest()
        with tempfile.TemporaryDirectory() as directory, patch.dict(
            BUILD_REAL.__globals__, {"PINNED_COLLECTION": (len(source), source_digest)}
        ):
            directory = Path(directory)
            collection = directory / "collection.bin"
            collection.write_bytes(source)
            for field, value in (("source_digest_verified", False), ("sha256", "0" * 64)):
                with self.subTest(field=field), self.assertRaisesRegex(ValueError, "verified pinned Intel Tahoe OTA"):
                    BUILD_REAL({**report, field: value}, collection)
            malformed = copy.deepcopy(report)
            malformed["ota_boot_collection"]["fileset"]["chained_fixups"]["datasize"] = "0x1000"
            with self.assertRaisesRegex(ValueError, "outer_fixups does not match"):
                BUILD_REAL(malformed, collection)
            collection.write_bytes(b"x" + source[1:])
            with self.assertRaisesRegex(ValueError, "source SHA-256 does not match inventory"):
                BUILD_REAL(report, collection)

            inventory = directory / "inventory.json"
            inventory.write_text(json.dumps(report), encoding="utf-8")
            output = directory / "manifest.bin"
            result = subprocess.run([
                "python3", TOOL, "--inventory", inventory, "--collection", collection, "--output", output,
            ], capture_output=True, text=True)
            self.assertEqual(result.returncode, 2)
            self.assertIn("does not identify the pinned Intel BootKC", result.stderr)
            self.assertFalse(output.exists())


if __name__ == "__main__":
    unittest.main()
