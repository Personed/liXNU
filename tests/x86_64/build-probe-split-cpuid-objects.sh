#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail

if [[ $# != 1 || ! -f $1/Makefile ]]; then
	echo "usage: $0 KDIR" >&2
	exit 2
fi

kdir=$(cd "$1" && pwd -P)
repo=$(cd "$(dirname "$0")/../.." && pwd -P)
release=$(cat "$kdir/include/config/kernel.release")
header="$kdir/arch/x86/include/asm/cpuid/api.h"
if [[ ! -s $header ]]; then
	header="${kdir%-amd64}-common/arch/x86/include/asm/cpuid/api.h"
fi
if [[ ! -s $header ]]; then
	echo "Linux $release headers do not provide the split CPUID API at $header" >&2
	exit 1
fi
printf 'split_cpuid_kernel_release=%s\n' "$release"
sha256sum "$header"

stage=$(mktemp -d)
trap 'rm -rf -- "$stage"' EXIT
mkdir -p "$stage/fki-ko" "$stage/tests/x86_64"
cp "$repo/fki-ko/fki.h" "$repo/fki-ko/fki_x86_64_cr3.h" \
	"$repo/fki-ko/fki_x86_64_context.h" "$repo/fki-ko/fki_x86_64_transaction.h" \
	"$stage/fki-ko/"

build_probe_source() {
	local probe_dir="$1" source="$2" module="$3" staged
	staged="$stage/tests/x86_64/$probe_dir"
	mkdir -p "$staged"
	cp -a "$repo/tests/x86_64/$probe_dir/." "$staged/"
	cat > "$staged/Makefile" <<EOF
# SPDX-License-Identifier: GPL-2.0-only
obj-m += $module.o
ccflags-y += -I\$(src)/../../../fki-ko
EOF
	make -C "$kdir" ARCH=x86_64 M="$staged" KBUILD_MODPOST_WARN=1 \
		CONFIG_DEBUG_INFO_BTF_MODULES= modules
	test -s "$staged/$module.ko"
	readelf -h "$staged/$module.ko" | grep -Eq '^[[:space:]]*Class:[[:space:]]+ELF64$'
	readelf -h "$staged/$module.ko" | grep -Eq '^[[:space:]]*Machine:[[:space:]]+Advanced Micro Devices X86-64$'
	printf 'compiled_split_cpuid_object=%s/%s\n' "$probe_dir" "$source"
}

build_probe_source cr3-switch cr3_switch_probe.c cr3_switch_probe
build_probe_source boundary-probe boundary_probe.c boundary_probe
build_probe_source exception-recovery exception_recovery.c exception_recovery
