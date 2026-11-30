# Disposable Linux CR3 switch probe

The probe switches through two private CR3 values and restores the Linux
value inside QEMU TCG. The positive guests use `Haswell-v4` and `EPYC-v4`
with one possible CPU each, four-level paging, NX and plain physical
addresses. A CR3 load invalidates non-global translations with PCID
disabled. The module checks these prerequisites and disabled kernel
page-table isolation before allocating pages or entering the assembly routine.

The module copies the active Linux PML4 into two owned pages while preemption
and maskable interrupts are disabled. It tests both a vacant lower-half
PML4 slot and the XNU bootstrap alias `0xffffff8000000000` in the same PML4
slot as the exported Linux `schedule()` kernel-text symbol. For the high alias,
both private roots get a copy of Linux's PDPT with the original parent flags.
The test requires the alias's PDPT entry to be vacant and checks the `schedule()`
PUD is present. An injected occupied alias is passed through the same guarded
dispatcher as the live CR3 switch; a call counter must stay at zero. It compares
all other PDPT entries in the copies with Linux, allowing hardware updates to
accessed and dirty bits.
For each VA, the two roots map different supervisor-only, read-only,
non-global, NX sentinel pages. The VM disables the NMI watchdog and runs
without event injection.
Linux enables CR4.PGE during early boot.
[Linux early CR4 setup](https://github.com/torvalds/linux/blob/v6.12/arch/x86/kernel/head_64.S#L192-L223)

The assembly invalidates the alias with `INVLPG` before the first switch,
then reads the first sentinel through the private root. It loads the second
root and reads the same VA without another `INVLPG`. The second sentinel
must come from the new backing page. The assembly restores Linux CR3 before
writing any observations to memory. The module checks both root readbacks,
both sentinels, the restored live CR3 and the still-vacant entry in Linux's
table for normal return and cooperative abort. Both guests verify a Linux
syscall, module unload and power-off. A third guest with two possible CPUs
must refuse before the switch. The harness requires four attempts per
positive guest and zero in the rejection guest.

Run with matching x86_64 Linux headers, an unsigned or local Linux kernel
image and a static BusyBox:

```sh
bash tests/x86_64/test-cr3-switch-vm.sh KDIR KERNEL_IMAGE BUSYBOX_STATIC
```

This exercise keeps Linux mappings live. A foreign XNU root still needs
its own entry and return mappings, table ownership, exception and NMI
handling, and PCID/TLB policy. The abort is a deliberate return path in
the shim. Fault recovery, concurrent page-table edits, and physical
Intel or AMD support require their own validation.
