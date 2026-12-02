<!-- SPDX-License-Identifier: GPL-2.0-only -->
# x86_64 Linux v6.12 IPI and TLB source audit

## Status and scope

This is a read-only source audit for the Linux progress gate in the
[kernel-cooperation proposal](x86_64-kernel-cooperation-proposal.md#linux-progress-while-the-owner-cpu-is-ceded).
It identifies the v6.12 TLB and cross-CPU callback behavior that a future
cooperation design must preserve or quiesce. It does not implement a service
path, CPU-offline protocol, entry transaction, or authorization to execute
XNU.

The inspected input is upstream Linux v6.12. The source archive SHA-256 is
`c148131ddf77ec5252eb1067cad8ed62b498c4bee79cc46b44659f2348cbd494`, the
digest checked by the [test-kernel mediation workflow](../.github/workflows/x86_64-kernel-mediation.yml).
This pins the disposable probe source; it does not declare v6.12 a supported
production host kernel or establish compatibility with the Tahoe target XNU.

## Observed source paths

| Path | Linux v6.12 behavior | Consequence for a ceded CPU |
| --- | --- | --- |
| Remote TLB invalidation: [`native_flush_tlb_multi()`](https://github.com/torvalds/linux/blob/v6.12/arch/x86/mm/tlb.c#L903-L933) | When page-table pages are freed, Linux calls `on_each_cpu_mask(..., wait=true)` without filtering lazy CPUs. Otherwise it calls `on_each_cpu_cond_mask(..., wait=true)` and skips CPUs marked lazy, which Linux expects to flush on their next context switch. In both cases, remote targets still pass through `cpu_online_mask`; the current CPU, if selected, runs locally. | Each selected online remote CPU must complete the callback before the synchronous caller can proceed. CPUs offline at target selection are excluded even on the freed-table path. The lazy-CPU exception relies on a later Linux context switch; it cannot be assumed for a CPU executing XNU. A freed page-table page must not be reclaimed before all required online-target acknowledgements. |
| Cross-CPU call queue: [`smp_call_function_many_cond()`](https://github.com/torvalds/linux/blob/v6.12/kernel/smp.c#L785-L887), [`__smp_call_single_queue()`](https://github.com/torvalds/linux/blob/v6.12/kernel/smp.c#L378-L412), [`send_call_function_single_ipi()`](https://github.com/torvalds/linux/blob/v6.12/kernel/smp.c#L112-L120), [`call_function_single_prep_ipi()`](https://github.com/torvalds/linux/blob/v6.12/kernel/sched/core.c#L3799-L3812), and the [idle queue flush](https://github.com/torvalds/linux/blob/v6.12/kernel/sched/idle.c#L331-L354) | Linux intersects remote targets with `cpu_online_mask` and queues callbacks on per-CPU lockless lists. It requests an IPI when a queue changes from empty to non-empty; additions to an already non-empty queue do not request another IPI. The single-target send can also be suppressed for a CPU marked as polling idle; the Linux idle loop later flushes its callback queue. Synchronous callers wait for each target's CSD lock via [`csd_lock_wait()`](https://github.com/torvalds/linux/blob/v6.12/kernel/smp.c#L318-L340). In the `CONFIG_CSD_LOCK_WAIT_DEBUG` path, Linux reports and may re-send for a stuck CSD, while configured `panic_on_ipistall` can trigger `BUG_ON` and panic instead of completing the callback. | If the owner remains online and is in the requested mask, Linux can queue work for it. Service must account for queue coalescing and the polling-idle path, as well as interrupts; receipt of a new IPI is not guaranteed for every queued callback. Normal synchronous waiting has no completion timeout or abort. A debug panic is not callback completion, and a task/CPU/generation token does not change mask membership or complete the callback. |
| Call-function IPI handlers: [`sysvec_call_function()` and `sysvec_call_function_single()`](https://github.com/torvalds/linux/blob/v6.12/arch/x86/kernel/smp.c#L257-L273) and [`__flush_smp_call_function_queue()`](https://github.com/torvalds/linux/blob/v6.12/kernel/smp.c#L450-L619) | The x86 handlers acknowledge the APIC vector and enter Linux's generic queue processing. The queue handles synchronous and asynchronous callbacks, IRQ work, and task-wakeup callbacks. | A service path cannot treat the vector as an acknowledgement-only event. It must run the required Linux work with valid host entry state, or the design must prevent such work from targeting the ceded CPU. Running these callbacks under XNU CR3, GS, or stack state is unproven. |
| Reschedule IPI: [`sysvec_reschedule_ipi()`](https://github.com/torvalds/linux/blob/v6.12/arch/x86/kernel/smp.c#L244-L255) | The handler enters `scheduler_ipi()` after APIC acknowledgement. | Reschedule IPIs also depend on Linux scheduler and per-CPU state. They are not covered by the owner-token test. |
| Stop-machine and CPU hotplug: [`stop_machine_cpuslocked()`](https://github.com/torvalds/linux/blob/v6.12/kernel/stop_machine.c#L586-L630), [`takedown_cpu()`](https://github.com/torvalds/linux/blob/v6.12/kernel/cpu.c#L1295-L1347) | Stop-machine rendezvous targets the online CPU set. CPU teardown parks per-CPU threads, runs a stop-machine callback, removes the CPU from the online state, waits for the AP thread to die, and then invokes architecture CPU removal. | Clearing a bit in `cpu_online_mask` is not a CPU-ownership protocol. Linux hotplug is a larger teardown and re-online lifecycle and does not authorize leaving XNU running on a logically offline CPU. |

## Assessment

Linux v6.12 does not provide evidence that a CPU can remain a normal online
Linux CPU while executing XNU and still service arbitrary Linux work safely.
In particular, a synchronous TLB or SMP operation can wait on a target CPU's
callback completion. If the CPU cannot enter the Linux handler with the
required Linux state, the wait has no built-in completion bound. The
page-table-freeing TLB path also cannot skip a target merely because it is in
lazy mode.

The alternative of excluding the owner from `cpu_online_mask` is not
established by the mediation probe. The v6.12 CPU-hotplug path performs
scheduler, interrupt, stop-machine, RCU, and architecture teardown work; its
offline state does not transfer physical CPU ownership or define a safe path
to execute and later resume XNU.

PR [#401](https://github.com/Personed/liXNU/pull/401) validates synthetic
task/CPU/generation token checks in a disposable test kernel. PR
[#406](https://github.com/Personed/liXNU/pull/406) adds a separate Linux v6.12
QEMU TCG probe for one synchronous kernel-range TLB flush: with
`CONFIG_DEBUG_PAGEALLOC` and the `debug_pagealloc=on` boot parameter,
`vfree()` queues a remote callback. The target CPU masks interrupts before
waiting for the local APIC IRR to report either `CALL_FUNCTION_SINGLE_VECTOR`
or `CALL_FUNCTION_VECTOR`; only then does the probe measure its bounded 100 ms
IRQ-off window. The passing run records that `vfree()` did not complete during
that window and did complete after interrupts were restored
([workflow run](https://github.com/Personed/liXNU/actions/runs/46787117216)).
This confirms delivery of the targeted IPI and the expected wait behavior for
that modified disposable-kernel path. It does not test the user-mm
`native_flush_tlb_multi()` path, service Linux callbacks while XNU is active,
change CPU-hotplug state, or exercise XNU entry. PR #410 adds a separate
user-mm probe but does not change those limits on XNU service.

PR [#410](https://github.com/Personed/liXNU/pull/410) adds a Linux 6.12/QEMU
TCG probe for the user-mm `native_flush_tlb_multi()` path and passed
[run #16](https://github.com/Personed/liXNU/actions/runs/46797366597) at head
`911d32b` (merged as `de49421`). With the target thread pinned to vCPU 1 and
holding the same `mm` with local interrupts masked, vCPU 0 ran both
`mprotect(PROT_NONE)` and a touched 4 MiB `munmap()`. The run observed
`CALL_FUNCTION_SINGLE_VECTOR` (`0xfb`); `freed_tables` was `0` for `mprotect`
and `1` for `munmap`, and each owner operation returned only after the target
restored interrupts and serviced the callback. The kernel-range case and
module cleanup passed in the same disposable guest.

PR [#413](https://github.com/Personed/liXNU/pull/413), merged as `a938859`,
extends this probe to exercise both CPU-role directions in
[run #46801926593](https://github.com/Personed/liXNU/actions/runs/46801926593).
For owner vCPU 0/target vCPU 1 and owner vCPU 1/target vCPU 0, the test ran
`mprotect(PROT_NONE)` (`freed_tables=0`) and a touched 4 MiB `munmap()`
(`freed_tables=1`). All four owner calls returned after the target restored
interrupts and serviced the callback, and both role-pass markers were
observed. The kernel-range case, module cleanup, and guest poweroff also
passed. This is direction coverage for the disposable Linux 6.12/QEMU path;
it does not test a production callback route while XNU is active, host-state
preservation, CPU hotplug, or physical Intel/AMD behavior.

Together, #406, #410, and #413 exercise selected test-only Linux v6.12 TLB
paths in QEMU. They do not establish a production callback route while a CPU
executes XNU, host-state preservation or recovery during XNU, CPU-hotplug
handling, or physical Intel/AMD behavior. The ceded-CPU progress gate remains
open.

## Evidence required before XNU entry

A design pinned to a Linux source, configuration, and CPU profile must choose
and validate one route:

1. **Linux-owned service:** define the exact interrupt and callback set that
   can arrive while the CPU is ceded, with a reviewed entry/restore sequence
   that makes Linux state valid before any Linux handler or callback runs.
2. **Enforced quiescence:** integrate with Linux scheduler, MM/TLB, interrupt,
   and CPU-hotplug ownership so no operation waits on the ceded CPU and no
   host mapping or page-table memory is reclaimed before safe completion.

For either route, the test plan must cover TLB invalidations both with and
without page-table freeing, synchronous cross-CPU callbacks, reschedule and
other in-scope IPI work, timeouts, and rollback. It must prove bounded
completion, absence of stale host translations, and preservation of Linux
state. Passing a QEMU shim would be test-kernel evidence only; production XNU
entry, fault recovery, shutdown, and physical Intel and AMD acceptance remain
separate gates.

Until a route passes design review and its tests, native x86_64 XNU entry
remains disabled and the normal `xnu.ko` refusal path remains in force.
