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
The low-level CPL0 `error_entry` assembly does not switch CR3 or GS and
continues on the interrupted stack before C; the later sysvec wrapper may
switch to Linux's IRQ stack. Stock `iretq` does not restore foreign state.
An out-of-tree module cannot make those assumptions safe. The bridge and
its call site must be a built-in patch in the disposable Linux test kernel,
where the v6.12 internal wrapper can be called directly. The actual bridge
assembly and its ABI still require review before implementation.

## Pinned build and execution profile

The source is upstream Linux tag `v6.12`, peeled commit
`adc218676eef25575469234709c2d87185ca223a`. The existing test source archive
has SHA-256
`c148131ddf77ec5252eb1067cad8ed62b498c4bee79cc46b44659f2348cbd494`.
The disposable kernel applies the repository's bounded boot-reservation and
TLB-marker patches plus a separately reviewed test-bridge patch. Record the
hash of every patch and the final `.config` hash in the runner output. The
companion PR #422 now records this provenance for its marker-only profile
(run `46828380709` passed); that profile contains no bridge patch, so a future
bridge run must emit its own patch and configuration evidence.

The experiment must use one frozen build profile:

| Setting | Required value or assertion |
| --- | --- |
| Kernel config | `tinyconfig`-based bridge profile with `CONFIG_SMP=y`, `CONFIG_CPU_MITIGATIONS=y`, `CONFIG_MITIGATION_PAGE_TABLE_ISOLATION=y`, `CONFIG_DEBUG_KERNEL=y`, `CONFIG_DEBUG_PAGEALLOC=y`, `CONFIG_PROVE_LOCKING=y`, and `CONFIG_TRACE_IRQFLAGS=y`. Require `CONFIG_KVM_INTEL` off. Record the final `.config` hash and every effective `MITIGATION_*` state. `PROVE_LOCKING` must enable lockdep/IRQ-flags tracing. |
| QEMU | `q35`, TCG, `-cpu max,+hypervisor`, two vCPUs, 1024 MiB RAM. No KVM acceleration. |
| QEMU debug console | Capture debugcon I/O port `0xe9` in a separate host log for the negative-control vector-delivery marker. |
| Boot parameters | Existing serial/initrd parameters plus `no5lvl nopcid nopti debug_pagealloc=on`. |
| Paging | Four-level paging; runtime guard requires `CR4.PCIDE=0`. With PCID disabled, CR3 bit 63/no-flush semantics are not used. |
| KPTI | Compile PTI with `CONFIG_MITIGATION_PAGE_TABLE_ISOLATION=y` and boot the profile with `nopti`; before arming, require `!boot_cpu_has(X86_FEATURE_PTI)` after early boot selection. In v6.12, `nopti` forces PTI off and `pti.c` sets this feature only when PTI is enabled. Confirm the runtime feature bit; do not infer it from the boot argument alone. |
| KVM L1TF entry hook | Require `!IS_ENABLED(CONFIG_KVM_INTEL)` in this TCG profile. With KVM Intel built, `kvm_set_cpu_l1tf_flush_l1d()` sets a per-CPU IRQ flag before the sysvec body; the test must otherwise measure and restore it. |
| FRED | Legacy IDT entry must be active. Fail before the experiment if FRED is enabled or the bridge cannot prove the selected entry mode. |
| IBT | Record `CONFIG_X86_KERNEL_IBT` and the exposed CPU feature. Every IDT target and indirect bridge destination must satisfy the v6.12 `ENDBR64` rules; use a direct call to the sysvec wrapper or prove its indirect target is valid. |
| Other control state | The bounded shim intentionally changes CR3, GS/KERNEL_GS, IDTR, RSP, `RFLAGS.IF`, local APIC mask state, and `CR4.PGE`. Require CR0, EFER, non-PGE CR4 bits, segment selectors, GDTR, and TR to match their saved Linux state; reject if the design changes any additional control state. |
| Global translations | Save the original `CR4.PGE` and keep PGE clear whenever the synthetic CR3 is active. Before entering Linux C, load the Linux CR3 with PGE clear, then restore the saved PGE value. After the sysvec wrapper returns, clear PGE again before switching back to the synthetic CR3, because Linux C may have refilled global TLB entries. The final shim-to-Linux return loads Linux CR3 with PGE clear, then restores the saved value. |

### Normal CPL0 IDT prologue versus the direct wrapper call

