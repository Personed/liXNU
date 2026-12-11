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

mkdir -p "$stage/module" "$stage/rootfs"/{bin,dev,proc,sys}
cp "$repo/tests/x86_64/boot-reservation/lixnu_boot_stage_test_main.c" "$stage/module/"
printf '%s\n' \
  'obj-m += lixnu_boot_stage_test.o' \
  'lixnu_boot_stage_test-y := lixnu_boot_stage_test_main.o bootkc_stage.o bootkc_manifest.o bootkc_pte.o x86_64_boot_args.o x86_64_boot_layout.o x86_64_boot_memory_map.o x86_64_bootkc_layout.o x86_64_boot_ptd.o x86_64_page_table_audit.o x86_64_pte_placement.o' \
  'CFLAGS_x86_64_boot_args.o += -Dget_random_bytes=lixnu_test_get_random_bytes' > "$stage/module/Makefile"
cp "$repo/tests/x86_64/carveout-probe/"{bootkc_stage.c,bootkc_stage.h,bootkc_manifest.c,bootkc_manifest.h,bootkc_pte.c,bootkc_pte.h} "$stage/module/"
cp "$repo/xnu-ko/"{x86_64_boot_args.c,x86_64_boot_args.h,x86_64_boot_layout.c,x86_64_boot_layout.h,x86_64_boot_memory_map.c,x86_64_boot_memory_map.h,x86_64_bootkc_layout.c,x86_64_bootkc_layout.h,x86_64_boot_ptd.c,x86_64_boot_ptd.h,x86_64_page_table_audit.c,x86_64_page_table_audit.h,x86_64_pte_placement.c,x86_64_pte_placement.h} "$stage/module/"
make -C "$kdir" ARCH=x86_64 M="$stage/module" modules
install -m 0755 "$busybox" "$stage/rootfs/bin/busybox"
install -m 0644 "$stage/module/lixnu_boot_stage_test.ko" "$stage/rootfs/boot_stage.ko"

cc -std=c11 -O2 -Wall -Wextra -Werror -Wstrict-prototypes -I "$repo/xnu-ko" \
  "$repo/tests/x86_64/test-x86-boot-kc.c" "$repo/xnu-ko/macho_parse_x86_64.c" \
  "$repo/xnu-ko/"{x86_64_boot_args,x86_64_boot_layout,x86_64_boot_kc,x86_64_boot_ptd,x86_64_page_table_audit,x86_64_pte_placement}.c \
  -o "$stage/test-x86-boot-kc"
"$stage/test-x86-boot-kc" --dump-collection "$stage/collection.bin"
"$stage/test-x86-boot-kc" --metadata > "$stage/metadata.txt"
mkdir -p "$stage/rootfs/lib/firmware/lixnu" "$stage/rootfs/manifest-cases"
python3 "$repo/tests/x86_64/build-bootkc-staged-image.py" \
  --metadata "$stage/metadata.txt" --collection "$stage/collection.bin" \
  --output "$stage/staged-bootkc.bin" >/dev/null
install -m 0600 "$stage/staged-bootkc.bin" "$stage/rootfs/lib/firmware/lixnu/staged-bootkc.bin"
sha256sum "$stage/staged-bootkc.bin" | awk '{print $1}' > "$stage/rootfs/expected-staged.sha256"
install -m 0600 "$stage/collection.bin" "$stage/rootfs/lib/firmware/lixnu/bootkc-collection.bin"
for case_name in valid bad-version overlap-destination overlap-source truncated; do
  python3 "$repo/tests/x86_64/build-bootkc-manifest.py" --metadata "$stage/metadata.txt" \
    --collection "$stage/collection.bin" --output "$stage/manifest-$case_name.bin" --mutate "$case_name" >/dev/null
  install -m 0600 "$stage/manifest-$case_name.bin" "$stage/rootfs/manifest-cases/$case_name"
done
install -m 0600 "$stage/manifest-valid.bin" "$stage/rootfs/lib/firmware/lixnu/bootkc-manifest.bin"

