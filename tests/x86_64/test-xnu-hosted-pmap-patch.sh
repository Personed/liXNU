#!/bin/bash
# SPDX-License-Identifier: APSL-2.0
set -euo pipefail

REPO=$(cd "$(dirname "$0")/../.." && pwd)
STAGE=$(mktemp -d)
trap 'rm -rf "$STAGE"' EXIT
mkdir -p "$STAGE/osfmk/i386" "$STAGE/osfmk/kdp" "$STAGE/osfmk/x86_64" \
  "$STAGE/osfmk/i386/AT386" "$STAGE/bsd/kern"
PIN=ac9718fb1af618d5ce8678d0dc6e8a58f252216f

fetch_seed_source() {
  local file=$1 digest=$2 target="$STAGE/$1"
  mkdir -p "$(dirname "$target")"
  if [ -n "${XNU_HOSTED_PMAP_XNU_ROOT:-}" ]; then
    cp -- "$XNU_HOSTED_PMAP_XNU_ROOT/$file" "$target"
  else
    curl --fail --silent --show-error --location --max-time 60 \
      "https://raw.githubusercontent.com/apple-oss-distributions/xnu/$PIN/$file" -o "$target"
  fi
  printf '%s  %s\n' "$digest" "$target" | sha256sum -c -
}

PRNG_SHA256=584dc0e00b65096c426697b66c029fb0aefe1769e78905d0eafefeb8203a7153
SOURCE="$STAGE/osfmk/i386/i386_init.c"
PAL="$STAGE/osfmk/i386/pal_routines.c"
KDP="$STAGE/osfmk/kdp/kdp_udp.c"
PMAP="$STAGE/osfmk/i386/pmap.h"
PINNED_PMAP="$STAGE/pmap.pinned.h"
PHYS="$STAGE/osfmk/i386/phys.c"
LOOSE="$STAGE/osfmk/x86_64/loose_ends.c"
COPYIO="$STAGE/osfmk/x86_64/copyio.c"
PMAP_SOURCE="$STAGE/osfmk/x86_64/pmap.c"
MODEL_DEP="$STAGE/osfmk/i386/AT386/model_dep.c"
TRUSTCACHE="$STAGE/bsd/kern/kern_trustcache.c"
HIBERNATE="$STAGE/osfmk/i386/hibernate_i386.c"
PATCH="$REPO/scripts/x86_64/experimental-owned-pmap.patch"

if [ "$#" -eq 0 ]; then
  curl --fail --silent --show-error --location --max-time 60 \
    "https://raw.githubusercontent.com/apple-oss-distributions/xnu/$PIN/osfmk/i386/i386_init.c" \
    -o "$SOURCE"
elif [ "$#" -ge 1 ] && [ "$#" -le 11 ]; then
  cp -- "$1" "$SOURCE"
else
  echo "usage: $0 [INIT [PAL [KDP [PMAP [PHYS [LOOSE_ENDS [COPYIO [PMAP_SOURCE [MODEL_DEP [TRUSTCACHE [HIBERNATE]]]]]]]]]]]" >&2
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
if [ "$#" -ge 4 ]; then
  cp -- "$4" "$PMAP"
else
  curl --fail --silent --show-error --location --max-time 60 \
    "https://raw.githubusercontent.com/apple-oss-distributions/xnu/$PIN/osfmk/i386/pmap.h" \
    -o "$PMAP"
fi
if [ "$#" -ge 5 ]; then
  cp -- "$5" "$PHYS"
else
  curl --fail --silent --show-error --location --max-time 60 \
    "https://raw.githubusercontent.com/apple-oss-distributions/xnu/$PIN/osfmk/i386/phys.c" -o "$PHYS"
fi
if [ "$#" -ge 6 ]; then
  cp -- "$6" "$LOOSE"
else
  curl --fail --silent --show-error --location --max-time 60 \
    "https://raw.githubusercontent.com/apple-oss-distributions/xnu/$PIN/osfmk/x86_64/loose_ends.c" -o "$LOOSE"
fi

check_source() {
  printf '%s  %s\n' '37df8205df9ae1e594bba4642a5f106a44eba3e9f9fc65ffc6c0c725b66ad492' \
    "$SOURCE" | sha256sum -c -
}

check_source
fetch_seed_source osfmk/prng/prng_random.c "$PRNG_SHA256"
printf '%s  %s\n' '0f2025e4fd376ef784d719bd3d8897ed5e5bd786f79ef2b16725227c12dae3d6' "$PAL" | sha256sum -c -
printf '%s  %s\n' 'a26bc6a8911fb64c4e0cec429fcf75b74a2918c5bc1de20fad627565a4152c1c' "$KDP" | sha256sum -c -
printf '%s  %s\n' 'b20d8f8e277a40962d88b36e08046a3b3ba8fe04c0099fb4d3b79a63cb8e5b26' "$PMAP" | sha256sum -c -
printf '%s  %s\n' 'de09bc0bacc45811786de43d2f54fc9a9cd5c95c667184ffa82eb65b06abc124' "$PHYS" | sha256sum -c -
printf '%s  %s\n' '2ea7faa4962d5691b2b31e18bc7ed6e4543fc48a01c17625b12e9ad51a2c76fb' "$LOOSE" | sha256sum -c -
if [ "$#" -ge 7 ]; then
  cp -- "$7" "$COPYIO"
else
  curl --fail --silent --show-error --location --max-time 60 \
    "https://raw.githubusercontent.com/apple-oss-distributions/xnu/$PIN/osfmk/x86_64/copyio.c" -o "$COPYIO"
fi
printf '%s  %s\n' '0dedccfa7994a6903c59817ba32a565cbcf0c97425b7df6ab8100f3d4bd3c821' "$COPYIO" | sha256sum -c -
if [ "$#" -ge 8 ]; then
  cp -- "$8" "$PMAP_SOURCE"
else
  curl --fail --silent --show-error --location --max-time 60 \
    "https://raw.githubusercontent.com/apple-oss-distributions/xnu/$PIN/osfmk/x86_64/pmap.c" -o "$PMAP_SOURCE"
fi
printf '%s  %s\n' '17d2d399da6ae5b67df6a7e93ec09addb9dae040bc8f548a1a1cab6afc6763ca' "$PMAP_SOURCE" | sha256sum -c -
if [ "$#" -ge 9 ]; then
  cp -- "$9" "$MODEL_DEP"
