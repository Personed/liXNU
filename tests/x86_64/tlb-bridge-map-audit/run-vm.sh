#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# Boot only the disposable Linux map-audit fixture under QEMU TCG.
set -euo pipefail

if [[ $# != 3 ]]; then
	echo "usage: $0 KERNEL_IMAGE BUSYBOX_STATIC OUTPUT_DIRECTORY" >&2
	exit 2
fi

kernel=$(realpath "$1")
busybox=$(realpath "$2")
out=$(realpath -m "$3")
repo=$(cd "$(dirname "$0")/../../.." && pwd)
stage=$(mktemp -d)
trap 'rm -rf -- "$stage"' EXIT
test -s "$kernel" && test -x "$busybox"
mkdir -p "$out"

cat > "$stage/init" <<'INIT'
#!/bin/busybox sh
set -eu
exec </dev/console >/dev/console 2>&1
/bin/busybox mount -t proc proc /proc
echo LIXNU_TLB_MAP_AUDIT_VM_PASS
/bin/busybox poweroff -f
INIT
chmod 0755 "$stage/init"
python3 "$repo/tests/x86_64/tlb-bridge-map-audit/make_initramfs.py" \
	"$stage/initramfs.cpio.gz" "$stage/init" "$busybox"

run_case() {
	local cpu=$1 status=0 log="$stage/qemu-$1.log"
	printf 'QEMU TCG CPU model %s\n' "$cpu"
	if timeout 180 qemu-system-x86_64 -machine q35 -accel tcg \
	    -cpu "$cpu,+hypervisor,-pcid,-la57,tcg-cpuid=on" -smp 1 -m 512 \
	    -nodefaults -kernel "$kernel" -initrd "$stage/initramfs.cpio.gz" \
	    -append "console=ttyS0,115200 rdinit=/init panic=1 pti=off nmi_watchdog=0 loglevel=7" \
	    -display none -serial stdio -monitor none -no-reboot >"$log" 2>&1; then
		status=0
	else
		status=$?
	fi
	cp "$log" "$out/qemu-$cpu.log"
	if (( status != 0 )); then
		cat "$log" >&2
		return 1
	fi
	cat "$log"
	grep -Eq 'LIXNU_TLB_MAP_AUDIT_PASS source=init_mm.pgd synthetic=never_loaded levels=4 guards=1 linux_global_text=[01] linux_global_data=[01] negative_checks=7' "$log"
	grep -Fq 'LIXNU_TLB_RECORD_MAP_PASS record_bytes=432 record_align=16' "$log"
	grep -Fq 'negative_checks=9' "$log"
	grep -Fq 'synthetic=never_loaded entry=not_called' "$log"
	grep -Fq 'actual_linux_stack_bounds=not_checked stack_headroom=not_measured' "$log"
	grep -Fq 'LIXNU_TLB_MAP_AUDIT_VM_PASS' "$log"
	grep -Fq 'reboot: Power down' "$log"
	if grep -Eq 'LIXNU_TLB_MAP_AUDIT_FAIL|Kernel panic|Oops:|BUG:' "$log"; then
		return 1
	fi
}

run_case Haswell-v4
run_case EPYC-v4