cat > "$stage/rootfs/init" <<'INIT'
#!/bin/busybox sh
set -eu
/bin/busybox mount -t devtmpfs devtmpfs /dev
exec </dev/console >/dev/console 2>&1
/bin/busybox mount -t proc proc /proc
/bin/busybox mount -t sysfs sysfs /sys

if /bin/busybox grep -q 'expect_lease_error=1' /proc/cmdline; then
  if error=$(/bin/busybox insmod /boot_stage.ko stage_whole=1 "whole_sha256=$(/bin/busybox cat /expected-staged.sha256)" 2>&1); then
    echo 'unexpected successful lease-backed staging without a reservation'
    exit 1
  fi
  echo "expected lease failure: $error"
  echo LIXNU_BOOT_STAGE_VM_PASS
  /bin/busybox poweroff -f
fi
if /bin/busybox grep -q 'expect_validation_error=1' /proc/cmdline; then
  if error=$(/bin/busybox insmod /boot_stage.ko stage_whole=1 "whole_sha256=$(/bin/busybox cat /expected-staged.sha256)" 2>&1); then
    echo 'unexpected successful lease-backed staging with an invalid extent'
    exit 1
  fi
  echo "expected validation failure: $error"
  echo LIXNU_BOOT_STAGE_VM_PASS
  /bin/busybox poweroff -f
fi

case " $(/bin/busybox cat /proc/cmdline) " in
  *' probe_vendor=GenuineIntel '*) /bin/busybox grep -q GenuineIntel /proc/cpuinfo ;;
  *' probe_vendor=AuthenticAMD '*) /bin/busybox grep -q AuthenticAMD /proc/cpuinfo ;;
esac

if /bin/busybox grep -q 'expect_zero_init_quarantine=1' /proc/cmdline; then
  expected_whole=$(/bin/busybox cat /expected-staged.sha256)
  actual_whole=$(/bin/busybox sha256sum /lib/firmware/lixnu/staged-bootkc.bin)
  test "${actual_whole%% *}" = "$expected_whole"
  echo 'LIXNU_BOOT_STAGE zero_init_case name=readback-failure'
  if error=$(/bin/busybox insmod /boot_stage.ko stage_whole=1 zero_init_fail=1 "whole_sha256=$expected_whole" 2>&1); then
    echo 'unexpected success after zero-initialization readback failure'
    exit 1
  fi
  case "$error" in
    *'Input/output error'*|*'Device or resource busy'*) ;;
    *) echo "$error"; exit 1 ;;
  esac
  test ! -e /sys/module/lixnu_boot_stage_test
  echo 'LIXNU_BOOT_STAGE zero_init_reuse_case name=after-quarantine'
  if error=$(/bin/busybox insmod /boot_stage.ko stage_whole=1 "whole_sha256=$expected_whole" 2>&1); then
    echo 'unexpected reuse after zero-initialization quarantine'
    exit 1
  fi
  case "$error" in
    *'Device or resource busy'*) ;;
    *) echo "$error"; exit 1 ;;
  esac
  test ! -e /sys/module/lixnu_boot_stage_test
  echo LIXNU_BOOT_STAGE_VM_PASS
  /bin/busybox poweroff -f
  exit 1
fi

/bin/busybox insmod /boot_stage.ko small_control=1
/bin/busybox rmmod lixnu_boot_stage_test
echo 'LIXNU_BOOT_STAGE unload_ordered mode=small_control'
if error=$(/bin/busybox insmod /boot_stage.ko stage_seed=1 seed_fail_after_write=1 2>&1); then
  echo 'unexpected success after hosted seed write failure'
  exit 1
fi
case "$error" in
  *'Input/output error'*) ;;
  *) echo "$error"; exit 1 ;;
