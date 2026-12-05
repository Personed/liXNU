#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail

if [ "$#" -ne 4 ]; then
  echo "usage: $0 KERNEL_IMAGE BUSYBOX_STATIC tcg-intel|tcg-amd|kvm-amd LOG_DIR" >&2
  exit 2
fi
kernel=$1
profile=$3
log_dir=$4
case "$profile" in
  tcg-intel) accel=tcg; cpu=Haswell-v1; vendor=GenuineIntel ;;
  tcg-amd) accel=tcg; cpu=EPYC-v1; vendor=AuthenticAMD ;;
  kvm-amd) accel=kvm; cpu=host; vendor=AuthenticAMD ;;
  *) echo "unknown profile: $profile" >&2; exit 2 ;;
esac

stage=$(mktemp -d)
trap 'rm -rf -- "$stage"' EXIT
rootfs="$stage/rootfs"
mkdir -p "$rootfs/bin" "$rootfs/dev" "$rootfs/proc" "$log_dir"
install -m 0755 "$2" "$rootfs/bin/busybox"
printf '%s\n' "$vendor" > "$rootfs/vendor"
cat > "$rootfs/init" <<'INIT'
#!/bin/busybox sh
set -eu
export PATH=/bin
/bin/busybox --install -s /bin
trap '/bin/busybox poweroff -f' EXIT
mount -t devtmpfs devtmpfs /dev
mount -t proc proc /proc
test "$(awk '/^vendor_id[[:space:]]*:/ { print $NF; exit }' /proc/cpuinfo)" = "$(cat /vendor)"
# Linux 6.12 hashes %pK at level 0. Level 1 discloses it only to privileged
# readers. The pristine guest runs this check as root and prints one fixed VA.
kptr=/proc/sys/kernel/kptr_restrict
previous=$(cat "$kptr")
printf '1\n' > "$kptr"
if grep -F '0xffffff8002100000-0xffffff8006179000' /proc/vmallocinfo; then
  echo LIXNU_BOOTKC_VA_TRACKED
fi
printf '%s\n' "$previous" > "$kptr"
echo LIXNU_BOOTKC_VA_LINUX_INIT_PASS
INIT
chmod +x "$rootfs/init"
(cd "$rootfs" && find . -print0 | cpio --null -o -H newc | gzip -1) > "$stage/initrd.gz"

run_case() {
  local name=$1 options=$2 log="$log_dir/$profile-$1.log"
  timeout 120 qemu-system-x86_64 -machine q35 -accel "$accel" -cpu "$cpu" -m 1024 -smp 2 \
    -nographic -monitor none -no-reboot -net none -kernel "$kernel" -initrd "$stage/initrd.gz" \
    -append "console=ttyS0 no5lvl panic=1 $options" </dev/null >"$log" 2>&1
  if ! grep -Fq LIXNU_BOOTKC_VA_LINUX_INIT_PASS "$log" ||
     ! grep -Fq 'reboot: Power down' "$log" ||
     grep -Eq 'BUG:|Oops:|Kernel panic|WARNING: CPU:' "$log"; then
    tail -50 "$log" >&2
    return 1
  fi
  if [ "$name" = reserve ]; then
    grep -F 'LIXNU_BOOTKC_VA_RESERVED overlap_refused=1 scratch_unmapped=1 guard_unmapped=1' "$log"
    grep -F LIXNU_BOOTKC_VA_TRACKED "$log"
  else
    if grep -Eq 'LIXNU_BOOTKC_VA_(RESERVED|TRACKED)' "$log"; then
      echo "VA reservation unexpectedly active in $name" >&2
      return 1
    fi
    if [ "$name" != absent ]; then
      grep -F 'LIXNU_BOOTKC_VA_DISABLED invalid_or_duplicate=1' "$log"
    fi
  fi
  sha256sum "$log"
}

run_case reserve 'lixnu_bootkc_va=1'
run_case absent ''
run_case duplicate 'lixnu_bootkc_va=1 lixnu_bootkc_va=1'
run_case malformed 'lixnu_bootkc_va=bad'
