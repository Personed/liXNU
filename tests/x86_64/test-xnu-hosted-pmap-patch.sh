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
PMAP="$STAGE/osfmk/i386/pmap.h"
PATCH="$REPO/scripts/x86_64/experimental-owned-pmap.patch"

if [ "$#" -eq 0 ]; then
  curl --fail --silent --show-error --location --max-time 60 \
    "https://raw.githubusercontent.com/apple-oss-distributions/xnu/$PIN/osfmk/i386/i386_init.c" \
    -o "$SOURCE"
elif [ "$#" -ge 1 ] && [ "$#" -le 4 ]; then
  cp -- "$1" "$SOURCE"
else
  echo "usage: $0 [PINNED_I386_INIT_C [PINNED_PAL_ROUTINES_C [PINNED_KDP_UDP_C [PINNED_PMAP_H]]]]" >&2
  exit 2
fi
if [ "$#" -ge 2 ]; then
  cp -- "$2" "$PAL"
else
  curl --fail --silent --show-error --location --max-time 60 \
    "https://raw.githubusercontent.com/apple-oss-distributions/xnu/$PIN/osfmk/i386/pal_routines.c" \
    -o "$PAL"
fi
if [ "$#" -ge 3 ]; then
  cp -- "$3" "$KDP"
else
  curl --fail --silent --show-error --location --max-time 60 \
    "https://raw.githubusercontent.com/apple-oss-distributions/xnu/$PIN/osfmk/kdp/kdp_udp.c" \
    -o "$KDP"
fi
if [ "$#" -eq 4 ]; then
  cp -- "$4" "$PMAP"
else
  curl --fail --silent --show-error --location --max-time 60 \
    "https://raw.githubusercontent.com/apple-oss-distributions/xnu/$PIN/osfmk/i386/pmap.h" \
    -o "$PMAP"
fi

check_source() {
  printf '%s  %s\n' '37df8205df9ae1e594bba4642a5f106a44eba3e9f9fc65ffc6c0c725b66ad492' \
    "$SOURCE" | sha256sum -c -
}

check_source
printf '%s  %s\n' '0f2025e4fd376ef784d719bd3d8897ed5e5bd786f79ef2b16725227c12dae3d6' "$PAL" | sha256sum -c -
printf '%s  %s\n' 'a26bc6a8911fb64c4e0cec429fcf75b74a2918c5bc1de20fad627565a4152c1c' "$KDP" | sha256sum -c -
printf '%s  %s\n' 'b20d8f8e277a40962d88b36e08046a3b3ba8fe04c0099fb4d3b79a63cb8e5b26' "$PMAP" | sha256sum -c -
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
python3 - "$KDP" "$STAGE" <<'PY'
import sys
from pathlib import Path

source = Path(sys.argv[1]).read_text()
stage = Path(sys.argv[2])
guard = "#if CONFIG_SERIAL_KDP && !defined(XNU_LINUX_HOSTED_PMAP)"
assert source.count(guard) == 4, "expected macro, serial-reporting, helper, and registration KDP guards"

def extract_block(source, start):
    lines = source.splitlines(keepends=True)
    depth = 0
    for end in range(start, len(lines)):
        directive = lines[end].lstrip().split(None, 1)[0:1]
        if directive and directive[0] in ("#if", "#ifdef", "#ifndef"):
            depth += 1
        elif directive and directive[0] == "#endif":
            depth -= 1
            if depth == 0:
                return "".join(lines[start:end + 1])
    raise AssertionError(f"unterminated block at line {start + 1}")

lines = source.splitlines(keepends=True)
starts = [i for i, line in enumerate(lines) if line.strip() == guard]
assert len(starts) == 4, "expected macro, serial-reporting, helper, and registration KDP guards"
blocks = [extract_block(source, start) for start in starts]
# These guards follow source order: macro, connection-wait report, helpers, registration.
(stage / "kdp-macro.c").write_text(blocks[0] + "\nKDP_SERIAL_ENABLED()\n")
(stage / "kdp-helpers.c").write_text(blocks[2])
(stage / "kdp-registration.c").write_text(blocks[3])
wait_start = next(i for i, line in enumerate(lines) if line.strip() == "kdp_connection_wait(void)")
wait_end = next(
    i for i in range(wait_start + 1, len(lines))
    if lines[i].strip() == "}" and not lines[i][0].isspace()
)
(stage / "kdp-connection-wait.c").write_text(
    blocks[0] + "\nstatic void\n" + "".join(lines[wait_start:wait_end + 1]),
)
init_start = next(i for i, line in enumerate(lines) if line.strip() == "kdp_init(void)")
init_end = next(
    i for i in range(init_start + 1, len(lines))
    if lines[i].strip() == "}" and not lines[i][0].isspace()
)
(stage / "kdp-init.c").write_text("void\n" + "".join(lines[init_start:init_end + 1]))
PY
preprocess_kdp() {
  local mode="$1" input="$2" output="$3"
  local hosted_flag=()
  if [ "$mode" = hosted ]; then
    hosted_flag=(-DXNU_LINUX_HOSTED_PMAP)
  fi
  "${CC:-cc}" -E -P -x c -D__x86_64__ -DCONFIG_SERIAL_KDP=1 \
    "${hosted_flag[@]}" "$input" > "$output"
}
for block in macro helpers registration connection-wait init; do
  preprocess_kdp hosted "$STAGE/kdp-$block.c" "$STAGE/kdp-$block-hosted.c"
  preprocess_kdp native "$STAGE/kdp-$block.c" "$STAGE/kdp-$block-native.c"
done
python3 - "$STAGE" <<'PY'
import re
import sys
from pathlib import Path

