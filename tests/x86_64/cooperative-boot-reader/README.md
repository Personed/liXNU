# Cooperative boot-argument reader VM test

Run from an x86_64 Linux build host with matching kernel headers and boot
image, static BusyBox, binutils, cpio, gzip and QEMU. Supply the original
`pexpert/pexpert/i386/boot.h` from public XNU `xnu-12377.121.6`. The harness
verifies its pinned digest before building.

```sh
bash tests/x86_64/cooperative-boot-reader/test-vm.sh \
  "$KDIR" "$KERNEL_IMAGE" "$BUSYBOX_STATIC" "$PINNED_BOOT_H" tcg-intel intel.log
bash tests/x86_64/cooperative-boot-reader/test-vm.sh \
  "$KDIR" "$KERNEL_IMAGE" "$BUSYBOX_STATIC" "$PINNED_BOOT_H" kvm-amd amd.log
```

`tcg-intel` uses the Haswell-v1 CPU model. `kvm-amd` requires a usable KVM
device on an AMD host. Each guest checks its reported CPU vendor and booted
kernel release. The probe checks the reader's text and its known direct-map
alias, then calls the reader on CPU 0 with a Linux-owned buffer and an
unmapped trailing guard page. It tests acceptance of a version-2, revision-1
block and rejection of a short span at the guard page. It compares CR0, CR3,
CR4, EFER and GS base before and after. The guest then unloads the module,
checks Linux syscall progress under the same affinity and powers off.

This exercises an ordinary module call compiled against the public XNU 26.5
header. The formal handoff, exhaustive alias and ownership checks, and
Tahoe 25G342 bootstrap remain separate work.