else
  curl --fail --silent --show-error --location --max-time 60 \
    "https://raw.githubusercontent.com/apple-oss-distributions/xnu/$PIN/osfmk/i386/AT386/model_dep.c" -o "$MODEL_DEP"
fi
if [ "$#" -ge 10 ]; then
  cp -- "${10}" "$TRUSTCACHE"
else
  curl --fail --silent --show-error --location --max-time 60 \
    "https://raw.githubusercontent.com/apple-oss-distributions/xnu/$PIN/bsd/kern/kern_trustcache.c" -o "$TRUSTCACHE"
fi
printf '%s  %s\n' '4495f562c4562a966b0b6f93120346b1826c767ff758525b2e23d1ed69fa9095' "$MODEL_DEP" | sha256sum -c -
printf '%s  %s\n' '3d33000984455d22459401bfae80f0d61d4847e0c403a62a44d1b662cb544ae2' "$TRUSTCACHE" | sha256sum -c -
if [ "$#" -ge 11 ]; then
  cp -- "${11}" "$HIBERNATE"
else
  curl --fail --silent --show-error --location --max-time 60 \
    "https://raw.githubusercontent.com/apple-oss-distributions/xnu/$PIN/osfmk/i386/hibernate_i386.c" -o "$HIBERNATE"
fi
printf '%s  %s\n' '2c009a9edcbcf5ee31d6f70bb75c275a9bbf0c37cc6248ff56e0092abde28cd4' "$HIBERNATE" | sha256sum -c -
cp -- "$SOURCE" "$STAGE/i386_init.pinned.c"
cp -- "$MODEL_DEP" "$STAGE/model_dep.pinned.c"
cp -- "$TRUSTCACHE" "$STAGE/kern_trustcache.pinned.c"
cp -- "$HIBERNATE" "$STAGE/hibernate_i386.pinned.c"
cp -- "$PMAP" "$PINNED_PMAP"
git -C "$STAGE" init -q
git -C "$STAGE" apply --whitespace=error "$PATCH"
python3 - "$MODEL_DEP" "$TRUSTCACHE" "$HIBERNATE" "$STAGE/model_dep.pinned.c" "$STAGE/kern_trustcache.pinned.c" "$STAGE/hibernate_i386.pinned.c" "$STAGE/trustcache-header.c" "$SOURCE" "$STAGE/i386_init.pinned.c" "$STAGE/trustcache-range.c" <<'PY'
import sys
from pathlib import Path

model_dep = Path(sys.argv[1]).read_text()
trustcache = Path(sys.argv[2]).read_text()
hibernate_i386 = Path(sys.argv[3]).read_text()
model_dep_pinned = Path(sys.argv[4]).read_text()
trustcache_pinned = Path(sys.argv[5]).read_text()
hibernate_i386_pinned = Path(sys.argv[6]).read_text()
init = Path(sys.argv[8]).read_text()
init_pinned = Path(sys.argv[9]).read_text()

def function_body(source, signature):
    start = source.index(signature)
    brace = source.index("{", start)
    depth = 0
    for end in range(brace, len(source)):
        if source[end] == "{":
            depth += 1
        elif source[end] == "}":
            depth -= 1
            if depth == 0:
                return source[brace + 1:end]
    raise AssertionError(f"unterminated function: {signature}")

def hosted_arm(body):
    start = body.index("#if defined(XNU_LINUX_HOSTED_PMAP)")
    end = body.index("#else", start)
    return body[start:end]

def select_hosted_profile(body, hosted):
    active = True
    stack = []
    selected = []
    for line in body.splitlines(keepends=True):
        directive = line.strip()
        if directive.startswith(("#if ", "#ifdef ", "#ifndef ")):
            is_hosted = directive == "#if defined(XNU_LINUX_HOSTED_PMAP)"
            condition = hosted if is_hosted else True
            stack.append((active, condition, is_hosted))
            if active and not is_hosted:
                selected.append(line)
            active = active and condition
        elif directive == "#else" and stack:
            parent, condition, is_hosted = stack[-1]
            if is_hosted:
                active = parent and not condition
            else:
                if parent:
                    selected.append(line)
                active = parent
        elif directive == "#endif" and stack:
            parent, _, is_hosted = stack.pop()
            if parent and not is_hosted:
                selected.append(line)
            active = parent
        elif active:
            selected.append(line)
    assert not stack, "unterminated hosted profile conditional"
    return "".join(selected).strip()

hibernate_attribute = model_dep[:model_dep.index("hibernate_newruntime_map(")]
assert hibernate_attribute.endswith(
    "#if defined(XNU_LINUX_HOSTED_PMAP)\n"
    "__attribute__((noreturn))\n"
    "#endif\n"
    "void\n"
)

efi_init = hosted_arm(function_body(model_dep, "efi_init(void)"))
assert "gPEEFISystemTable = NULL;" in efi_init
assert "gPEEFIRuntimeServices = NULL;" in efi_init
assert "return;" in efi_init
assert "pmap_map_bd(" not in efi_init and "efi_set_tables_64(" not in efi_init

hibernate = hosted_arm(function_body(model_dep, "hibernate_newruntime_map("))
assert "EFI hibernation remapping is disabled" in hibernate
assert "pmap_remove(" not in hibernate and "pmap_map(" not in hibernate
assert "efi_set_tables_64(" not in hibernate

hibernate_allocator = hosted_arm(function_body(
    hibernate_i386, "hibernate_page_list_allocate(boolean_t log)"
))
assert "return NULL;" in hibernate_allocator
assert "ml_static_ptovirt" not in hibernate_allocator
assert "args->MemoryMap" not in hibernate_allocator

hosted_cpu_count = init.index("max_cpus_from_firmware = 1;")
cpu_count_guard = init.rfind("#if defined(XNU_LINUX_HOSTED_PMAP)", 0, hosted_cpu_count)
cpu_count_end = init.index("#endif", hosted_cpu_count)
cpu_count_block = init[cpu_count_guard:cpu_count_end]
assert "max_ncpus = 1;" in cpu_count_block
assert "acpi_count_enabled_logical_processors()" not in cpu_count_block.split("#else", 1)[0]
cpu_count_native = cpu_count_block.split("#else", 1)[1].strip()
native_count_line = next(
    line.strip() for line in init_pinned.splitlines()
    if "max_cpus_from_firmware = acpi_count_enabled_logical_processors();" in line
)
assert cpu_count_native == native_count_line

