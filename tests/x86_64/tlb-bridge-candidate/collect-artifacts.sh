#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# Collect static candidate artifacts; never boots or executes a kernel.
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
candidate_object="$build_dir/arch/x86/kernel/lixnu_tlb_bridge_candidate_entry.o"
stack_usage="$build_dir/arch/x86/kernel/lixnu_tlb_bridge_candidate_layout.su"

test -s "$vmlinux"
test -s "$offsets"
test -s "$candidate_object"
test -s "$stack_usage"

require_define()
{
	local symbol=$1
	local value=$2
	if ! grep -Eq "^#define[[:space:]]+$symbol[[:space:]]+$value([[:blank:]]+/[*].*[*]/)?[[:blank:]]*$" "$offsets"; then
		echo "generated candidate offset mismatch: $symbol expected $value" >&2
		exit 1
	fi
}

require_define LIXNU_TLB_BRIDGE_CANDIDATE_CONTROL_SIZE 432
require_define LIXNU_TLB_BRIDGE_CANDIDATE_CONTROL_ALIGN 16
require_define LIXNU_TLB_BRIDGE_CANDIDATE_VECTOR_FB 251
require_define LIXNU_TLB_BRIDGE_CANDIDATE_VECTOR_FC 252
require_define LIXNU_TLB_BRIDGE_CANDIDATE_MASK_BIT_FB 0
require_define LIXNU_TLB_BRIDGE_CANDIDATE_MASK_BIT_FC 1
require_define LIXNU_TLB_BRIDGE_CANDIDATE_STATE_ARMED 1
require_define LIXNU_TLB_BRIDGE_CANDIDATE_STATE_SERVICING 2
require_define LIXNU_TLB_BRIDGE_CANDIDATE_STATE_SERVED 3
require_define LIXNU_TLB_BRIDGE_CANDIDATE_CONTROL_GENERATION 0
require_define LIXNU_TLB_BRIDGE_CANDIDATE_CONTROL_ALLOWED_VECTOR_MASK 8
require_define LIXNU_TLB_BRIDGE_CANDIDATE_CONTROL_DELIVERED_VECTOR 16
require_define LIXNU_TLB_BRIDGE_CANDIDATE_CONTROL_STATE 24
require_define LIXNU_TLB_BRIDGE_CANDIDATE_CONTROL_EXPECTED_CPU 28
require_define LIXNU_TLB_BRIDGE_CANDIDATE_CONTROL_SHIM_RSP 32
require_define LIXNU_TLB_BRIDGE_CANDIDATE_CONTROL_FRAME_RSP 40
require_define LIXNU_TLB_BRIDGE_CANDIDATE_CONTROL_SCRATCH_RSP 48
require_define LIXNU_TLB_BRIDGE_CANDIDATE_CONTROL_SHIM_RIP 56
require_define LIXNU_TLB_BRIDGE_CANDIDATE_CONTROL_SHIM_CS 64
require_define LIXNU_TLB_BRIDGE_CANDIDATE_CONTROL_SHIM_RFLAGS 72
require_define LIXNU_TLB_BRIDGE_CANDIDATE_CONTROL_SHIM_RAX 80
require_define LIXNU_TLB_BRIDGE_CANDIDATE_CONTROL_SHIM_RBX 88
require_define LIXNU_TLB_BRIDGE_CANDIDATE_CONTROL_SHIM_RCX 96
require_define LIXNU_TLB_BRIDGE_CANDIDATE_CONTROL_SHIM_RDX 104
require_define LIXNU_TLB_BRIDGE_CANDIDATE_CONTROL_SHIM_RSI 112
require_define LIXNU_TLB_BRIDGE_CANDIDATE_CONTROL_SHIM_RDI 120
require_define LIXNU_TLB_BRIDGE_CANDIDATE_CONTROL_SHIM_RBP 128
require_define LIXNU_TLB_BRIDGE_CANDIDATE_CONTROL_SHIM_R8 136
require_define LIXNU_TLB_BRIDGE_CANDIDATE_CONTROL_SHIM_R9 144
require_define LIXNU_TLB_BRIDGE_CANDIDATE_CONTROL_SHIM_R10 152
require_define LIXNU_TLB_BRIDGE_CANDIDATE_CONTROL_SHIM_R11 160
require_define LIXNU_TLB_BRIDGE_CANDIDATE_CONTROL_SHIM_R12 168
require_define LIXNU_TLB_BRIDGE_CANDIDATE_CONTROL_SHIM_R13 176
require_define LIXNU_TLB_BRIDGE_CANDIDATE_CONTROL_SHIM_R14 184
require_define LIXNU_TLB_BRIDGE_CANDIDATE_CONTROL_SHIM_R15 192
require_define LIXNU_TLB_BRIDGE_CANDIDATE_CONTROL_LINUX_WORKER_IP 200
require_define LIXNU_TLB_BRIDGE_CANDIDATE_CONTROL_LINUX_TASK_RSP 208
require_define LIXNU_TLB_BRIDGE_CANDIDATE_CONTROL_LINUX_RFLAGS 216
require_define LIXNU_TLB_BRIDGE_CANDIDATE_CONTROL_LINUX_CR3 224
require_define LIXNU_TLB_BRIDGE_CANDIDATE_CONTROL_SYNTHETIC_CR3 232
require_define LIXNU_TLB_BRIDGE_CANDIDATE_CONTROL_LINUX_CR4 240
require_define LIXNU_TLB_BRIDGE_CANDIDATE_CONTROL_SYNTHETIC_CR4 248
require_define LIXNU_TLB_BRIDGE_CANDIDATE_CONTROL_LINUX_GS_BASE 256
require_define LIXNU_TLB_BRIDGE_CANDIDATE_CONTROL_LINUX_KERNEL_GS_BASE 264
require_define LIXNU_TLB_BRIDGE_CANDIDATE_CONTROL_SHIM_GS_BASE 272
require_define LIXNU_TLB_BRIDGE_CANDIDATE_CONTROL_SHIM_KERNEL_GS_BASE 280
require_define LIXNU_TLB_BRIDGE_CANDIDATE_CONTROL_LINUX_GDTR_BASE 288
require_define LIXNU_TLB_BRIDGE_CANDIDATE_CONTROL_LINUX_GDTR_LIMIT 296
require_define LIXNU_TLB_BRIDGE_CANDIDATE_CONTROL_TR 298
require_define LIXNU_TLB_BRIDGE_CANDIDATE_CONTROL_CS 300
require_define LIXNU_TLB_BRIDGE_CANDIDATE_CONTROL_SS 302
require_define LIXNU_TLB_BRIDGE_CANDIDATE_CONTROL_DS 304
require_define LIXNU_TLB_BRIDGE_CANDIDATE_CONTROL_ES 306
require_define LIXNU_TLB_BRIDGE_CANDIDATE_CONTROL_FS 308
require_define LIXNU_TLB_BRIDGE_CANDIDATE_CONTROL_GS 310
require_define LIXNU_TLB_BRIDGE_CANDIDATE_CONTROL_LINUX_IDTR_BASE 312
require_define LIXNU_TLB_BRIDGE_CANDIDATE_CONTROL_LINUX_IDTR_LIMIT 320
require_define LIXNU_TLB_BRIDGE_CANDIDATE_CONTROL_CSD_ADDR 328
require_define LIXNU_TLB_BRIDGE_CANDIDATE_CONTROL_REQUEST_INFO_ADDR 336
require_define LIXNU_TLB_BRIDGE_CANDIDATE_CONTROL_CALLBACK_ADDR 344
require_define LIXNU_TLB_BRIDGE_CANDIDATE_CONTROL_LINUX_REGS_ADDR 352
require_define LIXNU_TLB_BRIDGE_CANDIDATE_CONTROL_TASK_STACK_LOW 360
require_define LIXNU_TLB_BRIDGE_CANDIDATE_CONTROL_TASK_STACK_HIGH 368
require_define LIXNU_TLB_BRIDGE_CANDIDATE_CONTROL_HARDIRQ_STACK_LOW 376
require_define LIXNU_TLB_BRIDGE_CANDIDATE_CONTROL_HARDIRQ_STACK_HIGH 384
require_define LIXNU_TLB_BRIDGE_CANDIDATE_CONTROL_BRIDGE_STACK_LOW 392
require_define LIXNU_TLB_BRIDGE_CANDIDATE_CONTROL_BRIDGE_STACK_HIGH 400
require_define LIXNU_TLB_BRIDGE_CANDIDATE_CONTROL_SHIM_STACK_LOW 408
require_define LIXNU_TLB_BRIDGE_CANDIDATE_CONTROL_SHIM_STACK_HIGH 416
require_define LIXNU_TLB_BRIDGE_CANDIDATE_PTREGS_SIZE 168
require_define LIXNU_TLB_BRIDGE_CANDIDATE_PTREGS_FLAGS 144
if ! grep -Eq '^#define[[:space:]]+LIXNU_TLB_BRIDGE_CANDIDATE_THREAD_SIZE[[:space:]]+[0-9]+([[:blank:]]+/[*].*[*]/)?[[:blank:]]*$' "$offsets"; then
	echo "generated candidate task-stack size is missing" >&2
	exit 1
