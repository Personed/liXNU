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
cp "$repo/tests/x86_64/carveout-probe/"{Makefile,carveout_probe_main.c,bootkc_stage.c,bootkc_stage.h,bootkc_manifest.c,bootkc_manifest.h} "$stage/module/"
cp "$repo/xnu-ko/"{x86_64_boot_args,x86_64_boot_layout,x86_64_bootkc_layout}.{c,h} "$stage/module/"
make -C "$kdir" ARCH=x86_64 M="$stage/module" CONFIG_DEBUG_INFO_BTF_MODULES= modules
cc -std=c11 -Wall -Wextra -Werror -I "$repo/xnu-ko" \
  "$repo/tests/x86_64/carveout-probe/check_bootkc_layout.c" \
  "$repo/xnu-ko/"{x86_64_boot_args,x86_64_boot_layout}.c -o "$stage/check-layout"
"$stage/check-layout" --boundary
install -m 0755 "$busybox" "$stage/rootfs/bin/busybox"
install -m 0644 "$stage/module/carveout_probe.ko" "$stage/rootfs/carveout_probe.ko"
printf '%s\n' "$bytes" > "$stage/rootfs/bytes"
if [[ ${FKI_CONTIG_PROBE:-0} == 1 ]]; then
  cp -a "$repo/fki-ko" "$stage/fki-ko"
  make -C "$kdir" ARCH=x86_64 M="$stage/fki-ko" CONFIG_DEBUG_INFO_BTF_MODULES= modules
  mkdir "$stage/fki-probe"
  cp "$repo/tests/x86_64/fki-contig-probe/"{Makefile,fki_contig_probe_main.c} "$stage/fki-probe/"
  cp "$stage/module/"{bootkc_stage.c,bootkc_stage.h,bootkc_manifest.c,bootkc_manifest.h,x86_64_boot_args.c,x86_64_boot_args.h,x86_64_boot_layout.c,x86_64_boot_layout.h,x86_64_bootkc_layout.c,x86_64_bootkc_layout.h} "$stage/fki-probe/"
  cp "$repo/fki-ko/fki.h" "$stage/fki-probe/"
  make -C "$kdir" ARCH=x86_64 M="$stage/fki-probe" \
    KBUILD_EXTRA_SYMBOLS="$stage/fki-ko/Module.symvers" CONFIG_DEBUG_INFO_BTF_MODULES= modules
  install -m 0644 "$stage/fki-ko/fki.ko" "$stage/rootfs/fki.ko"
  install -m 0644 "$stage/fki-probe/fki_contig_probe.ko" "$stage/rootfs/fki_contig_probe.ko"
fi
if [[ ${BOOTKC_MANIFEST:-0} == 1 ]]; then
  [[ $profile == full ]] || { echo "BootKC manifest staging requires the full profile" >&2; exit 1; }
  cc -std=c11 -O2 -Wall -Wextra -Werror -Wstrict-prototypes -I "$repo/xnu-ko"     "$repo/tests/x86_64/test-x86-boot-kc.c" "$repo/xnu-ko/macho_parse_x86_64.c"     "$repo/xnu-ko/"{x86_64_boot_args,x86_64_boot_layout,x86_64_boot_kc,x86_64_boot_ptd,x86_64_page_table_audit,x86_64_pte_placement}.c     -o "$stage/test-x86-boot-kc"
  "$stage/test-x86-boot-kc" --dump-collection "$stage/collection.bin"
  "$stage/test-x86-boot-kc" --metadata > "$stage/metadata.txt"
  mkdir -p "$stage/rootfs/lib/firmware/lixnu" "$stage/rootfs/manifest-cases"
  install -m 0600 "$stage/collection.bin" "$stage/rootfs/lib/firmware/lixnu/bootkc-collection.bin"
  for case_name in valid bad-version trailing zero-length moved-destination overlap-destination overlap-source truncated; do
    python3 "$repo/tests/x86_64/build-bootkc-manifest.py" --metadata "$stage/metadata.txt"       --collection "$stage/collection.bin" --output "$stage/manifest-$case_name.bin" --mutate "$case_name" >/dev/null
    install -m 0600 "$stage/manifest-$case_name.bin" "$stage/rootfs/manifest-cases/$case_name"
  done
  sha256sum "$stage/collection.bin" | awk '{print $1}' > "$stage/rootfs/collection.sha256"
