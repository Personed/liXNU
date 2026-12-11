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


def check_chain(path, create=False):
    """Check each directory as traversed; reject aliases and parent components."""
    if path.startswith("//"):
        fail(path, "multiple leading slashes are not allowed")
    if ".." in path.split(os.sep):
        fail(path, "parent components are not allowed")
    start = os.path.abspath(path)
    current = os.sep
    components = [part for part in start.split(os.sep) if part]
    for part in [None] + components:
        if part is not None:
            current = os.path.join(current, part)
        try:
            info = os.lstat(current)
        except FileNotFoundError:
            if not create:
                raise
            os.mkdir(current, 0o755)
            info = os.lstat(current)
        if info.st_uid != 0:
            fail(current, "not owned by root")
        if stat.S_ISLNK(info.st_mode):
            fail(current, "directory symlinks are not allowed")
        if not stat.S_ISDIR(info.st_mode):
            fail(current, "not a directory")
        if info.st_mode & 0o022:
            if current == start or not info.st_mode & stat.S_ISVTX:
                fail(current, "writable by group or others")
    return start


def check_link(root, path):
    """Resolve relative links step by step without ever leaving the checkout."""
    current = os.path.dirname(path)
    pending = [os.path.basename(path)]
    links = 0
    while pending:
        part = pending.pop(0)
        if part in ("", "."):
            continue
        if part == "..":
            if current == root:
                fail(path, "link leaves the checkout")
            current = os.path.dirname(current)
            continue
        current = os.path.join(current, part)
        info = os.lstat(current)
        if info.st_uid != 0:
            fail(current, "not owned by root")
        if stat.S_ISLNK(info.st_mode):
            links += 1
            if links > 40:
                fail(path, "too many symbolic links")
            target = os.readlink(current)
            if os.path.isabs(target):
                fail(path, "absolute links are not allowed")
            current = os.path.dirname(current)
            pending = target.split(os.sep) + pending
        elif not (stat.S_ISDIR(info.st_mode) or stat.S_ISREG(info.st_mode)):
            fail(current, "not a regular file or directory")
        elif info.st_mode & 0o022:
            fail(current, "writable by group or others")
        elif pending and not stat.S_ISDIR(info.st_mode):
            fail(current, "not a directory")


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
                check_link(root, path)
            elif not (stat.S_ISDIR(info.st_mode) or stat.S_ISREG(info.st_mode)):
                fail(path, "not a regular file or directory")
            elif info.st_mode & 0o022:
                fail(path, "writable by group or others")


def main(argv):
    if len(argv) == 2:
        operation, path = check_checkout, argv[1]
    elif len(argv) == 3 and argv[1] == "--directory":
        operation, path = check_chain, argv[2]
    elif len(argv) == 3 and argv[1] == "--create-directory":
        operation, path = lambda path: check_chain(path, create=True), argv[2]
    else:
        print("usage: verify-global-checkout.py [--directory|--create-directory] PATH", file=sys.stderr)
        return 2
    try:
        operation(path)
    except (OSError, UnsafePath, ValueError) as error:
        print(f"xnulinux: unsafe system checkout or wrapper directory: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
