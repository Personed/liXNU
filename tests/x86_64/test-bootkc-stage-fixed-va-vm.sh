#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail

if [ "$#" -ne 5 ]; then
  echo "usage: $0 KERNEL_IMAGE BUSYBOX_STATIC STAGED_BOOTKC tcg-intel|kvm-amd LOG_DIR" >&2
  exit 2
fi
kernel=$1
profile=$4
log_dir=$5
case "$profile" in
  tcg-intel) accel=tcg; cpu=Haswell-v1; vendor=GenuineIntel; sysenter=verified ;;
  kvm-amd) accel=kvm; cpu=host; vendor=AuthenticAMD; sysenter=preserved ;;
  *) echo "unknown VM profile: $profile" >&2; exit 2 ;;
esac
printf '%s  %s\n' 834d252be2542316700810c6977f06c2f7d337aa448c6b0972f71d1f4223f91d "$3" |
  sha256sum --check --strict
stage=$(mktemp -d)
trap 'rm -rf -- "$stage"' EXIT
rootfs="$stage/rootfs"
mkdir -p "$rootfs/bin" "$rootfs/dev" "$rootfs/proc" "$rootfs/lib/firmware/lixnu" "$log_dir"
install -m 0755 "$2" "$rootfs/bin/busybox"
firmware="$rootfs/lib/firmware/lixnu/bootkc-25g342-stage.bin"
install -m 0644 "$3" "$firmware"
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
test "$(uname -r)" = '6.12.0-lixnutest'
cpu=$(dmesg | sed -n 's/.*LIXNU_BOOTKC_COOPERATIVE_RETURN cpu=\([0-9][0-9]*\) state=.*/\1/p')
if [ -n "$cpu" ]; then
  test "$(taskset -c "$cpu" /bin/busybox uname -r)" = '6.12.0-lixnutest'
  printf '<5>LIXNU_BOOTKC_COOPERATIVE_USER_RETURN cpu=%s\n' "$cpu" > /dev/kmsg
fi
# Keep the init marker in a single kernel record so asynchronous messages
# cannot split it on the serial console.
printf '<5>LIXNU_BOOTKC_STAGE_LINUX_INIT_PASS\n' > /dev/kmsg
INIT
chmod +x "$rootfs/init"

pack_initrd() {
  (cd "$rootfs" && find . -print0 | cpio --null -o -H newc | gzip -1) > "$stage/initrd.gz"
}