fi

if [[ -n ${BOOTKC_STAGED_IMAGE:-} ]]; then
  [[ $profile == full ]] || { echo "BootKC staging requires the full profile" >&2; exit 1; }
  [[ ${BOOTKC_STAGED_SHA256:-} =~ ^[0-9a-f]{64}$ ]] || {
    echo "a staged SHA-256 from the verified planner report is required" >&2
    exit 1
  }
  [[ $(stat -c %s "$BOOTKC_STAGED_IMAGE") == 67600384 ]] || {
    echo "unexpected staged BootKC image size" >&2
    exit 1
  }
  mkdir -p "$stage/rootfs/lib/firmware/lixnu"
  install -m 0600 "$BOOTKC_STAGED_IMAGE" "$stage/rootfs/lib/firmware/lixnu/staged-bootkc.bin"
  copied_sha=$(sha256sum "$stage/rootfs/lib/firmware/lixnu/staged-bootkc.bin")
  [[ ${copied_sha%% *} == "$BOOTKC_STAGED_SHA256" ]] || {
    echo "staged image SHA-256 changed before VM preparation" >&2
    exit 1
  }
  printf '%s\n' "$BOOTKC_STAGED_SHA256" > "$stage/rootfs/staged.sha256"
fi

cat > "$stage/rootfs/init" <<'INIT'
#!/bin/busybox sh
set -eu
/bin/busybox mount -t devtmpfs devtmpfs /dev
exec </dev/console >/dev/console 2>&1
/bin/busybox mount -t sysfs sysfs /sys
bytes=$(/bin/busybox cat /bytes)
stage_arg=
fki_copy_arg=

if [ -f /staged.sha256 ]; then
  expected=$(/bin/busybox cat /staged.sha256)
  actual=$(/bin/busybox sha256sum /lib/firmware/lixnu/staged-bootkc.bin)
  actual=${actual%% *}
  test "$actual" = "$expected"
  echo "LIXNU_BOOTKC_SOURCE sha256=$actual"
  stage_arg=stage_bootkc=1
  fki_copy_arg=copy_image=1
fi
if [ -f /collection.sha256 ]; then
  expected=$(/bin/busybox cat /collection.sha256)
  actual=$(/bin/busybox sha256sum /lib/firmware/lixnu/bootkc-collection.bin)
  actual=${actual%% *}
  test "$actual" = "$expected"
  echo "LIXNU_BOOTKC_COLLECTION sha256=$actual"
  manifest_sum=$(/bin/busybox sha256sum /manifest-cases/valid)
  stage_arg="stage_manifest=1 manifest_sha256=${manifest_sum%% *}"
  fki_copy_arg="copy_manifest=1 manifest_sha256=${manifest_sum%% *}"