esac
test ! -e /sys/module/lixnu_boot_stage_test
/bin/busybox insmod /boot_stage.ko stage_seed=1
/bin/busybox rmmod lixnu_boot_stage_test
echo 'LIXNU_BOOT_STAGE unload_ordered mode=seed'
expected_whole=$(/bin/busybox cat /expected-staged.sha256)
actual_whole=$(/bin/busybox sha256sum /lib/firmware/lixnu/staged-bootkc.bin)
test "${actual_whole%% *}" = "$expected_whole"
different_digest() {
  case "$1" in
    0*) printf '1%s\n' "${1#?}" ;;
    *) printf '0%s\n' "${1#?}" ;;
  esac
}
echo 'LIXNU_BOOT_STAGE negative_case name=whole-digest-wrong'
if error=$(/bin/busybox insmod /boot_stage.ko stage_whole=1 "whole_sha256=$(different_digest "$expected_whole")" 2>&1); then
  echo 'unexpected successful whole-image staging with a wrong digest'
  exit 1
fi
case "$error" in
  *'Invalid argument'*) ;;
  *) echo "$error"; exit 1 ;;
esac
test ! -e /sys/module/lixnu_boot_stage_test
/bin/busybox insmod /boot_stage.ko stage_whole=1 "whole_sha256=$expected_whole"
/bin/busybox rmmod lixnu_boot_stage_test
echo 'LIXNU_BOOT_STAGE unload_ordered mode=whole'
/bin/busybox insmod /boot_stage.ko stage_pte=1 "whole_sha256=$expected_whole"
/bin/busybox rmmod lixnu_boot_stage_test
echo 'LIXNU_BOOT_STAGE unload_ordered mode=pte'
echo 'LIXNU_BOOT_STAGE pte_cleanup_case name=after-table-write'
if error=$(/bin/busybox insmod /boot_stage.ko stage_pte=1 pte_fail_after_write=1 "whole_sha256=$expected_whole" 2>&1); then
  echo 'unexpected successful synthetic PTE cleanup-failure injection'
  exit 1
fi
case "$error" in
  *'Input/output error'*) ;;
  *) echo "$error"; exit 1 ;;
esac
test ! -e /sys/module/lixnu_boot_stage_test
run_manifest_positive() {
  /bin/busybox cp /manifest-cases/valid /lib/firmware/lixnu/bootkc-manifest.bin
  sum=$(/bin/busybox sha256sum /lib/firmware/lixnu/bootkc-manifest.bin)
  /bin/busybox insmod /boot_stage.ko stage_manifest=1 "manifest_sha256=${sum%% *}"
  /bin/busybox rmmod lixnu_boot_stage_test
  echo 'LIXNU_BOOT_STAGE unload_ordered mode=manifest'
}
run_manifest_positive

for case_name in bad-version overlap-destination overlap-source truncated; do
  echo "LIXNU_BOOT_STAGE negative_case name=$case_name"
  /bin/busybox cp "/manifest-cases/$case_name" /lib/firmware/lixnu/bootkc-manifest.bin
  sum=$(/bin/busybox sha256sum /lib/firmware/lixnu/bootkc-manifest.bin)
  if error=$(/bin/busybox insmod /boot_stage.ko stage_manifest=1 "manifest_sha256=${sum%% *}" 2>&1); then
    echo "unexpected successful lease-backed staging with $case_name"
    exit 1
  fi
  case "$error" in
    *'Invalid argument'*) ;;
    *) echo "$error"; exit 1 ;;
  esac
  test ! -e /sys/module/lixnu_boot_stage_test
done
/bin/busybox cp /manifest-cases/valid /lib/firmware/lixnu/bootkc-manifest.bin
sum=$(/bin/busybox sha256sum /lib/firmware/lixnu/bootkc-manifest.bin)
wrong_manifest_digest=$(different_digest "${sum%% *}")
for digest_name in digest-empty digest-short digest-wrong; do
  case "$digest_name" in
    digest-empty) digest= ;;
    digest-short) digest=abc ;;
    *) digest=$wrong_manifest_digest ;;
  esac
  echo "LIXNU_BOOT_STAGE negative_case name=$digest_name"
  if error=$(/bin/busybox insmod /boot_stage.ko stage_manifest=1 "manifest_sha256=$digest" 2>&1); then
    echo 'unexpected successful lease-backed staging with a bad digest'
    exit 1
  fi
  case "$error" in
    *'Invalid argument'*) ;;
    *) echo "$error"; exit 1 ;;
  esac
  test ! -e /sys/module/lixnu_boot_stage_test