cfg = hosted_arm(function_body(model_dep, "efi_get_cfgtbl_by_guid(EFI_GUID *guidp)"))
assert "return 0;" in cfg and "(void)guidp;" in cfg
for unsafe_access in ("Hdr.CRC32", "ConfigurationTable", "efi_efiboot_virtual_to_physmap_virtual"):
    assert unsafe_access not in cfg, unsafe_access

for signature in (
    "efi_init(void)",
    "hibernate_newruntime_map(",
    "efi_get_cfgtbl_by_guid(EFI_GUID *guidp)",
):
    patched_native = select_hosted_profile(function_body(model_dep, signature), False)
    pinned_native = function_body(model_dep_pinned, signature).strip()
    assert patched_native == pinned_native, f"native behavior changed in {signature}"
assert select_hosted_profile(function_body(
    hibernate_i386, "hibernate_page_list_allocate(boolean_t log)"
), False) == function_body(
    hibernate_i386_pinned, "hibernate_page_list_allocate(boolean_t log)"
).strip(), "native hibernation allocator behavior changed"

ptov = function_body(trustcache, "PHYSMAP_PTOV_check(void *paddr)")
assert ptov.index("linux_hosted_phys_contains") < ptov.index("pvaddr >= physmap_max")
assert select_hosted_profile(ptov, False) == function_body(
    trustcache_pinned, "PHYSMAP_PTOV_check(void *paddr)"
).strip(), "native TrustCache physmap helper changed"

load = function_body(trustcache, "load_static_trust_cache(void)")
host_start = load.index("#if defined(XNU_LINUX_HOSTED_PMAP)")
host_end = load.index("#else", host_start)
host_range = load[host_start:host_end]
assert host_range.index("linux_hosted_phys_contains(tc_range->paddr, tc_range->length)") < host_range.index("phystokv(tc_range->paddr)")
assert "tc_segment_length = (size_t)tc_range->length;" in host_range
assert "(uint64_t)tc_segment_length != tc_range->length" in host_range
assert load.index("tc_segment_length < sizeof(tc_offsets->num_caches)") < load.index("tc_offsets->num_caches == 0")
assert select_hosted_profile(load, False) == function_body(
    trustcache_pinned, "load_static_trust_cache(void)"
).strip(), "native TrustCache loader behavior changed"

start = load.index("\tif (tc_segment_length == 0) {")
end = load.index("\n\tsize_t offsets_length", start)
segment_header = load[start:end]
fixture = r'''
#include <assert.h>
#include <setjmp.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
struct trust_cache_offsets { uint32_t num_caches; };
static struct trust_cache_offsets *tc_offsets;
static size_t tc_segment_length;
static jmp_buf panic_env;
static void panic(const char *format, ...) { (void)format; longjmp(panic_env, 1); }
static void check_segment_header(void) {
'''
fixture += segment_header
fixture += r'''
}
#ifdef XNU_LINUX_HOSTED_PMAP
static void expect_panic(void) {
  if (setjmp(panic_env) == 0) {
    check_segment_header();
    assert(0 && "expected TrustCache header rejection");
  }
}
#endif
int main(void) {
  tc_offsets = NULL;
  tc_segment_length = 0;
  check_segment_header();
#ifdef XNU_LINUX_HOSTED_PMAP
  tc_segment_length = sizeof(tc_offsets->num_caches) - 1;
  expect_panic();
  struct trust_cache_offsets offsets = {.num_caches = 1};
  tc_offsets = &offsets;
  tc_segment_length = sizeof(offsets.num_caches);
  check_segment_header();
  offsets.num_caches = 0;
  expect_panic();
#else
  struct trust_cache_offsets offsets = {.num_caches = 1};
  tc_offsets = &offsets;
  tc_segment_length = sizeof(offsets.num_caches);
  check_segment_header();
#endif
  return 0;
}
'''
Path(sys.argv[7]).write_text(fixture)

range_fixture = r'''
#include <assert.h>
#include <setjmp.h>
#include <stddef.h>
#include <stdint.h>
#include <i386/linux_hosted_boot_memory.h>
struct trust_cache_range { uint64_t paddr, length; };
struct trust_cache_offsets { uint32_t num_caches; };
static struct trust_cache_range range;
static struct trust_cache_range *tc_range = &range;
static struct trust_cache_offsets *tc_offsets;
static size_t tc_segment_length;
static struct linux_hosted_boot_memory linux_hosted_memory;
static jmp_buf panic_env;
static unsigned int conversions;
static int linux_hosted_phys_contains(uint64_t pa, uint64_t bytes) {
  return linux_hosted_boot_contains(&linux_hosted_memory, pa, bytes);
}
static void *phystokv(uint64_t pa) {
  conversions++;
  return (void *)(uintptr_t)pa;
}
static void panic(const char *format, ...) { (void)format; longjmp(panic_env, 1); }
static void validate_segment(void) {
'''
range_fixture += host_range.replace("#if defined(XNU_LINUX_HOSTED_PMAP)\n", "")
range_fixture += r'''
}
static void expect_panic(void) {
  if (setjmp(panic_env) == 0) {
    validate_segment();
    assert(0 && "expected hosted TrustCache range rejection");
  }
}
int main(void) {
  assert(linux_hosted_boot_memory_init(&linux_hosted_memory, 0x400000, 0x400000));
  range = (struct trust_cache_range){.paddr = 0x900000, .length = 0};
  tc_offsets = NULL;
  validate_segment();
  assert(tc_segment_length == 0 && tc_offsets == NULL && conversions == 0);
  range = (struct trust_cache_range){.paddr = 0x7ffff8, .length = 8};
  validate_segment();
  assert(tc_segment_length == 8 && tc_offsets == (void *)(uintptr_t)0x7ffff8);
  assert(conversions == 1);
  range = (struct trust_cache_range){.paddr = 0x7ffff8, .length = 9};
  expect_panic();
  assert(conversions == 1);
  range = (struct trust_cache_range){.paddr = UINT64_MAX - 3, .length = 8};
  expect_panic();
  assert(conversions == 1);
  return 0;
}
'''
Path(sys.argv[10]).write_text(range_fixture)
PY
for profile in hosted native; do
  flags=()
  if [ "$profile" = hosted ]; then flags=(-DXNU_LINUX_HOSTED_PMAP=1); fi
  "${CC:-cc}" -std=c11 -O2 -Wall -Wextra -Werror "${flags[@]}" \
    "$STAGE/trustcache-header.c" -o "$STAGE/trustcache-header"
  "$STAGE/trustcache-header"