fi

cp "$offsets" "$artifact_dir/asm-offsets.h"
cp "$build_dir/.config" "$artifact_dir/kernel.config"
cp "$stack_usage" "$artifact_dir/candidate-layout-stack-usage.su"
if ! grep -F 'lixnu_tlb_bridge_candidate_stack_witness' "$stack_usage" > "$artifact_dir/candidate-pt-regs-stack-witness.txt"; then
	echo "candidate C stack witness is missing" >&2
	exit 1
fi

objdump -d --disassemble=lixnu_tlb_bridge_candidate_vector_fb "$vmlinux" > "$artifact_dir/candidate-vector-fb.disasm"
objdump -d --disassemble=lixnu_tlb_bridge_candidate_vector_fc "$vmlinux" > "$artifact_dir/candidate-vector-fc.disasm"
objdump -dr "$candidate_object" > "$artifact_dir/candidate-object-relocations.txt"
nm -u "$candidate_object" > "$artifact_dir/candidate-object-undefined-symbols.txt"
nm -n -S --defined-only "$vmlinux" > "$artifact_dir/vmlinux.symbols"
objdump -d "$vmlinux" > "$artifact_dir/vmlinux.disasm"

require_local_function()
{
	local symbol=$1
	if ! awk -v symbol="$symbol" \
		'$4 == symbol && $3 == "t" && $2 ~ /[1-9a-fA-F]/ { found = 1 } END { exit !found }' \
		"$artifact_dir/vmlinux.symbols"; then
		echo "candidate symbol is missing, not local text, or empty: $symbol" >&2
		exit 1
	fi
}