The Linux v6.12 IDT macro executes `ENDBR`, `ASM_CLAC`, `cld`, pushes
`orig_ax=-1`, and enters `error_entry()` before calling the sysvec C
wrapper ([`entry_64.S`](https://github.com/torvalds/linux/blob/v6.12/arch/x86/entry/entry_64.S#L329-L365)).
The bridge calls the wrapper directly, so its assembly ABI must account for
the steps that the normal stub supplies:

| Normal CPL0 entry step | v6.12 expansion or state | Bridge requirement |
| --- | --- | --- |
| `ENDBR` | Empty when `CONFIG_X86_KERNEL_IBT=n` ([`ibt.h`](https://github.com/torvalds/linux/blob/v6.12/arch/x86/include/asm/ibt.h#L83-L110)). | Pin the config; if IBT is enabled in a later profile, prove every indirect target has the required landing instruction. |
| `ASM_CLAC` | The alternative emits `clac` only when runtime `X86_FEATURE_SMAP` is active ([`smap.h`](https://github.com/torvalds/linux/blob/v6.12/arch/x86/include/asm/smap.h#L19-L25)). | The bridge must enter C with AC clear. Record the runtime feature and prove the patched instruction or an equivalent checked RFLAGS transition; the marker-only #422 log does not record `X86_FEATURE_SMAP`. |
| `cld` and `orig_ax` | `cld` is unconditional; the stub pushes `-1` for `orig_ax` before `error_entry()`. | Execute `cld` and construct the complete Linux `pt_regs` with `orig_ax=-1`; keep the shim's hardware frame separate. |
| CPL0 `error_entry()` | After saving/clearing GPRs, the kernel-mode path does not `swapgs`, switch CR3, enter IBRS, or run the user-return untraining sequence. It does execute `FENCE_SWAPGS_KERNEL_ENTRY`, `CALL_DEPTH_ACCOUNT`, and `VALIDATE_UNRET_END` before returning the register-frame pointer ([`entry_64.S`](https://github.com/torvalds/linux/blob/v6.12/arch/x86/entry/entry_64.S#L1034-L1060)). | Restore and validate Linux state before C; explicitly reproduce each active alternative below or prove an equivalent sequence for the pinned profile. |
| `FENCE_SWAPGS_KERNEL_ENTRY` | The alternative emits `lfence` only when runtime `X86_FEATURE_FENCE_SWAPGS_KERNEL` is active ([`calling.h`](https://github.com/torvalds/linux/blob/v6.12/arch/x86/entry/calling.h#L362-L367)). | Record the runtime feature and show the matching bridge instruction sequence; `CPU_MITIGATIONS=y` alone does not establish the patched alternative. |
| `CALL_DEPTH_ACCOUNT` | `CALL_DEPTH_ACCOUNT` expands to `INCREMENT_CALL_DEPTH` only when `CONFIG_MITIGATION_CALL_DEPTH_TRACKING=y` and runtime `X86_FEATURE_CALL_DEPTH` is active ([account macro](https://github.com/torvalds/linux/blob/v6.12/arch/x86/include/asm/nospec-branch.h#L311-L316), [state transform](https://github.com/torvalds/linux/blob/v6.12/arch/x86/include/asm/nospec-branch.h#L94-L103)). In v6.12 the transform applies `sarq $5` to `pcpu_hot.call_depth`: an arithmetic right shift of the call-depth history state, not a conventional integer increment. The marker-only #422 config has Kconfig enabled but does not record the runtime gate. The artificial `iretq` return does not undo the entry transform, and the direct wrapper path does not use `error_return`. | Record both gates, the effective `x86_return_thunk` target, and final disassembly for the entry transform, wrapper callsite, callthunks, and return thunk ([`retpoline.S`](https://github.com/torvalds/linux/blob/v6.12/arch/x86/lib/retpoline.S#L338-L365)). Capture `pcpu_hot.call_depth` at worker baseline, after the entry transform, after wrapper return, and when the worker resumes in Linux after the shim return. Derive expected state from the pinned source and binary; a same-profile native CPL0 IPI is a useful control. Do not require naive pre/post equality or assume `iretq` reverses the transform. Fail closed if the gate, thunk target, or state transition is unknown. |
| `VALIDATE_UNRET_END` and returns | The validation macro is an objtool annotation plus `nop` when `CONFIG_NOINSTR_VALIDATION` and `CONFIG_MITIGATION_UNRET_ENTRY` or `CONFIG_MITIGATION_SRSO` are enabled ([`nospec-branch.h`](https://github.com/torvalds/linux/blob/v6.12/arch/x86/include/asm/nospec-branch.h#L204-L210)). The #422 report records UNRET and SRSO, but not `CONFIG_NOINSTR_VALIDATION`; its profile also has `MITIGATION_RETHUNK=y`, which routes the stock `RET` sequence through the return thunk ([`linkage.h`](https://github.com/torvalds/linux/blob/v6.12/arch/x86/include/asm/linkage.h#L43-L50)). | Record `CONFIG_NOINSTR_VALIDATION`, inspect the linked bridge/trampoline disassembly under the exact profile, and verify the C return plus custom IRET path rather than assuming the stock `error_return` sequence. |

These exclusions narrow the candidate path, but do not approve a direct
wrapper call. Before implementation acceptance, a bridge-specific build and
run must emit its own source/patch/config hashes, `CONFIG_NOINSTR_VALIDATION`,
and the runtime `SMAP`, `FENCE_SWAPGS_KERNEL`, and `CALL_DEPTH` gates. It
must also show the linked assembly expansion, check AC=0 and DF=0 before
Linux C, and prove that lockdep, RCU, IRQ, and preemption state return to
their measured baselines. When both the
`CONFIG_MITIGATION_CALL_DEPTH_TRACKING` and runtime
`X86_FEATURE_CALL_DEPTH` gates are active, compare `pcpu_hot.call_depth`
with the transition predicted by the pinned source and final disassembly at
worker baseline, after the entry transform, after wrapper return, and after
resumption in Linux; do not require the original baseline after the artificial
return. A same-profile native CPL0 IPI is a useful control. The #422 run
`46828380709` is marker only and supplies none of this bridge-specific
runtime or disassembly evidence.

The bridge must reject startup if any assertion fails. The point of this
profile is to make one test path reviewable; it does not cover PCID-enabled operation, PTI enabled at runtime,
five-level paging, FRED, or production host-kernel configurations.

## Supplemental call-depth control evidence

PR [#476](https://github.com/Personed/liXNU/pull/476) was merged to `main` at
`0946a5f`. Its separate Linux v6.12/QEMU TCG fixture recorded the call-depth
Kconfig and runtime gates, selected `call_depth_return_thunk` through the normal
RETBleed stuffing path without `retbleed=force`, and retained final thunk
disassembly. [CI run #67](https://github.com/Personed/liXNU/actions/runs/47250153024)
passed; artifact `x86-ipi-progress-evidence` (`15800610424`, SHA-256
`baa3e3704aa9fddca9be6a44eda2068adf1c44cd01cb7164967494687df4a8d3`) carries
that initial record.

PR [#478](https://github.com/Personed/liXNU/pull/478) was merged at
`ea645f0`. Its [CI run #69](https://github.com/Personed/liXNU/actions/runs/47262607663)
retained linked `vmlinux` disassembly for `error_entry` and both return-thunk
symbols in `entry-and-call-depth-thunks.disasm.txt`; the artifact
(`15806588441`, SHA-256
`091af223e50f38fd52e7c2f7fc1bcbc0d4e776583c79639f729293bb3a3c32cd`) also
records the runtime gates and raw call-depth samples.

In that run, the worker value immediately before `local_irq_restore()` was
`0xffffffffc0000000`; the tagged single-call wrapper-entry sample (vector 251)
was `0xfffffffffe000000`, exactly the arithmetic right shift by five. The first
worker sample after `local_irq_restore()` returned to the original value.
This observation is consistent with `CALL_DEPTH_ACCOUNT` on the normal Linux
v6.12 QEMU TCG IPI path, but does not isolate the instruction: the wrapper
observer runs after `irqentry_enter()`, and the linked `error_entry`
disassembly predates runtime alternatives and does not show the patched bytes.
The normal Linux return is a control and does not establish the behavior of the
proposed bridge's artificial `iretq` path.

PR [#479](https://github.com/Personed/liXNU/pull/479) was merged to `main` at
`60d3f8d`. Linux v6.12/QEMU TCG CI run #72
([`47267457202`](https://github.com/Personed/liXNU/actions/runs/47267457202))
captured three selected `X86_FEATURE_CALL_DEPTH` alternatives at `error_entry`.
The parser retained all three byte groups and identified exactly one 9-byte
`GS sarq $5` call-depth accounting instruction by its encoding, while
preserving the other selected sites for review. Artifact
`x86-ipi-progress-evidence` (`15810115089`, ZIP SHA-256
`b23e970d0950d657094c52ed74d5894d499df8443bfeeea263f42ad75363a419`)
contains the run record. Linux emits these computed bytes immediately before
`text_poke_early()`; they are not a patched-memory readback or proof that the
instruction executed.

The #476, #478, and #479 fixtures do not build or execute this bridge or XNU,
do not establish the effective entry/IBT/FRED configuration for the proposed
probe, and do not measure bridge stack high-water or headroom. They are neither
physical CPU evidence nor hosted-XNU evidence. The bridge-specific gates below
remain open.

## Address-space and event layout

The disposable kernel's built-in test patch owns a per-target shadow IDT and
a fixed bridge island. The synthetic root contains no general Linux kernel
mapping. It maps only the shim plus the following pinned pages, with the same
virtual-to-physical translations and permissions in both roots:

| Region | Linux-root permissions | Synthetic-root permissions |
| --- | --- | --- |
| Entry and return bridge text | supervisor RX | supervisor RX |
| Bridge control record | supervisor RW, NX | supervisor RW, NX |
| Shared bridge stack | supervisor RW, NX | supervisor RW, NX |
| Shadow IDT and descriptor | supervisor R, NX | supervisor R, NX |
| GDT and TSS state used by shim/fail-stop gates | native Linux page permissions | identical per-page permissions and physical backing as Linux |
| Existing Linux per-CPU TSS IST stacks used by terminal gates | supervisor RW, NX | supervisor RW, NX |
| Shim stack and saved interrupt frame | supervisor RW, NX | supervisor RW, NX |
| Linux task stack used for the wrapper | Linux-owned mapping | not mapped |
| Linux kernel text and data outside the bridge island | Linux-owned mappings | not mapped |

All synthetic-root bridge-island mappings have the global bit clear; the
Linux root retains native attributes. Both roots must use the same
virtual-to-physical translations and page permissions for shared regions.
Before arming, a built-in mapping audit walks the effective Linux and
synthetic page tables for every shared region and records VA, PA, page
permissions, and the global bit. If any mapping or permission cannot be
proven, setup fails closed. The mappings remain pinned and unreclaimed for
the full QEMU run. The bridge code,
descriptor, IDT, control page, shared bridge stack, shim stack, and each
selected IST fail-stop stack must be mapped before the first switch. Each
stack needs explicit bounds, guard pages, and sentinels. Aliases and
mismatched permissions are a setup failure.

The complete 256-entry shadow IDT is initialized before use.
`CALL_FUNCTION_SINGLE_VECTOR` (`0xfb`) and `CALL_FUNCTION_VECTOR` (`0xfc`)
use distinct vector-specific assembly stubs that converge on a common bridge
save path only after preserving any scratch registers they use. The hardware
frame does not encode the vector, so the two gates must not point at an
indistinguishable entry that later guesses which handler to call. They use
CPL0 interrupt gates with IST=0, matching the Linux gates. Every other
maskable vector in the shadow IDT
uses a valid assembly-only terminal gate; the IDT must not contain an
uninitialized or stock Linux entry. NMI, double fault, machine check, and
every exception that can arise during a root/stack transition use mapped,
assembly-only terminal paths. Preserve the exact v6.12 IST indices and the
existing per-CPU TSS IST pointers; do not substitute new stack addresses or
rewrite the TSS for this probe. Resolve and record the virtual ranges and
physical backing of every Linux IST stack selected by a shadow gate, then
map those same addresses and pages into the synthetic root with the native
Linux per-page permissions. Pin the backing for the QEMU run and record
stack bounds and canaries. Snapshot and verify GDTR, TR, the TSS descriptor,
and relevant TSS IST entries; none may change while the shim is active. If
the exact Linux stack backing cannot be mapped and kept valid, fail before
arming. FRED must remain inactive.

This design chooses a per-target shadow IDT rather than changing the
initialized Linux table at runtime: the normal IDT is read-only after setup
and `idt_install_sysvec()` is initialization-only. The test patch saves the
original IDTR before arming the shim, loads the Linux IDTR before running
the normal sysvec wrapper, and restores it again only after the synthetic
run has returned to Linux state.

## Linux task preconditions

The target worker is pinned to one online CPU, non-idle, in a kernel task
with RCU watching. It records `current`, CPU identity, task stack bounds,
Linux RSP, Linux CR3, `CR4`, `GS_BASE`, `KERNEL_GS_BASE`, selectors, IDTR,
and the Linux continuation before entering the shim. It disables
preemption, saves the caller's IRQ flags, and disables local IRQs. It also
captures the complete Linux RFLAGS after local IRQ disable, separately from
the caller's saved IRQ flags; the synthetic `pt_regs.flags` is built from
that snapshot with IF=0, DF=0, AC=0 and the remaining bits normalized to the
v6.12 wrapper ABI. The Linux
continuation at bridge service time therefore has IF=0; the saved caller
flags are restored only after the worker has returned to its ordinary Linux
continuation. The test keeps preemption disabled until the worker is fully
back in Linux state. Before entering the shim, record and assert the exact
task-context `preempt_count` baseline for the pinned `.config`, that the
target is outside hardirq/softirq/NMI context, and that
`pcpu_hot.hardirq_stack_inuse` is false. Assert physical `irqs_disabled()`
and that lockdep/IRQ-flags tracing reports hardirqs off. After the wrapper
balances its IRQ-entry accounting, the worker must still have the same
preempt/lockdep/RCU baseline.

The shim sets IF only in the synthetic context. Save the target's local APIC
mask state before arming and restore it only after the worker has returned to
Linux state. While the synthetic root is
active, the target's local APIC timer and known unrelated maskable sources
are masked; any unexpected vector remains terminal. NMI and machine check
are not claimed to be serviceable in the shim. Before entering the Linux
wrapper, restore the original Linux IDTR, so nested IRQs and any softirq
path that temporarily enables IF run only with verified Linux state. The
test records `local_softirq_pending` at wrapper entry and instruments
`invoke_softirq`; the positive run requires no pending or processed
softirq. Any invocation is a failed attempt, not PASS. The owner CPU starts
one synchronous
`vfree()`/`flush_tlb_kernel_range()` operation only after the target emits
the armed marker. Before arming, the test patch verifies the remote
call-function queue is empty and records the selected request generation.
If another CSD appears or the selected request cannot be isolated, the run
fails closed. The empty-queue snapshot is diagnostic only: a built-in hook
in the v6.12 queue-drain path must validate each dequeued CSD generation
before invoking its callback, and abort the disposable run before executing
any nonselected callback. This closes the race with producers that enqueue
after the snapshot. Since v6.12 `struct __call_single_data` has no generation
field, the built-in test hook records a sidecar keyed by the exact CSD pointer
at enqueue time, before the node is published. It records the destination CPU,
monotonic 64-bit generation, callback, and exact request-info pointer. At
dequeue, the hook requires that CSD pointer and its `(func, info)` pair to
match the single active generation before dispatch, then retires the sidecar
only after CSD completion is observed. Keep the request-info object, CSD
storage, and sidecar live and unreused through that completion/acknowledgment.
A reused/stale pointer, unexpected CSD, or incomplete enqueue/dequeue hook
coverage aborts before callback and keeps the probe blocked.

### Shim-stack bootstrap for the control record and vector

A same-CPL interrupt frame contains RIP, CS, and RFLAGS, but not the vector;
with IST=0 the CPU also leaves RSP on the interrupted shim stack. At that
point GPRs are the interrupted shim register state, `%rdi` has no bridge
calling convention, and synthetic-root code may not read Linux GS/per-CPU
data or call C. The bridge must therefore obtain its control-record address
and vector without borrowing an unsaved GPR. The original Linux worker
registers were captured separately by the Linux-to-shim handoff.

The handoff reserves two words at `[shim_rsp, shim_rsp + 16)`: a
supervisor-RW/NX control-record pointer followed by the active 64-bit request
generation. `shim_rsp` is the fixed, 16-byte-aligned RSP after the initial
same-CPL `iretq` enters the parked shim. The initial IRET frame occupies
`[shim_rsp - 24, shim_rsp)`; setup validates and writes both reserved words
before entering the shim. The parked shim must not push, call, or otherwise
change RSP or overwrite either word while it waits. Hardware does not put the
vector in the same-CPL frame; distinct `0xfb` and `0xfc` IDT stubs provide
their fixed vector identities. The C record must keep an
`allowed_vector_mask` and `delivered_vector` as separate fields. Its two
named mask bits map `0xfb` to bit 0 and `0xfc` to bit 1; do not derive a bit
with `1 << vector`. The active probe may admit both when the queue shape is
not known before delivery. Each stub checks its own vector bit before
recording its fixed delivered constant. Assembly offsets for both fields
remain generated from the C layout, not handwritten. The
`lixnu_tlb_bridge_preflight_record` from #430 is a compile-only layout witness,
not the final control-record ABI; its single `vector` field must not be treated
as both allowed and delivered vector state.

On delivery, the hardware frame occupies `[shim_rsp - 24, shim_rsp)` and the
entry RSP is `shim_rsp - 24`. After any required GPR-neutral landing
instruction such as `ENDBR64`, the first scratch operation is `pushq %rax`;
this preserves the interrupted RAX at `[shim_rsp - 32, shim_rsp - 24)`. The
stub then loads the pointer from `32(%rsp)` into RAX. Keep `%rsp` fixed at
`scratch_rsp` until the pointer and generation token have both been consumed:
the token is at `40(%rsp)`. Preserve all other GPRs directly to their
generated control-record slots through the pointer, without extra pushes or
calls, so those header offsets remain stable. Save the original RAX from the
first scratch slot into its control-record field using a GPR already saved in
the record. Once all interrupted GPRs are preserved, reuse a saved GPR as a
temporary to copy the hardware frame from its fixed stack offsets into the
record; keep `%rsp` unchanged throughout so the header offsets stay stable.
Then the vector-specific stub checks its own bit in `allowed_vector_mask`
and compares the generation from the reserved header with the record's active
generation before recording its fixed delivered constant through generated
offsets. Only after every interrupted GPR and frame field is preserved may
the entry use saved registers as scratch for the locked compare-exchange that
transitions the target-local latch from `ARMED` to `SERVICING`. This
transition must succeed before any root switch. A mismatch in generation,
vector mask, or state is terminal; the wrapper is not called unless the
transition succeeds. The bridge does not read GS/per-CPU data or call C while
the synthetic root is active.

In this design, `record->shim_rsp` means the parked RSP/slot base. The
hardware frame starts at `frame_rsp = shim_rsp - 24`; after the first scratch
push, `scratch_rsp = shim_rsp - 32`. Save or derive these values explicitly:
the return `iretq` must use `frame_rsp`, not the parked slot base or scratch
RSP. The `shim_rsp` member in #430's compile-only preflight record is not by
itself an accepted final ABI definition.

Before arming or entering the shim, the Linux-side handoff must prove all of
the following; the first push cannot safely establish its own bounds after an
interrupt has arrived:

- `shim_rsp` and the full interval `[shim_rsp - 32, shim_rsp + 16)` are inside
  the pinned shim stack, outside guard pages, and mapped supervisor RW/NX in
  both roots with identical VA-to-PA translations and permissions.
- The first reserved word contains a canonical control-record address whose
  full record is pinned, supervisor RW/NX, and identically mapped in both
  roots; the second word contains the generation written by the Linux-side
  handoff for this armed request.
- The initial IRET frame fits in `[shim_rsp - 24, shim_rsp)`; the extra word
  below it is reserved for the first scratch save; both request words remain
  untouched by the parked shim.

Before a root switch, the stub may validate only the record pointer, the
stub's vector bit against `allowed_vector_mask`, the active generation, and
the target-local latch, using the prevalidated mapping. `record->cpu` is an
expected token, not proof of the
currently executing hardware CPU. Actual CPU identity must be established independently of restored
GS/per-CPU state. Capture the target hardware APIC identity before entering
the shim; after Linux CR3, GS, IDTR, and task RSP are restored, read the
executing hardware identity through an audited source that does not depend on
GS or Linux per-CPU data and compare it with the captured identity before
reading any per-CPU or task state or calling either sysvec wrapper. A
`record->cpu` token or `smp_processor_id()` alone does not prove which
hardware CPU is executing. If the hardware-identity-to-Linux-CPU mapping
cannot be proven for this profile, fail closed. After assembly validates and
restores Linux architectural state and the hardware identity matches, the
first bounded Linux-side verification helper may inspect CPU and task
ownership, RCU/preemption baselines, and stack bounds.
It must be a leaf `noinstr` helper (or equivalent audited inline sequence): no
tracing or instrumentation, locks, allocations, `printk`, scheduling,
callbacks, or hidden out-of-line helpers. Its only permitted purpose is
verification; failure returns to an assembly fail-stop path before callback
or wrapper dispatch. This explicitly places CPU identity checking after Linux
state restoration rather than claiming it can be proved from the synthetic
root.

## Entry trace: Linux worker to synthetic shim

Before the owner starts the TLB operation, the target worker enters the
synthetic shim through a separate assembly-only handoff:

1. With Linux IF already clear, save all Linux GPRs and the listed control
   and descriptor state: original CR3/CR4, GS/KERNEL_GS, GDTR, TR, selectors,
   task RSP, IDTR, and caller IRQ flags in the pinned control record. Verify
   the task/CPU token, task-stack bounds, TSS descriptor, and every IST
   pointer/bounds. FP/SIMD and XSAVE state are outside this probe's claim.
2. Install the target CPU's shadow IDTR while Linux mappings are active.
   The IDTR points to a table mapped in both roots. IF remains clear, so the
   transition cannot take an ordinary maskable interrupt between `lidt`
   and the root switch.
3. While the Linux CR3 is still active and IF is clear, switch RSP from the
   Linux task stack to the shared bridge stack. Verify the active RSP lies
   within that stack before changing roots; the Linux task stack is not
   mapped in the synthetic root.
4. Clear CR4.PGE if set, load the synthetic CR3 with PCIDE disabled, then
   install the synthetic GS/KERNEL_GS bases. Keep RSP on the shared bridge
   stack until those root and GS changes are complete. Keep PGE clear for
   the entire time the synthetic root is active. The shared bridge island,
   GDT, and any TSS/IST state needed by a fail-stop gate must be valid in the
   synthetic root.
5. Switch RSP to the mapped shim stack, build a same-CPL `iretq` frame with
   kernel CS and exactly RFLAGS `0x202` (fixed bit 1 plus IF; every other bit
   clear), then execute `iretq`. Construct this field from that constant,
   not saved Linux flags. Before the instruction, verify the complete frame
   and reject any set TF, DF, AC, NT, VM, IOPL, or reserved bits. The
   `pt_regs.flags` sanitizer does not cover this separate hardware frame. If
   the exact mask cannot be enforced, fail closed. The shim starts with the
   synthetic IDTR, root, GS, and stack active. No Linux C is called while
   those values are active.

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
| 1. Deliver | The APIC delivers vector `0xfb` or `0xfc` through its distinct shadow-IDT stub while shim IF is 1. The interrupt gate clears active IF. With CPL0 and IST=0, hardware leaves the three-word RIP/CS/RFLAGS frame on the shim RSP; it does not load Linux RSP or switch CR3/GS. | Require the vector-specific stub, kernel CS, PGE=0, and frame inside the pinned shim stack. After the prevalidated first scratch save, hold RSP fixed while consuming the reserved header. Do not claim actual CPU identity yet. |
| 2. Save and validate foreign state | The vector-specific stub saves its first scratch GPR in prevalidated shim-stack headroom and obtains the record pointer and generation from the reserved slots. The common assembly path preserves every remaining GPR and copies the hardware frame using a GPR already saved in the record, then records the parked `shim_rsp`. The Linux CR3/CR4/GS/KERNEL_GS bases and selectors captured by the handoff remain the saved return state in the pinned record. Any live synthetic-root state is kept in separate shim/synthetic fields. The stub checks its bit in `allowed_vector_mask`, compares the generation, records the fixed constant as `delivered_vector`, and performs the locked `ARMED -> SERVICING` latch transition before any root switch. | Keep RSP exactly at `scratch_rsp` until both header words are consumed and the hardware-frame copy is complete. All stores must use prevalidated shim-stack/control-record mappings. Any vector, generation, or latch mismatch is terminal; switch roots only after the atomic transition succeeds. No Linux callback or Linux per-CPU access is allowed. |
| 3. Normalize translations | With IF still clear and PGE=0, load the saved Linux CR3 with PCIDE=0. The bridge island remains mapped at the same virtual addresses. | Verify CR3 root and `CR4.PCIDE=0`; no PCID/no-flush interpretation is permitted. The initial Linux-to-synthetic switch cleared PGE, so no global translation from the Linux root remains. |
| 4. Restore Linux entry state | Restore the saved Linux CR4 after Linux CR3 is active, then restore Linux GS and KERNEL_GS bases, selectors, and the recorded Linux task RSP. Load the original Linux IDTR before the sysvec wrapper so normal nested Linux IRQs remain valid. Execute the v6.12 entry prologue operations applicable to the pinned `.config`, including `ASM_CLAC` and `cld`; the exact fence/call-depth/entry mitigations must be pinned or reproduced. | In assembly, verify Linux CR3/CR4/GS/IDTR/RSP, DF=0, AC=0, GDTR/TR, and IST state before C. Then a leaf `noinstr` Linux-side verification helper (or equivalent audited inline sequence) compares actual CPU and `current` with the record and checks RCU watching, preemption/lockdep baseline, task-stack bounds, and that the target is outside hardirq/softirq/NMI context. It must not trace, instrument, lock, allocate, print, schedule, invoke callbacks, or dispatch work; failure returns to assembly fail-stop before the wrapper. |
| 5. Build wrapper frame | On the Linux task stack, construct the full v6.12 `struct pt_regs` expected by the sysvec wrapper. `r15`, `r14`, `r13`, `r12`, `bp`, `bx`, `r11`, `r10`, `r9`, `r8`, `ax`, `cx`, `dx`, `si`, and `di` contain the saved Linux GPRs; `orig_ax=-1`; `ip` records the saved Linux worker continuation RIP (`worker_ip`); `cs=__KERNEL_CS`; `flags` derive from the complete Linux RFLAGS snapshot captured with IRQs disabled and are sanitized for the v6.12 wrapper ABI (IF=0, DF=0, AC=0, fixed/reserved bits validated); `sp` records the saved Linux task-stack continuation RSP (`saved_task_rsp`); `ss=__KERNEL_DS`. Do not pass any shim GPR, RSP, or flags as Linux state. This is a synthetic `pt_regs` description of the saved Linux worker continuation, not the direct C-wrapper callsite or the hardware frame captured by the shadow IDT. Keep the actual shim frame and its IF=1 in the pinned control record; the SysV call returns to its separate assembly label through the call stack. The wrapper's `irqentry_exit()` consults `regs->flags`; IF=0 keeps Linux hardirq tracing disabled, matching the worker's saved IRQ-disabled state. The bridge must not imply that this `pt_regs` image describes the hardware interruption. | Place the struct in the task stack with verified bounds and alignment. Align the wrapper call stack so `%rsp` is 16-byte aligned immediately before `call`. Keep the target pinned and preemption disabled; `current` cannot change. The frame's IF=0 must agree with real disabled hardware IF and Linux's saved IRQ state. Source/disassembly review must prove that every field consumed by the wrapper, IRQ-stack path, handler, and enabled instrumentation is valid for this synthetic image. |
| 6. Run normal sysvec wrapper | Call the in-tree `sysvec_call_function_single(&regs)` or `sysvec_call_function(&regs)` wrapper matching the delivered vector with hardware IF=0 at entry. The wrapper performs Linux IRQ-entry accounting, then calls `kvm_set_cpu_l1tf_flush_l1d()` before the regular sysvec handler, which acknowledges APIC and drains the Linux CSD queue. Require `!IS_ENABLED(CONFIG_KVM_INTEL)` in this TCG profile; if KVM Intel is enabled, the per-CPU IRQ flag set by that call must be included in the measured baseline and restored. `irq_exit_rcu()` may process softirq and enable IF; the original Linux IDTR and fully restored Linux state are active during that interval. | Call only after Linux CR3/GS/RSP and the original Linux IDTR are valid and the pinned entry prologue has run. Assert physical `irqs_disabled()`, lockdep/IRQ-flags hardirqs-off, the expected task `preempt_count` baseline, no hardirq/softirq nesting, and `hardirq_stack_inuse == false` before entry. Do not call `error_entry`, `error_return`, `generic_smp_*`, the CSD callback, or `do_kernel_range_flush` directly. Do not issue a second APIC EOI in the bridge. |
| 7. Validate completion | The queue-drain hook validates every CSD before callback dispatch. Test instrumentation checks that the selected generation ran once on the target CPU, owner-local callback was counted separately, APIC EOI occurred once, and the selected synchronous CSD was released. After the wrapper returns, transition the latch from `SERVICING` to `SERVED` before any `iretq` restores shim IF=1. | A vector marker, queue marker, APIC IRR observation, or owner-local callback does not count as remote service. Any nonselected CSD aborts before its callback. Require IF=0 after the wrapper, no softirq processed, lockdep/IRQ-flags still hardirqs-off, `hardirq_stack_inuse == false`, the original task `preempt_count` baseline, and Linux task/CPU identity plus preemption/RCU accounting verified. A later `0xfb`/`0xfc` gate that sees `SERVED` must log CPU/vector and enter the terminal path before another wrapper call. |
| 8. Leave Linux C | On return from the sysvec wrapper, require hardware IF=0, then restore the shadow IDTR while Linux CR3/GS are still active. The bridge continues in assembly only and moves to the shared bridge stack/control page before changing roots; the Linux task stack is not mapped in the synthetic root. Clear PGE again after the wrapper, before loading the synthetic CR3. | No Linux C, per-CPU access, callback, or lockdep operation may run after this point until the worker later returns through its normal Linux continuation. |
| 9. Restore shim | With IF and PGE clear, restore the saved synthetic CR4 (PGE=0), load the synthetic CR3, restore shim GS/KERNEL_GS and GPRs, point RSP at the original three-word hardware frame, then execute the bridge's `iretq`. | The IRET restores the shim RIP/CS/RFLAGS and IF=1 while PGE remains 0 and the shadow IDTR is active. The bridge must not use stock `error_return`; CR3, CR4, and GS are restored explicitly before IRET. |

The normal wrapper and callback must execute only after the Linux context
has been verified. The bridge must not resume a partial context or unwind
through unchecked host state. The worker starts with local IRQs disabled and
lockdep/tracing in the corresponding hardirqs-off state, while the synthetic
shim temporarily runs with hardware IF=1 and no Linux-instrumented code. The
synthetic `pt_regs` passed to the wrapper describes the saved Linux worker
continuation (IF=0), not the actual shim IPI frame (IF=1). The design must
prove that the wrapper's lockdep/RCU entry and exit are balanced from that
baseline, that no unexpected second service can enter the wrapper, and that
every exit to the worker restores its exact IRQ/preemption baseline. If any
wrapper or instrumentation path instead requires `pt_regs` to mirror the
hardware-saved shim IF=1, the bridge needs an explicitly reviewed
hardirq-tracing transition; it may not silently mix the two frames.

### Step 5 SysV call frame and `pt_regs` layout

In Linux v6.12, `struct pt_regs` is 168 bytes. These offsets are the
expected layout; the bridge patch must derive its assembly constants from
the pinned header or generated offsets and fail at build time if they differ
([source](https://github.com/torvalds/linux/blob/v6.12/arch/x86/include/asm/ptrace.h#L103-L170)):

| Field | Offset | Field | Offset | Field | Offset |
| --- | ---: | --- | ---: | --- | ---: |
| `r15` | 0 | `r14` | 8 | `r13` | 16 |
| `r12` | 24 | `bp` | 32 | `bx` | 40 |
| `r11` | 48 | `r10` | 56 | `r9` | 64 |
| `r8` | 72 | `ax` | 80 | `cx` | 88 |
| `dx` | 96 | `si` | 104 | `di` | 112 |
| `orig_ax` | 120 | `ip` | 128 | `cs` slot | 136 |
| `flags` | 144 | `sp` | 152 | `ss` slot | 160 |

For the direct call, the bridge invokes the selected wrapper as
`void wrapper(struct pt_regs *regs)`: set live `%rdi = regs_base`, where
`regs_base` points to the 168-byte synthetic frame. The saved Linux worker
`di` value remains in `regs->di`; it is not the live `%rdi` call argument.
Let `saved_task_rsp` be the captured Linux worker RSP. Choose
`regs_base = ALIGN_DOWN(saved_task_rsp - sizeof(struct pt_regs), 16)` so
the frame ends no higher than `saved_task_rsp`; reserve the wrapper frames that execute on the task stack below `regs_base`. Before arming, assert both the `pt_regs` region and every task-stack frame stay inside the task-stack bounds.

### Separate stack budgets and measurements

The Linux v6.12 sysvec path uses more than one stack. The outer wrapper and
`irqentry_enter()` begin on the worker's Linux task stack. When kernel-mode
`pt_regs` arrive with `hardirq_stack_inuse == false`,
`run_sysvec_on_irqstack_cond()` moves the sysvec body to the per-CPU hardirq
stack; `irq_enter_rcu()`, the handler/CSD callback, and `irq_exit_rcu()`
run there before the wrapper returns to the task stack
([`idtentry.h`](https://github.com/torvalds/linux/blob/v6.12/arch/x86/include/asm/idtentry.h#L248-L265),
[`irq_stack.h`](https://github.com/torvalds/linux/blob/v6.12/arch/x86/include/asm/irq_stack.h#L132-L152),
[sysvec stack path](https://github.com/torvalds/linux/blob/v6.12/arch/x86/include/asm/irq_stack.h#L169-L182)).
The bridge-specific build must confirm this exact stack selection; if the
pinned configuration changes it, revise the contract before arming.

| Stack | Frames that must fit | Required measurement |
| --- | --- | --- |
| Linux task stack | The synthetic `pt_regs`, alignment/padding, SysV return address, the bounded CPU/task/RCU verification helper, and the wrapper/`irqentry_enter()` frames before the hardirq-stack switch and after return. | Record `THREAD_SIZE`, task-stack bounds, peak use, and minimum headroom. |
| Linux per-CPU hardirq stack | The sysvec body, `irq_enter_rcu()`, handler/CSD callback, `irq_exit_rcu()`, and any additional work allowed by the selected profile. | Record `IRQ_STACK_SIZE`, hardirq-stack bounds, peak use, and minimum headroom independently of the task stack. |
| Shared bridge stack | The assembly bridge and exit-trampoline frames used while changing roots; control-record storage is pinned data, not stack space. | Record bounds, peak use, canary/high-water result, and minimum headroom. |
| Shim stack | The synthetic worker's call frames, hardware IPI frame, and any shim-local exit frame before switching stacks. Saved GPR state lives in the control record and is not charged to this stack. | Record bounds, peak use, canary/high-water result, and minimum headroom separately from the bridge stack. |

For the exact bridge profile, inspect the final `vmlinux` disassembly and
compiler stack-usage artifacts, and measure canary/high-water use on each
stack during the complete positive path. Publish the effective bounds and
sizes, peak use, and remaining headroom separately; a combined total does
not close any individual stack budget. Until the bridge-specific build and
measurements exist, the numeric maximum budget for every stack remains
unresolved and x86 stays fail-closed.

### Control-record offsets must be generated from C

The design does not assign numeric assembly offsets to the bridge control
record because its C layout has not been implemented or reviewed. Define the
record once in C, generate assembly constants from `offsetof()` through the
pinned kernel's `asm-offsets` build, and make the assembly consume only
those generated constants. Add compile-time checks for record size, alignment,
member widths, and any fixed layout invariants; make the build fail if the
generated offsets are stale or the architecture/pointer-width assumptions
change. Preserve the generated offsets and bridge-specific build identity
with the disassembly and runtime evidence. Handwritten or guessed control-
record offsets are not acceptable.

With the frame at `[regs_base, regs_base + 168)`, use
`%rsp = regs_base` at the call site: `%rsp % 16 == 0` before `call`,
and the wrapper enters with `%rsp % 16 == 8` after the return address is
pushed. Capture `worker_ip` and `saved_task_rsp` together in the pinned
control record; set `regs->ip` and `regs->sp` to those worker-continuation
values. In this pinned wrapper path they are descriptive metadata, not
control-flow inputs. The C wrapper returns `void` to the separate assembly
label immediately after `call`, through the SysV return address on the
temporary call stack; it does not resume using `pt_regs.ip` or `pt_regs.sp`.
The exact bridge configuration and enabled instrumentation must be audited
for any consumer that interprets those fields; if one does, fail closed or
revise the frame contract. Its live `%rax`, `%rcx`, `%rdx`, `%rsi`, `%rdi`,
`%r8`-`%r11` values are caller-clobbered; the bridge must restore every
value needed for shim restoration from the control record, not from live
registers after the call.

This specifies the data and SysV call contract, not the assembly
implementation. The bridge still needs an independently reviewed
instruction-level prologue/epilogue, stack budget, return-thunk/call-depth
behavior, and fail-stop path.

## Return from the test shim to the Linux worker

Servicing one IPI returns to the synthetic shim; it does not finish the
test's Linux task handoff. After checking its sentinels and saved CPU state,
the shim uses a separate assembly-only exit trampoline:

1. Save the final synthetic state and switch to the shared bridge stack.
2. With PGE still clear, load the saved Linux CR3 with IF clear; restore
   Linux GS/KERNEL_GS, the saved CR4 including PGE, selectors, task RSP, and
   the original Linux IDTR.
3. Verify the task/CPU token and Linux stack envelope, restore the saved
   Linux registers and IF-disabled Linux flags, then return to the target C
   call site on the original task stack.
4. The worker verifies host state before releasing `preempt_disable()` and
   restoring the caller's saved IRQ flags. Only then may it release the
   pinned test control pages.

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
  normal Linux guest shutdown. The bridge and shim use no FP/SIMD; this
  result must not imply preservation of XSAVE or other extended state.
- A negative control uses the same kernel and QEMU profile with only the
  bridge service disabled. Keep the shadow IDT installed and route both
  call-function vectors to a terminal non-service stub; never restore the
  stock Linux gates while the synthetic CR3/GS/RSP are active. On entry, the
  vector-specific terminal gate records the target CPU token and vector in
  the pinned control record and emits a host-visible QEMU debugcon marker;
  it must do so in assembly without calling Linux C. The host accepts a
  negative timeout only after that delivery marker, which proves the IPI
  reached the terminal gate; the earlier armed marker alone is insufficient.
  Boot failure, panic, or timeout before delivery is not negative evidence.
  Accept only the timeout result defined by the runner (normally `124`, with
  the documented kill-after result if SIGKILL is needed), require no callback
  or guest PASS marker, and verify the QEMU process is gone before removing
  temporary files. The host does not attempt guest module unload.
- The QEMU runner imposes an external 180-second deadline, with its existing
  20-second kill-after interval, and must fail if a QEMU process remains.

## Source map

The review must use the pinned v6.12 sources, not current `master`:

- [`irq_vectors.h`](https://github.com/torvalds/linux/blob/v6.12/arch/x86/include/asm/irq_vectors.h#L63-L65): call-function vectors `0xfb` and `0xfc`.
- [`idt.c`](https://github.com/torvalds/linux/blob/v6.12/arch/x86/kernel/idt.c#L33-L50) and [`idt.c` sysvec gates](https://github.com/torvalds/linux/blob/v6.12/arch/x86/kernel/idt.c#L133-L138): Linux gate type, selector, DPL, and IST.
- [`idt.c` setup](https://github.com/torvalds/linux/blob/v6.12/arch/x86/kernel/idt.c#L172-L178), [IST setup](https://github.com/torvalds/linux/blob/v6.12/arch/x86/kernel/idt.c#L84-L109), [`idt.c` read-only setup](https://github.com/torvalds/linux/blob/v6.12/arch/x86/kernel/idt.c#L307-L314), and [`idt_install_sysvec()`](https://github.com/torvalds/linux/blob/v6.12/arch/x86/kernel/idt.c#L343-L353): static/read-only IDT, IST assignments, and init-only installation.
- [`entry_64.S` sysvec prologue](https://github.com/torvalds/linux/blob/v6.12/arch/x86/entry/entry_64.S#L329-L365): `ENDBR64` and assembly state clearing before normal entry, including `ASM_CLAC`/`cld` and config-selected entry steps. The hardware frame retains pre-entry RFLAGS; these instructions normalize live state and do not rewrite the saved IF/DF/AC bits.
- [`idtentry.h` sysvec wrapper](https://github.com/torvalds/linux/blob/v6.12/arch/x86/include/asm/idtentry.h#L248-L265): `irqentry_enter/exit` and IRQ-stack path.
- [`hardirq.h` KVM L1TF flag](https://github.com/torvalds/linux/blob/v6.12/arch/x86/include/asm/hardirq.h#L76-L91): `kvm_set_cpu_l1tf_flush_l1d()` sets per-CPU state when `CONFIG_KVM_INTEL` is enabled and is an inline stub otherwise.
- [`entry_64.S` IDT entry](https://github.com/torvalds/linux/blob/v6.12/arch/x86/entry/entry_64.S#L288-L316) and [kernel-mode `error_entry`](https://github.com/torvalds/linux/blob/v6.12/arch/x86/entry/entry_64.S#L1003-L1060): the normal CPL0 path does not switch CR3 or GS.
- [`entry_64.S` error return](https://github.com/torvalds/linux/blob/v6.12/arch/x86/entry/entry_64.S#L1088-L1094) and [kernel restore path](https://github.com/torvalds/linux/blob/v6.12/arch/x86/entry/entry_64.S#L619-L659): `iretq` restores the saved frame but does not switch address spaces or GS.
- [`smp.c` x86 vector handlers](https://github.com/torvalds/linux/blob/v6.12/arch/x86/kernel/smp.c#L257-L273): APIC EOI and call-function dispatch.
- [`kernel/smp.c` queue processing](https://github.com/torvalds/linux/blob/v6.12/kernel/smp.c#L450-L490), [CSD callback dispatch and completion](https://github.com/torvalds/linux/blob/v6.12/kernel/smp.c#L527-L542), and [synchronous wait](https://github.com/torvalds/linux/blob/v6.12/kernel/smp.c#L879-L885): upstream dispatch/completion semantics; the generation validation is a proposed test-only hook inserted before dispatch.
- [`ptrace.h`](https://github.com/torvalds/linux/blob/v6.12/arch/x86/include/asm/ptrace.h#L103-L170): exact v6.12 `pt_regs` layout.
- [`irq_stack.h`](https://github.com/torvalds/linux/blob/v6.12/arch/x86/include/asm/irq_stack.h#L132-L152) and [`irq_stack.h` sysvec path](https://github.com/torvalds/linux/blob/v6.12/arch/x86/include/asm/irq_stack.h#L169-L182): hardirq stack selection.
- [`entry/common.c`](https://github.com/torvalds/linux/blob/v6.12/kernel/entry/common.c#L236-L367): kernel-mode `irqentry_enter()` lockdep/RCU setup, `irqentry_exit()` interpretation of `regs->flags`, and conditional reschedule behavior.
- [`lib/Kconfig.debug`](https://github.com/torvalds/linux/blob/v6.12/lib/Kconfig.debug): `PROVE_LOCKING` selects `LOCKDEP` and `TRACE_IRQFLAGS`; require these effective symbols to observe hardirq tracing in the disposable kernel.
- [`softirq.c`](https://github.com/torvalds/linux/blob/v6.12/kernel/softirq.c#L535-L539) and [`softirq.c` IRQ exit](https://github.com/torvalds/linux/blob/v6.12/kernel/softirq.c#L627-L649): softirq processing can enable IRQs and may run from IRQ exit.
- [`tlbflush.h`](https://github.com/torvalds/linux/blob/v6.12/arch/x86/include/asm/tlbflush.h#L421-L425): PGE toggle used to flush global translations.

## Review decision required before implementation

This document is a candidate trace, not proof that the transitions are
correct. Reviewers must either approve the exact bridge ABI and every state
transition or identify the failing step. In particular, resolve:

1. Whether a direct in-tree call to the v6.12 sysvec wrapper with a
   synthetic `pt_regs` preserves all `irqentry`, lockdep, RCU, preemption,
   and IRQ-stack invariants for this task context. In particular, prove that
   `irqentry_enter()`/`irqentry_exit()` are balanced when the worker's
   hardirqs-off state spans a shim interval with hardware IF=1 and the
   wrapper frame intentionally describes the IF=0 worker continuation.
   Require `CONFIG_PROVE_LOCKING=y` and `CONFIG_TRACE_IRQFLAGS=y`, and assert
   physical `irqs_disabled()` plus lockdep's hardirqs-off state before and
   after the wrapper.
2. The exact synthetic `pt_regs` values/alignment, its distinction from
   the saved hardware shim frame, pinned `entry_64.S` prologue operations,
   and the source and sanitization of the complete Linux RFLAGS snapshot
   used for `pt_regs.flags` (IF=0, DF=0, AC=0, fixed/reserved bits), including
   proof that the target cannot reschedule before shim restoration.
3. The CR3/PCID/KPTI/PGE sequence and mapping audit for the shared bridge
   island and every stack; in particular, prove that clearing PGE after the
   wrapper flushes global translations before the synthetic root is loaded.
4. The shadow-IDT ABI, IDTR restore order, GDTR/TR/TSS/IST state, fail-stop
   stacks, softirq behavior, and all maskable/non-maskable event routing
   while the target runs with IF=1.
5. The exact callback/CSD correlation and how the test rejects unexpected
   queued work without unloading a module or reclaiming pinned state on a
   stuck CPU. The generation sidecar must be joined to the CSD's exact
   callback and request-info pointer until completion. The negative control
   must retain the shadow IDT and require a target-CPU/vector delivery marker
   from the terminal call-function gate before the timeout counts.
6. The TLB-marker job in companion PR #422, head `db1f859`, now emits the
   source archive hash, each applied-patch hash, the final `.config` hash, and
   effective `PREEMPT*`, `X86_KERNEL_IBT`, `X86_FRED`, `X86_5LEVEL`,
   `CPU_MITIGATIONS`, `KVM_INTEL`, and `MITIGATION_*` states. Run
   `46828380709` passed with `.config` hash
   `46a9926549a2feba3cd9bd69194c4b573161cc10e47f42012531bc946201706d`;
   it recorded `PREEMPT=n`, `PREEMPT_COUNT=y`, `PREEMPT_DYNAMIC=n`,
   `X86_KERNEL_IBT=n`, `X86_FRED=n`, `X86_5LEVEL=n`,
   `CPU_MITIGATIONS=y`, `MITIGATION_PAGE_TABLE_ISOLATION=y`,
   `KVM_INTEL=undef`, and `MITIGATION_SLS=n`. This evidence is for the
   marker-only profile, which does not include the bridge patch. The bridge
   profile must emit its own provenance and effective configuration before
   design acceptance.
7. The bridge runtime must emit and assert the task `preempt_count` baseline,
   `hardirq_stack_inuse` state, task-vs-hardirq/softirq context, and
   lockdep/RCU state before and after the wrapper. The marker job records
   compile-time `PREEMPT*` settings only; it does not publish these runtime
   values. The direct wrapper path remains unapproved until a bridge-specific
   run measures and checks them against its exact `.config`.
8. The bridge must implement and verify a target-local one-shot latch with
   `ARMED -> SERVICING -> SERVED` transitions. A later `0xfb`/`0xfc` gate
   must log CPU/vector and fail-stop before another wrapper call; the current
   design has not been implemented or exercised.

9. The bridge-control C layout, field widths, alignment, and assembly
   constants are generated from `offsetof()` through the pinned
   `asm-offsets` build and checked at compile time. The bridge build fails on
   stale generated offsets or architecture/pointer-width mismatches; no
   handwritten offsets are accepted.
10. The stack budget is derived independently for the Linux task stack,
    Linux hardirq stack, shared bridge stack, and shim stack. Record
    `THREAD_SIZE`, `IRQ_STACK_SIZE`, effective bounds/guards, high-water use,
    and remaining headroom for each during the full positive path. Include
    bridge-specific `vmlinux` disassembly and compiler stack-usage output.
    Any unmeasured stack keeps implementation blocked.
11. The call-depth state transition is proven for the effective profile:
    record both `CONFIG_MITIGATION_CALL_DEPTH_TRACKING` and runtime
    `X86_FEATURE_CALL_DEPTH`; verify the `sarq $5` entry transform and
    effective `x86_return_thunk`/call-thunk path in final disassembly; and
    capture `pcpu_hot.call_depth` at worker baseline, after entry transform,
    after wrapper return, and when the worker resumes in Linux. Match the
    source-derived transition; preferably compare with a same-profile native
    CPL0 IPI control. Do not require naive pre/post equality or assume
    `iretq` reverses the entry transform.

If any item cannot be verified against the pinned source and a proposed
assembly ABI, the bridge remains blocked before implementation. A future
passing QEMU probe would show only this single test path; it would not
establish a general Linux/XNU ownership protocol, Tahoe 26.7.3 source
compatibility, native hosted-XNU boot, host integrity under XNU, guest
shutdown, or Intel/AMD hardware acceptance.
