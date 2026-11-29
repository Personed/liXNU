#!/bin/bash
# SPDX-License-Identifier: APSL-2.0
set -euo pipefail

REPO=$(cd "$(dirname "$0")/../.." && pwd)
STAGE=$(mktemp -d)
trap 'rm -rf "$STAGE"' EXIT
mkdir -p "$STAGE/osfmk/i386"
PIN=ac9718fb1af618d5ce8678d0dc6e8a58f252216f
SOURCE="$STAGE/osfmk/i386/i386_init.c"
PAL="$STAGE/osfmk/i386/pal_routines.c"
PATCH="$REPO/scripts/x86_64/experimental-owned-pmap.patch"

if [ "$#" -eq 0 ]; then
  curl --fail --silent --show-error --location --max-time 60 \
    "https://raw.githubusercontent.com/apple-oss-distributions/xnu/$PIN/osfmk/i386/i386_init.c" \
    -o "$SOURCE"
elif [ "$#" -eq 1 ] || [ "$#" -eq 2 ]; then
  cp -- "$1" "$SOURCE"
else
  echo "usage: $0 [PINNED_I386_INIT_C [PINNED_PAL_ROUTINES_C]]" >&2
  exit 2
fi
if [ "$#" -eq 2 ]; then
  cp -- "$2" "$PAL"
else
  curl --fail --silent --show-error --location --max-time 60 \
    "https://raw.githubusercontent.com/apple-oss-distributions/xnu/$PIN/osfmk/i386/pal_routines.c" \
    -o "$PAL"
fi

check_source() {
  printf '%s  %s\n' '37df8205df9ae1e594bba4642a5f106a44eba3e9f9fc65ffc6c0c725b66ad492' \
    "$SOURCE" | sha256sum -c -
}

check_source
printf '%s  %s\n' '0f2025e4fd376ef784d719bd3d8897ed5e5bd786f79ef2b16725227c12dae3d6' "$PAL" | sha256sum -c -
git -C "$STAGE" init -q
git -C "$STAGE" apply --whitespace=error "$PATCH"
# Check the actual patched vstart call in both configurations.
sed -n '/^#if !defined(XNU_LINUX_HOSTED_PMAP)$/,/^#endif$/p' "$SOURCE" > "$STAGE/serial-guard.c"
test "$(grep -c 'pal_serial_init();' "$SOURCE")" -eq 1
test "$(grep -c 'pal_serial_init();' "$STAGE/serial-guard.c")" -eq 1
"${CC:-cc}" -E -P -x c -DXNU_LINUX_HOSTED_PMAP "$STAGE/serial-guard.c" > "$STAGE/hosted.c"
"${CC:-cc}" -E -P -x c "$STAGE/serial-guard.c" > "$STAGE/native.c"
if grep -q 'pal_serial_init();' "$STAGE/hosted.c"; then
  echo "hosted vstart still probes the physical serial port" >&2
  exit 1
fi
grep -q 'pal_serial_init();' "$STAGE/native.c"
sed -n '/^pal_serial_init(void)$/,/^}$/p' "$PAL" > "$STAGE/pal-serial.c"
"${CC:-cc}" -E -P -x c -DXNU_LINUX_HOSTED_PMAP "$STAGE/pal-serial.c" > "$STAGE/pal-hosted.c"
"${CC:-cc}" -E -P -x c "$STAGE/pal-serial.c" > "$STAGE/pal-native.c"
grep -q 'return 0;' "$STAGE/pal-hosted.c"
if grep -q 'serial_init();' "$STAGE/pal-hosted.c"; then
  echo "hosted PAL still probes the physical serial port" >&2
  exit 1
fi
grep -q 'return serial_init();' "$STAGE/pal-native.c"
"${CC:-cc}" -std=c11 -O2 -Wall -Wextra -Werror -Wstrict-prototypes \
  -I"$STAGE/osfmk" "$REPO/tests/x86_64/test-xnu-hosted-boot-memory.c" \
  -o "$STAGE/test-boot-memory"
"$STAGE/test-boot-memory"
git -C "$STAGE" apply --whitespace=error --reverse "$PATCH"
check_source
printf '%s  %s\n' '0f2025e4fd376ef784d719bd3d8897ed5e5bd786f79ef2b16725227c12dae3d6' "$PAL" | sha256sum -c -
test ! -e "$STAGE/osfmk/i386/linux_hosted_boot_memory.h"
