#!/bin/bash
# SPDX-License-Identifier: APSL-2.0
set -euo pipefail

REPO=$(cd "$(dirname "$0")/../.." && pwd)
STAGE=$(mktemp -d)
trap 'rm -rf "$STAGE"' EXIT
mkdir -p "$STAGE/osfmk/i386" "$STAGE/osfmk/kdp"
PIN=ac9718fb1af618d5ce8678d0dc6e8a58f252216f
SOURCE="$STAGE/osfmk/i386/i386_init.c"
PAL="$STAGE/osfmk/i386/pal_routines.c"
KDP="$STAGE/osfmk/kdp/kdp_udp.c"
PATCH="$REPO/scripts/x86_64/experimental-owned-pmap.patch"

if [ "$#" -eq 0 ]; then
  curl --fail --silent --show-error --location --max-time 60 \
    "https://raw.githubusercontent.com/apple-oss-distributions/xnu/$PIN/osfmk/i386/i386_init.c" \
    -o "$SOURCE"
elif [ "$#" -ge 1 ] && [ "$#" -le 3 ]; then
  cp -- "$1" "$SOURCE"
else
  echo "usage: $0 [PINNED_I386_INIT_C [PINNED_PAL_ROUTINES_C [PINNED_KDP_UDP_C]]]" >&2
  exit 2
fi
if [ "$#" -ge 2 ]; then
  cp -- "$2" "$PAL"
else
  curl --fail --silent --show-error --location --max-time 60 \
    "https://raw.githubusercontent.com/apple-oss-distributions/xnu/$PIN/osfmk/i386/pal_routines.c" \
    -o "$PAL"
fi
if [ "$#" -eq 3 ]; then
  cp -- "$3" "$KDP"
else
  curl --fail --silent --show-error --location --max-time 60 \
    "https://raw.githubusercontent.com/apple-oss-distributions/xnu/$PIN/osfmk/kdp/kdp_udp.c" \
    -o "$KDP"
fi

check_source() {
  printf '%s  %s\n' '37df8205df9ae1e594bba4642a5f106a44eba3e9f9fc65ffc6c0c725b66ad492' \
    "$SOURCE" | sha256sum -c -
}

check_source
printf '%s  %s\n' '0f2025e4fd376ef784d719bd3d8897ed5e5bd786f79ef2b16725227c12dae3d6' "$PAL" | sha256sum -c -
printf '%s  %s\n' 'a26bc6a8911fb64c4e0cec429fcf75b74a2918c5bc1de20fad627565a4152c1c' "$KDP" | sha256sum -c -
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
sed -n '/^kdp_serial_setmode(boolean_t active)$/,/^}$/p' "$KDP" > "$STAGE/kdp-serial.c"
"${CC:-cc}" -E -P -x c -DXNU_LINUX_HOSTED_PMAP "$STAGE/kdp-serial.c" > "$STAGE/kdp-hosted.c"
"${CC:-cc}" -E -P -x c "$STAGE/kdp-serial.c" > "$STAGE/kdp-native.c"
grep -q 'return FALSE;' "$STAGE/kdp-hosted.c"
if grep -q 'return FALSE;' "$STAGE/kdp-native.c"; then
  echo "native serial KDP behavior changed" >&2
  exit 1
fi
# The KDP caller ignores setmode's return, so registration must be guarded too.
sed -n '/^kdp_init(void)$/,/^}$/p' "$KDP" > "$STAGE/kdp-init.c"
"${CC:-cc}" -E -P -x c -D__x86_64__ -DCONFIG_SERIAL_KDP=1 \
  -DXNU_LINUX_HOSTED_PMAP "$STAGE/kdp-init.c" > "$STAGE/kdp-init-hosted.c"
"${CC:-cc}" -E -P -x c -D__x86_64__ -DCONFIG_SERIAL_KDP=1 \
  "$STAGE/kdp-init.c" > "$STAGE/kdp-init-native.c"
python3 - "$STAGE/kdp-init-hosted.c" "$STAGE/kdp-init-native.c" <<'PY'
import sys
from pathlib import Path

hosted, native = (Path(path).read_text() for path in sys.argv[1:])
marker = 'kprintf("Initializing serial KDP\\n");'
for source in (hosted, native):
    assert source.count(marker) == 1
    start = source.index(marker)
    assert start < source.index("kdp_register_link(NULL, kdp_serial_setmode);", start)
    assert start < source.index("kdp_register_send_receive(kdp_serial_send, kdp_serial_receive);", start)
assert hosted[:hosted.index(marker)].rstrip().endswith("return;")
assert not native[:native.index(marker)].rstrip().endswith("return;")
PY
"${CC:-cc}" -std=c11 -O2 -Wall -Wextra -Werror -Wstrict-prototypes \
  -I"$STAGE/osfmk" "$REPO/tests/x86_64/test-xnu-hosted-boot-memory.c" \
  -o "$STAGE/test-boot-memory"
"$STAGE/test-boot-memory"
git -C "$STAGE" apply --whitespace=error --reverse "$PATCH"
check_source
printf '%s  %s\n' '0f2025e4fd376ef784d719bd3d8897ed5e5bd786f79ef2b16725227c12dae3d6' "$PAL" | sha256sum -c -
printf '%s  %s\n' 'a26bc6a8911fb64c4e0cec429fcf75b74a2918c5bc1de20fad627565a4152c1c' "$KDP" | sha256sum -c -
test ! -e "$STAGE/osfmk/i386/linux_hosted_boot_memory.h"