stage = Path(sys.argv[1])
hosted_macro = (stage / "kdp-macro-hosted.c").read_text().strip()
native_macro = (stage / "kdp-macro-native.c").read_text().strip()
assert hosted_macro == "(0)", hosted_macro
assert "static void kdp_serial_send(void *rpkt, unsigned int rpkt_len);" in native_macro
assert native_macro.splitlines()[-1] == "(kdp_en_send_pkt == kdp_serial_send)", native_macro

hosted_helpers = (stage / "kdp-helpers-hosted.c").read_text()
native_helpers = (stage / "kdp-helpers-native.c").read_text()
for symbol in ("kdp_serial_send", "kdp_serial_receive", "kdp_serial_setmode", "kdp_serial_callout"):
    assert symbol not in hosted_helpers, symbol
    assert symbol in native_helpers, symbol

hosted_registration = (stage / "kdp-registration-hosted.c").read_text()
native_registration = (stage / "kdp-registration-native.c").read_text()
for symbol in (
    'kprintf("Initializing serial KDP\\n");',
    "kdp_register_callout(kdp_serial_callout, NULL);",
    "kdp_register_link(NULL, kdp_serial_setmode);",
    "kdp_register_send_receive(kdp_serial_send, kdp_serial_receive);",
):
    assert symbol not in hosted_registration, symbol
    assert symbol in native_registration, symbol

hosted_init = (stage / "kdp-init-hosted.c").read_text()
native_init = (stage / "kdp-init-native.c").read_text()
hosted_wait = (stage / "kdp-connection-wait-hosted.c").read_text()
native_wait = (stage / "kdp-connection-wait-native.c").read_text()
assert "Using serial KDP." not in hosted_wait, hosted_wait
assert "Using serial KDP." in native_wait, native_wait
assert "ethernet MAC address" in hosted_wait, hosted_wait
assert "ethernet MAC address" in native_wait, native_wait
for function in (hosted_init, native_init):
    assert not re.search(r"(?m)^\treturn;\s*$", function), function
for symbol in (
    'kprintf("Initializing serial KDP\\n");',
    "kdp_register_callout(kdp_serial_callout, NULL);",
    "kdp_register_link(NULL, kdp_serial_setmode);",
    "kdp_register_send_receive(kdp_serial_send, kdp_serial_receive);",
):
    assert symbol not in hosted_init, symbol
    assert symbol in native_init, symbol
assert native_init.index("kdp_core_init();") < native_init.index('kprintf("Initializing serial KDP\\n");')
PY
"${CC:-cc}" -std=c11 -O2 -Wall -Wextra -Werror -Wstrict-prototypes \
  -I"$STAGE/osfmk" "$REPO/tests/x86_64/test-xnu-hosted-boot-memory.c" \
  -o "$STAGE/test-boot-memory"
"$STAGE/test-boot-memory"
{
  cat <<'C'
#include <assert.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdint.h>
#include <i386/linux_hosted_boot_memory.h>
struct linux_hosted_boot_memory linux_hosted_memory;
static uint64_t physmap_base = 0x100000000ULL, physmap_max = 0x102000000ULL;
static jmp_buf on_panic;
#define __improbable(x) (x)
static void panic(const char *format, ...) { (void)format; longjmp(on_panic, 1); }
static void *
C
  sed -n '/^PHYSMAP_PTOV_check(void \*paddr)$/,/^}$/p' "$PMAP"
  cat <<'C'
int main(void)
{
  assert(linux_hosted_boot_memory_init(&linux_hosted_memory, 0x400000, 0x400000));
  assert((uintptr_t)PHYSMAP_PTOV_check((void *)0x400000) == 0x100400000ULL);
  assert((uintptr_t)PHYSMAP_PTOV_check((void *)0x7fffff) == 0x1007fffffULL);
#ifdef XNU_LINUX_HOSTED_PMAP
  if (!setjmp(on_panic)) { PHYSMAP_PTOV_check((void *)0x3fffff); assert(0); }
  if (!setjmp(on_panic)) { PHYSMAP_PTOV_check((void *)0x800000); assert(0); }
#else
  assert((uintptr_t)PHYSMAP_PTOV_check((void *)0x3fffff) == 0x1003fffffULL);
  assert((uintptr_t)PHYSMAP_PTOV_check((void *)0x800000) == 0x100800000ULL);
#endif
  if (!setjmp(on_panic)) { PHYSMAP_PTOV_check((void *)0x2000000); assert(0); }
  return 0;
}
C
} > "$STAGE/test-physmap.c"
for profile in hosted native; do
  flags=()
  if [ "$profile" = hosted ]; then flags=(-DXNU_LINUX_HOSTED_PMAP=1); fi
  "${CC:-cc}" -std=c11 -O2 -Wall -Wextra -Werror -Wstrict-prototypes \
    "${flags[@]}" -I"$STAGE/osfmk" "$STAGE/test-physmap.c" -o "$STAGE/test-physmap"
  "$STAGE/test-physmap"
done
git -C "$STAGE" apply --whitespace=error --reverse "$PATCH"
check_source
printf '%s  %s\n' '0f2025e4fd376ef784d719bd3d8897ed5e5bd786f79ef2b16725227c12dae3d6' "$PAL" | sha256sum -c -
printf '%s  %s\n' 'a26bc6a8911fb64c4e0cec429fcf75b74a2918c5bc1de20fad627565a4152c1c' "$KDP" | sha256sum -c -
printf '%s  %s\n' 'b20d8f8e277a40962d88b36e08046a3b3ba8fe04c0099fb4d3b79a63cb8e5b26' "$PMAP" | sha256sum -c -
test ! -e "$STAGE/osfmk/i386/linux_hosted_boot_memory.h"
