#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# Load the mediation probe only in a disposable QEMU guest.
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

mkdir -p "$stage/module" "$stage/rootfs"/{bin,dev,proc,sys}
cp "$repo/tests/x86_64/kernel-mediation/"* "$stage/module/"
make -C "$kdir" ARCH=x86_64 M="$stage/module" modules
gcc -O2 -Wall -Wextra -Werror -static \
	-I"$repo/tests/x86_64/kernel-mediation" \
	-o "$stage/mediation-user-test" \
	"$repo/tests/x86_64/kernel-mediation/user_test.c"

install -m 0755 "$busybox" "$stage/rootfs/bin/busybox"
install -m 0755 "$stage/mediation-user-test" "$stage/rootfs/mediation-user-test"
install -m 0644 "$stage/module/lixnu_mediation_probe.ko" \
	"$stage/rootfs/lixnu_mediation_probe.ko"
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
insmod /lixnu_mediation_probe.ko
/mediation-user-test loaded
rmmod lixnu_mediation_probe
test ! -e /sys/module/lixnu_mediation_probe
/mediation-user-test unloaded
dmesg > /mediation-dmesg.log
grep -F 'LIXNU_TEST_MEDIATION_MODULE_PASS syscall=#19544 pf=14 gp=13' \
	/mediation-dmesg.log
grep -F 'lixnu-test-mediation: vector=14 ' /mediation-dmesg.log
grep -F 'lixnu-test-mediation: vector=13 ' /mediation-dmesg.log
grep -F 'owner_cpu=' /mediation-dmesg.log
grep -F 'LIXNU_TEST_MEDIATION_MODULE_UNLOADED' /mediation-dmesg.log
echo LIXNU_TEST_MEDIATION_VM_PASS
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
	-append 'console=ttyS0,115200 rdinit=/init panic=1 loglevel=7 no5lvl' \
	-display none -serial stdio -monitor none -no-reboot \
	> "$stage/qemu.log" 2>&1
status=$?
set -e
tr -d '\r' < "$stage/qemu.log" > "$stage/qemu.txt"
if (( status != 0 )) || \
	! grep -Fx 'LIXNU_TEST_MEDIATION_USER_LOADED_PASS' "$stage/qemu.txt" >/dev/null || \
	! grep -Fx 'LIXNU_TEST_MEDIATION_OWNER_PASS' "$stage/qemu.txt" >/dev/null || \
	! grep -Fx 'LIXNU_TEST_MEDIATION_USER_UNLOADED_PASS' "$stage/qemu.txt" >/dev/null || \
	! grep -Fx 'LIXNU_TEST_MEDIATION_VM_PASS' "$stage/qemu.txt" >/dev/null || \
	! grep -F 'reboot: Power down' "$stage/qemu.txt" >/dev/null; then
	cat "$stage/qemu.txt" >&2
	echo "test-only Linux kernel mediation VM failed (status $status)" >&2
	exit 1
fi
grep -F 'LIXNU_TEST_MEDIATION_' "$stage/qemu.txt"
grep -F 'lixnu-test-mediation: vector=' "$stage/qemu.txt"
