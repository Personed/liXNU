<!-- SPDX-License-Identifier: GPL-2.0-only -->
# Candidate Linux v6.12 TLB service bridge design

## Status and scope

This is a source-pinned, test-only design candidate for the next step after
the [bounded TLB service probe contract](x86_64-linux-6.12-tlb-service-probe-contract.md).
It is for review before implementation. It does not authorize XNU entry,
change the normal x86_64 fail-closed path, or establish support on physical
Intel or AMD hardware.

The proposed experiment keeps a Linux worker pinned on the target CPU and
temporarily runs a synthetic CPL0 shim with a distinct CR3, GS base, and RSP.
While the shim is active with IF set, a synchronous Linux TLB operation on
the other CPU sends its normal call-function IPI. A test-only shadow IDT
enters an assembly bridge. The bridge restores Linux state before calling
the normal Linux `sysvec_call_function[_single]()` C wrapper, then restores
the shim and returns through the bridge's original hardware frame.

This design deliberately does **not** jump directly from the foreign shim
to Linux's stock `asm_sysvec_*` entry stub or return through `error_return`.
The stock CPL0 entry path does not switch CR3, GS, or RSP, and its `iretq`
does not restore foreign state. An out-of-tree module cannot make those
assumptions safe. The bridge and its call site must be a built-in patch in
the disposable Linux test kernel, where the v6.12 internal wrapper can be
called directly. The actual bridge assembly and its ABI still require review
before implementation.

## Pinned build and execution profile

The source is upstream Linux tag `v6.12`, peeled commit
`adc218676eef25575469234709c2d87185ca223a`. The existing test source archive
has SHA-256
`c148131ddf77ec5252eb1067cad8ed62b498c4bee79cc46b44659f2348cbd494`.
The disposable kernel applies the repository's bounded boot-reservation and
TLB-marker patches plus a separately reviewed test-bridge patch. Record the
hash of every patch and the final `.config` hash in the runner output; the
current kernel builder does not yet publish a final config hash.

The experiment must use one frozen build profile:

| Setting | Required value or assertion |
| --- | --- |
| Kernel config | Existing `tinyconfig`-based disposable profile, with `CONFIG_SMP=y`, `CONFIG_DEBUG_KERNEL=y`, and `CONFIG_DEBUG_PAGEALLOC=y`; record the final `.config` digest. |
| QEMU | `q35`, TCG, `-cpu max,+hypervisor`, two vCPUs, 1024 MiB RAM. No KVM acceleration. |
| Boot parameters | Existing serial/initrd parameters plus `no5lvl nopcid nopti debug_pagealloc=on`. |
| Paging | Four-level paging; runtime guard requires `CR4.PCIDE=0`. With PCID disabled, CR3 bit 63/no-flush semantics are not used. |
| KPTI | Disabled for this bounded test; the in-kernel guard must confirm the effective v6.12 state before arming the shim. A boot argument alone is not evidence. |
| FRED | Legacy IDT entry must be active. Fail before the experiment if FRED is enabled or the bridge cannot prove the selected entry mode. |
| Global translations | Record the original `CR4.PGE`. Before leaving Linux CR3, clear PGE while interrupts are disabled; restore the Linux CR3 with PGE still clear, then restore the saved PGE value before Linux C runs. Verify the sequence. |

The bridge must reject startup if any assertion fails. The point of this
profile is to make one test path reviewable; it does not cover PCID, KPTI,
five-level paging, FRED, or production host-kernel configurations.

## Address-space and event layout

The disposable kernel's built-in test patch owns a per-target shadow IDT and
a fixed bridge island. The synthetic root contains no general Linux kernel
mapping. It maps only the shim plus the following pinned pages, with the same
virtual-to-physical translations and permissions in both roots:

| Region | Linux-root permissions | Synthetic-root permissions |
| --- | --- | --- |
| Entry and return bridge text | supervisor RX | supervisor RX |
| Bridge control record | supervisor RW, NX | supervisor RW, NX |
| Shadow IDT and descriptor | supervisor R, NX | supervisor R, NX |
| GDT and TSS state used by shim/fail-stop gates | supervisor R, NX | supervisor R, NX |
| Shim stack and saved interrupt frame | supervisor RW, NX | supervisor RW, NX |
| Linux task stack used for the wrapper | Linux-owned mapping | not mapped |
| Linux kernel text and data outside the bridge island | Linux-owned mappings | not mapped |

All bridge-island mappings are non-global. They remain pinned and unreclaimed
for the full QEMU run. The bridge code, descriptor, IDT, control page, and
stack must be mapped before the first switch. Aliases and mismatched
permissions are a setup failure.

