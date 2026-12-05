#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail

if [ "$#" -ne 6 ]; then
  echo "usage: $0 KDIR KERNEL_IMAGE BUSYBOX_STATIC PINNED_BOOT_H tcg-intel|kvm-amd SERIAL_LOG" >&2
  exit 2
fi

kdir=$(cd -- "$1" && pwd)
kernel=$2
busybox=$3
header=$4
log=$6
case "$5" in
  tcg-intel) accel=tcg; cpu=Haswell-v1; vendor=GenuineIntel ;;
  kvm-amd) accel=kvm; cpu=host; vendor=AuthenticAMD ;;
  *) echo "unknown profile: $5" >&2; exit 2 ;;
esac

fixture=$(cd -- "$(dirname "$0")" && pwd)
repo=$(cd -- "$fixture/../../.." && pwd)
stage=$(mktemp -d)
trap 'rm -rf -- "$stage"' EXIT
build="$stage/build"
rootfs="$stage/rootfs"
mkdir -p -- "$build/include" "$rootfs/bin" "$rootfs/dev" "$rootfs/proc" "$rootfs/sys"
cp -- "$header" "$build/boot.h"
bash "$fixture/../test-x86-boot-args-source-pin.sh" "$build/boot.h"
cp -- "$fixture/Makefile" "$fixture/probe.c" "$repo"/xnu-ko/x86_64_cooperative_boot_reader.{c,h} "$build/"
# Expose Linux's freestanding equivalents to the unchanged Apple header.
printf '#include <linux/types.h>\n' > "$build/include/stdint.h"
printf '#include <linux/stddef.h>\n#include <linux/types.h>\n' > "$build/include/stddef.h"
printf '#include <linux/errno.h>\n' > "$build/include/errno.h"
make -C "$kdir" ARCH=x86_64 M="$build" modules

object="$build/x86_64_cooperative_boot_reader.o"
size=$(nm -S --defined-only "$object" | awk '$4 == "xnu_x86_cooperative_read_boot_args" {print $2}')
if [[ ! $size =~ ^[[:xdigit:]]+$ ]] || (( 16#$size < 1 || 16#$size > 128 )); then
  echo "reader symbol does not fit the checked module text span" >&2
  exit 1
fi
undefined=$(nm -u "$object" | awk '$NF != "__x86_return_thunk"')
if [ -n "$undefined" ]; then
  printf 'Unexpected reader dependencies:\n%s\n' "$undefined" >&2
  exit 1
fi
objdump -dr --disassemble=xnu_x86_cooperative_read_boot_args "$object"
sha256sum "$object" "$build/lixnu_reader_probe.ko"

install -m 0755 -- "$busybox" "$rootfs/bin/busybox"
install -m 0644 -- "$build/lixnu_reader_probe.ko" "$rootfs/"
cat "$kdir/include/config/kernel.release" > "$rootfs/expected-kernel"
printf '%s\n' "$vendor" > "$rootfs/expected-vendor"
cat > "$rootfs/init" <<'INIT'
#!/bin/busybox sh
set -eu
export PATH=/bin
trap '/bin/busybox poweroff -f' EXIT
/bin/busybox --install -s /bin
mount -t devtmpfs devtmpfs /dev
mount -t proc proc /proc
mount -t sysfs sysfs /sys
test "$(uname -r)" = "$(cat /expected-kernel)"
awk -v expected="$(cat /expected-vendor)" '
  /^vendor_id[[:space:]]*:/ { count++; if ($NF != expected) mismatch = 1 }
  END { exit (count != 2 || mismatch) }
' /proc/cpuinfo
taskset -c 0 /bin/busybox sh -ec '
  insmod /lixnu_reader_probe.ko
  test -d /sys/module/lixnu_reader_probe
  dmesg | grep -F "LIXNU_READER_KERNEL_CALL_PASS cpu=0 text=rx direct=ro-nx control=unchanged"
  rmmod lixnu_reader_probe
  test ! -e /sys/module/lixnu_reader_probe
  printf "LIXNU_READER_KERNEL_UNLOAD_PASS %s\n" "$(uname -r)"
'
INIT
chmod +x "$rootfs/init"
(cd -- "$rootfs" && find . -print0 | cpio --null -o -H newc | gzip -1) > "$stage/reader.img"
timeout 120 qemu-system-x86_64 -machine q35 -accel "$accel" -cpu "$cpu" \
  -m 1024 -smp 2 -nographic -monitor none -no-reboot -net none \
  -kernel "$kernel" -initrd "$stage/reader.img" \
  -append 'console=ttyS0 no5lvl panic=1' </dev/null >"$log" 2>&1
grep -F 'LIXNU_READER_KERNEL_CALL_PASS cpu=0 text=rx direct=ro-nx control=unchanged' "$log"
grep -F 'LIXNU_READER_KERNEL_UNLOAD_PASS' "$log"
grep -F 'reboot: Power down' "$log"
if grep -Eq 'BUG:|Oops:|Kernel panic|WARNING: CPU:' "$log"; then
  echo "Linux reported an unexpected kernel fault in $log" >&2
  exit 1
fi
sha256sum "$log"
