# SPDX-License-Identifier: GPL-2.0-only
"""Compare the recovery image on a FAT disk with its CNKL chunk digests."""

import argparse
import hashlib
import struct
import subprocess
import sys


# Version 1 layout used by the pinned OpenCorePkg macrecovery.py. Signature
# verification belongs to the macrecovery download step.
HEADER = struct.Struct("<4sIBBBxQQQ")
CHUNK = struct.Struct("<I32s")
RSA_SIGNATURE_BYTES = 256
READ_BYTES = 1024 * 1024


def verify_chunks(image, chunklist):
    header_bytes = chunklist.read(HEADER.size)
    if len(header_bytes) != HEADER.size:
        raise ValueError("recovery chunklist header is truncated")
    magic, size, version, digest_method, signature_method, count, offset, signature = (
        HEADER.unpack(header_bytes)
    )
    if (magic, size, version, digest_method, signature_method) != (b"CNKL", HEADER.size, 1, 1, 1):
        raise ValueError("unsupported recovery chunklist header")
    if not count or offset != HEADER.size or signature != offset + count * CHUNK.size:
        raise ValueError("invalid recovery chunklist offsets or count")

    for index in range(1, count + 1):
        entry = chunklist.read(CHUNK.size)
        if len(entry) != CHUNK.size:
            raise ValueError(f"recovery chunklist is truncated at chunk {index}")
        remaining, expected = CHUNK.unpack(entry)
        if not remaining:
            raise ValueError(f"recovery chunk {index} has zero length")

        digest = hashlib.sha256()
        while remaining:
            block = image.read(min(remaining, READ_BYTES))
            if not block:
                raise ValueError(f"recovery image is truncated at chunk {index}")
            digest.update(block)
            remaining -= len(block)
        if digest.digest() != expected:
            raise ValueError(f"recovery chunk {index} SHA-256 mismatch")

    if len(chunklist.read(RSA_SIGNATURE_BYTES)) != RSA_SIGNATURE_BYTES or chunklist.read(1):
        raise ValueError("recovery chunklist signature is truncated or has trailing data")
    if image.read(1):
        raise ValueError("recovery image has data beyond the last chunk")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("drive", help="mtools image and partition offset")
    parser.add_argument("image_name")
    parser.add_argument("chunklist_name")
    args = parser.parse_args()
    read_file = ["mtype", "-i", args.drive]
    directory = "::/com.apple.recovery.boot/"
    try:
        with subprocess.Popen(
            [*read_file, directory + args.image_name], stdout=subprocess.PIPE
        ) as image:
            with subprocess.Popen(
                [*read_file, directory + args.chunklist_name], stdout=subprocess.PIPE
            ) as chunklist:
                verify_chunks(image.stdout, chunklist.stdout)
                image_status = image.wait()
                chunklist_status = chunklist.wait()
                if image_status or chunklist_status:
                    raise ValueError("could not read the recovery pair from the temporary disk")
    except (OSError, ValueError) as error:
        print(f"xnulinux recovery disk: {error}", file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())
