#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
import json
import runpy
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
VERIFIER = runpy.run_path(str(ROOT / "scripts/x86_64/verify-xnu-hosted-compile.py"))


class HostedCompileTest(unittest.TestCase):
    def test_requires_define_for_each_patched_source(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            source = root / "source"
            obj = root / "obj"
            obj.mkdir()
            fragments = []
            for index, name in enumerate(sorted(VERIFIER["REQUIRED"])):
                fragment = obj / f"{index}.o.json"
                record = {
                    "directory": str(source),
                    "file": name,
                    "arguments": ["clang", "-DXNU_LINUX_HOSTED_PMAP=1", "-c", name],
                }
                fragment.write_text(json.dumps(record) + ",", encoding="utf-8")
                fragments.append((fragment, record))
            VERIFIER["verify"](obj, source)
            consumer = obj / "consumer.o.json"
            consumer_record = {
                "directory": str(source),
                "file": "bsd/kern/consumer.c",
                "arguments": ["clang", "-mkernel", "-c", "bsd/kern/consumer.c"],
            }
            consumer.write_text(json.dumps(consumer_record), encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "define missing"):
                VERIFIER["verify"](obj, source)
            consumer_record["arguments"].append("-DXNU_LINUX_HOSTED_PMAP=1")
            consumer.write_text(json.dumps(consumer_record), encoding="utf-8")
            VERIFIER["verify"](obj, source)
            consumer.unlink()
            fragment, record = fragments[0]
            record["arguments"] = ["clang", "-D", "XNU_LINUX_HOSTED_PMAP=1", "-c", record["file"]]
            fragment.write_text(json.dumps(record), encoding="utf-8")
            VERIFIER["verify"](obj, source)
            record["arguments"].append("-UXNU_LINUX_HOSTED_PMAP")
            fragment.write_text(json.dumps(record), encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "define missing"):
                VERIFIER["verify"](obj, source)
            fragment, record = fragments[0]
            record["arguments"] = ["clang", "-c", record["file"]]
            fragment.write_text(json.dumps(record), encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "define missing"):
                VERIFIER["verify"](obj, source)
            fragment.unlink()
            with self.assertRaisesRegex(ValueError, "commands missing"):
                VERIFIER["verify"](obj, source)


if __name__ == "__main__":
    unittest.main()