Both `CALL_FUNCTION_SINGLE_VECTOR` (`0xfb`) and `CALL_FUNCTION_VECTOR`
(`0xfc`) gates point to the bridge entry, because a different queued-work
shape can select either vector. They use CPL0 interrupt gates with IST=0,
matching the Linux gates. Every other maskable vector in the shadow IDT
takes an assembly-only terminal path. NMI, double fault, machine check, and
other exceptional events use dedicated fail-stop stacks where available and
never fall through to Linux C. FRED must remain inactive.

The shadow IDT is necessary because Linux's normal IDT is static and
read-only after setup, and `idt_install_sysvec()` is initialization-only.
The test patch saves the original IDTR before arming the shim and restores
it only after the synthetic run has returned to Linux state.

## Linux task preconditions

The target worker is pinned to one online CPU, non-idle, in a kernel task
with RCU watching. It records `current`, CPU identity, task stack bounds,
Linux RSP, Linux CR3, `CR4`, `GS_BASE`, `KERNEL_GS_BASE`, selectors, IDTR,
and the Linux continuation before entering the shim. It disables
preemption, saves the caller's IRQ flags, and disables local IRQs. The Linux
continuation at bridge service time therefore has IF=0; the saved caller
flags are restored only after the worker has returned to its ordinary Linux
continuation. The test keeps preemption disabled until the worker is fully
back in Linux state.

The shim sets IF only in the synthetic context. The target's local APIC
timer and known unrelated maskable sources are masked for the bounded test
window; any unexpected vector remains terminal. NMI and machine check are
not claimed to be serviceable. The owner CPU starts one synchronous
`vfree()`/`flush_tlb_kernel_range()` operation only after the target emits
the armed marker. Before arming, the test patch verifies the remote
call-function queue is empty and records the selected request generation.
If another CSD appears or the selected request cannot be isolated, the run
fails closed.

## Entry trace: Linux worker to synthetic shim

Before the owner starts the TLB operation, the target worker enters the
synthetic shim through a separate assembly-only handoff:

1. With Linux IF already clear, save the complete Linux register state,
   original CR3/CR4, GS/KERNEL_GS, selectors, task RSP, IDTR, and caller IRQ
   flags in the pinned control record. Verify the task/CPU token and stack
   bounds.
2. Install the target CPU's shadow IDTR while Linux mappings are active.
   The IDTR points to a table mapped in both roots. IF remains clear, so the
   transition cannot take an ordinary maskable interrupt between `lidt`
   and the root switch.
3. Clear CR4.PGE if set, load the synthetic CR3 with PCIDE disabled, then
   install the synthetic GS/KERNEL_GS bases and synthetic RSP. The shared
   bridge island, GDT, and any TSS/IST state needed by a fail-stop gate must
   be valid in the synthetic root.
4. Build a same-CPL `iretq` frame for the shim with kernel CS and IF=1. The
   `iretq` enters the shim with the synthetic IDTR, root, GS, and stack
   active. No Linux C is called while those values are active.

The implementation must prove the GDT descriptor and any TSS state touched
by the processor are mapped before using this transition. A failed check
leaves the CPU in a fail-stop state; it must not return through an
unvalidated root or selector.

## Entry trace: synthetic shim to Linux callback

This is the proposed instruction-level state transition. Register names
below describe roles; implementation must provide a checked, assembly ABI
and exact v6.12 `pt_regs` layout before the design can be accepted.