run_case() {
  local name=$1 reserve=$2 log="$log_dir/$profile-$1.log"
  timeout 180 qemu-system-x86_64 -machine q35 -accel "$accel" -cpu "$cpu" -m 1024 -smp 2 \
    -nographic -monitor none -no-reboot -net none -kernel "$kernel" -initrd "$stage/initrd.gz" \
    -append "console=ttyS0 no5lvl nopcid lapic=notscdeadline nmi_watchdog=0 panic=1 lixnu_bootkc_va=1 lixnu_bootkc_stage=1 $reserve" \
    </dev/null >"$log" 2>&1
  if ! grep -Fq LIXNU_BOOTKC_STAGE_LINUX_INIT_PASS "$log" ||
     ! grep -Fq 'reboot: Power down' "$log" ||
     grep -Eq 'BUG:|Oops:|Kernel panic|WARNING: CPU:|LIXNU_BOOTKC_VA_IMAGE_QUARANTINED' "$log"; then
    tail -60 "$log" >&2
    return 1
  fi
  case "$name" in
    valid)
      if ! grep -F 'LIXNU_BOOTKC_VA_IMAGE_MAPPED pages=16504 generation=1 rw_nx=1 digest=verified' "$log" ||
         ! grep -F 'LIXNU_BOOTKC_VA_IMAGE_REBASED words=401600 digest=verified' "$log" ||
         ! grep -F 'LIXNU_BOOTKC_VA_SEALED rx=8455 ro_nx=2731 rw_nx=5315 gaps=3 aliases=verified' "$log" ||
         ! grep -E 'LIXNU_BOOTKC_PLATFORM efi_pa=0x0*2003000 acpi_tables=1 madt_cpus=2 crc=verified runtime=absent' "$log" ||
         ! grep -E 'LIXNU_BOOTKC_VA_HANDOFF args_pa=0x0*2000000 image_pa=0x0*2100000 first_usable=0x0*637b000 efi_entries=2 adt=verified' "$log" ||
         ! grep -F 'LIXNU_BOOTKC_METADATA_ALIAS va=0xffffff8002000000 pages=5 guard=absent tables=verified' "$log" ||
         ! grep -F 'LIXNU_BOOTKC_XNU_EFI rsdp=0x2003090 physical=verified virtual=verified bad_crc=refused missing_guid=refused runtime=absent' "$log" ||
         ! grep -F 'LIXNU_BOOTKC_TAHOE_EFI entry=0xffffff80024dd4c0 rsdp=0x2003090 ptovirt=verified globals=restored' "$log" ||
         ! grep -E 'LIXNU_BOOTKC_PHYSMAP adt=verified pages=515 leaves=25458 next_free=0x637b000 physmap=0x[[:xdigit:]]+ hib=0x[[:xdigit:]]+ seed=[[:xdigit:]]{4} checkpoint=before_cr3' "$log" ||
         ! grep -E 'LIXNU_BOOTKC_CR3 root=0x6371000 physmap=verified hib=verified fault=0x[[:xdigit:]]+ linux=restored idt_gdt_tr=unchanged' "$log" ||
         ! grep -F 'LIXNU_BOOTKC_VSTART_RESUMED entry=0xffffff80024c7581 first_avail=0x637b000 bsp_descriptors=verified checkpoint=0xffffff80024c75d2' "$log" ||
         ! grep -F 'LIXNU_BOOTKC_DESC_ACTIVE entry=0xffffff80024babe0 idt_gdt_ldt_tr=verified gs_bases=verified tss_busy=verified linux=restored' "$log" ||
         ! grep -F "LIXNU_BOOTKC_SYSCALL_MSRS entry=0xffffff80024bac60 syscall=verified sysenter=$sysenter linux=restored" "$log" ||
         ! grep -F 'LIXNU_BOOTKC_I386_INIT entry=0xffffff8002bb15c0 stack=0xffffff80021ab000 early_boot=cleared checkpoint=0xffffff8002bb16d2 linux=restored' "$log" ||
         ! grep -E 'LIXNU_BOOTKC_CLOCKS tsc_khz=[1-9][0-9]* lapic_khz=[1-9][0-9]* nanotime=verified' "$log" ||
         ! grep -F 'LIXNU_BOOTKC_STARTUP entry=0xffffff8002ba81f3 records=3274 order=verified permutation=verified trace=verified' "$log" ||
         ! grep -F 'LIXNU_BOOTKC_DISPATCH entry=0xffffff8002ba832e records=192 oslog_stream_size=16384 cursor=advanced phase=pending' "$log" ||
         ! grep -F 'LIXNU_BOOTKC_TAHOE_IMAGE digest=adjusted' "$log" ||
         ! grep -E 'LIXNU_BOOTKC_COOPERATIVE_RETURN cpu=[0-9]+ state=unchanged stale=refused extent=refused phys=refused view=0xffffff8002000000' "$log" ||
         ! grep -E 'LIXNU_BOOTKC_COOPERATIVE_USER_RETURN cpu=[0-9]+' "$log" ||
         ! grep -F 'LIXNU_BOOTKC_VA_IMAGE_RELEASED generation=1 unmapped=1 scrubbed=1' "$log"; then
        tail -35 "$log" >&2
        return 1
      fi
      ;;
    missing-lease) grep -F 'LIXNU_BOOTKC_VA_IMAGE_REFUSED status=-19' "$log" ;;
    wrong-placement) grep -F 'LIXNU_BOOTKC_VA_IMAGE_REFUSED status=-34' "$log" ;;
    corrupt) grep -F 'LIXNU_BOOTKC_VA_IMAGE_REFUSED status=-74' "$log" ;;
  esac
  if [ "$name" != valid ] && grep -Eq 'LIXNU_BOOTKC_(VA_(IMAGE_(MAPPED|REBASED|RELEASED)|SEALED|HANDOFF)|COOPERATIVE_RETURN|PLATFORM|METADATA_ALIAS|XNU_EFI|TAHOE_(EFI|IMAGE)|PHYSMAP|CR3|VSTART_RESUMED|DESC_ACTIVE|SYSCALL_MSRS|I386_INIT|CLOCKS|STARTUP|DISPATCH)' "$log"; then
    echo "invalid input reached an image mapping or release in $name" >&2
    return 1
  fi
  sha256sum "$log"
}

reserve='lixnu_reserve=0x08000000:0x200000:0x0a000000'
pack_initrd
run_case valid "$reserve"
run_case missing-lease ''
run_case wrong-placement 'lixnu_reserve=0x08000000:0x200000:0x3e800000'
# Flip a byte in the staged Mach-O magic while retaining the exact length.
printf '\000' | dd of="$firmware" bs=1 count=1 conv=notrunc status=none
pack_initrd
run_case corrupt "$reserve"
