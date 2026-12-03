#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Start QEMU through the launcher and verify its UEFI guest stays running."""

import os
from pathlib import Path
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import time
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]


class UefiLaunchTest(unittest.TestCase):
    def terminate_qemu(self, qemu, force_tree=False):
        if os.name == "nt":
            if qemu.poll() is None or force_tree:
                try:
                    subprocess.run(
                        ["taskkill", "/PID", str(qemu.pid), "/T", "/F"],
                        stdout=subprocess.PIPE,
                        stderr=subprocess.STDOUT,
                        text=True,
                        timeout=10,
                        check=False,
                    )
                except (OSError, subprocess.TimeoutExpired):
                    if qemu.poll() is None:
                        try:
                            qemu.kill()
                        except OSError:
                            pass
        elif qemu.poll() is None:
            qemu.send_signal(signal.SIGTERM)

    @mock.patch("os.name", "nt")
    @mock.patch("subprocess.run", side_effect=subprocess.TimeoutExpired("taskkill", 10))
    def test_windows_cleanup_kills_launcher_when_taskkill_times_out(self, run):
        qemu = mock.Mock(pid=123, poll=mock.Mock(return_value=None))

        UefiLaunchTest().terminate_qemu(qemu)

        run.assert_called_once()
        qemu.kill.assert_called_once_with()

    @mock.patch("os.name", "nt")
    @mock.patch("subprocess.run", side_effect=OSError("taskkill could not start"))
    def test_windows_cleanup_falls_back_when_taskkill_cannot_start(self, run):
        qemu = mock.Mock(pid=123, poll=mock.Mock(return_value=None))
        qemu.kill.side_effect = OSError("process already exited")

        UefiLaunchTest().terminate_qemu(qemu)

        run.assert_called_once()
        qemu.kill.assert_called_once_with()

    def test_windows_firmware_discovery_uses_qemu_install_data_dir(self):
        with tempfile.TemporaryDirectory() as directory:
            install_dir = Path(directory) / "qemu"
            data_dir = install_dir / "share" / "qemu"
            data_dir.mkdir(parents=True)
            code = data_dir / "edk2-aarch64-code.fd"
            variables = data_dir / "edk2-aarch64-vars.fd"
            fallback_variables = data_dir / "edk2-arm-vars.fd"
            code.touch()
            variables.touch()
            fallback_variables.touch()

            path_type = type(install_dir)
            with mock.patch.object(sys.modules[__name__], "Path", path_type):
                with mock.patch("os.name", "nt"):
                    with mock.patch.dict(
                        os.environ,
                        {"QEMU_FIRMWARE_CODE": "", "QEMU_FIRMWARE_VARS": ""},
                    ):
                        with mock.patch(
                            "shutil.which",
                            return_value=str(install_dir / "qemu-system-aarch64.exe"),
                        ):
                            with mock.patch(
                                "subprocess.run",
                                side_effect=AssertionError(
                                    "Windows discovery must not run qemu -L help"
                                ),
                            ) as run:
                                self.assertEqual(self.firmware_pair(), (code, variables))

            run.assert_not_called()

    def test_windows_firmware_discovery_uses_msys2_data_dir(self):
        with tempfile.TemporaryDirectory() as directory:
            prefix_dir = Path(directory) / "ucrt64"
            binary_dir = prefix_dir / "bin"
            data_dir = prefix_dir / "share" / "qemu"
            binary_dir.mkdir(parents=True)
            data_dir.mkdir(parents=True)
            qemu = binary_dir / "qemu-system-aarch64.exe"
            qemu.touch()
            code = data_dir / "edk2-aarch64-code.fd"
            variables = data_dir / "edk2-arm-vars.fd"
            code.touch()
            variables.touch()

            path_type = type(binary_dir)
            with mock.patch.object(sys.modules[__name__], "Path", path_type):
                with mock.patch("os.name", "nt"):
                    with mock.patch.dict(
                        os.environ,
                        {"QEMU_FIRMWARE_CODE": "", "QEMU_FIRMWARE_VARS": ""},
                    ):
                        with mock.patch("shutil.which", return_value=str(qemu)):
                            with mock.patch(
                                "subprocess.run",
                                side_effect=AssertionError(
                                    "Windows discovery must not run qemu -L help"
                                ),
                            ) as run:
                                self.assertEqual(self.firmware_pair(), (code, variables))

            run.assert_not_called()

    def test_firmware_discovery_timeout_is_reported(self):
        path_type = type(Path())
        with mock.patch.object(sys.modules[__name__], "Path", path_type):
            with mock.patch("os.name", "posix"):
                with mock.patch.dict(
                    os.environ,
                    {"QEMU_FIRMWARE_CODE": "", "QEMU_FIRMWARE_VARS": ""},
                ):
                    with mock.patch("shutil.which", return_value="qemu-system-aarch64"):
                        with mock.patch(
                            "subprocess.run",
                            side_effect=subprocess.TimeoutExpired(
                                "qemu-system-aarch64 -L help", 15
                            ),
                        ) as run:
                            with self.assertRaisesRegex(
                                AssertionError, "QEMU firmware discovery did not finish"
                            ):
                                self.firmware_pair()
        self.assertEqual(run.call_args.kwargs["timeout"], 15)

    def firmware_pair(self):
        code_override = os.environ.get("QEMU_FIRMWARE_CODE")
        vars_override = os.environ.get("QEMU_FIRMWARE_VARS")
        if code_override or vars_override:
            self.assertTrue(code_override and vars_override, "set both QEMU_FIRMWARE_CODE and QEMU_FIRMWARE_VARS")
            code, variables = Path(code_override), Path(vars_override)
            self.assertTrue(code.is_file(), f"missing UEFI code image: {code}")
            self.assertTrue(variables.is_file(), f"missing UEFI variables template: {variables}")
            return code, variables

        pairs = (
            ("AAVMF_CODE.fd", "AAVMF_VARS.fd"),
            ("edk2-aarch64-code.fd", "edk2-aarch64-vars.fd"),
            ("edk2-aarch64-code.fd", "edk2-arm-vars.fd"),
        )
        directories = [Path("/usr/share/AAVMF")]
        qemu = shutil.which("qemu-system-aarch64")
        if qemu:
            qemu_directory = Path(qemu).parent
            directories.extend((
                qemu_directory,
                qemu_directory / "share",
                qemu_directory / "share" / "qemu",
                qemu_directory.parent / "share" / "qemu",
            ))
            if os.name != "nt":
                try:
                    result = subprocess.run(
                        [qemu, "-L", "help"],
                        stdout=subprocess.PIPE,
                        stderr=subprocess.STDOUT,
                        text=True,
                        errors="replace",
                        timeout=15,
                        check=False,
                    )
                except subprocess.TimeoutExpired:
                    self.fail(
                        "QEMU firmware discovery did not finish within 15 seconds "
                        "(qemu-system-aarch64 -L help)"
                    )
                directories.extend(Path(line.strip()) for line in (result.stdout or "").splitlines()
                                   if line.strip())
        for directory in directories:
            for code_name, vars_name in pairs:
                code = directory / code_name
                variables = directory / vars_name
                if code.is_file() and variables.is_file():
                    return code, variables
        self.fail("could not find matching AArch64 UEFI images; see `qemu-system-aarch64 -L help`")

    def wait_for_qemu_window(self, qemu, expected_titles, deadline):
        tree_output = ""
        title_pattern = re.compile(r'^\s*(0x[0-9a-fA-F]+)\s+"([^\"]+)"')
        while time.monotonic() < deadline and qemu.poll() is None:
            try:
                tree = subprocess.run(
                    ["xwininfo", "-root", "-tree"],
                    stdout=subprocess.PIPE,
                    stderr=subprocess.STDOUT,
                    text=True,
                    timeout=2,
                    check=False,
                )
                tree_output = tree.stdout or ""
                for line in tree_output.splitlines():
                    match = title_pattern.match(line)
                    if not match:
                        continue
                    title = self._normalize_window_title(match.group(2))
                    if title not in expected_titles:
                        continue
                    detail = subprocess.run(
                        ["xwininfo", "-id", match.group(1)],
                        stdout=subprocess.PIPE,
                        stderr=subprocess.STDOUT,
                        text=True,
                        timeout=2,
                        check=False,
                    )
                    detail_output = detail.stdout or ""
                    width = self._window_dimension(detail_output, "Width")
                    height = self._window_dimension(detail_output, "Height")
                    if (
                        detail.returncode == 0
                        and "Map State: IsViewable" in detail_output
                        and width >= 640
                        and height >= 480
                    ):
                        return True, tree_output
            except (OSError, subprocess.TimeoutExpired) as error:
                tree_output = f"{tree_output}\nxwininfo failed: {error}"
            time.sleep(0.25)
        return False, tree_output

    @staticmethod
    def _window_dimension(output, name):
        match = re.search(rf"^\s*{name}:\s*(\d+)\s*$", output, re.MULTILINE)
        return int(match.group(1)) if match else 0

    @staticmethod
    def _normalize_window_title(title):
        return re.sub(r" - Press Ctrl-Alt-G to exit grab$", "", title)

    def test_sdl_window_title_suffix_is_normalized(self):
        title = "QEMU (xnulinux-uefi,window=Test-0) - Press Ctrl-Alt-G to exit grab"
        self.assertEqual(
            self._normalize_window_title(title), "QEMU (xnulinux-uefi,window=Test-0)"
        )

    def start_guest(self, graphical=False):
        qemu_binary = shutil.which("qemu-system-aarch64")
        missing = []
        if not qemu_binary:
            missing.append("qemu-system-aarch64")
        if not shutil.which("qemu-img"):
            missing.append("qemu-img")
        if missing:
            message = "missing QEMU executable(s): " + ", ".join(missing)
            if os.environ.get("QEMU_TEST_REQUIRED") == "1":
                self.fail(message)
            self.skipTest(message)
        if graphical and not shutil.which("xwininfo"):
            if os.environ.get("QEMU_TEST_REQUIRED") == "1":
                self.fail("missing xwininfo; install x11-utils to validate the graphical window")
            self.skipTest("xwininfo is not installed")
        firmware_code, firmware_vars_template = self.firmware_pair()

        with tempfile.TemporaryDirectory() as directory:
            vm_dir = Path(directory)
            disk = vm_dir / "guest.qcow2"
            firmware_vars = vm_dir / "guest-vars.fd"
            serial_log = vm_dir / "guest-serial.log"
            subprocess.run(
                ["qemu-img", "create", "-q", "-f", "qcow2", str(disk), "1G"],
                timeout=30,
                check=True,
            )
            firmware_vars.write_bytes(firmware_vars_template.read_bytes())

            command = [
                sys.executable,
                str(ROOT / "scripts/qemu-vm.py"),
                str(disk),
                "--qemu", qemu_binary,
                "--firmware-code", str(firmware_code),
                "--firmware-vars", str(firmware_vars),
                "--serial-log", str(serial_log),
                "--memory", "1024",
                "--cpus", "1",
            ]
            guest_name = "xnulinux-uefi,window=Test"
            window_titles = {
                f"QEMU ({guest_name})",
                f"QEMU ({guest_name}) (0)",
                f"QEMU ({guest_name}-0)",
            }
            if graphical:
                command += ["--graphical", "--window-title", guest_name]
                display_backend = os.environ.get("QEMU_TEST_DISPLAY_BACKEND")
                if display_backend:
                    command += ["--display-backend", display_backend]
            qemu = subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
            guest_window_seconds = 30
            guest_window_deadline = time.monotonic() + guest_window_seconds
            window_found = False
            window_output = ""
            timed_out = False
            try:
                if graphical:
                    window_found, window_output = self.wait_for_qemu_window(
                        qemu, window_titles, guest_window_deadline
                    )
                try:
                    qemu.wait(timeout=max(0, guest_window_deadline - time.monotonic()))
                except subprocess.TimeoutExpired:
                    timed_out = True
            finally:
                self.terminate_qemu(qemu)
                try:
                    output, _ = qemu.communicate(timeout=10)
                except subprocess.TimeoutExpired:
                    self.terminate_qemu(qemu, force_tree=True)
                    if qemu.poll() is None:
                        qemu.kill()
                    output, _ = qemu.communicate(timeout=10)
            serial_output = (
                serial_log.read_text(errors="replace") if serial_log.is_file() else ""
            )
            combined_output = (output or "") + serial_output
            if not timed_out:
                self.fail(
                    f"QEMU exited before the UEFI guest could be stopped "
                    f"({qemu.returncode}):\n{combined_output}"
                )
            self.assertIsNotNone(qemu.returncode, combined_output)
            if os.name != "nt":
                self.assertEqual(qemu.returncode, 0, combined_output)
            if os.name != "nt":
                self.assertIn(
                    "UEFI Interactive Shell",
                    combined_output,
                    "QEMU serial output did not show the UEFI shell "
                    f"(code={firmware_code}, vars={firmware_vars_template}, "
                    f"exit={qemu.returncode}):\n{combined_output}",
                )
            # The Windows QEMU/EDK2 runner emits no UART banner. The timed_out
            # check above still requires the guest process to survive the boot window.
            if graphical:
                if not window_found:
                    display_environment = "\n".join(
                        f"  {name}={os.environ.get(name, '<unset>')}"
                        for name in (
                            "DISPLAY",
                            "SDL_VIDEODRIVER",
                            "SDL_RENDER_DRIVER",
                            "WAYLAND_DISPLAY",
                            "XDG_SESSION_TYPE",
                        )
                    )
                    self.fail(
                        "visible QEMU top-level window did not appear in Xvfb during "
                        f"the {guest_window_seconds}-second guest window.\n"
                        f"backend={os.environ.get('QEMU_TEST_DISPLAY_BACKEND', '<unset>')}\n"
                        f"display environment:\n{display_environment}\n"
                        f"QEMU exit code: {qemu.returncode}\n"
                        f"last xwininfo output:\n{window_output}\n"
                        f"QEMU output:\n{combined_output}"
                    )

    def test_launcher_starts_headless_uefi_guest(self):
        self.start_guest()

    @unittest.skipUnless(os.environ.get("QEMU_TEST_GRAPHICAL") == "1", "graphical QEMU CI is not enabled")
    def test_launcher_starts_graphical_uefi_guest(self):
        self.start_guest(graphical=True)


if __name__ == "__main__":
    unittest.main()