fi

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
if [ -f /collection.sha256 ]; then
  if error=$(/bin/busybox insmod /carveout_probe.ko bytes="$bytes" $stage_arg 2>&1); then
    echo 'unexpected successful manifest staging without manifest'
    exit 1
  fi
  test ! -e /sys/module/carveout_probe
  /bin/busybox mv /lib/firmware/lixnu/bootkc-collection.bin /lib/firmware/lixnu/bootkc-collection.saved
  if error=$(/bin/busybox insmod /carveout_probe.ko bytes="$bytes" $stage_arg 2>&1); then
    echo 'unexpected successful manifest staging with missing source'
    exit 1
  fi
  test ! -e /sys/module/carveout_probe
  printf 'truncated' > /lib/firmware/lixnu/bootkc-collection.bin
  /bin/busybox cp /manifest-cases/valid /lib/firmware/lixnu/bootkc-manifest.bin
  if error=$(/bin/busybox insmod /carveout_probe.ko bytes="$bytes" $stage_arg 2>&1); then
    echo 'unexpected successful manifest staging with truncated source'
    exit 1
  fi
  test ! -e /sys/module/carveout_probe
  /bin/busybox rm /lib/firmware/lixnu/bootkc-collection.bin
  /bin/busybox mv /lib/firmware/lixnu/bootkc-collection.saved /lib/firmware/lixnu/bootkc-collection.bin
  for case_name in bad-version trailing zero-length moved-destination overlap-destination overlap-source truncated; do
    /bin/busybox cp "/manifest-cases/$case_name" /lib/firmware/lixnu/bootkc-manifest.bin
    case_sum=$(/bin/busybox sha256sum /lib/firmware/lixnu/bootkc-manifest.bin)
    if error=$(/bin/busybox insmod /carveout_probe.ko bytes="$bytes" stage_manifest=1 "manifest_sha256=${case_sum%% *}" 2>&1); then
      echo "unexpected successful manifest staging with $case_name"
      exit 1
    fi
    case "$error" in
      *'Invalid argument'*) ;;
      *) echo "$error"; exit 1 ;;
    esac
    test ! -e /sys/module/carveout_probe
  done
  /bin/busybox cp /manifest-cases/valid /lib/firmware/lixnu/bootkc-manifest.bin
  for digest in '' abc; do
    if error=$(/bin/busybox insmod /carveout_probe.ko bytes="$bytes" stage_manifest=1 "manifest_sha256=$digest" 2>&1); then
      echo 'unexpected successful manifest staging with a short digest'
      exit 1
    fi
    case "$error" in
      *'Invalid argument'*) ;;
      *) echo "$error"; exit 1 ;;
    esac
    test ! -e /sys/module/carveout_probe
  done
  zero_digest=0000000000000000000000000000000000000000000000000000000000000000
  if error=$(/bin/busybox insmod /carveout_probe.ko bytes="$bytes" stage_manifest=1 "manifest_sha256=$zero_digest" 2>&1); then
    echo 'unexpected successful manifest staging with a wrong digest'
    exit 1
  fi
  case "$error" in
    *'Invalid argument'*) ;;
    *) echo "$error"; exit 1 ;;
  esac
  test ! -e /sys/module/carveout_probe
fi
if [ -f /staged.sha256 ]; then
  /bin/busybox mv /lib/firmware/lixnu/staged-bootkc.bin /lib/firmware/lixnu/staged-bootkc.saved
  if error=$(/bin/busybox insmod /carveout_probe.ko bytes="$bytes" $stage_arg 2>&1); then
    echo 'unexpected successful staging with missing source'
    exit 1
  fi
  test ! -e /sys/module/carveout_probe
  printf 'truncated' > /lib/firmware/lixnu/staged-bootkc.bin
  if error=$(/bin/busybox insmod /carveout_probe.ko bytes="$bytes" $stage_arg 2>&1); then
    echo 'unexpected successful staging with truncated source'
    exit 1
  fi
  test ! -e /sys/module/carveout_probe
  /bin/busybox rm /lib/firmware/lixnu/staged-bootkc.bin
  /bin/busybox mv /lib/firmware/lixnu/staged-bootkc.saved /lib/firmware/lixnu/staged-bootkc.bin
fi
for attempt in 1 2; do
  if [ -n "$stage_arg" ]; then
    /bin/busybox insmod /carveout_probe.ko bytes="$bytes" $stage_arg
  else
    /bin/busybox insmod /carveout_probe.ko bytes="$bytes"
  fi
  test -d /sys/module/carveout_probe
  /bin/busybox rmmod carveout_probe
  test ! -e /sys/module/carveout_probe
done
if [ -f /staged.sha256 ]; then
  actual=$(/bin/busybox sha256sum /lib/firmware/lixnu/staged-bootkc.bin)
  test "${actual%% *}" = "$expected"
elif [ -f /collection.sha256 ]; then
  actual=$(/bin/busybox sha256sum /lib/firmware/lixnu/bootkc-collection.bin)
  test "${actual%% *}" = "$expected"
