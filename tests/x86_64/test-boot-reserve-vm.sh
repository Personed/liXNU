#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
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
cp "$repo/tests/x86_64/boot-reservation/lixnu_boot_reserve_test.c" "$stage/module/"
printf 'obj-m += lixnu_boot_reserve_test.o\n' > "$stage/module/Makefile"
make -C "$kdir" ARCH=x86_64 M="$stage/module" modules
install -m 0755 "$busybox" "$stage/rootfs/bin/busybox"
install -m 0644 "$stage/module/lixnu_boot_reserve_test.ko" "$stage/rootfs/test.ko"
cat > "$stage/rootfs/init" <<'INIT'
#!/bin/busybox sh
set -eu
/bin/busybox mount -t devtmpfs devtmpfs /dev
exec </dev/console >/dev/console 2>&1
/bin/busybox mount -t proc proc /proc
/bin/busybox mount -t sysfs sysfs /sys
case " $(/bin/busybox cat /proc/cmdline) " in
  *' probe_vendor=GenuineIntel '*) /bin/busybox grep -q GenuineIntel /proc/cpuinfo ;;
  *' probe_vendor=AuthenticAMD '*) /bin/busybox grep -q AuthenticAMD /proc/cpuinfo ;;
esac
case " $(/bin/busybox cat /proc/cmdline) " in
  *' expect_absent=1 '*) /bin/busybox insmod /test.ko expect_absent=1 ;;
  *) /bin/busybox insmod /test.ko ;;
esac
/bin/busybox rmmod lixnu_boot_reserve_test
echo LIXNU_BOOT_RESERVE_VM_PASS
/bin/busybox poweroff -f
INIT
chmod 0755 "$stage/rootfs/init"
(
  cd "$stage/rootfs"
  find . -print0 | cpio --null --create --format=newc --owner=0:0
) | gzip -n > "$stage/initrd.gz"

run_case() {
  local name=$1 expected=$2 extra=$3 cpu=${4:-qemu64}
  if ! timeout 120 qemu-system-x86_64 -machine q35 -accel tcg -cpu "$cpu" -smp 2 -m 1024 \
    -nodefaults -display none -serial stdio -monitor none -no-reboot \
    -kernel "$kernel" -initrd "$stage/initrd.gz" \
    -append "console=ttyS0 rdinit=/init panic=1 loglevel=7 $extra" > "$stage/$name.log" 2>&1; then
    cat "$stage/$name.log" >&2
    return 1
  fi
  tr -d '\r' < "$stage/$name.log" > "$stage/$name.txt"
  if ! grep -F "$expected" "$stage/$name.txt" >/dev/null ||
     ! grep -Fx LIXNU_BOOT_RESERVE_VM_PASS "$stage/$name.txt" >/dev/null ||
     ! grep -F 'reboot: Power down' "$stage/$name.txt" >/dev/null; then
    cat "$stage/$name.txt" >&2
    echo "reservation VM case failed: $name" >&2
    return 1
  fi
  if [[ $name == duplicate ]] &&
     { ! grep -F 'liXNU: bounded boot reservation base=' "$stage/$name.txt" >/dev/null ||
       ! grep -F 'liXNU: duplicate boot reservation; lease disabled' "$stage/$name.txt" >/dev/null; }; then
    cat "$stage/$name.txt" >&2
    echo "duplicate reservation negative lacks exact provider evidence: $name" >&2
    return 1
  fi
  if [[ $expected == LIXNU_BOOT_RESERVE_PASS ]] &&
     ! grep -F 'LIXNU_BOOT_RESERVE_GUARDED_PASS stale=refused failed=retained finish=released race=verified' "$stage/$name.txt" >/dev/null; then
    cat "$stage/$name.txt" >&2
    echo "guarded lease operations were not verified: $name" >&2
    return 1
  fi
  printf '%s: ' "$name"
  grep -F "$expected" "$stage/$name.txt"
}

valid='lixnu_reserve=0x08000000:0x200000:0x3e800000'
run_case valid_intel 'LIXNU_BOOT_RESERVE_PASS' "$valid probe_vendor=GenuineIntel" Haswell
run_case positive_prefixes 'LIXNU_BOOT_RESERVE_PASS' 'lixnu_reserve=+0x08000000:+02097152:+0X3e800000'
run_case decimal_leading_zero 'LIXNU_BOOT_RESERVE_PASS' 'lixnu_reserve=0134217728:02097152:01048576000'
run_case valid_amd 'LIXNU_BOOT_RESERVE_PASS' "$valid probe_vendor=AuthenticAMD" qemu64
run_case duplicate 'LIXNU_BOOT_RESERVE_ABSENT_PASS' "expect_absent=1 $valid lixnu_reserve=0x04000000:0x200000:0x3e800000"
run_case absent 'LIXNU_BOOT_RESERVE_ABSENT_PASS' 'expect_absent=1'
run_case bad_alignment 'LIXNU_BOOT_RESERVE_ABSENT_PASS' 'expect_absent=1 lixnu_reserve=0x08000000:0x300000:0x3e800000'
run_case double_sign 'LIXNU_BOOT_RESERVE_ABSENT_PASS' 'expect_absent=1 lixnu_reserve=++0x08000000:0x200000:0x3e800000'
run_case excessive_alignment 'LIXNU_BOOT_RESERVE_ABSENT_PASS' 'expect_absent=1 lixnu_reserve=0x1000:0x8000000000000000:0x3e800000'
run_case bad_ceiling 'LIXNU_BOOT_RESERVE_ABSENT_PASS' 'expect_absent=1 lixnu_reserve=0x08000000:0x200000:0x1000000000'
run_case unavailable 'LIXNU_BOOT_RESERVE_ABSENT_PASS' 'expect_absent=1 lixnu_reserve=0x1000:0x1000:0x2000'
