#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Check a checkout or wrapper directory before privileged execution."""

import os
import stat
import sys


class UnsafePath(Exception):
    pass


def fail(path, reason):
    raise UnsafePath(f"{path}: {reason}")


def check_chain(path):
    """Check physical and symlinked ancestors, allowing root-owned sticky parents."""
    start = os.path.abspath(path)

    def check_one_chain(candidate):
        current = candidate
        while True:
            info = os.lstat(current)
            if info.st_uid != 0:
                fail(current, "not owned by root")
            if stat.S_ISLNK(info.st_mode):
                # Its containing directory is checked in the next iteration.
                pass
            elif not stat.S_ISDIR(info.st_mode):
                fail(current, "not a directory")
            elif info.st_mode & 0o022:
                if current == candidate or not info.st_mode & stat.S_ISVTX:
                    fail(current, "writable by group or others")
            if current == os.path.dirname(current):
                break
            current = os.path.dirname(current)

    check_one_chain(start)
    physical = os.path.realpath(start)
    if physical != start:
        check_one_chain(physical)
    return physical


def check_checkout(root):
    root = check_chain(root)

    def on_error(error):
        raise error

    for directory, dirs, files in os.walk(root, followlinks=False, onerror=on_error):
        for name in dirs + files:
            path = os.path.join(directory, name)
            info = os.lstat(path)
            if info.st_uid != 0:
                fail(path, "not owned by root")
            if stat.S_ISLNK(info.st_mode):
                target = os.path.realpath(path)
                if not os.path.exists(path) or os.path.commonpath((root, target)) != root:
                    fail(path, "link is broken or points outside the checkout")
            elif not (stat.S_ISDIR(info.st_mode) or stat.S_ISREG(info.st_mode)):
                fail(path, "not a regular file or directory")
            elif info.st_mode & 0o022:
                fail(path, "writable by group or others")


def main(argv):
    if len(argv) == 2:
        operation, path = check_checkout, argv[1]
    elif len(argv) == 3 and argv[1] == "--directory":
        operation, path = check_chain, argv[2]
    else:
        print("usage: verify-global-checkout.py [--directory] PATH", file=sys.stderr)
        return 2
    try:
        operation(path)
    except (OSError, UnsafePath, ValueError) as error:
        print(f"xnulinux: unsafe system checkout or wrapper directory: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