require_local_branches()
{
	local symbol=$1
	local file=$2
	if ! python3 - "$symbol" "$file" "$artifact_dir/vmlinux.symbols" <<'PY'
import re
import sys

symbol, disassembly_path, symbols_path = sys.argv[1:]
start = size = None
with open(symbols_path, encoding="utf-8") as symbols:
    for line in symbols:
        fields = line.split()
        if len(fields) >= 4 and fields[-1] == symbol and fields[2] == "t":
            start, size = int(fields[0], 16), int(fields[1], 16)
            break
if start is None or size is None or not size:
    raise SystemExit(f"could not find sized local symbol: {symbol}")

end = start + size
with open(disassembly_path, encoding="utf-8") as disassembly:
    for line in disassembly:
        match = re.search(r"\s([a-z][a-z0-9]*)\s+([0-9a-f]+)(?:\s+<[^>]+>)?\s*$", line, re.I)
        if not match:
            continue
        mnemonic, target_text = match.groups()
        if mnemonic.lower().startswith("j") or mnemonic.lower().startswith("loop"):
            target = int(target_text, 16)
            if not start <= target < end:
                raise SystemExit(f"{symbol} branches outside its local function: {line.strip()}")
PY
	then
		echo "candidate contains a branch outside its local function: $symbol" >&2
		exit 1
	fi
}

require_local_function lixnu_tlb_bridge_candidate_vector_fb
require_local_function lixnu_tlb_bridge_candidate_vector_fc