done
echo 'LIXNU_BOOT_STAGE negative_case name=dirty-refusal'
if error=$(/bin/busybox insmod /boot_stage.ko stage_manifest=1 manifest_fail_dirty=1 "manifest_sha256=$wrong_manifest_digest" 2>&1); then
  echo 'unexpected successful staging with an injected dirty refusal'
  exit 1
fi
case "$error" in
  *'Input/output error'*) ;;
  *) echo "$error"; exit 1 ;;
esac
test ! -e /sys/module/lixnu_boot_stage_test
run_manifest_positive
echo 'LIXNU_BOOT_STAGE pte_cleanup_case name=scrub-verify-after-table-write'
if error=$(/bin/busybox insmod /boot_stage.ko stage_pte=1 pte_fail_after_write=1 pte_fail_scrub=1 "whole_sha256=$expected_whole" 2>&1); then
  echo 'unexpected successful synthetic PTE scrub-failure injection'
  exit 1
fi
case "$error" in
  *'Input/output error'*|*'Device or resource busy'*) ;;
  *) echo "$error"; exit 1 ;;
esac
test ! -e /sys/module/lixnu_boot_stage_test
echo 'LIXNU_BOOT_STAGE pte_reuse_case name=after-quarantine'
if error=$(/bin/busybox insmod /boot_stage.ko stage_pte=1 "whole_sha256=$expected_whole" 2>&1); then
  echo 'unexpected successful synthetic PTE reuse of a quarantined lease'
  exit 1
fi
case "$error" in
  *'Device or resource busy'*) ;;
  *) echo "$error"; exit 1 ;;
esac
test ! -e /sys/module/lixnu_boot_stage_test

echo LIXNU_BOOT_STAGE_VM_PASS
/bin/busybox poweroff -f
INIT
chmod 0755 "$stage/rootfs/init"
(
  cd "$stage/rootfs"
  find . -print0 | cpio --null --create --format=newc --owner=0:0
) | gzip -n > "$stage/initrd.gz"

run_case() {
  local name=$1 mode=$2 extra=$3 cpu=${4:-qemu64}
  if ! timeout 300 qemu-system-x86_64 -machine q35 -accel "$qemu_accel" -cpu "$cpu" -smp 2 -m 1024 \
    -nodefaults -display none -serial stdio -monitor none -no-reboot \
    -kernel "$kernel" -initrd "$stage/initrd.gz" \
    -append "console=ttyS0 rdinit=/init panic=1 loglevel=7 $extra" > "$stage/$name.log" 2>&1; then
    cat "$stage/$name.log" >&2
    return 1
  fi
  tr -d '\r' < "$stage/$name.log" > "$stage/$name.txt"
  if ! grep -Fx LIXNU_BOOT_STAGE_VM_PASS "$stage/$name.txt" >/dev/null ||
     ! grep -F 'reboot: Power down' "$stage/$name.txt" >/dev/null; then
    cat "$stage/$name.txt" >&2
    echo "lease-backed staging VM case failed: $name" >&2
    return 1
  fi
  printf '%s: ' "$name"
  python3 "$repo/tests/x86_64/validate-boot-reserve-staging.py" "$stage/$name.txt" "$mode"
}

valid='lixnu_reserve=0x08000000:0x200000:0x3e800000'
run_case valid_intel valid "$valid probe_vendor=GenuineIntel" Haswell
run_case valid_amd valid "$valid probe_vendor=AuthenticAMD" qemu64
run_case zero_init_quarantine_intel zero_init_quarantine "$valid probe_vendor=GenuineIntel expect_zero_init_quarantine=1" Haswell
run_case absent lease_failed 'expect_lease_error=1'
run_case undersized validation_failed 'expect_validation_error=1 lixnu_reserve=0x04000000:0x200000:0x3e800000'
run_case unavailable lease_failed 'expect_lease_error=1 lixnu_reserve=0x1000:0x1000:0x2000'
