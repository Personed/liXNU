#!/bin/bash
# SPDX-License-Identifier: APSL-2.0
set -euo pipefail

if [ "$#" -ne 1 ] || [ ! -f "$1" ]; then
  echo "usage: $0 PATH_TO_PINNED_XNU_I386_BOOT_H" >&2
  exit 2
fi

repo=$(cd "$(dirname "$0")/../.." && pwd)
tmp=$(mktemp -d)
trap 'rm -f -- "$tmp/boot.h" "$tmp/reader.o" "$tmp/test-reader"; rmdir -- "$tmp"' EXIT

# Check the private copy that the compiler will actually read.
cp -- "$1" "$tmp/boot.h"
printf '%s  %s\n' \
  263825e4a59eda35532cdbbc4a27cc6470ba48a040c3ddd2e60b4f3cd5ec4dd7 \
  "$tmp/boot.h" | sha256sum --check --strict --status || {
  echo 'XNU i386 boot.h does not match the public xnu-12377.121.6 source pin' >&2
  exit 1
}

"${CC:-cc}" -m64 -std=c11 -Wall -Wextra -Werror -fsyntax-only \
  -I"$tmp" "$repo/tests/x86_64/test-x86-boot-args-source-pin.c"
echo 'XNU_X86_BOOT_ARGS_SOURCE_PIN_PASS'

compiler=${CC:-cc}
"$compiler" -m64 -std=c11 -O2 -Wall -Wextra -Werror -ffreestanding \
  -fno-stack-protector -fno-asynchronous-unwind-tables -fno-unwind-tables \
  -mno-red-zone -mgeneral-regs-only -fcf-protection=none \
  -I"$tmp" -c "$repo/xnu-ko/x86_64_cooperative_boot_reader.c" -o "$tmp/reader.o"

undefined=$(nm -u "$tmp/reader.o")
relocations=$(LC_ALL=C readelf -rW "$tmp/reader.o")
if [[ -n "$undefined" || "$relocations" != *'There are no relocations in this file.' ]]; then
  echo 'The freestanding boot reader must have no undefined symbols or relocations' >&2
  exit 1
fi
objdump -d "$tmp/reader.o"

"$compiler" -m64 -std=c11 -Wall -Wextra -Werror -I"$tmp" \
  "$repo/tests/x86_64/test-x86-cooperative-boot-reader.c" "$tmp/reader.o" -o "$tmp/test-reader"
"$tmp/test-reader"
echo 'XNU_X86_COOPERATIVE_BOOT_READER_PASS'