done
"${CC:-cc}" -std=c11 -O2 -Wall -Wextra -Werror -DXNU_LINUX_HOSTED_PMAP=1 \
  -I"$STAGE/osfmk" "$STAGE/trustcache-range.c" -o "$STAGE/trustcache-range"
"$STAGE/trustcache-range"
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
python3 - "$SOURCE" "$STAGE/cpc-startup.c" <<'PY'
import sys
from pathlib import Path

source = Path(sys.argv[1]).read_text()
vstart = source.split("\nvstart(vm_offset_t boot_args_start)\n", 1)[1]
vstart = vstart.split("\nvoid\npstate_trace(", 1)[0]
start = vstart.index("\t\tIdle_PTs_init();")
end = vstart.index("\t\tfirst_avail =", start)
startup = vstart[start:end]
assert startup.count("cpc_early_init();") == vstart.count("cpc_early_init();") == 1
Path(sys.argv[2]).write_text(startup)
PY
for config in 0 1; do
  "${CC:-cc}" -E -P -x c -DKASAN=0 -DCONFIG_CPU_COUNTERS="$config" \
    -DXNU_LINUX_HOSTED_PMAP "$STAGE/cpc-startup.c" > "$STAGE/cpc-hosted.c"
  "${CC:-cc}" -E -P -x c -DKASAN=0 -DCONFIG_CPU_COUNTERS="$config" \
    "$STAGE/cpc-startup.c" > "$STAGE/cpc-native.c"
  if grep -q 'cpc_early_init();' "$STAGE/cpc-hosted.c"; then
    echo "hosted vstart still initializes the native CPC provider" >&2
    exit 1
  fi
  if [ "$config" -eq 1 ]; then
    grep -q 'cpc_early_init();' "$STAGE/cpc-native.c"
  elif grep -q 'cpc_early_init();' "$STAGE/cpc-native.c"; then
    echo "native vstart initializes CPC with CPU counters disabled" >&2
    exit 1
  fi
done
echo 'pinned x86 CPC startup profile selection passed'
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
    assert function.count("kdp_core_init();") == 1, function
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
#define NPHYSMAP 1ULL
#define GB 0x40000000ULL
#define FALSE 0
typedef int boolean_t;
typedef uint64_t addr64_t;
boolean_t
C
  sed -n '/^linux_hosted_phys_contains(uint64_t pa, uint64_t bytes)$/,/^}$/p' "$SOURCE"
  cat <<'C'
static void panic(const char *format, ...) { (void)format; longjmp(on_panic, 1); }
static boolean_t
C
  sed -n '/^physmap_enclosed(addr64_t a)$/,/^}$/p' "$PMAP"
  cat <<'C'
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
  assert(physmap_enclosed(0x400000));
  assert(!physmap_enclosed(0x3fffff));
  assert(!physmap_enclosed(0x800000));
  if (!setjmp(on_panic)) { PHYSMAP_PTOV_check((void *)0x3fffff); assert(0); }
  if (!setjmp(on_panic)) { PHYSMAP_PTOV_check((void *)0x800000); assert(0); }
#else
  assert(physmap_enclosed(0x3fffff));
  assert(physmap_enclosed(0x800000));
  assert((uintptr_t)PHYSMAP_PTOV_check((void *)0x3fffff) == 0x1003fffffULL);
  assert((uintptr_t)PHYSMAP_PTOV_check((void *)0x800000) == 0x100800000ULL);
#endif
  if (!setjmp(on_panic)) { PHYSMAP_PTOV_check((void *)0x2000000); assert(0); }
  physmap_max = physmap_base + 0x600000;
  if (!setjmp(on_panic)) { PHYSMAP_PTOV_check((void *)0x600000); assert(0); }
  assert(linux_hosted_boot_contains(&linux_hosted_memory, 0x7ffff8, 8));
  assert(!linux_hosted_boot_contains(&linux_hosted_memory, 0x7ffff8, 9));
  assert(!linux_hosted_boot_contains(&linux_hosted_memory, 0x7ffff8,
      UINT64_MAX - 0x7ffff0));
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
python3 - "$PHYS" "$LOOSE" "$SOURCE" "$STAGE/range-guards.c" <<'PY'
import sys
from pathlib import Path

phys, loose, init = (Path(path).read_text() for path in sys.argv[1:4])
def guard(source, function):
    start = source.index(function)
    function_end = source.index("\n}", start)
    begin = source.index("#if defined(XNU_LINUX_HOSTED_PMAP)", start, function_end)
    end = source.index("#endif", begin, function_end) + len("#endif")
    return source[begin:end]
read_guard = guard(loose, "ml_phys_read_data(")
write_guard = guard(loose, "ml_phys_write_data(")
assert read_guard == write_guard
range_start = init.index("linux_hosted_phys_contains(uint64_t pa, uint64_t bytes)")
range_end = init.index("\n}", range_start) + len("\n}")
range_function = init[range_start:range_end]
Path(sys.argv[4]).write_text("""
#include <assert.h>
#include <setjmp.h>
#include <stdint.h>
#include <i386/linux_hosted_boot_memory.h>
#define EFAULT 14
static struct linux_hosted_boot_memory linux_hosted_memory;
static jmp_buf on_panic;
int
""" + range_function + """
static void panic(const char *s) { (void)s; longjmp(on_panic, 1); }
static int copy_guard(uint64_t src64, uint64_t dst64, uint64_t bytes) {
""" + guard(phys, "ml_copy_phys(") + """
    return 99;
}
static int io_guard(uint64_t paddr, int size) {
""" + read_guard + """
    return 99;
}
static int calls;
static void zero_guard(uint64_t src64, uint64_t bytes) {
""" + guard(loose, "bzero_phys(\n") + """
    calls++;
}
static void bulk_guard(uint64_t src64, uint64_t dst64, uint64_t bytes) {
""" + guard(loose, "bcopy_phys(\n") + """
    calls++;
}
static void callback_guard(uint64_t dst64, uint64_t bytes) {
""" + guard(loose, "apply_func_phys(\n") + """
    calls++;
}
int main(void) {
    assert(linux_hosted_boot_memory_init(&linux_hosted_memory, 0x400000, 0x400000));
#ifdef XNU_LINUX_HOSTED_PMAP
    assert(copy_guard(0x400000, 0x7ffff8, 8) == 99);
    assert(copy_guard(0x400000, 0x7ffff8, 9) == EFAULT);
    assert(copy_guard(0x3fffff, 0x400000, 1) == EFAULT);
    assert(copy_guard(UINT64_MAX, 0x400000, 2) == EFAULT);
    assert(copy_guard(0, 0, 0) == 0);
    assert(io_guard(0x7ffff8, 8) == 99);
    if (!setjmp(on_panic)) { io_guard(0x7ffff8, 9); assert(0); }
    if (!setjmp(on_panic)) { io_guard(0x400000, -1); assert(0); }
    zero_guard(0x7ffff8, 8);
    bulk_guard(0x400000, 0x7ffff8, 8);
    callback_guard(0x7ffff8, 8);
    callback_guard(0x400000, 0);
    assert(calls == 4);
    if (!setjmp(on_panic)) { zero_guard(0x7ffff8, 9); assert(0); }
    if (!setjmp(on_panic)) { bulk_guard(0x7ffff8, 0x400000, 9); assert(0); }
    if (!setjmp(on_panic)) { callback_guard(0x7ffff8, 9); assert(0); }
    if (!setjmp(on_panic)) { callback_guard(0x800000, 0); assert(0); }
    assert(calls == 4);
    zero_guard(0, 0);
    bulk_guard(0, 0, 0);
    assert(calls == 4);
#else
    (void)panic;
    assert(copy_guard(0x3fffff, 0x400000, 1) == 99);
    assert(io_guard(0x7ffff8, 9) == 99);
    zero_guard(0x7ffff8, 9);
    bulk_guard(0x7ffff8, 0x400000, 9);
    callback_guard(0x7ffff8, 9);
    assert(calls == 3);
#endif
    return 0;
}
""")
PY
for profile in hosted native; do
  flags=()
  if [ "$profile" = hosted ]; then flags=(-DXNU_LINUX_HOSTED_PMAP=1); fi
  "${CC:-cc}" -std=c11 -O2 -Wall -Wextra -Werror -Wstrict-prototypes \
    -Wno-unused-parameter "${flags[@]}" -I"$STAGE/osfmk" "$STAGE/range-guards.c" -o "$STAGE/range-guards"
  "$STAGE/range-guards"
