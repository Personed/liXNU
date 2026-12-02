#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# Patch and build only a disposable upstream Linux 6.12 test source tree.
set -euo pipefail

if [[ $# != 2 && $# != 3 ]]; then
  echo "usage: $0 DISPOSABLE_LINUX_6_12_SOURCE BUILD_DIRECTORY [ADDITIONAL_TEST_PATCH]" >&2
  exit 2
fi
source_dir=$(cd "$1" && pwd)
mkdir -p "$2"
build_dir=$(cd "$2" && pwd)
repo=$(cd "$(dirname "$0")/../.." && pwd)
additional_patch=
if [[ $# == 3 ]]; then
  additional_patch=$(cd "$(dirname "$3")" && pwd)/$(basename "$3")
  test -f "$additional_patch"
fi
# A workflow may opt into extra Kconfig symbols without changing the default
# disposable-kernel profile used by existing callers.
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
fi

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
  patch -p1 --forward --batch < "$repo/patches/linux/x86_64/0001-bounded-boot-reservation.patch"
  if [[ -n $additional_patch ]]; then
    patch -p1 --forward --batch < "$additional_patch"
  fi
)
make -C "$source_dir" O="$build_dir" ARCH=x86_64 tinyconfig
"$source_dir/scripts/config" --file "$build_dir/.config" \
  "${config_enable_args[@]}" \
  --set-str LOCALVERSION -lixnutest -d LOCALVERSION_AUTO
make -C "$source_dir" O="$build_dir" ARCH=x86_64 olddefconfig
if [[ -n ${LIXNU_TEST_KERNEL_ENABLE_CONFIG:-} ]]; then
  for symbol in "${extra_config[@]}"; do
    if ! grep -Fxq "CONFIG_${symbol}=y" "$build_dir/.config"; then
      echo "requested Kconfig symbol was not enabled: CONFIG_${symbol}" >&2
      exit 1
    fi
  done
fi
jobs=${JOBS:-$(getconf _NPROCESSORS_ONLN)}
if (( jobs > 8 )); then jobs=8; fi
make -C "$source_dir" O="$build_dir" ARCH=x86_64 -j"$jobs" bzImage modules