| Step | Operation | Required state and checks |
| --- | --- | --- |
| 1. Deliver | The APIC delivers vector `0xfb` or `0xfc` through the shadow IDT while shim IF is 1. The interrupt gate clears active IF. With CPL0 and IST=0, hardware leaves the three-word RIP/CS/RFLAGS frame on the shim RSP; it does not load Linux RSP or switch CR3/GS. | Require expected CPU, vector, kernel CS, and frame inside the pinned shim stack. Any other gate is terminal. |
| 2. Save foreign state | Assembly-only bridge saves all GPRs, the original frame, original shim RSP, vector, CR3, CR4, GS/KERNEL_GS bases, selectors, and bridge generation into the pinned control record. It does not read GS/per-CPU data or call C. | The first bridge instructions and all stores must work in the synthetic root. No Linux callback or Linux per-CPU access is allowed. |
| 3. Normalize translations | With IF still clear, clear CR4.PGE if it was set, then load the saved Linux CR3 with PCIDE=0. The bridge island remains mapped at the same virtual addresses. | Verify CR3 root and `CR4.PCIDE=0`; no PCID/no-flush interpretation is permitted. Clearing PGE must precede restoring the Linux root so no stale global translation survives from the shim root. |
| 4. Restore Linux entry state | Restore the saved Linux GS and KERNEL_GS bases, selectors, and the recorded Linux task RSP. Restore the saved PGE value only after Linux CR3 is active. Do not enable hardware interrupts. | Check CPU identity, `current`, RCU watching, preemption baseline, stack bounds, Linux root, and GS before any Linux C. Failure is terminal. |
| 5. Build wrapper frame | On the Linux task stack, construct the exact v6.12 `struct pt_regs` expected by the sysvec wrapper: kernel CS, a bridge continuation IP, `orig_ax=-1`, and flags for the saved Linux continuation with IF=0. Set required GPR/SP/SS fields according to `asm/ptrace.h`; do not pass the shim frame as though it were a Linux frame. | The frame must be inside the task stack and satisfy the v6.12 layout/alignment. Keep the target task pinned and preemption disabled so `current` cannot change. The frame's IF=0 must agree with real disabled hardware IF and Linux's saved IRQ state. |
| 6. Run normal sysvec wrapper | With hardware IF still clear, call the in-tree `sysvec_call_function_single(&regs)` or `sysvec_call_function(&regs)` wrapper that matches the delivered vector. The wrapper performs Linux IRQ-entry accounting and invokes the regular sysvec handler, which acknowledges APIC and drains the Linux CSD queue. | Call only after Linux CR3/GS/RSP are valid. Do not call `error_entry`, `error_return`, `generic_smp_*`, the CSD callback, or `do_kernel_range_flush` directly. Do not issue a second APIC EOI in the bridge. |
| 7. Validate completion | The test instrumentation checks that the expected callback generation ran once on the target CPU, the owner-local callback was counted separately, APIC EOI occurred once, and the selected synchronous CSD was released. | A vector marker, queue marker, APIC IRR observation, or owner-local callback does not count as remote service. The wrapper must return with Linux task/CPU identity and preemption/RCU accounting unchanged. |
| 8. Leave Linux C | On return from the sysvec wrapper, the bridge continues in assembly only. It moves to the shared bridge stack/control page before changing roots; the Linux task stack is not mapped in the synthetic root. | No Linux C, per-CPU access, callback, or lockdep operation may run after this point until the worker later returns through its normal Linux continuation. |
| 9. Restore shim | Restore the shadow IDTR and synthetic control state while IF is clear. Load the synthetic CR3, restore shim GS/KERNEL_GS and GPRs, point RSP at the original three-word hardware frame, then execute the bridge's `iretq`. | The IRET restores the shim RIP/CS/RFLAGS and IF=1. The bridge must not use stock `error_return`; CR3 and GS are restored explicitly before IRET. |

The normal wrapper and callback must execute only after the Linux context
has been verified. The bridge must not resume a partial context or unwind
through unchecked host state.

## Return from the test shim to the Linux worker

Servicing one IPI returns to the synthetic shim; it does not finish the
test's Linux task handoff. After checking its sentinels and saved CPU state,
the shim uses a separate assembly-only exit trampoline:

1. Save the final synthetic state and switch to the shared bridge stack.
2. Load the saved Linux CR3 with IF clear and PGE still clear; restore Linux
   GS/KERNEL_GS, the saved CR4 including PGE, selectors, task RSP, and the
   original Linux IDTR.
3. Verify the task/CPU token and Linux stack envelope, restore the saved
   Linux registers/flags, then resume the original worker after its entry
   stub.
4. Only after the normal Linux continuation has verified host state may it
   restore the worker's prior IRQ/preemption state and release pinned test
   control pages.

Every step before the worker resumes is assembly-only or uses explicitly
reviewed Linux state. A restore failure is terminal and leaves the test
guest for the external QEMU timeout; it must not unload code or reclaim
pages from the stuck CPU.

## Failure and teardown rules

- A fault, unexpected vector, nested entry, NMI, machine check, invalid
  token, invalid frame, failed CR3/GS check, mismatched CSD, or failed
  restore enters an assembly-only fail-stop loop. It never falls through to
  Linux C and never prints PASS.
- A positive run requires one target callback for the selected generation,
  one APIC EOI, one CSD completion, valid shim sentinels after IRET, and a
  normal Linux guest shutdown.
- A negative control uses the same kernel and QEMU profile with only the
  bridge service disabled. The host accepts a negative timeout only after
  the guest's armed marker; boot failure, panic, or timeout before arming is
  not negative evidence. The host waits for QEMU exit before removing the
  temporary files and does not attempt guest module unload.
- The QEMU runner imposes an external 180-second deadline, with its existing
  20-second kill-after interval, and must fail if a QEMU process remains.

## Source map

