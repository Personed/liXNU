# Linux synchronous TLB progress probe

This workflow boots a disposable Linux v6.12 guest under QEMU TCG. Its first
test-only module touches one `vmalloc()` page on each of two online vCPUs. The
target vCPU then masks local interrupts for a bounded 100 ms window while the
other vCPU frees that page with `vfree()`.

The builder also prints the resolved values of `HAVE_NOINSTR_VALIDATION`,
`NOINSTR_VALIDATION`, and `OBJTOOL`. These are build-time Kconfig observations;
they do not validate a future hosted-XNU bridge's `noinstr` code or assembly.

The guest is built with `CONFIG_DEBUG_KERNEL`, `CONFIG_DEBUG_PAGEALLOC`,
`CONFIG_FUTEX`, and `CONFIG_ADVISE_SYSCALLS`, and boots with
`debug_pagealloc=on`. `CONFIG_FUTEX` supports the static userspace harness's
pthread synchronization; `CONFIG_ADVISE_SYSCALLS` enables its
`madvise(MADV_NOHUGEPAGE)` request. This configuration matters: ordinary Linux
v6.12 `vfree()` lazily queues most vmalloc unmaps. With
debug page allocation enabled, `free_unmap_vmap_area()` calls
`flush_tlb_kernel_range()` synchronously; on x86-64 that path uses
`on_each_cpu(..., wait=1)`. See the pinned
[v6.12 vmalloc path](https://github.com/torvalds/linux/blob/v6.12/mm/vmalloc.c#L2366-L2374)
and [x86 TLB flush](https://github.com/torvalds/linux/blob/v6.12/arch/x86/mm/tlb.c#L1060-L1077).
The probe therefore requires `vfree()` to remain blocked until the target
services the pending TLB work after restoring interrupts.
The dedicated workflow requests these symbols through the builder's optional
`LIXNU_TEST_KERNEL_ENABLE_CONFIG` environment setting; existing callers without
that setting retain the prior kernel profile.

The workflow also applies
[`0003-lixnu-test-tlb-progress-marker.patch`](../../../patches/linux/x86_64/0003-lixnu-test-tlb-progress-marker.patch)
callback: `do_kernel_range_flush` for the kernel-range probe, or
`flush_tlb_func` and the `freed_tables` bit for the user-mm probe. The generic
Linux SMP path publishes the marker after queuing that callback and sending
an IPI, before the synchronous completion wait
([v6.12 source](https://github.com/torvalds/linux/blob/v6.12/kernel/smp.c#L853-L885)).
If the callback queue was already non-empty and the normal send was coalesced,
the test patch sends an additional IPI to the remote callback mask before
publishing the marker. The marker proves the send occurred, not that the remote
APIC received it. With local IRQs still masked, the remote vCPU polls its local
APIC IRR for `CALL_FUNCTION_SINGLE_VECTOR` or `CALL_FUNCTION_VECTOR`; Linux can
use the single-call vector when only one remote CPU is targeted. Only after
observing either pending vector does the probe begin the measured 100 ms
IRQ-off window, and the pass log records which vector arrived. This confirms
arrival at the local APIC, not handler execution; the callback runs after IRQs
are restored. The marker and pending-vector waits are each bounded at 5 seconds
and fail the test if they expire.

## User-mm invalidation paths

The same disposable guest also loads a separate test-only miscdevice and a
statically linked userspace harness. Two pthreads in the same process are
pinned to separate vCPUs. The target thread writes the mapped page(s), enters
the module ioctl with its user `mm` still active, disables local interrupts,
and waits for the kernel marker and pending call-function vector. The owner
thread then runs one of two synchronous user-mm operations:

- `mprotect(PROT_NONE)` on a resident page; the kernel marker must report
  `freed_tables=0`.
- `munmap()` of a touched 4 MiB mapping after requesting
  `MADV_NOHUGEPAGE` where supported; the kernel marker must report
  `freed_tables=1`, showing the page-table-freeing path was taken.

The harness runs both operations in both CPU-role directions: owner vCPU 0
with target vCPU 1, then owner vCPU 1 with target vCPU 0. It requires four
operation pass records, both role-specific markers, and one aggregate matrix
marker before the guest can pass.

For both operations the harness requires a call-function vector in the target
CPU's local APIC IRR and a bounded 100 ms IRQ-off measurement. It compares the
owner syscall's `CLOCK_MONOTONIC` return timestamp with the target's
`ktime_get_ns()` timestamp captured immediately before IRQ restoration; the
syscall must complete after that window. The Linux SMP marker snapshots the
`freed_tables` bit for the first matching queued flush before publishing the
trigger flag, so later invalidations inside `munmap()` cannot overwrite the
classification. These checks exercise the pinned `native_flush_tlb_multi()`
path with and without page-table freeing; they do not test a CPU executing
XNU.

After the IRQ-off window, the remote thread waits up to 30 seconds for `vfree()`
completion. After `vfree()` returns, the owner separately waits up to 30 seconds
for the remote worker to finish. Abort cleanup has a separate 5-second wait; on
expiry, the module leaves worker-owned memory intact and pins itself against
unload. The normal completion bounds allow delayed QEMU host scheduling but do
not turn a late or missing callback into a pass; expiry is a test failure. The
owner has a 90-second overall completion limit, and the QEMU harness has a
180-second external timeout.

## Boot and runtime feature profile

The test-only probe prints one `LIXNU_TEST_X86_RUNTIME_PROFILE` row. Fields
prefixed `boot_bitmap_` come from `boot_cpu_has()` and Linux's boot CPU feature
bitmap; that bitmap can contain Linux-synthesized features and is not raw CPUID.
Fields prefixed `kernel_enabled_` come from `cpu_feature_enabled()`, the Linux
kernel-use gate after its disabled mask and static feature selection. In
particular, `CALL_DEPTH` build configuration alone does not establish its
runtime bit.

Two additional rows record `CR4.SMAP` and `CR4.PCIDE` read with `__read_cr4()`
while the owner and remote test workers are pinned to their respective CPUs.
The runner requires rows for guest CPUs 0 and 1. The guest is launched with
`nopti nopcid`; the log records the resolved state rather than inferring it from
those boot arguments. These measurements describe only this QEMU TCG guest.

The workflow reports the QEMU host and guest profile separately: GitHub
Actions Ubuntu 24.04, QEMU `q35`/TCG, CPU `max,+hypervisor`, two vCPUs, and 1
GiB guest RAM. These values describe the CI test, not native-host minimums.

This is evidence for one synchronous Linux kernel-range TLB flush and four
user-mm invalidation runs across the two CPU-role directions in a modified
disposable Linux guest. It does not
exercise an XNU address space or register context, a ceded CPU, production
host recovery, physical Intel or AMD hardware, or a supported host profile.
x86-64 remains experimental and fail-closed.