fi
if [ -f /fki_contig_probe.ko ]; then
  /bin/busybox insmod /fki.ko
  if [ "$bytes" = 134217728 ]; then
    if [ -n "$fki_copy_arg" ]; then
      /bin/busybox insmod /fki_contig_probe.ko expect_large=1 $fki_copy_arg
    else
      /bin/busybox insmod /fki_contig_probe.ko expect_large=1
    fi
  else
    /bin/busybox insmod /fki_contig_probe.ko expect_large=0
  fi
  if /bin/busybox rmmod fki >/dev/null 2>&1; then
    echo 'FKI unloaded while the probe still held its symbols'
    exit 1
  fi
  /bin/busybox rmmod fki_contig_probe
  /bin/busybox rmmod fki
  test ! -e /sys/module/fki
fi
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
grep -E 'LIXNU_CARVEOUT|LIXNU_BOOTKC|LIXNU_FKI_CONTIG|LIXNU_FKI_BOOTKC|reboot: Power down' "$stage/serial.txt"
if [[ ${FKI_CONTIG_PROBE:-0} == 1 ]]; then
  grep -F 'LIXNU_FKI_CONTIG_VM_PASS' "$stage/serial.txt" >/dev/null
  mapfile -t fki_events < <(sed -n -E 's/^.*LIXNU_FKI_CONTIG (acquired|released) /\1 /p' "$stage/serial.txt")
  if [[ $profile == full ]]; then
    fki_sizes=(4096 2097152 2097152 134217728 134217728)
  else
    fki_sizes=(4096 2097152 2097152 2097152)
  fi
  expected_fki_events=$((2 * ${#fki_sizes[@]}))
  if (( ${#fki_events[@]} < expected_fki_events || ${#fki_events[@]} % 2 )); then
    echo "unexpected number of FKI allocation and release events" >&2
    exit 1
  fi
  # A retried module initialization may leave allocations from a rejected
  # attempt. Every such prefix event still has to be a complete acquire/release
  # pair using one of the sizes exercised by the probe.
  fki_start=$((${#fki_events[@]} - expected_fki_events))
  for ((i = 0; i < fki_start; i += 2)); do
    acquired=${fki_events[i]}
    if [[ $acquired != acquired\ pa=*" bytes="* ]]; then
      echo "malformed FKI prefix allocation $i" >&2
      exit 1
    fi
    base=${acquired#acquired pa=}
    base=${base% bytes=*}
    size=${acquired##* bytes=}
    allowed=0
    for allowed_size in "${fki_sizes[@]}"; do
      if [[ $size == "$allowed_size" ]]; then
        allowed=1
        break
      fi
    done
    if (( ! allowed )); then
      echo "unexpected FKI prefix allocation size $size" >&2
      exit 1
    fi
    if [[ ${fki_events[i+1]} != "released pa=$base pages=$((size / 4096)) refcounts=verified" ]]; then
      echo "incomplete FKI prefix allocation $i" >&2
      exit 1
    fi
  done

  # Validate the contiguous final successful sequence and retain its 128 MiB
  # placements so the copy/manifest markers below are tied to those same
  # allocations rather than merely appearing somewhere in the serial log.
  fki_events=("${fki_events[@]:$fki_start:$expected_fki_events}")
  large_bases=()
  for i in "${!fki_sizes[@]}"; do
    acquired=${fki_events[i*2]}
    size=${fki_sizes[i]}
    if [[ $acquired != acquired\ pa=*" bytes=$size" ]]; then
      echo "missing FKI allocation $i" >&2
      exit 1
    fi
    base=${acquired#acquired pa=}
    base=${base% bytes=*}
    if [[ ${fki_events[i*2+1]} != "released pa=$base pages=$((size / 4096)) refcounts=verified" ]]; then
      echo "missing FKI page-reference verification for allocation $i" >&2
      exit 1
    fi
    if [[ $size == 134217728 ]]; then
      large_bases+=("$base")
    fi
  done
  if [[ -n ${BOOTKC_STAGED_IMAGE:-} ]]; then
    mapfile -t fki_copies < <(sed -n 's/^.*LIXNU_FKI_BOOTKC copied pa=\([^ ]*\) bytes=67600384 omission=detected readback=matched$/\1/p' "$stage/serial.txt")
    if (( ${#fki_copies[@]} < 2 )); then
      echo "expected two BootKC copies through the FKI allocator" >&2
      exit 1
    fi
    fki_copies=("${fki_copies[@]:$((${#fki_copies[@]} - 2)):2}")
    if (( ${#large_bases[@]} != 2 )) || \
      [[ ${fki_copies[0]} != "${large_bases[0]}" || ${fki_copies[1]} != "${large_bases[1]}" ]]; then
      echo "FKI BootKC copies do not match the final 128 MiB allocations" >&2
      exit 1
    fi
    for base in "${fki_copies[@]}"; do
      "$stage/check-layout" "$base" 134217728
    done
  elif [[ ${BOOTKC_MANIFEST:-0} == 1 ]]; then
    mapfile -t fki_manifests < <(sed -n 's/^.*LIXNU_FKI_BOOTKC manifest pa=\([^ ]*\) entries=[0-9]* copy=matched zero_fill=matched positions=matched end_markers=matched omission=detected corruption=detected$/\1/p' "$stage/serial.txt")
    if (( ${#fki_manifests[@]} < 2 )); then
      echo "expected two BootKC manifest stagings through the FKI allocator" >&2
      exit 1
    fi
    fki_manifests=("${fki_manifests[@]:$((${#fki_manifests[@]} - 2)):2}")
    if (( ${#large_bases[@]} != 2 )) || \
      [[ ${fki_manifests[0]} != "${large_bases[0]}" || ${fki_manifests[1]} != "${large_bases[1]}" ]]; then
      echo "FKI BootKC manifests do not match the final 128 MiB allocations" >&2
      exit 1
    fi
    for base in "${fki_manifests[@]}"; do
      "$stage/check-layout" "$base" 134217728
    done
  fi
fi

mapfile -t events < <(sed -n -E 's/^.*LIXNU_(CARVEOUT|BOOTKC) (rejected|released|stage_failed|acquired|staged) /\2 /p' "$stage/serial.txt")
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
if (( index == 0 )); then
  echo "missing rejection and release sequence" >&2
  exit 1
fi
if [[ -n ${BOOTKC_STAGED_IMAGE:-} || ${BOOTKC_MANIFEST:-0} == 1 ]]; then
  for expected_error in -2 -22; do
    failed=0
    while [[ ${events[index]-} == stage_failed\ base=*" bytes=$bytes error=$expected_error" ]]; do
      range=${events[index]#stage_failed }
      if [[ ${events[index+1]-} != "released ${range% error=*}" ]]; then
        echo "failed staging did not release its allocation" >&2
        exit 1
      fi
      failed=$((failed + 1))
      index=$((index + 2))
    done
    if (( failed == 0 )); then
      echo "expected staging failure $expected_error was not exercised" >&2
      exit 1
    fi
  done
fi
for attempt in 1 2; do
  staged=
  if [[ -n ${BOOTKC_STAGED_IMAGE:-} || ${BOOTKC_MANIFEST:-0} == 1 ]]; then
    staged=${events[index]-}
    index=$((index + 1))
  fi
  acquired=${events[index]-}
  if [[ $acquired != acquired\ base=*" bytes=$bytes" ||
        ${events[index+1]-} != "released ${acquired#acquired }" ]]; then
    echo "missing acquisition and release pair" >&2
    exit 1
  fi
  index=$((index + 2))
  base=${acquired#acquired base=}
  base=${base% bytes=*}
  "$stage/check-layout" "$base" "$bytes"
  if [[ -n ${BOOTKC_STAGED_IMAGE:-} ]]; then
    if [[ $staged != "staged base=$base image_bytes=67600384 readback=matched omission=detected corruption=detected" ]]; then
      echo "missing staged readback for allocation $attempt" >&2
      exit 1
    fi
  elif [[ ${BOOTKC_MANIFEST:-0} == 1 ]]; then
    if [[ $staged != staged\ base=$base\ entries=*" image_bytes=67600384 copy=matched zero_fill=matched positions=matched end_markers=matched omission=detected corruption=detected" ]]; then
      echo "missing manifest staged readback for allocation $attempt" >&2
      exit 1
    fi
  fi
done
if (( index != ${#events[@]} )); then
  echo "unexpected carveout event after the final release" >&2
  exit 1
fi
