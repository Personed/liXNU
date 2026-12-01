#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Integration checks for the privileged system wrapper's checkout guard."""

import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]


@unittest.skipUnless(hasattr(os, "geteuid") and os.geteuid() == 0, "requires root")
class SystemWrapperTrustTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(dir="/tmp")
        self.addCleanup(self.temp.cleanup)
        self.parent = Path(self.temp.name).resolve()
        self.parent.chmod(0o755)
        self.checkout = self.parent / "checkout with spaces"
        self.scripts = self.checkout / "scripts"
        self.scripts.mkdir(parents=True)
        self.checkout.chmod(0o755)
        self.scripts.chmod(0o755)
        for name in ("install.sh", "verify-global-checkout.py"):
            shutil.copy2(ROOT / "scripts" / name, self.scripts / name)
        self.cli = self.scripts / "xnulinux"
        self.cli.write_text(
            '#!/bin/sh\ncase "$1" in doctor) echo fixture-doctor ;; '
            'boot) exec /bin/sh "$XNULINUX_HOME/scripts/action.sh" ;; esac\n',
            encoding="utf-8",
        )
        self.cli.chmod(0o755)
        self.action = self.scripts / "action.sh"
        self.action.write_text("#!/bin/sh\necho ACTION_EXECUTED\n", encoding="utf-8")
        self.action.chmod(0o755)
        self.prefix = self.parent / "prefix"
        self.wrapper = self.prefix / "bin/xnulinux"

    def install(self):
        return subprocess.run(
            [str(self.scripts / "install.sh"), "--prefix", str(self.prefix)],
            capture_output=True, text=True,
        )

    def boot(self):
        return subprocess.run([str(self.wrapper), "boot"], capture_output=True, text=True, timeout=5)

    def test_install_rejects_a_user_owned_descendant(self):
        os.chown(self.action, 65534, 65534)
        result = self.install()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("not owned by root", result.stderr)
        self.assertFalse(self.wrapper.exists())

    def test_root_wrapper_rechecks_ownership_and_permissions(self):
        result = self.install()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("ACTION_EXECUTED", self.boot().stdout)

        os.chown(self.action, 65534, 65534)
        result = self.boot()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("not owned by root", result.stderr)
        self.assertNotIn("ACTION_EXECUTED", result.stdout)

        os.chown(self.action, 0, 0)
        self.action.chmod(0o775)
        result = self.boot()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("writable by group or others", result.stderr)
        self.assertNotIn("ACTION_EXECUTED", result.stdout)

        self.action.chmod(0o755)
        self.assertIn("ACTION_EXECUTED", self.boot().stdout)

    def test_nonroot_invocation_stays_unprivileged(self):
        result = self.install()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.prefix.chmod(0o755)
        self.wrapper.parent.chmod(0o755)
        os.chown(self.action, 65534, 65534)
        self.action.write_text("#!/bin/sh\n/usr/bin/id -u\n", encoding="utf-8")
        result = subprocess.run(
            [str(self.wrapper), "boot"], capture_output=True, text=True,
            preexec_fn=lambda: (os.setgid(65534), os.setuid(65534)),
        )
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout.strip(), "65534")

    def test_internal_link_is_allowed_and_external_link_is_rejected(self):
        link = self.scripts / "link.sh"
        link.symlink_to("action.sh")
        result = self.install()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("ACTION_EXECUTED", self.boot().stdout)
        link.unlink()
        external = self.parent / "external.sh"
        external.write_text("#!/bin/sh\nexit 0\n", encoding="utf-8")
        link.symlink_to(external)
        result = self.boot()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("absolute links are not allowed", result.stderr)

    def test_link_cannot_leave_checkout_and_return_through_user_directory(self):
        external = self.parent / "external"
        external.mkdir()
        (external / "back").symlink_to(self.scripts, target_is_directory=True)
        os.chown(external, 65534, 65534)
        os.lchown(external / "back", 65534, 65534)
        (self.scripts / "link.sh").symlink_to("../../external/back/action.sh")
        result = self.install()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("link leaves the checkout", result.stderr)
        self.assertFalse(self.wrapper.exists())

    def test_guard_symlink_is_rejected_before_python_can_execute_it(self):
        guard = self.scripts / "verify-global-checkout.py"
        guard.unlink()
        marker = self.parent / "guard-ran"
        untrusted = self.parent / "untrusted.py"
        untrusted.write_text(f"open({str(marker)!r}, 'w').write('ran')\n", encoding="utf-8")
        os.chown(untrusted, 65534, 65534)
        guard.symlink_to(untrusted)
        result = self.install()
        self.assertNotEqual(result.returncode, 0)
        self.assertFalse(marker.exists())
        self.assertFalse(self.wrapper.exists())

    def test_prefix_cannot_use_symlink_then_parent_to_create_elsewhere(self):
        outside = self.parent / "outside"
        outside.mkdir()
        (outside / "child").mkdir()
        link = self.parent / "link"
        link.symlink_to(outside / "child", target_is_directory=True)
        os.chown(outside, 65534, 65534)
        prefix = link / ".." / "unexpected"
        result = subprocess.run(
            [str(self.scripts / "install.sh"), "--prefix", str(prefix)],
            capture_output=True, text=True,
        )
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("parent components are not allowed", result.stderr)
        self.assertFalse((outside / "unexpected").exists())

    def test_global_wrapper_directory_must_be_protected(self):
        self.prefix.mkdir()
        self.prefix.chmod(0o777)
        result = self.install()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("writable by group or others", result.stderr)
        self.assertFalse(self.wrapper.exists())

    def test_double_slash_prefix_cannot_hide_sticky_writable_bin(self):
        self.wrapper.parent.mkdir(parents=True)
        self.wrapper.parent.chmod(0o1777)
        prefix = "//" + str(self.prefix).lstrip("/")
        result = subprocess.run(
            [str(self.scripts / "install.sh"), "--prefix", prefix],
            capture_output=True, text=True,
        )
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("multiple leading slashes", result.stderr)
        self.assertFalse(self.wrapper.exists())

    def test_existing_wrapper_symlink_is_not_followed(self):
        self.wrapper.parent.mkdir(parents=True)
        target = self.parent / "target"
        target.write_text("unchanged", encoding="utf-8")
        self.wrapper.symlink_to(target)
        result = self.install()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("refusing unsafe existing system-wide wrapper", result.stderr)
        self.assertEqual(target.read_text(encoding="utf-8"), "unchanged")

    def test_directory_alias_cannot_hide_a_sticky_writable_target(self):
        link = self.parent / "link-to-tmp"
        link.symlink_to("/tmp", target_is_directory=True)
        result = subprocess.run(
            ["/usr/bin/python3", "-I", "-S", str(self.scripts / "verify-global-checkout.py"),
             "--directory", str(link)],
            capture_output=True, text=True,
        )
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("directory symlinks are not allowed", result.stderr)

    def test_fifo_in_checkout_is_rejected_without_opening_it(self):
        result = self.install()
        self.assertEqual(result.returncode, 0, result.stderr)
        os.mkfifo(self.scripts / "unexpected-fifo")
        result = self.boot()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("not a regular file or directory", result.stderr)


if __name__ == "__main__":
    unittest.main()
