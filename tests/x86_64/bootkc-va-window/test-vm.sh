#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail

if [ "$#" -ne 5 ]; then
  echo "usage: $0 KDIR KERNEL_IMAGE BUSYBOX_STATIC tcg-intel|kvm-amd SERIAL_LOG" >&2
  exit 2
fi
kdir=$(cd -- "$1" && pwd)
case "$4" in
  tcg-intel) accel=tcg; cpu=Haswell-v1; vendor=GenuineIntel ;;
  kvm-amd) accel=kvm; cpu=host; vendor=AuthenticAMD ;;
  *) echo "unknown VM profile: $4" >&2; exit 2 ;;
esac
stage=$(mktemp -d)
trap 'rm -rf -- "$stage"' EXIT
fixture=$(cd -- "$(dirname "$0")" && pwd)
rootfs="$stage/rootfs"
mkdir -p "$stage/module" "$rootfs/bin" "$rootfs/dev" "$rootfs/proc" "$rootfs/sys"
cp -- "$fixture/Makefile" "$fixture/lixnu_bootkc_window.c" "$stage/module/"
make -C "$kdir" ARCH=x86_64 M="$stage/module" modules
install -m 0644 "$stage/module/lixnu_bootkc_window.ko" "$rootfs/"
install -m 0755 "$3" "$rootfs/bin/busybox"
printf '%s\n' "$vendor" > "$rootfs/vendor"
cp -- "$kdir/include/config/kernel.release" "$rootfs/kernel-release"
cat > "$rootfs/init" <<'INIT'
#!/bin/busybox sh
set -eu
export PATH=/bin
/bin/busybox --install -s /bin
trap '/bin/busybox poweroff -f' EXIT
mount -t devtmpfs devtmpfs /dev
mount -t proc proc /proc
mount -t sysfs sysfs /sys
test "$(uname -r)" = "$(cat /kernel-release)"
test "$(awk '/^vendor_id[[:space:]]*:/ { print $NF; exit }' /proc/cpuinfo)" = "$(cat /vendor)"
insmod /lixnu_bootkc_window.ko
rmmod lixnu_bootkc_window
test ! -e /sys/module/lixnu_bootkc_window
echo LIXNU_BOOTKC_LIVE_WINDOW_UNLOADED
INIT
chmod +x "$rootfs/init"
(cd -- "$rootfs" && find . -print0 | cpio --null -o -H newc | gzip -1) > "$stage/initrd.gz"
timeout 120 qemu-system-x86_64 -machine q35 -accel "$accel" -cpu "$cpu" -m 1024 -smp 2 \
  -nographic -monitor none -no-reboot -net none -kernel "$2" -initrd "$stage/initrd.gz" \
  -append 'console=ttyS0 no5lvl panic=1' </dev/null >"$5" 2>&1
grep -F 'LIXNU_BOOTKC_LIVE_WINDOW_PASS windows=3 pdpt_slot=0 host_text_present=1' "$5"
grep -F 'LIXNU_BOOTKC_LIVE_WINDOW_UNLOADED' "$5"
grep -F 'reboot: Power down' "$5"
if grep -Eq 'BUG:|Oops:|Kernel panic|WARNING: CPU:' "$5"; then
  echo "kernel fault in $5" >&2
  exit 1
fi
sha256sum "$5"