The review must use the pinned v6.12 sources, not current `master`:

- [`irq_vectors.h`](https://github.com/torvalds/linux/blob/v6.12/arch/x86/include/asm/irq_vectors.h#L63-L65): call-function vectors `0xfb` and `0xfc`.
- [`idt.c`](https://github.com/torvalds/linux/blob/v6.12/arch/x86/kernel/idt.c#L33-L50) and [`idt.c` sysvec gates](https://github.com/torvalds/linux/blob/v6.12/arch/x86/kernel/idt.c#L133-L138): Linux gate type, selector, DPL, and IST.
- [`idt.c` setup](https://github.com/torvalds/linux/blob/v6.12/arch/x86/kernel/idt.c#L172-L178), [`idt.c` read-only setup](https://github.com/torvalds/linux/blob/v6.12/arch/x86/kernel/idt.c#L307-L314), and [`idt_install_sysvec()`](https://github.com/torvalds/linux/blob/v6.12/arch/x86/kernel/idt.c#L343-L353): static/read-only IDT and init-only installation.
- [`idtentry.h` sysvec wrapper](https://github.com/torvalds/linux/blob/v6.12/arch/x86/include/asm/idtentry.h#L248-L265): `irqentry_enter/exit` and IRQ-stack path.
- [`entry_64.S` IDT entry](https://github.com/torvalds/linux/blob/v6.12/arch/x86/entry/entry_64.S#L288-L316) and [kernel-mode `error_entry`](https://github.com/torvalds/linux/blob/v6.12/arch/x86/entry/entry_64.S#L1003-L1060): the normal CPL0 path does not switch CR3 or GS.
- [`entry_64.S` error return](https://github.com/torvalds/linux/blob/v6.12/arch/x86/entry/entry_64.S#L1088-L1094) and [kernel restore path](https://github.com/torvalds/linux/blob/v6.12/arch/x86/entry/entry_64.S#L619-L659): `iretq` restores the saved frame but does not switch address spaces or GS.
- [`smp.c` x86 vector handlers](https://github.com/torvalds/linux/blob/v6.12/arch/x86/kernel/smp.c#L257-L273): APIC EOI and call-function dispatch.
- [`kernel/smp.c` queue processing](https://github.com/torvalds/linux/blob/v6.12/kernel/smp.c#L450-L458), [CSD callback completion](https://github.com/torvalds/linux/blob/v6.12/kernel/smp.c#L529-L542), and [synchronous wait](https://github.com/torvalds/linux/blob/v6.12/kernel/smp.c#L879-L885): callback and CSD completion semantics.
- [`ptrace.h`](https://github.com/torvalds/linux/blob/v6.12/arch/x86/include/asm/ptrace.h#L103-L160): exact v6.12 `pt_regs` layout.
- [`irq_stack.h`](https://github.com/torvalds/linux/blob/v6.12/arch/x86/include/asm/irq_stack.h#L132-L152) and [`irq_stack.h` sysvec path](https://github.com/torvalds/linux/blob/v6.12/arch/x86/include/asm/irq_stack.h#L169-L182): hardirq stack selection.
- [`entry/common.c`](https://github.com/torvalds/linux/blob/v6.12/kernel/entry/common.c#L303-L367): IRQ exit and conditional reschedule behavior.

## Review decision required before implementation

This document is a candidate trace, not proof that the transitions are
correct. Reviewers must either approve the exact bridge ABI and every state
transition or identify the failing step. In particular, resolve:

1. Whether a direct in-tree call to the v6.12 sysvec wrapper with a
   constructed `pt_regs` preserves all `irqentry`, lockdep, RCU,
   preemption, and IRQ-stack invariants for this task context.
2. The exact `pt_regs` fields, alignment, continuation frame, and saved IF
   semantics accepted by that wrapper, including proof that the target
   cannot reschedule before shim restoration.
3. The CR3/PCID/KPTI/PGE sequence and mapping audit for the shared bridge
   island; in particular, prove that no global translation from the
   synthetic root can alias Linux state.
4. The shadow-IDT ABI, IDTR restore order, fail-stop stacks, and all
   maskable/non-maskable event routing while the target runs with IF=1.
5. The exact callback/CSD correlation and how the test rejects unexpected
   queued work without unloading a module or reclaiming pinned state on a
   stuck CPU.

If any item cannot be verified against the pinned source and a proposed
assembly ABI, the bridge remains blocked before implementation. A future
passing QEMU probe would show only this single test path; it would not
establish a general Linux/XNU ownership protocol, Tahoe 26.7.3 source
compatibility, native hosted-XNU boot, host integrity under XNU, guest
shutdown, or Intel/AMD hardware acceptance.
