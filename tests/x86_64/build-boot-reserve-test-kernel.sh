#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# Patch and build only a disposable upstream Linux 6.12 test source tree.
set -euo pipefail

if [[ $# -lt 2 ]]; then
  echo "usage: $0 DISPOSABLE_LINUX_6_12_SOURCE BUILD_DIRECTORY [ADDITIONAL_TEST_PATCH ...]" >&2
  exit 2
fi
source_dir=$(cd "$1" && pwd)
mkdir -p "$2"
build_dir=$(cd "$2" && pwd)
repo=$(cd "$(dirname "$0")/../.." && pwd)
patch_files=("$repo/patches/linux/x86_64/0001-bounded-boot-reservation.patch")
for patch_arg in "${@:3}"; do
  additional_patch=$(cd "$(dirname "$patch_arg")" && pwd)/$(basename "$patch_arg")
  test -f "$additional_patch"
  patch_files+=("$additional_patch")
done
# A workflow may opt into extra Kconfig symbols without changing the default
# disposable-kernel profile used by existing callers.
extra_config=()
disabled_config=()
config_disable_args=()
config_set_args=()
nr_cpus_value=${LIXNU_TEST_KERNEL_NR_CPUS:-}
required_config_symbols=(64BIT SMP)
required_disabled_config_symbols=()
config_enable_args=(
  -e 64BIT -e BLK_DEV_INITRD -e RD_GZIP -e BINFMT_ELF -e BINFMT_SCRIPT
  -e MODULES -e MODULE_UNLOAD -e TTY -e SERIAL_8250 -e SERIAL_8250_CONSOLE
  -e FW_LOADER -e CRYPTO -e CRYPTO_SHA256 -e CRYPTO_LIB_SHA256
  -e NET -e NETDEVICES -e ETHERNET
  -e PRINTK -e SYSFS -e PROC_FS -e DEVTMPFS -e TMPFS -e KALLSYMS -e SMP -e ACPI -e PCI
)
if [[ -n ${LIXNU_TEST_KERNEL_ENABLE_CONFIG:-} ]]; then
  read -r -a extra_config <<< "$LIXNU_TEST_KERNEL_ENABLE_CONFIG"
  for symbol in "${extra_config[@]}"; do
    if [[ ! $symbol =~ ^[A-Z][A-Z0-9_]*$ || $symbol == CONFIG_* ]]; then
      echo "invalid Kconfig symbol in LIXNU_TEST_KERNEL_ENABLE_CONFIG: $symbol" >&2
      exit 2
    fi
    config_enable_args+=(-e "$symbol")
  done
  required_config_symbols+=("${extra_config[@]}")
fi
if [[ -n $nr_cpus_value ]]; then
  if [[ ! $nr_cpus_value =~ ^[1-9][0-9]*$ ]] ||
      (( nr_cpus_value < 3 || nr_cpus_value > 8192 )); then
    echo "LIXNU_TEST_KERNEL_NR_CPUS must be between 3 and 8192" >&2
    exit 2
  fi
  config_set_args+=(--set-val NR_CPUS "$nr_cpus_value")
fi
if [[ -n ${LIXNU_TEST_KERNEL_DISABLE_CONFIG:-} ]]; then
  read -r -a disabled_config <<< "$LIXNU_TEST_KERNEL_DISABLE_CONFIG"
  required_disabled_config_symbols+=("${disabled_config[@]}")
  for symbol in "${disabled_config[@]}"; do
    if [[ ! $symbol =~ ^[A-Z][A-Z0-9_]*$ || $symbol == CONFIG_* ]]; then
      echo "invalid Kconfig symbol in LIXNU_TEST_KERNEL_DISABLE_CONFIG: $symbol" >&2
      exit 2
    fi
    config_disable_args+=(--disable "$symbol")
  done
fi

for patch_path in "${patch_files[@]}"; do
  patch_sha256=$(sha256sum "$patch_path" | awk '{print $1}')
  printf 'LIXNU_TEST_KERNEL_PATCH name=%s sha256=%s\n' \
    "$(basename "$patch_path")" "$patch_sha256"
done

# These files pin the early-boot call order and memblock API used by the patch.
# CI additionally verifies the complete upstream source archive digest.
(
  cd "$source_dir"
  sha256sum -c <<'SUMS'
96ec6a92139d7af01fa3c4be4f8f521f86f48d249861c578dc00f4ff38df1b61  Makefile
ed25903a28fea110d582028b83f405376c0441058d2616253142bb977a37230c  mm/memblock.c
dfa6cecef3ee0c4ef3e9768d161f7739d9fbfa5c0a821c11ee53afde8dca3ec6  init/main.c
9c760581331ec7fc5f3539a6d67bb9f7b1d0b62f6903f7bef7d1e16e2c594457  arch/x86/kernel/Makefile
SUMS
  for patch_path in "${patch_files[@]}"; do
    patch -p1 --forward --batch < "$patch_path"
  done
  # The optional handoff test links the same validated ABI helpers as the
  # project. Keep the disposable Linux copy tied to this checkout.
  if [ -f arch/x86/kernel/lixnu_bootkc_handoff.c ]; then
    cp -- "$repo"/xnu-ko/x86_64_boot_{args,layout,memory_map}.{c,h} arch/x86/kernel/
  fi
  if [ -f arch/x86/kernel/lixnu_bootkc_cooperative.c ]; then
    reader_dir=arch/x86/kernel/lixnu-reader-include
    xnu_url=https://raw.githubusercontent.com/apple-oss-distributions/xnu/ac9718fb1af618d5ce8678d0dc6e8a58f252216f
    mkdir -- "$reader_dir"
    curl --fail --silent --show-error --location --retry 3 \
      "$xnu_url/pexpert/pexpert/i386/boot.h" \
      --output "$reader_dir/boot.h"
    bash "$repo/tests/x86_64/test-x86-boot-args-source-pin.sh" "$reader_dir/boot.h"
    printf '#include <linux/types.h>\n' > "$reader_dir/stdint.h"
    printf '#include <linux/stddef.h>\n#include <linux/types.h>\n' > "$reader_dir/stddef.h"
    printf '#include <linux/errno.h>\n' > "$reader_dir/errno.h"
    cp -- "$repo"/xnu-ko/x86_64_cooperative_boot_reader.{c,h} arch/x86/kernel/
    if grep -Fq 'lixnu_bootkc_xnu_efi.o' arch/x86/kernel/Makefile; then
      curl --fail --silent --show-error --location --retry 3 \
        "$xnu_url/pexpert/pexpert/i386/efi.h" --output "$reader_dir/efi.h"
      curl --fail --silent --show-error --location --retry 3 \
        "$xnu_url/osfmk/i386/AT386/model_dep.c" --output "$reader_dir/model_dep.c"
      (
        cd "$reader_dir"
        sha256sum --check --strict <<'SUMS'
647a6fe6424d6b8edf3001c35cd90ed5a063b8703fcc06cc93c2308a79c79085  efi.h
4495f562c4562a966b0b6f93120346b1826c767ff758525b2e23d1ed69fa9095  model_dep.c
SUMS
        # Preserve the upstream function bodies, including their EFI CRC writes.
        sed -n '353,479p;1798,1907p' model_dep.c > model_dep_efi.inc
      )
      cp -- "$repo/tests/x86_64/boot-reservation/xnu_efi_adapter.c" \
        arch/x86/kernel/lixnu_bootkc_xnu_efi.c
    fi
    if grep -Fq 'lixnu_bootkc_vstart.o' arch/x86/kernel/Makefile; then
      cp -- "$repo/tests/x86_64/boot-reservation/bootkc_vstart_probe.c" \
        arch/x86/kernel/lixnu_bootkc_vstart.c
    fi
    if grep -Fq 'lixnu_bootkc_cr3_bridge.o' arch/x86/kernel/Makefile; then
      cp -- "$repo/tests/x86_64/boot-reservation/bootkc_cr3_bridge.c" \
        arch/x86/kernel/lixnu_bootkc_cr3_bridge.c
      cp -- "$repo/tests/x86_64/boot-reservation/bootkc_cr3_sample.S" \
        arch/x86/kernel/lixnu_bootkc_cr3_sample.S
    fi
  fi
)
make -C "$source_dir" O="$build_dir" ARCH=x86_64 tinyconfig
"$source_dir/scripts/config" --file "$build_dir/.config" \
  "${config_enable_args[@]}" \
  "${config_disable_args[@]}" \
  "${config_set_args[@]}" \
  --set-str LOCALVERSION -lixnutest -d LOCALVERSION_AUTO
make -C "$source_dir" O="$build_dir" ARCH=x86_64 olddefconfig
for symbol in "${required_config_symbols[@]}"; do
  if ! grep -Fxq "CONFIG_${symbol}=y" "$build_dir/.config"; then
    echo "required Kconfig symbol was not enabled: CONFIG_${symbol}" >&2
    exit 1
  fi
done
for symbol in "${required_disabled_config_symbols[@]}"; do
  if ! grep -Fxq "# CONFIG_${symbol} is not set" "$build_dir/.config"; then
    echo "required Kconfig symbol was not disabled: CONFIG_${symbol}" >&2
    exit 1
  fi
done
if [[ -n $nr_cpus_value ]] &&
    ! grep -Fxq "CONFIG_NR_CPUS=$nr_cpus_value" "$build_dir/.config"; then
  echo "required CONFIG_NR_CPUS value was not retained: $nr_cpus_value" >&2
  exit 1
fi

printf 'LIXNU_TEST_KERNEL_CONFIG_SHA256=%s\n' \
  "$(sha256sum "$build_dir/.config" | awk '{print $1}')"
for symbol in \
  64BIT SMP DEBUG_KERNEL DEBUG_PAGEALLOC DEBUG_ENTRY PREEMPT PREEMPTION \
  PREEMPT_COUNT PREEMPT_DYNAMIC PROVE_LOCKING LOCKDEP DEBUG_LOCKDEP \
  TRACE_IRQFLAGS TREE_RCU TINY_RCU PREEMPT_RCU PROVE_RCU RCU_TRACE \
  RCU_EQS_DEBUG CPU_MITIGATIONS KVM_INTEL \
  MITIGATION_PAGE_TABLE_ISOLATION MITIGATION_L1TF MITIGATION_RETPOLINE \
  MITIGATION_RETHUNK MITIGATION_UNRET_ENTRY MITIGATION_CALL_DEPTH_TRACKING \
  MITIGATION_IBPB_ENTRY MITIGATION_IBRS_ENTRY MITIGATION_SRSO MITIGATION_SLS \
  MITIGATION_SPECTRE_BHI MITIGATION_SPECTRE_V1 MITIGATION_SPECTRE_V2 NR_CPUS \
  HAVE_NOINSTR_VALIDATION NOINSTR_VALIDATION OBJTOOL \
  X86_KERNEL_IBT X86_FRED X86_5LEVEL; do
  state=$("$source_dir/scripts/config" --file "$build_dir/.config" --state "$symbol")
  printf 'LIXNU_TEST_KERNEL_CONFIG_%s=%s\n' "$symbol" "$state"
done
jobs=${JOBS:-$(getconf _NPROCESSORS_ONLN)}
if (( jobs > 8 )); then jobs=8; fi
make -C "$source_dir" O="$build_dir" ARCH=x86_64 -j"$jobs" bzImage modules
if [ -f "$source_dir/arch/x86/kernel/lixnu_bootkc_cooperative.c" ]; then
  reader_symbol=$(nm -S "$build_dir/vmlinux" |
    awk '$4 == "xnu_x86_cooperative_read_boot_args" { print $1, $2 }')
  read -r reader_address reader_size <<< "$reader_symbol"
  if [[ ! $reader_address =~ ^[[:xdigit:]]+000$ || ! $reader_size =~ ^[[:xdigit:]]+$ ]] ||
     (( 16#$reader_size < 1 || 16#$reader_size > 128 )); then
    echo 'The linked cooperative reader must fit inside one aligned text page' >&2
    exit 1
  fi
  printf 'LIXNU_TEST_COOPERATIVE_READER_BYTES=%d\n' "$((16#$reader_size))"
fi
