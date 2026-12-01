#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# Exercise CR3 writes exclusively inside a disposable QEMU TCG guest.
set -euo pipefail

if [ "$#" -ne 3 ] || [ ! -f "$1/Makefile" ] || [ ! -r "$2" ] || [ ! -x "$3" ]; then
	echo "usage: $0 KDIR KERNEL_IMAGE BUSYBOX_STATIC" >&2
	exit 2
fi

KDIR=$(cd -- "$1" && pwd)
KERNEL=$2
BUSYBOX=$3
REPO=$(cd "$(dirname "$0")/../.." && pwd)
release=$(cat "$KDIR/include/config/kernel.release")
test -n "$release"
stage=$(mktemp -d)
trap 'rm -rf -- "$stage"' EXIT
build="$stage/build/tests/x86_64/cr3-switch"
mkdir -p "$build" "$stage/build/fki-ko"
cp -a "$REPO/tests/x86_64/cr3-switch/." "$build/"
cp "$REPO/fki-ko/fki.h" "$REPO/fki-ko/fki_x86_64_cr3.h" "$stage/build/fki-ko/"
make -C "$KDIR" ARCH=x86_64 M="$build" CONFIG_DEBUG_INFO_BTF_MODULES= modules

cat > "$stage/init" <<'INIT'
#!/bin/busybox sh
set -eu
export PATH=/bin
/bin/busybox --install -s /bin
mount -t proc proc /proc
mount -t sysfs sysfs /sys
cleanup() {
	echo X86_CR3_SWITCH_VM_FAIL
	dmesg
	poweroff -f
}
trap cleanup EXIT
test "$(uname -r)" = "$(cat /expected-release)"
if grep -qw cr3_probe_reject /proc/cmdline; then
	if insmod /x86-cr3-switch.ko; then
		exit 1
	fi
	probe_log=$(dmesg)
	printf '%s\n' "$probe_log" | grep -F 'x86-cr3-switch: requires exactly one possible CPU'
	if printf '%s\n' "$probe_log" | grep -Fq 'x86-cr3-switch: switch attempt'; then
		exit 1
	fi
	marker=X86_CR3_SWITCH_VM_REJECT_PASS
else
	insmod /x86-cr3-switch.ko
	cat /proc/uptime >/dev/null
	rmmod x86_cr3_switch
	marker=X86_CR3_SWITCH_VM_PASS
fi
test ! -e /sys/module/x86_cr3_switch
trap - EXIT
echo "$marker"
poweroff -f
INIT
python3 "$build/make_initramfs.py" "$stage/initramfs.cpio.gz" "$stage/init" \
	"$BUSYBOX" "$build/x86-cr3-switch.ko" "$release"

run_vm() {
	local cpu=$1 cpus=$2 extra_args=$3 marker=$4 log="$stage/qemu-$1-$2.log"
	printf 'QEMU TCG CPU model %s, vCPUs %s\n' "$cpu" "$cpus"
	if ! timeout 120 qemu-system-x86_64 -machine q35 -accel tcg \
	    -cpu "$cpu,+hypervisor,-pcid,-la57,tcg-cpuid=on" -smp "$cpus" -m 512 \
	    -nodefaults -kernel "$KERNEL" -initrd "$stage/initramfs.cpio.gz" \
	    -append "console=ttyS0,115200 rdinit=/init panic=1 pti=off nmi_watchdog=0 loglevel=7 $extra_args" \
	    -display none -serial stdio -monitor none -no-reboot >"$log" 2>&1; then
		cat "$log" >&2
		return 1
	fi
	cat "$log"
	grep -Fq "$marker" "$log"
	grep -Fq 'reboot: Power down' "$log"
	if grep -Eq 'Kernel panic|Oops:|BUG:|X86_CR3_SWITCH_VM_FAIL' "$log"; then
		return 1
	fi
}

for cpu in Haswell-v4 EPYC-v4; do
	run_vm "$cpu" 1 "" X86_CR3_SWITCH_VM_PASS
	log="$stage/qemu-$cpu-1.log"
	test "$(grep -Fc 'x86-cr3-switch: switch attempt' "$log")" -eq 4
	test "$(grep -Fc 'x86-cr3-switch: live Linux schedule() mapping is present' "$log")" -eq 2
	test "$(grep -Fc 'x86-cr3-switch: occupied XNU alias refused with schedule() preserved before CR3 dispatch (calls=0)' "$log")" -eq 1
	for alias in 0x80000000000 0xffffff8000000000; do
		test "$(grep -Fc "x86-cr3-switch: switch attempt alias=$alias" "$log")" -eq 2
		grep -Fq "x86-cr3-switch: return verified alias=$alias" "$log"
		grep -Fq "x86-cr3-switch: abort verified alias=$alias" "$log"
	done
	fault_addr=$(printf '0x%x' "$((0xffffff8000000000 + 4096))")
	test "$(grep -Fc "x86-cr3-switch: private-root #PF return verified alias=0xffffff8000000000 cr2=$fault_addr" "$log")" -eq 1
done
run_vm max 2 cr3_probe_reject X86_CR3_SWITCH_VM_REJECT_PASS
if grep -Eq 'x86-cr3-switch: (switch attempt|(return|abort) verified)' "$stage/qemu-max-2.log"; then
	exit 1
fi