done
python3 - "$COPYIO" "$STAGE/copyio-test.c" <<'PY'
import re
import sys
from pathlib import Path
src = Path(sys.argv[1]).read_text()
match = re.search(r'static int\ncopyio_phys\(addr64_t source, addr64_t sink, vm_size_t csize, int which\)\n\{.*?\n\}', src, re.S)
assert match
helper = re.search(r'static boolean_t\nlinux_hosted_copypv_valid\(addr64_t src, addr64_t dst, unsigned int size, int which\)\n\{.*?\n\}', src, re.S)
assert helper
copypv_match = re.search(r'kern_return_t\ncopypv\(addr64_t src64, addr64_t snk64, unsigned int size, int which\)\n\{.*?\n\}', src, re.S)
assert copypv_match
copypv = copypv_match.group(0)
assert copypv.index("linux_hosted_copypv_valid(src64, snk64, size, which)") < copypv.index("while (size)")
fixture = r'''
#include <assert.h>
#include <stdint.h>
#include <stddef.h>
#include <errno.h>
#include <stdlib.h>
typedef uint64_t addr64_t;
typedef uint64_t user_addr_t;
typedef uint64_t vm_size_t;
typedef int boolean_t;
typedef int kern_return_t;
#define KERN_FAILURE 5
#define KERN_SUCCESS 0
#define PAGE_SIZE 4096
#define DBG_FUNC_START 1
#define DBG_FUNC_END 2
#define KERNEL_DEBUG(...) ((void)0)
#define panic(...) abort()
#define cppvPsrc 2
#define cppvPsnk 1
#define cppvKmap 64
#define COPYINPHYS 3
#define COPYOUTPHYS 4
static int conversions, shims, copies;
static void bcopy_phys(addr64_t src, addr64_t dst, unsigned int n) { (void)src; (void)dst; (void)n; copies++; }
static int linux_hosted_phys_contains(uint64_t p, uint64_t n) { return p >= 0x400000 && p < 0x800000 && n <= 0x800000 - p; }
static void *convert(uint64_t p) { conversions++; return (void *)(uintptr_t)p; }
#define PHYSMAP_PTOV(x) convert(x)
#define CALL_COPYOUT_SHIM_PHYS(p, s, n) do { (void)(p); shims++; } while (0);
static int copyio(int type, user_addr_t u, char *p, vm_size_t n, void *l, int flags) { (void)type; (void)u; (void)p; (void)n; (void)l; (void)flags; copies++; return 42; }
'''
fixture += "\n#ifdef XNU_LINUX_HOSTED_PMAP\n" + helper.group(0) + "\n#endif\n"
fixture += match.group(0)
fixture += "\n" + copypv
fixture += r'''
int main(void) {
#ifdef XNU_LINUX_HOSTED_PMAP
  assert(linux_hosted_copypv_valid(0x7ffff8, 0x900000, 8, cppvPsrc));
  assert(!linux_hosted_copypv_valid(0x7ffff8, 0x900000, 9, cppvPsrc));
  assert(!linux_hosted_copypv_valid(0x900000, 0x7ffff8, 9, cppvPsnk));
  assert(!linux_hosted_copypv_valid(0x400000, 0x7ffff8, 9, cppvPsrc | cppvPsnk));
  assert(linux_hosted_copypv_valid(0, 0, 0, cppvPsrc | cppvPsnk));
  assert(copypv(0x7ffff8, 0x900000, 9, cppvPsrc) == KERN_FAILURE);
  assert(copypv(0x900000, 0x7ffff8, 9, cppvPsnk) == KERN_FAILURE);
  assert(copypv(0x400000, 0x7ffff8, 9, cppvPsrc | cppvPsnk) == KERN_FAILURE);
  assert(conversions == 0 && shims == 0 && copies == 0);
  assert(copypv(0x400ff8, 0x500ff8, 9, cppvPsrc | cppvPsnk) == KERN_SUCCESS);
  assert(copies == 2);
  copies = 0;
  assert(copyio_phys(0x900000, 0x7ffff8, 8, cppvPsnk) == 42);
  assert(copyio_phys(0x7ffff8, 0x900000, 8, 0) == 42);
  assert(conversions == 1 && shims == 1 && copies == 2);
  assert(copyio_phys(0x900000, 0x7ffff8, 9, cppvPsnk) == EFAULT);
  assert(copyio_phys(0x7ffff8, 0x900000, 9, 0) == EFAULT);
  assert(copyio_phys(UINT64_MAX, 0x900000, 2, 0) == EFAULT);
  assert(conversions == 1 && shims == 1 && copies == 2);
#else
  (void)linux_hosted_phys_contains;
  assert(copyio_phys(0x7ffff8, 0x900000, 9, 0) == 42);
  assert(conversions == 1 && shims == 1 && copies == 1);
#endif
  return 0;
}
'''
Path(sys.argv[2]).write_text(fixture)
PY
for profile in hosted native; do
  flags=()
  if [ "$profile" = hosted ]; then flags=(-DXNU_LINUX_HOSTED_PMAP=1); fi
  "${CC:-cc}" -std=c11 -O2 -Wall -Wextra -Werror "${flags[@]}" "$STAGE/copyio-test.c" -o "$STAGE/copyio-test"
  "$STAGE/copyio-test"
