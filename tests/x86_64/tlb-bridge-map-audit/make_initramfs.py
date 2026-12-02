#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Build a deterministic initramfs for the built-in map-audit fixture."""

import gzip
from pathlib import Path
import stat
import sys


def write_archive(output, init_path, busybox_path):
    with open(output, "wb") as archive_file:
        with gzip.GzipFile(filename="", mode="wb", fileobj=archive_file, mtime=0) as archive:
            inode = 0

            def entry(name, mode, data=b"", major=0, minor=0):
                nonlocal inode
                inode += 1
                path = name.encode("ascii") + b"\0"
                fields = (inode, mode, 0, 0, 1, 0, len(data), 0, 0,
                          major, minor, len(path), 0)
                header = b"070701" + "".join(
                    f"{field:08x}" for field in fields
                ).encode("ascii")
                archive.write(header + path)
                archive.write(b"\0" * (-(len(header) + len(path)) % 4))
                archive.write(data)
                archive.write(b"\0" * (-len(data) % 4))

            for directory in ("bin", "dev", "proc", "sys"):
                entry(directory, stat.S_IFDIR | 0o755)
            entry("dev/console", stat.S_IFCHR | 0o600, major=5, minor=1)
            entry("dev/null", stat.S_IFCHR | 0o666, major=1, minor=3)
            entry("init", stat.S_IFREG | 0o755, Path(init_path).read_bytes())
            entry("bin/busybox", stat.S_IFREG | 0o755, Path(busybox_path).read_bytes())
            entry("TRAILER!!!", 0)


if __name__ == "__main__":
    if len(sys.argv) != 4:
        raise SystemExit("usage: make_initramfs.py OUTPUT INIT BUSYBOX_STATIC")
    write_archive(sys.argv[1], sys.argv[2], sys.argv[3])
