#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# Load the TLB progress probe only in a disposable QEMU guest.
set -euo pipefail

if [[ $# != 3 ]]; then
	echo "usage: $0 PATCHED_KDIR KERNEL_IMAGE STATIC_BUSYBOX" >&2
	exit 2
fi
kdir=$(cd "$1" && pwd)
kernel=$(realpath "$2")
busybox=$(realpath "$3")
repo=$(cd "$(dirname "$0")/../.." && pwd)
stage=$(mktemp -d)
trap 'rm -rf -- "$stage"' EXIT
test -s "$kernel" && test -x "$busybox"

mkdir -p "$stage/tlb" "$stage/rootfs"/{bin,dev,proc,sys}
cp "$repo/tests/x86_64/kernel-tlb-progress/"* "$stage/tlb/"
make -C "$kdir" ARCH=x86_64 M="$stage/tlb" modules
cc -O2 -Wall -Wextra -Werror -static -pthread \
	-I "$repo/tests/x86_64/kernel-tlb-progress" \
	"$repo/tests/x86_64/kernel-tlb-progress/user_mm_tlb_progress_test.c" \
	-o "$stage/user_mm_tlb_progress_test"

install -m 0755 "$busybox" "$stage/rootfs/bin/busybox"
install -m 0644 "$stage/tlb/lixnu_tlb_progress_probe.ko" \
	"$stage/rootfs/lixnu_tlb_progress_probe.ko"
install -m 0644 "$stage/tlb/lixnu_user_mm_tlb_progress_probe.ko" \
	"$stage/rootfs/lixnu_user_mm_tlb_progress_probe.ko"
install -m 0755 "$stage/user_mm_tlb_progress_test" \
	"$stage/rootfs/bin/user_mm_tlb_progress_test"
printf '%s\n' "$(cat "$kdir/include/config/kernel.release")" > \
	"$stage/rootfs/expected-kernel-release"
cat > "$stage/rootfs/init" <<'INIT'
#!/bin/busybox sh
set -eu
export PATH=/bin
/bin/busybox --install -s /bin
mount -t devtmpfs devtmpfs /dev 2>/dev/null || true
mount -t proc proc /proc
mount -t sysfs sysfs /sys
exec </dev/console >/dev/console 2>&1
expected_release=$(cat /expected-kernel-release)
actual_release=$(uname -r)
if [ "$actual_release" != "$expected_release" ]; then
	printf 'kernel release mismatch: headers %s, booted kernel %s\n' \
		"$expected_release" "$actual_release" >&2
	exit 1
fi
insmod /lixnu_tlb_progress_probe.ko
dmesg > /tlb-progress-dmesg.log
grep -F 'LIXNU_TEST_X86_RUNTIME_PROFILE boot_bitmap_' /tlb-progress-dmesg.log
grep -F 'LIXNU_TEST_TLB_PROGRESS_PASS' /tlb-progress-dmesg.log
rmmod lixnu_tlb_progress_probe
dmesg > /tlb-progress-dmesg.log
grep -F 'LIXNU_TEST_X86_RUNTIME_PROFILE_CPU role=owner cpu=0 ' /tlb-progress-dmesg.log
grep -F 'LIXNU_TEST_X86_RUNTIME_PROFILE_CPU role=remote cpu=1 ' /tlb-progress-dmesg.log
grep -F 'LIXNU_TEST_TLB_PROGRESS_UNLOADED' /tlb-progress-dmesg.log
echo LIXNU_TEST_TLB_PROGRESS_VM_PASS
insmod /lixnu_user_mm_tlb_progress_probe.ko
/bin/user_mm_tlb_progress_test
dmesg > /tlb-progress-dmesg.log
rmmod lixnu_user_mm_tlb_progress_probe
dmesg > /tlb-progress-dmesg.log
grep -F 'LIXNU_TEST_USER_MM_TLB_PROGRESS_UNLOADED' /tlb-progress-dmesg.log
echo LIXNU_TEST_USER_MM_TLB_PROGRESS_VM_PASS
sync
poweroff -f
INIT
chmod 0755 "$stage/rootfs/init"
(
	cd "$stage/rootfs"
	find . -print0 | sort -z | cpio --null --create --format=newc --owner=0:0 2>/dev/null
) | gzip -n -9 > "$stage/initrd.gz"

set +e
timeout --kill-after=20 180 qemu-system-x86_64 -machine q35 -accel tcg \
	-cpu max,+hypervisor -smp 2 -m 1024 -kernel "$kernel" \
	-initrd "$stage/initrd.gz" \
	-append 'console=ttyS0,115200 rdinit=/init panic=1 loglevel=7 no5lvl nopcid nopti debug_pagealloc=on' \
	-display none -serial stdio -monitor none -no-reboot \
	> "$stage/qemu.log" 2>&1
status=$?
set -e
tr -d '\r' < "$stage/qemu.log" > "$stage/qemu.txt"
if (( status != 0 )) || \
	! grep -F 'LIXNU_TEST_X86_RUNTIME_PROFILE boot_bitmap_' "$stage/qemu.txt" >/dev/null || \
	! grep -F 'LIXNU_TEST_X86_RUNTIME_PROFILE_CPU role=owner cpu=0 ' "$stage/qemu.txt" >/dev/null || \
	! grep -F 'LIXNU_TEST_X86_RUNTIME_PROFILE_CPU role=remote cpu=1 ' "$stage/qemu.txt" >/dev/null || \
	! grep -Fx 'LIXNU_TEST_TLB_PROGRESS_VM_PASS' "$stage/qemu.txt" >/dev/null || \
	! grep -F 'LIXNU_TEST_USER_MM_TLB_PROGRESS_PASS operation=mprotect owner_cpu=0 target_cpu=1 ' "$stage/qemu.txt" >/dev/null || \
	! grep -F 'LIXNU_TEST_USER_MM_TLB_PROGRESS_PASS operation=munmap owner_cpu=0 target_cpu=1 ' "$stage/qemu.txt" >/dev/null || \
	! grep -F 'LIXNU_TEST_USER_MM_TLB_PROGRESS_PASS operation=mprotect owner_cpu=1 target_cpu=0 ' "$stage/qemu.txt" >/dev/null || \
	! grep -F 'LIXNU_TEST_USER_MM_TLB_PROGRESS_PASS operation=munmap owner_cpu=1 target_cpu=0 ' "$stage/qemu.txt" >/dev/null || \
	! grep -Fx 'LIXNU_TEST_USER_MM_TLB_PROGRESS_ROLE_PASS owner_cpu=0 target_cpu=1' "$stage/qemu.txt" >/dev/null || \
	! grep -Fx 'LIXNU_TEST_USER_MM_TLB_PROGRESS_ROLE_PASS owner_cpu=1 target_cpu=0' "$stage/qemu.txt" >/dev/null || \
	! grep -Fx 'LIXNU_TEST_USER_MM_TLB_PROGRESS_MATRIX_PASS' "$stage/qemu.txt" >/dev/null || \
	! grep -Fx 'LIXNU_TEST_USER_MM_TLB_PROGRESS_VM_PASS' "$stage/qemu.txt" >/dev/null || \
	! grep -F 'reboot: Power down' "$stage/qemu.txt" >/dev/null; then
	cat "$stage/qemu.txt" >&2
	echo "test-only Linux TLB progress VM failed (status $status)" >&2
	exit 1
fi
grep -F 'LIXNU_TEST_X86_RUNTIME_PROFILE' "$stage/qemu.txt"
grep -F 'LIXNU_TEST_TLB_PROGRESS_' "$stage/qemu.txt"
grep -F 'LIXNU_TEST_USER_MM_TLB_PROGRESS_' "$stage/qemu.txt"