done
python3 - "$LOOSE" "$STAGE/cache-flush-test.c" <<'PY'
import re
import sys
from pathlib import Path
src = Path(sys.argv[1]).read_text()
match = re.search(r'void\ndcache_incoherent_io_store64\(addr64_t pa, unsigned int count\)\n\{.*?\n\}', src, re.S)
page_match = re.search(r'void\ncache_flush_page_phys\(ppnum_t pa\)\n\{.*?\n\}', src, re.S)
assert match and page_match
fixture = r'''
#include <assert.h>
#include <stdint.h>
#include <setjmp.h>
#include <stdlib.h>
typedef uint64_t addr64_t;
typedef uint32_t ppnum_t;
typedef int boolean_t;
typedef struct { uint64_t cache_linesize; } i386_cpu_info_t;
#define PAGE_SIZE 4096
#define FALSE 0
#define i386_ptob(p) ((uint64_t)(p) << 12)
static i386_cpu_info_t cpu = {64};
#define cpuid_info() (&cpu)
static int flushes, fences, irq_changes;
static boolean_t ml_set_interrupts_enabled(boolean_t enabled) { (void)enabled; irq_changes++; return 1; }
static uint64_t addresses[80];
static jmp_buf failure;
#define panic(...) longjmp(failure, 1)
#define mfence() (++fences)
#define PHYSMAP_PTOV(p) ((void *)(uintptr_t)(p))
static void __clflush(void *p) { assert(flushes < 80); addresses[flushes++] = (uintptr_t)p; }
static int linux_hosted_phys_contains(uint64_t p, uint64_t n) { return p >= 0x400000 && p < 0x800000 && n && n <= 0x800000 - p; }
'''
fixture += match.group(0) + '\n' + page_match.group(0)
fixture += r'''
int main(void) {
  dcache_incoherent_io_store64(0x7fff80, 128);
  assert(flushes == 2 && fences == 2);
  assert(addresses[0] == 0x7fff80 && addresses[1] == 0x7fffc0);
  flushes = fences = 0;
  dcache_incoherent_io_store64(0x7fff81, 127);
  assert(flushes == 2 && fences == 2);
  assert(addresses[0] == 0x7fff81 && addresses[1] == 0x7fffc1);
#ifdef XNU_LINUX_HOSTED_PMAP
  dcache_incoherent_io_store64(0, 0);
  assert(flushes == 2 && fences == 2);
  if (!setjmp(failure)) { dcache_incoherent_io_store64(0x7fff80, 129); assert(0); }
  if (!setjmp(failure)) { dcache_incoherent_io_store64(UINT64_MAX, 2); assert(0); }
  cpu.cache_linesize = 3;
  if (!setjmp(failure)) { dcache_incoherent_io_store64(0x400000, 1); assert(0); }
  cpu.cache_linesize = 8192;
  if (!setjmp(failure)) { dcache_incoherent_io_store64(0x400000, 1); assert(0); }
  cpu.cache_linesize = 0;
  if (!setjmp(failure)) { dcache_incoherent_io_store64(0x400000, 1); assert(0); }
  assert(flushes == 2 && fences == 2);
  cpu.cache_linesize = 64;
  if (!setjmp(failure)) { cache_flush_page_phys(0x800); assert(0); }
  cpu.cache_linesize = 3;
  if (!setjmp(failure)) { cache_flush_page_phys(0x7ff); assert(0); }
  cpu.cache_linesize = 64;
  assert(flushes == 2 && fences == 2 && irq_changes == 0);
#else
  (void)failure;
  (void)linux_hosted_phys_contains;
#endif
  flushes = fences = 0;
  cache_flush_page_phys(0x7ff);
  assert(flushes == 64 && fences == 2 && irq_changes == 2);
  assert(addresses[0] == 0x7ff000 && addresses[63] == 0x7fffc0);
  return 0;
}
'''
Path(sys.argv[2]).write_text(fixture)
PY
for profile in hosted native; do
  flags=()
  if [ "$profile" = hosted ]; then flags=(-DXNU_LINUX_HOSTED_PMAP=1); fi
  "${CC:-cc}" -std=c11 -O2 -Wall -Wextra -Werror "${flags[@]}" "$STAGE/cache-flush-test.c" -o "$STAGE/cache-flush-test"
  "$STAGE/cache-flush-test"
done
python3 - "$PMAP_SOURCE" "$SOURCE" "$STAGE/ro-zone-test.c" <<'PY'
import re
import sys
from pathlib import Path
src = Path(sys.argv[1]).read_text()
init = Path(sys.argv[2]).read_text()
functions = []
for ret, name in (("void", "pmap_ro_zone_memcpy"), ("uint64_t", "pmap_ro_zone_atomic_op"), ("void", "pmap_ro_zone_bzero")):
    match = re.search(r'\b' + ret + r'\n' + name + r'\(.*?\n\}', src, re.S)
    assert match
    functions.append(match.group(0))
