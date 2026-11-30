#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Exercise the rebuild's SDK-link placement with a disposable DroidVM fixture."""

import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]


class RebuildNetincTests(unittest.TestCase):
    def test_standalone_kcc_prepares_and_cleans_sdk_overlay(self):
        with tempfile.TemporaryDirectory() as temp:
            parent = Path(temp)
            dvm = parent / "DroidVM with spaces"
            headers = dvm / "toolchains/sdks/test.sdk/System/Library/Frameworks/Kernel.framework/Headers"
            storage = headers / "IOKit/storage"
            storage.mkdir(parents=True)
            (storage / "IOBlockStorageDevice.h").touch()
            sdk_include = dvm / "toolchains/sdks/test.sdk/usr/include"
            sdk_include.mkdir(parents=True)
            (sdk_include / "TargetConditionals.h").touch()
            compiler = parent / "fake-compiler"
            compiler.write_text(
                '#!/bin/sh\nset -eu\nprevious=\nfor argument do\n'
                '  if [ "$previous" = -idirafter ] && [ -L "$argument/IOKit/storage" ]; then\n'
                '    test -f "$argument/TargetConditionals.h"\n'
                '    printf "%s\\n%s\\n" "$argument" "$(readlink "$argument/IOKit/storage")" > "$CAPTURE"\n'
                '  fi\n  previous=$argument\ndone\n', encoding="utf-8")
            compiler.chmod(0o755)
            source = parent / "unit.c"
            source.write_text("int value;\n", encoding="utf-8")
            recipe = {"directory": str(parent), "file": str(source),
                      "arguments": [str(compiler), "-c", str(source), "-o", "ignored.o"]}
            tree = dvm / "out/x12377/build/xnu/k27-obj/DEVELOPMENT_ARM64_BCM2837"
            for name in ("bsd/DEVELOPMENT/bsd_init.o.json", "iokit/DEVELOPMENT/IOPlatformExpert.cpo.json"):
                path = tree / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(json.dumps(recipe), encoding="utf-8")
            capture = parent / "capture"
            # Exercise relative paths: the compiler runs in this parent directory.
            env = dict(os.environ, DVM=dvm.name, CAPTURE=str(capture))
            env.pop("NETINC", None)

            def compile_once():
                return subprocess.run(
                    [sys.executable, str(ROOT / "scripts/free-kc/kcc.py"), str(parent / "out"),
                     "--kext-view", str(source)], env=env, cwd=parent,
                    capture_output=True, text=True, timeout=30,
                )

            result = compile_once()
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            netinc, actual_storage = capture.read_text().splitlines()
            self.assertEqual(actual_storage, str(storage))
            self.assertEqual(Path(netinc).parent, Path("/tmp"))
            self.assertFalse(Path(netinc).exists())

            custom = parent / "user netinc"
            (custom / "IOKit").mkdir(parents=True)
            (custom / "IOKit/storage").symlink_to(storage, target_is_directory=True)
            (custom / "TargetConditionals.h").symlink_to(sdk_include / "TargetConditionals.h")
            env["NETINC"] = str(custom)
            result = compile_once()
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertEqual(capture.read_text().splitlines()[0], str(custom))
            self.assertTrue(custom.is_dir())

    def test_sdk_links_stay_outside_checkout_for_both_collections(self):
        for apple_collection, fail_kext in ((False, False), (True, False), (False, True)):
            with self.subTest(apple_collection=apple_collection, fail_kext=fail_kext), tempfile.TemporaryDirectory() as temp:
                parent = Path(temp)
                parent.chmod(0o755)
                checkout = parent / "checkout with spaces"
                dvm = parent / "droidvm with spaces"
                stubs = parent / "stubs"
                stubs.mkdir()

                def write(path, content="", executable=False):
                    path.parent.mkdir(parents=True, exist_ok=True)
                    path.write_text(content, encoding="utf-8")
                    if executable:
                        path.chmod(0o755)

                def stub(name, body):
                    write(stubs / name, "#!/bin/sh\nset -eu\n" + body + "\n", True)

                (checkout / "scripts").mkdir(parents=True)
                shutil.copy2(ROOT / "scripts/sdk-netinc.sh", checkout / "scripts/sdk-netinc.sh")
                write(checkout / "xnu-patches/test.patch", "+++ b/test\n")
                for path in ("include/test.h", "corecrypto/include/corecrypto/test.h",
                             "corecrypto/kernel/test.c"):
                    write(checkout / "xnu-patches" / path)
                for name in ("XnuCPU", "XnuDisk", "XnuDrm"):
                    write(checkout / "kexts" / name / f"{name}.json", "{}\n")
                    write(checkout / "kexts" / name / f"{name}.cpp")
                write(dvm / "k27/build-kernel27.sh", "#!/bin/sh\ntouch out/k27/kernel-k27.macho\n", True)
                write(dvm / "k27/segaddrs.sh", "fixture\n")
                (dvm / "out/k27/xnu").mkdir(parents=True)
                if apple_collection:
                    write(dvm / "out/kc/kc27.bin")
                sdk = dvm / "toolchains/sdks/test.sdk"
                headers = sdk / "System/Library/Frameworks/Kernel.framework/Headers"
                write(headers / "IOKit/storage/IOBlockStorageDevice.h")
                write(headers / "IOKit/hid/IOHIDDevice.h")
                for family in ("hidsystem", "graphics"):
                    (headers / "IOKit" / family).mkdir(parents=True)
                (headers / "HIDDriverKit").mkdir()
                write(sdk / "usr/include/TargetConditionals.h")

                stub("git", 'if [ "$1" = clone ]; then\n  for last do :; done\n'
                     '  mkdir -p "$last"; touch "$last/IOEthernetController.h"\nfi')
                stub("python3", 'printf "%s\\n" "$*" >> "$STUB_LOG"\n'
                     'if [ "$1" = scripts/build-native-kext.py ]; then\n'
                     '  previous=\n  for argument do\n'
                     '    if [ "$previous" = -I ]; then\n'
                     '      test -L "$argument/IOKit/storage"\n'
                     '      test -f "$argument/TargetConditionals.h"\n'
                     '      printf "netinc=%s\\nstorage=%s\\n" "$argument" '
                     '"$(readlink "$argument/IOKit/storage")" >> "$STUB_LOG"\n'
                     '      if [ -L "$argument/IOKit/network" ]; then echo network-link >> "$STUB_LOG"; fi\n'
                     '    fi\n    previous=$argument\n  done\n'
                     '  if [ "${STUB_FAIL_KEXT:-0}" = 1 ] && [ "$2" = XnuDisk ]; then exit 42; fi\n'
                     'fi\necho wrote')
                stub("sudo", "exit 0")
                stub("sync", "exit 0")
                # The real rebuild uses this fixed temporary name during Apple layout fitting.
                stub("cp", 'if [ "$2" = /tmp/segaddrs.before ]; then\n'
                     '  /bin/cp "$1" "$STUB_SEGADDRS"\nelse\n  /bin/cp "$@"\nfi')
                stub("cmp", 'if [ "$1" = /tmp/segaddrs.before ]; then\n'
                     '  /usr/bin/cmp "$STUB_SEGADDRS" "$2"\nelse\n  /usr/bin/cmp "$@"\nfi')
                env = dict(os.environ, POC=str(checkout), DVM=str(dvm),
                           PATH=str(stubs) + os.pathsep + os.environ["PATH"],
                           STUB_LOG=str(parent / "commands"),
                           STUB_SEGADDRS=str(parent / "segaddrs.before"),
                           STUB_FAIL_KEXT="1" if fail_kext else "0")
                result = subprocess.run(["bash", str(ROOT / "scripts/vm-xnu-rebuild.sh")],
                                        env=env, capture_output=True, text=True, timeout=30)
                if fail_kext:
                    self.assertNotEqual(result.returncode, 0)
                    self.assertIn("kext XnuDisk is required", result.stderr)
                else:
                    self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                commands = (parent / "commands").read_text(encoding="utf-8")
                netinc = Path(next(line[len("netinc="):] for line in commands.splitlines()
                                   if line.startswith("netinc=")))
                self.assertEqual(netinc.parent, Path("/tmp"))
                self.assertFalse(netinc.exists())
                self.assertFalse((checkout / "build/netinc").exists())
                self.assertIn("scripts/build-native-kext.py XnuDisk", commands)
                self.assertIn(f"-I {netinc}", commands)
                self.assertIn(f"storage={headers / 'IOKit/storage'}", commands)
                if apple_collection:
                    self.assertIn("network-link", commands)

                # A completed rebuild must leave a checkout usable by the system guard.
                if not fail_kext and hasattr(os, "geteuid") and os.geteuid() == 0:
                    scripts = checkout / "scripts"
                    scripts.mkdir(exist_ok=True)
                    for name in ("install.sh", "verify-global-checkout.py"):
                        shutil.copy2(ROOT / "scripts" / name, scripts / name)
                    write(scripts / "xnulinux", "#!/bin/sh\nexit 0\n", True)
                    installed = subprocess.run([str(scripts / "install.sh"), "--prefix", str(parent / "system")],
                                               capture_output=True, text=True, timeout=30)
                    self.assertEqual(installed.returncode, 0, installed.stdout + installed.stderr)


if __name__ == "__main__":
    unittest.main()
