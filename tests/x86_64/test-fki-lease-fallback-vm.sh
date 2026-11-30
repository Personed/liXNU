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
qemu_accel=${QEMU_ACCEL:-tcg}
repo=$(cd "$(dirname "$0")/../.." && pwd)
stage=$(mktemp -d)
trap 'rm -rf -- "$stage"' EXIT
test -s "$kernel" && test -x "$busybox"

mkdir -p "$stage/rootfs"/{bin,dev,proc,sys}
cp -a "$repo/fki-ko" "$stage/fki-ko"
mkdir "$stage/xnu-ko"
cp "$repo/xnu-ko/"{x86_64_boot_args.c,x86_64_boot_args.h,x86_64_boot_layout.c,x86_64_boot_layout.h,x86_64_bootkc_layout.c,x86_64_bootkc_layout.h,x86_64_boot_memory_map.c,x86_64_boot_memory_map.h} "$stage/xnu-ko/"
make -C "$kdir" ARCH=x86_64 M="$stage/fki-ko" clean >/dev/null
make -C "$kdir" ARCH=x86_64 M="$stage/fki-ko" modules
mkdir "$stage/probe"
cp "$repo/tests/x86_64/fki-lease-probe/"{Makefile,fki_lease_probe_main.c} "$stage/probe/"
cp "$repo/fki-ko/fki.h" "$stage/probe/"
make -C "$kdir" ARCH=x86_64 M="$stage/probe" \
  KBUILD_EXTRA_SYMBOLS="$stage/fki-ko/Module.symvers" modules
install -m 0755 "$busybox" "$stage/rootfs/bin/busybox"
install -m 0644 "$stage/fki-ko/fki.ko" "$stage/rootfs/fki.ko"
install -m 0644 "$stage/probe/fki_lease_probe.ko" "$stage/rootfs/fki_lease_probe.ko"
cat > "$stage/rootfs/init" <<'INIT'
#!/bin/busybox sh
set -eu
/bin/busybox mount -t devtmpfs devtmpfs /dev
exec </dev/console >/dev/console 2>&1
/bin/busybox mount -t proc proc /proc
/bin/busybox mount -t sysfs sysfs /sys

/bin/busybox insmod /fki.ko
if /bin/busybox grep -q 'expect_fallback_error=' /proc/cmdline; then
  expected=$(/bin/busybox sed -n 's/.*expect_fallback_error=\([^ ]*\).*/\1/p' /proc/cmdline)
  case "$expected" in
    enodev) needle='No such device' ;;
    erange) needle='Numerical result out of range' ;;
    *) echo "unknown expected fallback error: $expected"; exit 1 ;;
  esac
  if error=$(/bin/busybox insmod /fki_lease_probe.ko exact_large=1 2>&1); then
    echo 'unexpected successful lease-backed FKI allocation in negative profile'
    exit 1
  fi
  case "$error" in
    *"$needle"*) ;;
    *) echo "$error"; exit 1 ;;
  esac
  echo LIXNU_FKI_LEASE_FALLBACK_VM_PASS
  /bin/busybox poweroff -f
fi
case " $(/bin/busybox cat /proc/cmdline) " in
  *' probe_vendor=GenuineIntel '*) /bin/busybox grep -q GenuineIntel /proc/cpuinfo ;;
  *' probe_vendor=AuthenticAMD '*) /bin/busybox grep -q AuthenticAMD /proc/cpuinfo ;;
esac
/bin/busybox insmod /fki_lease_probe.ko exact_large=1
/bin/busybox rmmod fki_lease_probe
echo 'LIXNU_FKI_LEASE_PROBE unload_ordered module=probe'
/bin/busybox rmmod fki
echo 'LIXNU_FKI_LEASE_PROBE unload_ordered module=fki'
echo LIXNU_FKI_LEASE_FALLBACK_VM_PASS
/bin/busybox poweroff -f
INIT
chmod 0755 "$stage/rootfs/init"
(
  cd "$stage/rootfs"
  find . -print0 | cpio --null --create --format=newc --owner=0:0
) | gzip -n > "$stage/initrd.gz"

run_case() {
  local name=$1 mode=$2 extra=$3 cpu=${4:-qemu64} memory=${5:-1024} expected_base=${6:-}
  if ! timeout 180 qemu-system-x86_64 -machine q35 -accel "$qemu_accel" -cpu "$cpu" -smp 2 -m "$memory" \
    -nodefaults -display none -serial stdio -monitor none -no-reboot \
    -kernel "$kernel" -initrd "$stage/initrd.gz" \
    -append "console=ttyS0 rdinit=/init panic=1 loglevel=7 $extra" > "$stage/$name.log" 2>&1; then
    cat "$stage/$name.log" >&2
    return 1
  fi
  tr -d '\r' < "$stage/$name.log" > "$stage/$name.txt"
  if ! grep -Fx LIXNU_FKI_LEASE_FALLBACK_VM_PASS "$stage/$name.txt" >/dev/null ||
     ! grep -F 'reboot: Power down' "$stage/$name.txt" >/dev/null; then
    cat "$stage/$name.txt" >&2
    echo "lease fallback VM case failed: $name" >&2
    return 1
  fi
  if [[ $name == duplicate ]] &&
     { ! grep -F 'liXNU: bounded boot reservation base=' "$stage/$name.txt" >/dev/null ||
       ! grep -F 'liXNU: duplicate boot reservation; lease disabled' "$stage/$name.txt" >/dev/null; }; then
    cat "$stage/$name.txt" >&2
    echo "duplicate reservation negative lacks exact provider evidence: $name" >&2
    return 1
  fi
  if [[ -n $expected_base ]] && ! grep -F "liXNU: bounded boot reservation base=$expected_base" "$stage/$name.txt" >/dev/null; then
    cat "$stage/$name.txt" >&2
    echo "reservation negative lacks expected base $expected_base: $name" >&2
    return 1
  fi
  if [[ $mode == valid ]]; then
    python3 "$repo/tests/x86_64/validate-fki-lease-fallback.py" "$stage/$name.txt"
  else
    echo "$name: expected failure validated"
  fi
}

valid='lixnu_reserve=0x08000000:0x200000:0x3e800000'
run_case valid_intel valid "$valid probe_vendor=GenuineIntel" Haswell
run_case valid_amd valid "$valid probe_vendor=AuthenticAMD" qemu64
run_case absent invalid 'expect_fallback_error=enodev'
run_case duplicate invalid 'expect_fallback_error=enodev lixnu_reserve=0x08000000:0x200000:0x3e800000 lixnu_reserve=0x04000000:0x200000:0x3e800000'
run_case undersized invalid 'expect_fallback_error=erange lixnu_reserve=0x04000000:0x200000:0x3e800000'
run_case unavailable invalid 'expect_fallback_error=enodev lixnu_reserve=0x1000:0x1000:0x2000'
run_case above_aperture invalid 'expect_fallback_error=erange lixnu_reserve=0x08000000:0x200000:0x100000000' qemu64 2048
run_case crossing_aperture invalid 'expect_fallback_error=erange lixnu_reserve=0x08000000:0x200000:0x40400000' qemu64 2048 0x0000000038400000
