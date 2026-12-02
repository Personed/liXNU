#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# Collect compile-only artifacts; never boots or executes the fixture.
set -euo pipefail

if [[ $# != 2 ]]; then
	echo "usage: $0 BUILD_DIRECTORY ARTIFACT_DIRECTORY" >&2
	exit 2
fi

build_dir=$(cd "$1" && pwd)
artifact_dir=$2
mkdir -p "$artifact_dir"
artifact_dir=$(cd "$artifact_dir" && pwd)
vmlinux="$build_dir/vmlinux"
offsets="$build_dir/include/generated/asm-offsets.h"
stack_usage="$build_dir/arch/x86/kernel/lixnu_tlb_bridge_preflight_layout.su"

test -s "$vmlinux"
test -s "$offsets"
test -s "$stack_usage"

require_define()
{
	local symbol=$1
	local value=$2
	if ! grep -Eq "^#define[[:space:]]+$symbol[[:space:]]+$value([[:blank:]]+\/\*.*\*\/)?[[:blank:]]*$" "$offsets"; then
		echo "generated asm offset mismatch: $symbol expected $value" >&2
		exit 1
	fi
}

require_define LIXNU_TLB_BRIDGE_CONTROL_SIZE 160
require_define LIXNU_TLB_BRIDGE_CONTROL_LINUX_REGS_ADDR 152
require_define LIXNU_TLB_BRIDGE_PTREGS_SIZE 168
require_define LIXNU_TLB_BRIDGE_PTREGS_FLAGS 144
if ! grep -Eq '^#define[[:space:]]+LIXNU_TLB_BRIDGE_THREAD_SIZE[[:space:]]+[0-9]+([[:blank:]]+/[*].*[*]/)?[[:blank:]]*$' "$offsets"; then
	echo "generated task-stack size is missing" >&2
	exit 1
fi

cp "$offsets" "$artifact_dir/asm-offsets.h"
cp "$build_dir/.config" "$artifact_dir/kernel.config"
cp "$stack_usage" "$artifact_dir/preflight-stack-usage.su"
if ! grep -F 'lixnu_tlb_bridge_preflight_stack_witness' "$stack_usage" > "$artifact_dir/pt-regs-stack-witness.txt"; then
	echo "compiler stack-usage record for the pt_regs witness is missing" >&2
	exit 1
fi

objdump -d --disassemble=lixnu_tlb_bridge_preflight_gates "$vmlinux" > "$artifact_dir/gates.disasm"
objdump -D -j .altinstr_replacement "$vmlinux" > "$artifact_dir/alternatives.disasm"
objdump -s -j .altinstructions "$vmlinux" > "$artifact_dir/alternative-sites.hex"
nm -n "$vmlinux" > "$artifact_dir/vmlinux.symbols"

if ! grep -Fq 'lixnu_tlb_bridge_preflight_gates' "$artifact_dir/gates.disasm"; then
	echo "linked preflight gate fixture is missing" >&2
	exit 1
fi
if ! grep -Fq 'cld' "$artifact_dir/gates.disasm"; then
	echo "expected direction-flag normalization is missing from linked fixture" >&2
	exit 1
fi
if grep -Eiq '(%cr3|%cr4|wrmsr|wrgsbase|wrfsbase|lidt|swapgs|sysvec_call_function)' "$artifact_dir/gates.disasm"; then
	echo "compile-only fixture contains a forbidden state transition or wrapper call" >&2
	exit 1
fi
if ! grep -Eq 'jmp.*__x86_return_thunk' "$artifact_dir/gates.disasm"; then
	echo "expected return-thunk alternative is missing from linked fixture" >&2
	exit 1
fi
for instruction in clac lfence sar; do
	if ! grep -Eiq "$instruction" "$artifact_dir/alternatives.disasm"; then
		echo "expected alternative instruction not found: $instruction" >&2
		exit 1
	fi
done

find "$build_dir" -type f -name '*.su' -print0 |
	while IFS= read -r -d '' file; do
		grep -EH 'sysvec_call_function|irqentry_(enter|exit)|irq_(enter|exit)_rcu|do_kernel_range_flush' "$file" || true
	done > "$artifact_dir/linux-static-stack-entries.txt"

{
	echo "scope=compile-only; no QEMU boot or runtime execution"
	echo "runtime_stack_high_water=not_measured"
	echo "full_call_chain_budget=not_established"
	echo "bridge_or_XNU_execution=not_performed"
} > "$artifact_dir/scope.txt"

objdump --version | head -n 1 > "$artifact_dir/binutils.txt"
readelf -SW "$vmlinux" > "$artifact_dir/vmlinux.sections"
 "$offsets"; then
	echo "generated task-stack size is missing" >&2
	exit 1
fi

cp "$offsets" "$artifact_dir/asm-offsets.h"
cp "$build_dir/.config" "$artifact_dir/kernel.config"
cp "$stack_usage" "$artifact_dir/preflight-stack-usage.su"
if ! grep -F 'lixnu_tlb_bridge_preflight_stack_witness' "$stack_usage" > "$artifact_dir/pt-regs-stack-witness.txt"; then
	echo "compiler stack-usage record for the pt_regs witness is missing" >&2
	exit 1
fi

objdump -d --disassemble=lixnu_tlb_bridge_preflight_gates "$vmlinux" > "$artifact_dir/gates.disasm"
objdump -D -j .altinstr_replacement "$vmlinux" > "$artifact_dir/alternatives.disasm"
objdump -s -j .altinstructions "$vmlinux" > "$artifact_dir/alternative-sites.hex"
nm -n "$vmlinux" > "$artifact_dir/vmlinux.symbols"

if ! grep -Fq 'lixnu_tlb_bridge_preflight_gates' "$artifact_dir/gates.disasm"; then
	echo "linked preflight gate fixture is missing" >&2
	exit 1
fi
if ! grep -Fq 'cld' "$artifact_dir/gates.disasm"; then
	echo "expected direction-flag normalization is missing from linked fixture" >&2
	exit 1
fi
if grep -Eiq '(%cr3|%cr4|wrmsr|wrgsbase|wrfsbase|lidt|swapgs|sysvec_call_function)' "$artifact_dir/gates.disasm"; then
	echo "compile-only fixture contains a forbidden state transition or wrapper call" >&2
	exit 1
fi
if ! grep -Eq 'jmp.*__x86_return_thunk' "$artifact_dir/gates.disasm"; then
	echo "expected return-thunk alternative is missing from linked fixture" >&2
	exit 1
fi
for instruction in clac lfence sar; do
	if ! grep -Eiq "$instruction" "$artifact_dir/alternatives.disasm"; then
		echo "expected alternative instruction not found: $instruction" >&2
		exit 1
	fi
done

find "$build_dir" -type f -name '*.su' -print0 |
	while IFS= read -r -d '' file; do
		grep -EH 'sysvec_call_function|irqentry_(enter|exit)|irq_(enter|exit)_rcu|do_kernel_range_flush' "$file" || true
	done > "$artifact_dir/linux-static-stack-entries.txt"

{
	echo "scope=compile-only; no QEMU boot or runtime execution"
	echo "runtime_stack_high_water=not_measured"
	echo "full_call_chain_budget=not_established"
	echo "bridge_or_XNU_execution=not_performed"
} > "$artifact_dir/scope.txt"

objdump --version | head -n 1 > "$artifact_dir/binutils.txt"
readelf -SW "$vmlinux" > "$artifact_dir/vmlinux.sections"
