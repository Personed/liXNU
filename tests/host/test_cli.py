#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Tests for the unified xnulinux CLI and install.sh."""

import os
import json
import pathlib
import shutil
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
CLI = ROOT / "scripts" / "xnulinux"
INSTALLER = ROOT / "scripts" / "install.sh"
CHECKOUT_GUARD = ROOT / "scripts" / "verify-global-checkout.py"
DIRECT_BOOT = ROOT / "scripts" / "xnulinux-boot.sh"


class TestCliAndInstaller(unittest.TestCase):
    def simulated_user_env(self, tmp, *, without_python=False, sudo_log=None):
        shim = pathlib.Path(tmp) / "shim"
        shim.mkdir(exist_ok=True)
        fake_id = shim / "id"
        fake_id.write_text("#!/bin/sh\nprintf '1000\\n'\n", encoding="utf-8")
        fake_id.chmod(0o755)
        if sudo_log is not None:
            fake_sudo = shim / "sudo"
            fake_sudo.write_text(
                '#!/bin/sh\nprintf "called\\n" >> "$SUDO_LOG"\nexit 97\n', encoding="utf-8"
            )
            fake_sudo.chmod(0o755)
        if without_python:
            fake_python = shim / "python3"
            fake_python.write_text("#!/bin/sh\nexit 127\n", encoding="utf-8")
            fake_python.chmod(0o755)
        env = {**os.environ, "PATH": f"{shim}{os.pathsep}{os.environ.get('PATH', '')}"}
        if sudo_log is not None:
            env["SUDO_LOG"] = str(sudo_log)
        return env

    def make_install_fixture(self, tmp):
        checkout = pathlib.Path(tmp) / "repo space 'single' \"double\" $dollar"
        scripts = checkout / "scripts"
        scripts.mkdir(parents=True)
        fixture_installer = scripts / "install.sh"
        shutil.copy2(INSTALLER, fixture_installer)
        shutil.copy2(CHECKOUT_GUARD, scripts / "verify-global-checkout.py")
        fixture_cli = scripts / "xnulinux"
        fixture_cli.write_text(
            '#!/bin/sh\nprintf \'root=%s\\narg=%s\\n\' "$XNULINUX_HOME" "${1:-}"\n',
            encoding="utf-8",
        )
        fixture_cli.chmod(0o755)
        return checkout.resolve(), fixture_installer

    def test_help_doctor_status(self):
        for cmd in ("help", "doctor", "status"):
            res = subprocess.run([str(CLI), cmd], capture_output=True, text=True, check=True)
            self.assertTrue(res.stdout.strip())

    def test_build_modules_uses_the_selected_headers_architecture(self):
        with tempfile.TemporaryDirectory(dir="/tmp") as tmp:
            headers = pathlib.Path(tmp) / "kernel headers"
            config = headers / "include" / "config" / "auto.conf"
            config.parent.mkdir(parents=True)
            checkout = (pathlib.Path(tmp) / "checkout").resolve()
            (checkout / "scripts").mkdir(parents=True)
            make = pathlib.Path(tmp) / "make"
            make.write_text('#!/bin/sh\nprintf "%s\\n" "$@"\n', encoding="utf-8")
            make.chmod(0o755)

            for selected, inherited, expected_arch_args in (
                ("CONFIG_X86_64=y", "arm64", ["ARCH=x86_64"]),
                ("CONFIG_ARM64=y", "x86_64", ["ARCH=arm64"]),
                ("CONFIG_PPC64=y", "powerpc", []),
            ):
                with self.subTest(selected=selected, inherited=inherited):
                    config.write_text(f"{selected}\n", encoding="utf-8")
                    env = {
                        **os.environ,
                        "PATH": f"{tmp}{os.pathsep}{os.environ.get('PATH', '')}",
                        "KDIR": str(headers),
                        "ARCH": inherited,
                        "XNULINUX_HOME": str(checkout),
                    }
                    result = subprocess.run(
                        [str(CLI), "build-modules"], env=env, capture_output=True, text=True, check=True
                    )
                    make_args = ["-C", str(headers), *expected_arch_args]
                    self.assertEqual(
                        result.stdout.splitlines()[:-1],
                        [
                            *make_args, f"M={checkout / 'fki-ko'}", "modules",
                            *make_args, f"M={checkout / 'xnu-ko'}",
                            f"KBUILD_EXTRA_SYMBOLS={checkout / 'fki-ko' / 'Module.symvers'}", "modules",
                        ],
                    )

    def test_build_modules_handles_special_checkout_paths_and_cleans_up(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp) / "repo space 'single' \"double\" $dollar"
            scripts = root / "scripts"
            scripts.mkdir(parents=True)
            cli = scripts / "xnulinux"
            shutil.copy2(CLI, cli)
            for name in ("fki-ko", "xnu-ko"):
                (root / name).mkdir()
                (root / name / "source-marker").write_text(name)
                (root / name / "stale.o").write_text("old output")
            (root / "xnu-patches/include").mkdir(parents=True)
            (root / "xnu-patches/include/linux64_abi.h").write_text("abi")
            headers = pathlib.Path(tmp) / "headers"
            config = headers / "include" / "config" / "auto.conf"
            config.parent.mkdir(parents=True)
            config.write_text("CONFIG_X86_64=y\n", encoding="utf-8")
            shim = pathlib.Path(tmp) / "shim"
            shim.mkdir()
            fake_make = shim / "make"
            fake_make.write_text(
                "#!/usr/bin/env python3\n"
                "import json, os, pathlib, sys\n"
                "args = sys.argv[1:]\n"
                "module = pathlib.Path(next(a[2:] for a in args if a.startswith('M=')))\n"
                "record = {'args': args, 'module': str(module), 'resolved': str(module.resolve()),\n"
                "          'source': (module / 'source-marker').read_text(),\n"
                "          'abi': (module.parent / 'xnu-patches/include/linux64_abi.h').read_text()}\n"
                "with open(os.environ['FAKE_MAKE_LOG'], 'a', encoding='utf-8') as log:\n"
                "    log.write(json.dumps(record) + '\\n')\n"
                "if args[-1] == 'clean':\n"
                "    (module / 'stale.o').unlink(missing_ok=True)\n"
                "    sys.exit(0)\n"
                "if (module / 'stale.o').exists(): sys.exit(44)\n"
                "if os.environ.get('FAIL_BUILD') == '1': sys.exit(42)\n"
                "if module.name == 'fki-ko':\n"
                "    (module / 'Module.symvers').write_text('0x1\\tfki_symbol\\t' + str(module / 'fki') + '\\tEXPORT_SYMBOL\\t\\n')\n"
                "    (module / 'fki.ko').write_text('fki')\n"
                "else:\n"
                "    symbols = pathlib.Path(next(a.split('=', 1)[1] for a in args if a.startswith('KBUILD_EXTRA_SYMBOLS=')))\n"
                "    if 'fki_symbol' not in symbols.read_text(): sys.exit(43)\n"
                "    (module / 'Module.symvers').write_text('')\n"
                "    (module / 'xnu.ko').write_text('xnu')\n",
                encoding="utf-8",
            )
            fake_make.chmod(0o755)
            log = pathlib.Path(tmp) / "make.jsonl"
            env = {
                **os.environ,
                "PATH": f"{shim}{os.pathsep}{os.environ.get('PATH', '')}",
                "XNULINUX_HOME": str(root),
                "KDIR": str(headers),
                "ARCH": "arm64",
                "KCFLAGS": "-DUSER_C_FLAG",
                "KAFLAGS": "-DUSER_ASM_FLAG",
                "FAKE_MAKE_LOG": str(log),
            }
            for fail, relative in ((False, False), (False, True), (True, True)):
                with self.subTest(fail=fail, relative=relative):
                    log.unlink(missing_ok=True)
                    home = root.name if relative else str(root)
                    result = subprocess.run(
                        [str(cli), "build-modules"], cwd=tmp,
                        env={**env, "XNULINUX_HOME": home, "FAIL_BUILD": "1" if fail else "0"},
                        capture_output=True, text=True,
                    )
                    self.assertEqual(result.returncode, 42 if fail else 0, result.stderr)
                    records = [json.loads(line) for line in log.read_text().splitlines()]
                    self.assertEqual(len(records), 3 if fail else 4)
                    stage = pathlib.Path(records[0]["module"]).parent
                    self.assertFalse(stage.parent.exists(), "temporary build directory was not removed")
                    for index, record in enumerate(records):
                        self.assertEqual(pathlib.Path(record["module"]).parent, stage)
                        self.assertFalse(any(ch.isspace() for ch in record["module"]))
                        self.assertEqual(record["resolved"], str(pathlib.Path(record["module"]).resolve()))
                        self.assertNotEqual(record["resolved"], str((root / record["source"]).resolve()))
                        self.assertEqual(record["source"], "fki-ko" if index % 2 == 0 else "xnu-ko")
                        self.assertEqual(record["abi"], "abi")
                        self.assertIn("ARCH=x86_64", record["args"])
                        prefix_map = f"-ffile-prefix-map={stage}=/usr/src/lixnu"
                        self.assertIn(f"KCFLAGS=-DUSER_C_FLAG {prefix_map}", record["args"])
                        self.assertIn(f"KAFLAGS=-DUSER_ASM_FLAG {prefix_map}", record["args"])
                    if not fail:
                        self.assertTrue((root / "fki-ko/fki.ko").is_file())
                        self.assertTrue((root / "xnu-ko/xnu.ko").is_file())
                        self.assertEqual((root / "fki-ko/Module.symvers").read_text(),
                                         "0x1\tfki_symbol\tfki\tEXPORT_SYMBOL\t\n")
                        self.assertTrue((root / "fki-ko/stale.o").exists())
                        self.assertIn(str(pathlib.Path(home) / "fki-ko/fki.ko"), result.stdout)

    def test_screenshot(self):
        with tempfile.TemporaryDirectory() as tmp:
            fb = os.path.join(tmp, "fb.raw")
            out = os.path.join(tmp, "out.png")
            with open(fb, "wb") as f:
                f.write(b"\x00\x80\xff\xff" * 4)
            env = {**os.environ, "FB_DUMP": fb}
            subprocess.run([str(CLI), "screenshot", out, "2", "2"], env=env, check=True, capture_output=True)
            with open(out, "rb") as f:
                self.assertEqual(f.read(8), b"\x89PNG\r\n\x1a\n")

    def test_missing_optional_scripts_report_cleanly(self):
        with tempfile.TemporaryDirectory() as tmp:
            # Isolated minimal tree without optional PR #3 / PR #9 scripts
            scripts_dir = pathlib.Path(tmp) / "scripts"
            scripts_dir.mkdir()
            shutil.copy2(CLI, scripts_dir / "xnulinux")
            (scripts_dir / "xnu-console.sh").write_text("#!/bin/bash\nexit 0\n", encoding="utf-8")
            env = {**os.environ, "XNULINUX_HOME": tmp}

            res_vnc = subprocess.run([str(scripts_dir / "xnulinux"), "vnc"], env=env, capture_output=True, text=True)
            self.assertNotEqual(res_vnc.returncode, 0)
            self.assertIn("xnu-vnc.py", res_vnc.stderr)

            res_vm = subprocess.run([str(scripts_dir / "xnulinux"), "vm"], env=env, capture_output=True, text=True)
            self.assertNotEqual(res_vm.returncode, 0)
            self.assertIn("qemu-vm.py", res_vm.stderr)

            res_con = subprocess.run(
                [str(scripts_dir / "xnulinux"), "console", "--local"], env=env, capture_output=True, text=True
            )
            self.assertNotEqual(res_con.returncode, 0)
            self.assertIn("--local", res_con.stderr)

    def test_non_arm64_guards_boot_and_setup_mem(self):
        if os.uname().machine == "aarch64":
            self.skipTest("host is aarch64")
        res_boot = subprocess.run([str(CLI), "boot"], capture_output=True, text=True)
        self.assertNotEqual(res_boot.returncode, 0)
        self.assertIn("ARM64", res_boot.stderr)

        res_mem = subprocess.run([str(CLI), "setup-mem", "--dry-run"], capture_output=True, text=True)
        self.assertNotEqual(res_mem.returncode, 0)
        self.assertIn("ARM64", res_mem.stderr)

    def test_stop_checks_host_before_sudo(self):
        with tempfile.TemporaryDirectory() as tmp:
            shim = pathlib.Path(tmp)
            fake_uname = shim / "uname"
            fake_uname.write_text('#!/bin/sh\nprintf "%s\\n" "$TEST_HOST"\n', encoding="utf-8")
            fake_uname.chmod(0o755)
            sudo_log = shim / "sudo.log"
            module_check_log = shim / "module-check.log"
            console_in = shim / "console-in"
            fake_sudo = shim / "sudo"
            fake_sudo.write_text('#!/bin/sh\nprintf "%s\\n" "$*" >> "$TEST_SUDO_LOG"\nexit 99\n', encoding="utf-8")
            fake_sudo.chmod(0o755)
            bash_env = shim / "bash-env.sh"
            # Simulate an idle ARM64 host without consulting the test runner's modules.
            bash_env.write_text(
                '[() {\n'
                '  if [[ "$*" == "! -d /sys/module/xnu ]" ]]; then\n'
                '    : > "$TEST_MODULE_CHECK_LOG"\n'
                '    return 0\n'
                '  fi\n'
                '  builtin [ "$@"\n'
                '}\n',
                encoding="utf-8",
            )
            env = {
                **os.environ,
                "PATH": f"{shim}{os.pathsep}{os.environ.get('PATH', '')}",
                "TEST_SUDO_LOG": str(sudo_log),
                "TEST_MODULE_CHECK_LOG": str(module_check_log),
                "CONSOLE_IN": str(console_in),
                "BASH_ENV": str(bash_env),
            }
            for host in ("Linux x86_64", "Darwin arm64"):
                for command in (CLI, DIRECT_BOOT):
                    with self.subTest(host=host, command=command.name):
                        result = subprocess.run(
                            [str(command), "stop"],
                            env={**env, "TEST_HOST": host},
                            capture_output=True,
                            text=True,
                        )
                        self.assertEqual(result.returncode, 1, result)
                        self.assertIn(f"requires ARM64 Linux for direct hosted XNU (detected {host})", result.stderr)
                        self.assertFalse(sudo_log.exists())
                        self.assertFalse(module_check_log.exists())
                        self.assertFalse(console_in.exists())

            for command in (CLI, DIRECT_BOOT):
                with self.subTest(host="Linux aarch64", command=command.name):
                    result = subprocess.run(
                        [str(command), "stop"],
                        env={**env, "TEST_HOST": "Linux aarch64"},
                        capture_output=True,
                        text=True,
                    )
                    self.assertEqual(result.returncode, 0, result)
                    self.assertIn("no hosted system is running", result.stdout)
                    self.assertEqual(sudo_log.read_text(encoding="utf-8").splitlines(), ["systemctl stop xnudrmd"])
                    self.assertTrue(module_check_log.exists())
                    self.assertFalse(console_in.exists())
                    sudo_log.unlink()
                    module_check_log.unlink()

    def test_install_relative_prefix_and_uninstall(self):
        with tempfile.TemporaryDirectory() as tmp:
            # Install using a relative --prefix, then run from another working directory
            env = self.simulated_user_env(tmp)
            subprocess.run(
                [str(INSTALLER), "--prefix", "relprefix"], cwd=tmp, env=env, check=True, capture_output=True, text=True
            )
            installed = pathlib.Path(tmp) / "relprefix" / "bin" / "xnulinux"
            self.assertTrue(installed.is_file())
            res = subprocess.run([str(installed), "doctor"], cwd="/", check=True, capture_output=True, text=True)
            self.assertIn("=== xnulinux PC check ===", res.stdout)
            subprocess.run(
                [str(INSTALLER), "--prefix", "relprefix", "--uninstall"],
                cwd=tmp,
                env=env,
                check=True,
                capture_output=True,
                text=True,
            )
            self.assertFalse(installed.exists())

    def test_install_and_uninstall_absolute_prefix_without_python(self):
        with tempfile.TemporaryDirectory() as tmp:
            env = self.simulated_user_env(tmp, without_python=True)
            prefix = pathlib.Path(tmp) / "absolute-prefix"
            installed = prefix / "bin" / "xnulinux"
            subprocess.run(
                [str(INSTALLER), "--prefix", str(prefix)], env=env, check=True, capture_output=True, text=True
            )
            self.assertTrue(installed.is_file())
            subprocess.run(
                [str(INSTALLER), "--prefix", str(prefix), "--uninstall"],
                env=env,
                check=True,
                capture_output=True,
                text=True,
            )
            self.assertFalse(installed.exists())

    def test_user_install_wrapper_preserves_shell_special_checkout_path(self):
        with tempfile.TemporaryDirectory() as tmp:
            sudo_log = pathlib.Path(tmp) / "sudo.log"
            env = self.simulated_user_env(tmp, sudo_log=sudo_log)
            checkout, fixture_installer = self.make_install_fixture(tmp)
            prefix = pathlib.Path(tmp) / "prefix space 'single' \"double\" $dollar"
            installed = prefix / "bin" / "xnulinux"

            result = subprocess.run(
                [str(fixture_installer), "--prefix", str(prefix)],
                env=env,
                capture_output=True,
                text=True,
            )
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertFalse(sudo_log.exists(), "user install must not call sudo")
            launched = subprocess.run(
                [str(installed), "probe"], cwd="/", env=env, capture_output=True, text=True
            )
            self.assertEqual(launched.returncode, 0, launched.stderr)
            self.assertEqual(launched.stdout, f"root={checkout}\narg=probe\n")

    def test_system_install_wrapper_preserves_shell_special_checkout_path(self):
        if not hasattr(os, "geteuid") or os.geteuid() != 0:
            self.skipTest("requires root to exercise the system-wide install branch")
        with tempfile.TemporaryDirectory(dir="/tmp") as tmp:
            public_root = pathlib.Path(tmp)
            public_root.chmod(0o755)
            checkout, fixture_installer = self.make_install_fixture(tmp)
            checkout.chmod(0o755)
            (checkout / "scripts").chmod(0o755)
            fixture_installer.chmod(0o755)

            shim = public_root / "shim"
            shim.mkdir()
            sudo_log = public_root / "sudo.log"
            fake_sudo = shim / "sudo"
            fake_sudo.write_text(
                '#!/bin/sh\nprintf "called\\n" >> "$SUDO_LOG"\nexit 97\n', encoding="utf-8"
            )
            fake_sudo.chmod(0o755)
            env = {
                **os.environ,
                "PATH": f"{shim}{os.pathsep}{os.environ.get('PATH', '')}",
                "SUDO_LOG": str(sudo_log),
            }
            prefix = public_root / "system prefix 'single' \"double\" $dollar"
            installed = prefix / "bin" / "xnulinux"

            result = subprocess.run(
                [str(fixture_installer), "--prefix", str(prefix)],
                env=env,
                capture_output=True,
                text=True,
            )
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertFalse(sudo_log.exists(), "root install must not call sudo")
            self.assertTrue(installed.is_file())
            launched = subprocess.run(
                [str(installed), "probe"], cwd="/", env=env, capture_output=True, text=True
            )
            self.assertEqual(launched.returncode, 0, launched.stderr)
            self.assertEqual(launched.stdout, f"root={checkout}\narg=probe\n")

    def test_system_install_rejects_private_checkout_parent(self):
        if not hasattr(os, "geteuid") or os.geteuid() != 0:
            self.skipTest("requires root to exercise system-wide install checks")
        with tempfile.TemporaryDirectory() as tmp:
            private = pathlib.Path(tmp) / "private"
            private.mkdir(mode=0o700)
            checkout = private / "xnulinux"
            scripts = checkout / "scripts"
            scripts.mkdir(parents=True)
            fixture_installer = scripts / "install.sh"
            shutil.copy2(INSTALLER, fixture_installer)
            shutil.copy2(CHECKOUT_GUARD, scripts / "verify-global-checkout.py")
            fixture_cli = scripts / "xnulinux"
            fixture_cli.write_text("#!/bin/sh\nexit 0\n", encoding="utf-8")
            fixture_cli.chmod(0o755)

            prefix = pathlib.Path(tmp) / "system-prefix"
            result = subprocess.run(
                [str(fixture_installer), "--prefix", str(prefix)], capture_output=True, text=True
            )
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("refusing system-wide install", result.stderr)
            self.assertFalse((prefix / "bin" / "xnulinux").exists())

    def test_system_install_succeeds_from_public_root_owned_checkout(self):
        if not hasattr(os, "geteuid") or os.geteuid() != 0:
            self.skipTest("requires root to exercise system-wide install checks")
        with tempfile.TemporaryDirectory(dir="/tmp") as tmp:
            public_root = pathlib.Path(tmp)
            public_root.chmod(0o755)
            checkout = public_root / "public-checkout"
            scripts = checkout / "scripts"
            scripts.mkdir(parents=True, mode=0o755)
            checkout.chmod(0o755)
            scripts.chmod(0o755)
            fixture_installer = scripts / "install.sh"
            shutil.copy2(INSTALLER, fixture_installer)
            shutil.copy2(CHECKOUT_GUARD, scripts / "verify-global-checkout.py")
            fixture_cli = scripts / "xnulinux"
            fixture_cli.write_text("#!/bin/sh\nprintf 'fixture-doctor-ok\\n'\n", encoding="utf-8")
            fixture_cli.chmod(0o755)

            prefix = public_root / "system-prefix"
            installed = prefix / "bin" / "xnulinux"
            result = subprocess.run(
                [str(fixture_installer), "--prefix", str(prefix)], capture_output=True, text=True
            )
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertTrue(installed.is_file())
            self.assertEqual(installed.stat().st_mode & 0o777, 0o755)
            launched = subprocess.run(
                [str(installed), "doctor"], cwd=public_root, capture_output=True, text=True
            )
            self.assertEqual(launched.returncode, 0, launched.stderr)
            self.assertEqual(launched.stdout, "fixture-doctor-ok\n")


if __name__ == "__main__":
    unittest.main()