for symbol in lixnu_tlb_bridge_candidate_vector_fb lixnu_tlb_bridge_candidate_vector_fc; do
	suffix=$(printf '%s' "$symbol" | sed 's/^.*_//')
	file="$artifact_dir/candidate-vector-$suffix.disasm"
	if ! grep -Fq "<$symbol>:" "$file"; then
		echo "candidate disassembly missing symbol body: $symbol" >&2
		exit 1
	fi
	if ! grep -Eiq '\bud2\b' "$file" || ! grep -Eiq 'lock[[:space:]]+cmpxchg' "$file"; then
		echo "candidate disassembly missing terminal gate or one-shot latch: $symbol" >&2
		exit 1
	fi
	if grep -Eiq '(%cr[0-9]+|wrmsr|wrgsbase|wrfsbase|swapgs|lgdt|lidt|ltr|iretq|sysret|cli|sti|ret[q]?[[:space:]]|call[q]?[[:space:]]|jmp[q]?[[:space:]]+\*)' "$file"; then
		echo "candidate disassembly contains a privileged transition, call, return, or indirect jump: $symbol" >&2
		exit 1
	fi
	require_local_branches "$symbol" "$file"
	if ! grep -Eiq 'push[q]?[[:space:]]+%rax' "$file" ||
	   ! grep -Eiq 'bt[q]?[[:space:]]+\$0x?[01]' "$file" ||
	   ! grep -Eiq 'cmp[q]?[[:space:]].*%r13' "$file"; then
		echo "candidate missing first-scratch/vector/generation checks: $symbol" >&2
		exit 1
	fi
done

if [[ -s "$artifact_dir/candidate-object-undefined-symbols.txt" ]]; then
	echo "candidate object has external undefined references; review allowlist before proceeding" >&2
	exit 1
fi
if awk '
	/<lixnu_tlb_bridge_candidate_vector_(fb|fc)>:/ { in_candidate = 1; next }
	/^[[:xdigit:]]+ <[^>]+>:/ { in_candidate = 0 }
	!in_candidate && /<lixnu_tlb_bridge_candidate_vector_(fb|fc)([+>])/ { bad = 1 }
	END { exit bad ? 0 : 1 }
' "$artifact_dir/vmlinux.disasm"; then
	echo "an instruction outside the local candidates references a candidate entry symbol" >&2
	exit 1
fi

objdump -D -j .altinstr_replacement "$vmlinux" > "$artifact_dir/alternatives.disasm"
objdump -s -j .altinstructions "$vmlinux" > "$artifact_dir/alternative-sites.hex"
readelf -SW "$vmlinux" > "$artifact_dir/vmlinux.sections"
{
	printf 'vmlinux_sha256=%s\n' "$(sha256sum "$vmlinux" | cut -d ' ' -f 1)"
	printf 'kernel_config_sha256=%s\n' "$(sha256sum "$build_dir/.config" | cut -d ' ' -f 1)"
	printf 'asm_offsets_sha256=%s\n' "$(sha256sum "$offsets" | cut -d ' ' -f 1)"
	printf 'candidate_object_sha256=%s\n' "$(sha256sum "$candidate_object" | cut -d ' ' -f 1)"
	for file in "$artifact_dir/candidate-vector-fb.disasm" "$artifact_dir/candidate-vector-fc.disasm"; do
		printf '%s_sha256=%s\n' "$(basename "$file")" "$(sha256sum "$file" | cut -d ' ' -f 1)"
	done
} > "$artifact_dir/candidate-disassembly.sha256"

cat > "$artifact_dir/candidate-stack-accounting.txt" <<'STACK'
classification=static assembly account; not measured high-water
hardware_frame_bytes=24 (RIP/CS/RFLAGS on the shim stack)
first_scratch_save_bytes=8 (pushq RAX)
candidate_pushes_after_first_scratch=0
candidate_calls_before_terminal_gate=0
scratch_rsp=shim_rsp-32
frame_rsp=shim_rsp-24
task_stack_headroom=unknown
hardirq_stack_headroom=unknown
shared_bridge_stack_headroom=unknown
shim_stack_high_water=not_measured
STACK
cat > "$artifact_dir/scope.txt" <<'SCOPE'
scope=compile-only local entry candidate
candidate_functions=local and unreferenced
outgoing_external_code_references=none in this entry-only slice
success_path=ARMED-to-SERVICING CAS followed by ud2
qemu_boot=not_performed
kernel_load_or_execution=not_performed
cr3_or_cr4_transition=not_present
idtr_transition=not_present
sysvec_wrapper_call=not_present
xnu_entry=not_present
runtime_stack_high_water=not_measured
physical_intel_or_amd_acceptance=not_established
SCOPE
objdump --version | head -n 1 > "$artifact_dir/binutils.txt"
