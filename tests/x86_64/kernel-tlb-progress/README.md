# Linux synchronous TLB progress probe

This test boots a disposable Linux v6.12 guest under QEMU TCG and loads a
test-only module. The module touches one `vmalloc()` page on each of two online
vCPUs. The target vCPU then masks local interrupts for a bounded 100 ms window
while the other vCPU frees that page with `vfree()`.

The guest is built with `CONFIG_DEBUG_KERNEL` and `CONFIG_DEBUG_PAGEALLOC` and
boots with `debug_pagealloc=on`. This configuration matters: ordinary Linux
v6.12 `vfree()` lazily queues most vmalloc unmaps. With debug page allocation
enabled, `free_unmap_vmap_area()` calls `flush_tlb_kernel_range()` synchronously;
on x86-64 that path uses `on_each_cpu(..., wait=1)`. See the pinned
[v6.12 vmalloc path](https://github.com/torvalds/linux/blob/v6.12/mm/vmalloc.c#L2366-L2374)
and [x86 TLB flush](https://github.com/torvalds/linux/blob/v6.12/arch/x86/mm/tlb.c#L1060-L1077).
The probe therefore requires `vfree()` to remain blocked until the target
services the pending TLB work after restoring interrupts.
The dedicated workflow requests these symbols through the builder's optional
`LIXNU_TEST_KERNEL_ENABLE_CONFIG` environment setting; existing callers without
that setting retain the prior kernel profile.

The workflow also applies
[`0003-lixnu-test-tlb-progress-marker.patch`](../../../patches/linux/x86_64/0003-lixnu-test-tlb-progress-marker.patch)
to the disposable Linux source. The x86 TLB path records the expected
`do_kernel_range_flush` callback. The generic Linux SMP path publishes the
marker after queuing that callback and sending an IPI, before the synchronous
completion wait ([v6.12 source](https://github.com/torvalds/linux/blob/v6.12/kernel/smp.c#L853-L885)).
If the callback queue was already non-empty and the normal send was coalesced,
the test patch sends an additional IPI to the remote callback mask before
publishing the marker. The marker proves that the matching callback was queued
and an IPI send was attempted; it does not prove delivery. The remote vCPU
starts its measured IRQ-off window only after observing the marker, so service
of a pending TLB IPI after that 100 ms window is the expected path. After
restoring interrupts, the remote worker waits up to 30 seconds for `vfree()`
completion. After `vfree()` returns, the owner waits up to a separate 30 seconds
for the worker to finish. These bounds absorb delayed QEMU host scheduling
without weakening the measured IRQ-off interval; exceeding either one fails the
test conservatively. Precondition, marker, and abort-cleanup waits remain
bounded at 5 seconds, the owner has a 90-second overall completion limit, and
the QEMU harness has a 180-second external timeout.

The workflow reports the QEMU host and guest profile separately: GitHub
Actions Ubuntu 24.04, QEMU `q35`/TCG, CPU `max,+hypervisor`, two vCPUs, and 1
GiB guest RAM. These values describe the CI test, not native-host minimums.

This is evidence for one synchronous Linux kernel-range TLB flush path in a
modified disposable Linux guest. It does not exercise Linux user-mm
`native_flush_tlb_multi()`, an XNU address space or register context, a ceded
CPU, production host recovery, physical Intel or AMD hardware, or a supported
host profile. x86-64 remains experimental and fail-closed.