range_start = init.index("boolean_t\nlinux_hosted_phys_contains(uint64_t pa, uint64_t bytes)")
range_end = init.index("\n}", range_start) + len("\n}")
range_function = init[range_start:range_end]
fixture = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <setjmp.h>
#include <i386/linux_hosted_boot_memory.h>
typedef int boolean_t;
typedef uint64_t vm_offset_t;
typedef uint64_t vm_size_t;
typedef uint64_t pmap_paddr_t;
typedef unsigned int zone_id_t;
typedef unsigned int zro_atomic_op_t;
static struct linux_hosted_boot_memory linux_hosted_memory;
static int writes;
static jmp_buf failure;
#define panic(...) longjmp(failure, 1)
static uint64_t kvtophys(uint64_t va) { return va; }
static uint64_t phystokv(uint64_t pa) { return pa; }
static void pmap_ro_zone_validate_element(zone_id_t z, vm_offset_t v, vm_offset_t o, vm_offset_t d, vm_size_t n) { (void)z; (void)v; (void)o; (void)d; (void)n; }
static void pmap_ro_zone_validate_element_dst(zone_id_t z, vm_offset_t v, vm_offset_t o, vm_size_t n) { (void)z; (void)v; (void)o; (void)n; }
static void *test_memcpy(void *d, const void *s, vm_size_t n) { (void)s; (void)n; writes++; return d; }
#define memcpy(d, s, n) test_memcpy(d, s, n)
static void test_bzero(void *d, vm_size_t n) { (void)d; (void)n; writes++; }
#define bzero(d, n) test_bzero(d, n)
static uint64_t __zalloc_ro_mut_atomic(uint64_t p, zro_atomic_op_t op, uint64_t v) { (void)p; (void)op; writes++; return v; }
'''
fixture += range_function
fixture += '\n'.join(functions)
fixture += r'''
int main(void) {
  assert(linux_hosted_boot_memory_init(&linux_hosted_memory, 0xffe00000, 0x200000));
  pmap_ro_zone_memcpy(1, 0xfffffff8, 0, 1, 8);
  assert(pmap_ro_zone_atomic_op(1, 0xfffffff8, 0, 0x18, 123) == 123);
  pmap_ro_zone_bzero(1, 0xfffffff8, 0, 8);
  assert(writes == 3);
#ifdef XNU_LINUX_HOSTED_PMAP
  if (!setjmp(failure)) { pmap_ro_zone_memcpy(1, 0xfffffff8, 0, 1, 9); assert(0); }
  if (!setjmp(failure)) { pmap_ro_zone_atomic_op(1, 0xfffffff9, 0, 0x18, 123); assert(0); }
  if (!setjmp(failure)) { pmap_ro_zone_bzero(1, 0xfffffff8, 0, 9); assert(0); }
  if (!setjmp(failure)) { pmap_ro_zone_bzero(1, UINT64_MAX, 0, 2); assert(0); }
  if (!setjmp(failure)) {
    /* Low 32 bits narrow to a valid 8-byte span, while pa + size wraps to zero. */
    pmap_ro_zone_bzero(1, 0xfffffff8, 0, UINT64_MAX - UINT64_C(0xfffffff7));
    assert(0);
  }
  assert(writes == 3);
  pmap_ro_zone_memcpy(1, 0, 0, 1, 0);
  assert(writes == 3);
  pmap_ro_zone_bzero(1, 0xfffffff0, 0, 0);
  assert(writes == 4);
#else
  (void)failure;
  (void)linux_hosted_phys_contains;
  pmap_ro_zone_bzero(1, 0xfffffff8, 0, 9);
  assert(writes == 4);
#endif
  return 0;
}
'''
Path(sys.argv[3]).write_text(fixture)
PY
for profile in hosted native; do
  flags=()
  if [ "$profile" = hosted ]; then flags=(-DXNU_LINUX_HOSTED_PMAP=1); fi
  "${CC:-cc}" -std=c11 -O2 -Wall -Wextra -Werror "${flags[@]}" -I"$STAGE/osfmk" "$STAGE/ro-zone-test.c" -o "$STAGE/ro-zone-test"
  "$STAGE/ro-zone-test"
done
python3 - "$PMAP_SOURCE" "$SOURCE" "$STAGE/debug-text-test.c" <<'PY'
import re
import sys
from pathlib import Path
src = Path(sys.argv[1]).read_text()
match = re.search(r'kern_return_t\npmap_test_text_corruption\(pmap_paddr_t pa\)\n\{.*?\n\}', src, re.S)
assert match
source = Path(sys.argv[2]).read_text()
contains = re.search(r'boolean_t\nlinux_hosted_phys_contains\(uint64_t pa, uint64_t bytes\)\n\{.*?\n\}', source, re.S)
assert contains
fixture = r'''
#include <assert.h>
#include <stdint.h>
#include "i386/linux_hosted_boot_memory.h"
typedef int boolean_t;
static struct linux_hosted_boot_memory linux_hosted_memory = { 0x400000, 0x800000 };
typedef uint64_t pmap_paddr_t;
typedef int kern_return_t;
#define KERN_FAILURE 5
#define KERN_SUCCESS 0
static uint8_t bytes[2];
static int conversions, managed = 1;
#define atop(pa) ((pa) >> 12)
#define ppn_to_pai(pn) ((int)(pn))
#define IS_MANAGED_PAGE(pai) ((void)(pai), managed)
static void *physmap(uint64_t pa) { (void)pa; conversions++; return bytes; }
#define PHYSMAP_PTOV(pa) physmap(pa)
'''
fixture += contains.group(0) + '\n' + match.group(0)
fixture += r'''
int main(void) {
  assert(pmap_test_text_corruption(0x7ffffe) == KERN_SUCCESS);
  assert(conversions == 1 && bytes[0] == 0x0f && bytes[1] == 0x0b);
  managed = 0;
  assert(pmap_test_text_corruption(0x400000) == KERN_FAILURE);
  assert(conversions == 1);
  managed = 1;
#ifdef XNU_LINUX_HOSTED_PMAP
  assert(pmap_test_text_corruption(0x7fffff) == KERN_FAILURE);
  assert(pmap_test_text_corruption(UINT64_MAX) == KERN_FAILURE);
  assert(conversions == 1);
#else
  (void)linux_hosted_phys_contains;
  assert(pmap_test_text_corruption(0x7fffff) == KERN_SUCCESS);
  assert(conversions == 2);
#endif
  return 0;
}
'''
Path(sys.argv[3]).write_text(fixture)
PY
for profile in hosted native; do
  flags=()
  if [ "$profile" = hosted ]; then flags=(-DXNU_LINUX_HOSTED_PMAP=1); fi
  "${CC:-cc}" -std=c11 -O2 -Wall -Wextra -Werror "${flags[@]}" -I"$STAGE/osfmk" "$STAGE/debug-text-test.c" -o "$STAGE/debug-text-test"
  "$STAGE/debug-text-test"
done
BOOT_HEADER="$STAGE/boot.pinned.h"
if [ -n "${XNU_HOSTED_PMAP_BOOT_H:-}" ]; then
  cp -- "$XNU_HOSTED_PMAP_BOOT_H" "$BOOT_HEADER"
else
  curl --fail --silent --show-error --location --max-time 60 \
    "https://raw.githubusercontent.com/apple-oss-distributions/xnu/$PIN/pexpert/pexpert/i386/boot.h" \
    -o "$BOOT_HEADER"
fi
printf '%s  %s\n' '263825e4a59eda35532cdbbc4a27cc6470ba48a040c3ddd2e60b4f3cd5ec4dd7' \
  "$BOOT_HEADER" | sha256sum -c -
python3 "$REPO/tests/x86_64/extract-xnu-owned-idle-pmap-functions.py" \
  "$SOURCE" "$PINNED_PMAP" "$PMAP" "$STAGE/xnu-owned-idle-pmap-functions.h"
"${CC:-cc}" -std=gnu11 -O2 -Wall -Wextra -Werror -Wstrict-prototypes \
  -DXNU_LINUX_HOSTED_PMAP \
  -I"$STAGE" -I"$STAGE/osfmk" -I"$REPO/xnu-ko" \
  "$REPO/tests/x86_64/test-xnu-owned-idle-pagetables.c" \
  "$REPO/xnu-ko/x86_64_boot_args.c" "$REPO/xnu-ko/x86_64_boot_layout.c" \
  "$REPO/xnu-ko/x86_64_boot_memory_map.c" "$REPO/xnu-ko/x86_64_boot_ptd.c" \
  "$REPO/xnu-ko/x86_64_page_table_audit.c" \
  -o "$STAGE/test-owned-idle-pagetables"
"$STAGE/test-owned-idle-pagetables"

# Link the pinned ADT parser and seed reader with the patched seed entry points.
fetch_seed_source pexpert/gen/pe_gen.c 647f11b0602e2bbce2bddf0f5e9249a9530d245833ab0a59884afbb1723efc89
fetch_seed_source pexpert/gen/device_tree.c 8dccf6192ddaf4c77e504912a44883447a2eae23e3c7f149e0b0997042903614
fetch_seed_source pexpert/pexpert/device_tree.h 4778156e16addc5cd631be849e6cb72c2eed7c6de6346e3638e5e5756a31e37c
sed '/^#include /d' "$STAGE/pexpert/pexpert/device_tree.h" > "$STAGE/device-tree.pinned.h"
sed '/^#include /d' "$STAGE/pexpert/gen/device_tree.c" > "$STAGE/device-tree.pinned.inc"
python3 - "$STAGE" <<'PY'
from pathlib import Path
import sys

stage = Path(sys.argv[1])
pe = (stage / "pexpert/gen/pe_gen.c").read_text()
start = pe.index("uint32_t\nPE_get_random_seed(")
end = pe.index("\n}", start) + len("\n}")
prng = (stage / "osfmk/prng/prng_random.c").read_text()
globals_begin = prng.index("static uint8_t kprngseed")
profile = prng[prng.index("#define SEED_SIZE "):globals_begin]
loader = prng.index("static void\nbootseed_init_bootloader(")
init = prng.index("static void\nbootseed_init(void)", loader)
init_end = prng.index("\n}", init) + len("\n}")
functions = prng[loader:init].replace("#include <i386/cpuid.h>", "")
rdrand = 'asm volatile ("rdrand %0; setc %1" : "=r"(x), "=qm"(ok) : : "cc");'
assert functions.count(rdrand) == 1, "pinned RDRAND instruction changed"
# Keep the native loop and feature checks while making its entropy repeatable.
functions = functions.replace(rdrand, "x = test_rdrand(); ok = 1;")
(stage / "boot-seed.pinned.inc").write_text(
    pe[start:end] + "\n" + profile + prng[globals_begin:loader] +
    functions + prng[init:init_end] + "\n"
)
PY
for profile in hosted native; do
  flags=()
  if [ "$profile" = hosted ]; then flags=(-DXNU_LINUX_HOSTED_PMAP=1); fi
  "${CC:-cc}" -std=gnu11 -O2 -Wall -Wextra -Werror -Wstrict-prototypes \
    "${flags[@]}" -I"$STAGE" -I"$REPO/xnu-ko" \
    "$REPO/tests/x86_64/test-xnu-hosted-boot-seed.c" "$REPO/xnu-ko/x86_64_boot_args.c" \
    -o "$STAGE/test-hosted-boot-seed"
  "$STAGE/test-hosted-boot-seed"
done

git -C "$STAGE" apply --whitespace=error --reverse "$PATCH"
check_source
printf '%s  %s\n' "$PRNG_SHA256" "$STAGE/osfmk/prng/prng_random.c" | sha256sum -c -
printf '%s  %s\n' '0f2025e4fd376ef784d719bd3d8897ed5e5bd786f79ef2b16725227c12dae3d6' "$PAL" | sha256sum -c -
printf '%s  %s\n' 'a26bc6a8911fb64c4e0cec429fcf75b74a2918c5bc1de20fad627565a4152c1c' "$KDP" | sha256sum -c -
printf '%s  %s\n' 'b20d8f8e277a40962d88b36e08046a3b3ba8fe04c0099fb4d3b79a63cb8e5b26' "$PMAP" | sha256sum -c -
printf '%s  %s\n' 'de09bc0bacc45811786de43d2f54fc9a9cd5c95c667184ffa82eb65b06abc124' "$PHYS" | sha256sum -c -
printf '%s  %s\n' '2ea7faa4962d5691b2b31e18bc7ed6e4543fc48a01c17625b12e9ad51a2c76fb' "$LOOSE" | sha256sum -c -
test ! -e "$STAGE/osfmk/i386/linux_hosted_boot_memory.h"

printf '%s  %s\n' '0dedccfa7994a6903c59817ba32a565cbcf0c97425b7df6ab8100f3d4bd3c821' "$COPYIO" | sha256sum -c -

printf '%s  %s\n' '17d2d399da6ae5b67df6a7e93ec09addb9dae040bc8f548a1a1cab6afc6763ca' "$PMAP_SOURCE" | sha256sum -c -
printf '%s  %s\n' '4495f562c4562a966b0b6f93120346b1826c767ff758525b2e23d1ed69fa9095' "$MODEL_DEP" | sha256sum -c -
printf '%s  %s\n' '3d33000984455d22459401bfae80f0d61d4847e0c403a62a44d1b662cb544ae2' "$TRUSTCACHE" | sha256sum -c -
printf '%s  %s\n' '2c009a9edcbcf5ee31d6f70bb75c275a9bbf0c37cc6248ff56e0092abde28cd4' "$HIBERNATE" | sha256sum -c -
