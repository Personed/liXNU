#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail

if [[ $# != 2 && $# != 4 ]]; then
  echo "usage: $0 KDIR {small|full} [KERNEL BUSYBOX]" >&2
  exit 2
fi
kdir=$(cd "$1" && pwd)
profile=$2
case "$profile" in
  small) bytes=2097152; guest_mib=768 ;;
  full) bytes=134217728; guest_mib=1536 ;;
  *) echo "invalid carveout profile: $profile" >&2; exit 2 ;;
esac
repo=$(cd "$(dirname "$0")/../.." && pwd)
release=$(cat "$kdir/include/config/kernel.release")
stage=$(mktemp -d)
trap 'rm -rf -- "$stage"' EXIT

if [[ $# == 4 ]]; then
  kernel=$3
  busybox=$4
else
  for candidate in "linux-image-unsigned-$release" "linux-image-$release-unsigned" "linux-image-$release"; do
    if apt-cache show "$candidate" 2>/dev/null | grep -Fx "Package: $candidate" >/dev/null; then
      (cd "$stage" && apt-get download "$candidate")
      dpkg-deb -x "$stage/${candidate}_"*.deb "$stage/kernel"
      break
    fi
  done
  kernel="$stage/kernel/boot/vmlinuz-$release"
  busybox=$(command -v busybox)
fi
test -s "$kernel" && test -x "$busybox" || {
  echo "a matching kernel image and executable static BusyBox are required" >&2
  exit 1
}

mkdir -p "$stage/module" "$stage/rootfs"/{bin,dev,sys}
cp "$repo/tests/x86_64/carveout-probe/"{Makefile,carveout_probe.c} "$stage/module/"
make -C "$kdir" ARCH=x86_64 M="$stage/module" CONFIG_DEBUG_INFO_BTF_MODULES= modules
cc -std=c11 -Wall -Wextra -Werror -I "$repo/xnu-ko" \
  "$repo/tests/x86_64/carveout-probe/check_bootkc_layout.c" \
  "$repo/xnu-ko/"{x86_64_boot_args,x86_64_boot_layout}.c -o "$stage/check-layout"
"$stage/check-layout" --boundary
install -m 0755 "$busybox" "$stage/rootfs/bin/busybox"
install -m 0644 "$stage/module/carveout_probe.ko" "$stage/rootfs/carveout_probe.ko"
printf '%s\n' "$bytes" > "$stage/rootfs/bytes"

cat > "$stage/rootfs/init" <<'INIT'
#!/bin/busybox sh
set -eu
/bin/busybox mount -t devtmpfs devtmpfs /dev
exec </dev/console >/dev/console 2>&1
/bin/busybox mount -t sysfs sysfs /sys
bytes=$(/bin/busybox cat /bytes)

if [ "$bytes" = 2097152 ]; then
  if error=$(/bin/busybox insmod /carveout_probe.ko bytes=134217728 2>&1); then
    echo 'unexpected 128 MiB allocation in the small profile'
    exit 1
  fi
  case "$error" in
    *'Operation not supported'*) echo 'LIXNU_CARVEOUT_LARGE_UNAVAILABLE' ;;
    *) echo "$error"; exit 1 ;;
  esac
fi

# Exercise the cleanup path after Linux has supplied an out-of-bounds address.
if /bin/busybox insmod /carveout_probe.ko bytes="$bytes" max_base=0; then
  echo 'unexpected acquisition with a zero ceiling'
  exit 1
fi
test ! -e /sys/module/carveout_probe
for attempt in 1 2; do
  /bin/busybox insmod /carveout_probe.ko bytes="$bytes"
  test -d /sys/module/carveout_probe
  /bin/busybox rmmod carveout_probe
  test ! -e /sys/module/carveout_probe
done
echo LIXNU_CARVEOUT_VM_PASS
/bin/busybox poweroff -f
INIT
chmod 0755 "$stage/rootfs/init"
(
  cd "$stage/rootfs"
  find . -print0 | cpio --null --create --format=newc --owner=0:0
) | gzip -n > "$stage/initrd.gz"

if ! timeout 180 qemu-system-x86_64 -machine q35 -accel tcg -smp 1 -m "$guest_mib" \
  -nodefaults -display none -serial stdio -monitor none -no-reboot \
  -kernel "$kernel" -initrd "$stage/initrd.gz" \
  -append 'console=ttyS0 rdinit=/init panic=1 loglevel=7' > "$stage/serial.log" 2>&1; then
  cat "$stage/serial.log" >&2
  exit 1
fi
tr -d '\r' < "$stage/serial.log" > "$stage/serial.txt"
if ! grep -Fx LIXNU_CARVEOUT_VM_PASS "$stage/serial.txt" >/dev/null ||
   ! grep -F 'reboot: Power down' "$stage/serial.txt" >/dev/null; then
  cat "$stage/serial.txt" >&2
  echo "VM did not report the carveout pass and power-down markers" >&2
  exit 1
fi
grep -E 'LIXNU_CARVEOUT|reboot: Power down' "$stage/serial.txt"

mapfile -t events < <(sed -n 's/^.*LIXNU_CARVEOUT \(.*\)$/\1/p' "$stage/serial.txt")
# Some insmod implementations retry a rejected finit_module via init_module.
index=0
while [[ ${events[index]-} == rejected\ base=*" bytes=$bytes "max_base=* ]]; do
  range=${events[index]#rejected }
  if [[ ${events[index+1]-} != "released ${range% max_base=*}" ]]; then
    echo "rejected carveout was not released" >&2
    exit 1
  fi
  index=$((index + 2))
done
if (( index == 0 || ${#events[@]} - index != 4 )); then
  echo "missing rejection and release sequence" >&2
  exit 1
fi
for ((i=index; i<${#events[@]}; i+=2)); do
  acquired=${events[i]}
  if [[ $acquired != acquired\ base=*" bytes=$bytes" ||
        ${events[i+1]} != "released ${acquired#acquired }" ]]; then
    echo "missing acquisition and release pair" >&2
    exit 1
  fi
  base=${acquired#acquired base=}
  "$stage/check-layout" "${base% bytes=*}" "$bytes"
done
