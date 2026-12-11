<!-- SPDX-License-Identifier: GPL-2.0-only -->
# Bounded Linux v6.12 TLB service probe contract

## Status and question

This is a design contract for one disposable Linux 6.12 experiment. It does
not select the production Linux/XNU cooperation route, authorize XNU entry, or
change the fail-closed x86_64 backend.

The narrow question is whether one Linux call-function TLB callback can be
serviced while a test shim runs on the target CPU with a distinct synthetic
CR3/PCID, GS base, and stack, then return to that shim with its state intact.
The experiment must use a reviewed assembly entry/return design before an
executable bridge is written.

## What the existing probes establish

PRs [#406](https://github.com/Personed/liXNU/pull/406),
[#410](https://github.com/Personed/liXNU/pull/410), and
[#413](https://github.com/Personed/liXNU/pull/413) test selected synchronous
TLB paths in disposable Linux 6.12/QEMU guests. The kernel-range probe's
[`lixnu_tlb_remote_thread()`](../tests/x86_64/kernel-tlb-progress/lixnu_tlb_progress_probe.c)
disables local interrupts, waits for the flush marker, observes a call-function
vector in APIC IRR, and then restores Linux interrupt state before waiting for
callback completion. In the
[`user-mm target handler`](../tests/x86_64/kernel-tlb-progress/lixnu_user_mm_tlb_progress_probe.c),
the target restores local interrupts and Linux execution state; the pending
callback then runs before that target ioctl returns. These probes do not
switch to synthetic CR3/PCID, GS, or RSP and do not run the Linux callback
from a foreign CPU context.

Their evidence is useful for choosing a synchronous TLB operation and a
falsifiable callback, but it does not establish an interrupt service path
while XNU owns a CPU. The existing source audit
([`x86_64-linux-6.12-ipi-tlb-source-audit.md`](x86_64-linux-6.12-ipi-tlb-source-audit.md))
also records that call-function IPIs carry queued Linux work; acknowledging
the APIC vector alone is insufficient.

## Design artifact required before implementation

The experiment author must first submit a reviewable, source-pinned entry and
return contract for the exact Linux 6.12 build and test configuration. At a
minimum it must name:

1. The vector(s) the probe will accept, the active IDT gate, privilege level,
   interrupt-enable behavior, IST use, APIC acknowledgement, and the hardware
   frame present at the first instruction. The shim must wait with
   `RFLAGS.IF=1` so the experiment demonstrates delivery and service, not
   another interrupt-disabled observation of a pending vector. The exact
   Linux entry configuration must say whether KPTI is enabled.
2. Every instruction and mapping needed before Linux state is valid. The
   entry stub must save the complete foreign frame to a dedicated control
   mapping before it reads Linux per-CPU state or calls C. The mappings and
   permissions for the stub, control record, and both stacks must be valid in
   each address space in which they are used. These control pages and stacks
   remain pinned and non-reclaimable for the entire run. The synthetic root
   must not have another path to Linux C before the reviewed bridge.
3. A concrete translation profile: either PCID is disabled for the run, or
   `CR4.PCIDE`, CR3 PCID/no-flush bits, KPTI roots, and the required
   `INVPCID`/TLB invalidation sequence are specified and checked. Do not infer
   a valid host TLB merely from loading a saved CR3 value.
4. The exact CR3/PCID, GS/`swapgs`, stack, selector, and flags sequence that
   reaches the normal Linux vector handler. The entry must construct the
   expected `pt_regs` frame and follow the exact v6.12 Linux IRQ-entry
   accounting path (`irqentry_enter()`/`irqentry_exit()` or its equivalent),
   hardirq/preemption and RCU state, target CPU and `current` task identity,
   and the normal APIC EOI and CSD callback acknowledgement. Directly calling
   the Linux callback from the bridge is not an acceptable substitute. Linux
   C and the TLB callback may run only after the design has restored and
   checked the Linux context expected by that handler.
5. The return sequence that records callback completion and APIC/CSD effects,
   restores the synthetic CR3/PCID, GS/KERNEL_GS, stack, GPRs, RIP, RFLAGS,
   and interrupt frame, then returns through the approved `iretq` path. The
   initial shim must not use FP/SIMD; XSAVE/FPU preservation is outside this
   bounded probe and must not be inferred from its result.
6. Behavior for a nested fault, NMI, machine check, any maskable interrupt
   other than the selected vector, or failure at every intermediate switch
   step. No partially restored path may fall through into Linux C or return
   through unchecked state. The design must also define teardown and module
   lifetime if the guest times out.

If any step cannot be reviewed against the pinned Linux source and the exact
test shim ABI, the experiment remains blocked before implementation. In
particular, a marker set before an IPI or a delayed callback in ordinary
Linux state cannot substitute for this contract.

## Bounded experiment and pass conditions

After the design is reviewed, an opt-in probe may use one synchronous
kernel-range TLB operation on the pinned Linux 6.12 test kernel. The existing
`CONFIG_DEBUG_PAGEALLOC` plus `debug_pagealloc=on` `vfree()` case is a candidate
because it makes the caller wait for the remote callback. The probe must boot
only in a disposable SMP QEMU guest, and the external QEMU runner must impose
a hard deadline because the Linux wait itself has no normal completion
timeout.

The target CPU enters a test-owned shim with distinct synthetic CR3, a
specified PCID profile, GS/KERNEL_GS, and RSP values, `RFLAGS.IF=1`, and
memory sentinels. The test masks unrelated maskable interrupt sources on the
target; any other vector, NMI, or machine check takes the reviewed failure
path. A Linux owner on the other CPU triggers the selected synchronous flush
while the target is in that shim. The service path must dispatch the normal
Linux vector handler and callback under validated Linux CR3/PCID, GS, and
interrupt-stack state, then restore the shim and return to it.

The test patch must instrument the selected callback body itself—for the
existing `vfree()` candidate, `do_kernel_range_flush`. The bridge records the
delivered vector on the target CPU; the callback instrumentation records the
target CPU and a test request generation tied to that exact queued CSD. Because
`on_each_cpu()` also executes the callback locally on the owner CPU, all
callback counts must be per-CPU: record the expected owner-local callback
separately and accept remote service only when the matching request executes
once on the target CPU. A global count cannot distinguish those executions.

Before entering the shim, the probe must establish that the target call-
function queue is empty, or record and identify every queued CSD. If unrelated
work is coalesced with the selected request, it must be accounted for and the
selected CSD's completion must remain identifiable; otherwise that attempt
fails. The target APIC EOI for the recorded vector and completion of the
selected CSD must each be observed once. A marker set when the owner queues
the callback, sends an IPI, or observes APIC IRR is not callback-service
evidence.

The runner may print a PASS marker only if all of these are observed:

- the expected call-function vector reaches the reviewed bridge on the target
  CPU while the saved shim flags show `RFLAGS.IF=1`;
- the normal Linux TLB callback sees the expected Linux CR3/PCID, GS,
  interrupt-stack bounds, target CPU, the `current` task recorded for that
  ceded CPU, hardirq and preemption state, and RCU/entry accounting; the
  target-CPU callback body marker is correlated with the selected request
  generation, while the owner-local callback is recorded separately; the
  target APIC EOI and selected CSD completion each occur exactly once;
- the synchronous TLB owner returns within 10 seconds;
- the target resumes at the expected shim instruction with its saved
  GPRs, RIP, RSP, RFLAGS (`IF=1`), selectors, CR3/PCID, `CR4.PCIDE` profile,
  GS/KERNEL_GS, stack sentinels, and test memory unchanged; and
- Linux remains responsive and the guest exits through the harness's normal
  shutdown path.

Run the same guest with the bridge disabled as a negative control. It must
never print PASS or report callback service. If Linux waits on the target, the
external 180-second QEMU deadline must terminate the guest and report failure
without attempting to unload code from a possibly stuck CPU.

## Limits and next gate

A pass would demonstrate only that one reviewed test bridge can service the
selected Linux 6.12 callback in a QEMU test kernel. It would not prove service
for the other call-function vector, queue coalescing, polling-idle suppression,
user-mm page-table freeing, reschedule IPIs, stop-machine, CPU hotplug, IRQ,
NMI, or machine check. It would not prove a general quiescence protocol,
production Linux compatibility, XNU entry/return, Tahoe 26.7.3 source
compatibility, physical Intel/AMD behavior, or PC-wide support.

The broader ceded-CPU progress gate in the
[kernel-cooperation proposal](x86_64-kernel-cooperation-proposal.md#linux-progress-while-the-owner-cpu-is-ceded)
remains open until every in-scope Linux operation is covered by a reviewed
service path or by enforced quiescence that delays invalidation and memory
reuse until safe return. This probe is a bounded prerequisite, not a
replacement for that gate.
