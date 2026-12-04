# Disposable Linux IPI progress probe

This probe is built only with the pinned Linux 6.12 test kernel and the
test-only owner API from patches/linux/x86_64/0002-lixnu-test-mediation.patch.
The VM script loads lixnu_mediation_probe.ko first so the owner API is
registered, then runs this probe on a separate three-vCPU QEMU TCG guest.
The workflow explicitly enables PREEMPT_COUNT, PROVE_LOCKING, and
TRACE_IRQFLAGS in the disposable kernel and records the resulting .config hash.
The test-only patch also enables the built-in IPI wrapper observer; the workflow
sets and verifies `CONFIG_NR_CPUS=4` and `CONFIG_X86_FRED=n`, so the three-vCPU
guest has sufficient CPU capacity and the measured path is the IDT wrapper.

One pinned Linux kthread claims the test lease on the target CPU. A second
kthread queues an asynchronous smp_call_function_single() request from the
other CPU, then waits for its callback. The target masks local interrupts for
a bounded 100 ms interval, records that the request was queued without its
callback or remote worker completing, then restores interrupts and requires
both to complete on the expected CPU. Timeouts and uncertain worker cleanup
fail the disposable guest; the test module stays pinned if a worker might still
execute its code.

At callback entry and immediately before the callback signals completion, the
probe records CPU, preempt_count, IRQ-disabled state, hardirq/softirq/task
context, pending softirqs, RCU-watching state, the Linux hardirq-stack-in-use
flag, and a stack-pointer sample. The report parser checks the expected
callback interrupt context and emits a versioned JSON result. A second
remote target makes `smp_call_function()` use the generic call-function vector.
The test callbacks opt in to per-CPU tags while their expected Linux wrapper is
active. The observer consumes and clears each tag at wrapper exit. Validation
requires exactly one tagged single-call callback on the owner CPU and one tagged
generic callback on each expected target. Untagged wrapper samples stay in the
report as background traffic; buffer overflow still fails the fixture. These
tags correlate callbacks with wrappers only in this Linux 6.12 TCG fixture and
do not demonstrate a bridge or XNU path. The report includes entry and exit
snapshots at the outer
`sysvec_call_function_single` and `sysvec_call_function` wrapper boundaries.
Entry follows `irqentry_enter()` but precedes the `irq_enter_rcu()` call inside
`instr_*`; exit follows `irq_exit_rcu()` but precedes `irqentry_exit()`. These
outer snapshots should show `hardirq=0`, `in_task=1`, and local IRQs disabled,
while callback snapshots inside the handler show hardirq context. The parser
checks selected IRQ, RCU, and lockdep fields across each pair of wrapper
samples. The artifact retains the raw serial log, final kernel `.config`,
kernel release, QEMU version, config-symbol manifest, QEMU CPU model and exact
command line, linked `vmlinux` disassembly for `error_entry` and both return-thunk
symbols, and SHA-256 hashes for the source archive, kernel image, `vmlinux`,
disassembly, config, patch, probe, harness, and filtered runtime-alternative log.

The fixture also records raw `pcpu_hot.call_depth` values at the wrapper
entry and exit macros. The value is read before calling the observer and
passed by value, so the observer's own call/return is outside that captured
value. These wrapper samples are after `irqentry_enter()` and before
`irqentry_exit()`; they do not isolate the `CALL_DEPTH_ACCOUNT` instruction.
The owner kthread records a baseline immediately before `local_irq_restore()`
releases the pending single-call IPI, then reads `call_depth` as its first
statement after `local_irq_restore()` returns. The report records the CPU,
preempt count, IRQ state, and gate state for both points. It does not assume
the values should be equal.

The report distinguishes `CONFIG_MITIGATION_CALL_DEPTH_TRACKING`, the
boot-CPU `X86_FEATURE_CALL_DEPTH` kernel capability bit, the effective runtime
feature state, and the actual `x86_return_thunk == call_depth_return_thunk`
pointer selection. The feature bit is set by the Linux mitigation path; it is
not a raw CPUID hardware feature. The fixture uses QEMU TCG's
`Skylake-Client,+hypervisor` model, which Linux v6.12 classifies as RETBleed
affected, and requests `spectre_v2=retpoline retbleed=stuff` without
`retbleed=force`. Validation requires the kernel's `RETBleed: Mitigation:
Stuffing` message and the runtime pointer comparison. If either gate is absent,
the fixture fails instead of treating a zero sample as evidence. The report
also packages linked `vmlinux` disassembly for `error_entry`,
`call_depth_return_thunk`, and `__x86_return_thunk`, along with the exact virtual
CPU and kernel command line. That linked image is from before Linux applies
runtime alternatives. The guest also boots with `debug-alternative=1` and
retains every selected `X86_FEATURE_CALL_DEPTH` alternative at `error_entry` in
`runtime-alternatives.txt`, including old, replacement, and computed final
bytes. The parser requires all selected records to be present and identifies
exactly one nine-byte GS `sarq $5` increment among them.

Linux emits these byte records immediately before `text_poke_early()`. They show
the selected alternative and bytes Linux intends to write; they are not a
readback after patching or evidence that the instruction executed. The worker
and wrapper samples still do not isolate the `CALL_DEPTH_ACCOUNT` transition.
The feature gate, effective return-thunk selection, and selected entry
alternative remain separate fields in the emulated guest report.

`measurement_status=effective_thunk_selected` confirms selection in this
emulated Linux kernel. It does not prove a particular bridge call site used
that thunk, establish a physical CPU feature floor, or demonstrate physical
Intel/AMD behavior. The artifact still records only point-in-time stack
pointers; task and hardirq stack high-water/headroom remain unmeasured, and
none of these Linux-only measurements describe bridge or shim stacks.

The owner kthread also records the same context immediately before its
IRQ-off window, during that window, and after `local_irq_restore()` and
`preempt_enable()` have run and the remote worker has completed. After the
IRQ-off window, the test restores IRQs but keeps preemption disabled while it
busy-waits, with a bounded timeout, for the tagged callbacks to finish. This
keeps the owner kthread in task context while still allowing the IPI handlers
to run. The remote worker waits for the owner loop to observe that the single
callback has returned to task context before it queues the generic
call-function IPI; the owner does not sleep between those callbacks. The parser
requires the owner task PID and CPU to remain the same and compares the
before/after preempt count and task-context flags, checking that the ordinary
Linux owner context returned to its baseline. The IRQ-off sample must show
local IRQs disabled and exactly one additional preempt-disable nesting level.
The report hashes the C probe and VM harness that produce and validate these
snapshots.

These are point-in-time observations. The built-in test hook samples
`preempt_count`, IRQ/softirq context, pending softirqs, RCU watching and
preempt depth, lockdep's hardirq/softirq context and IRQ tracing flags when
enabled, `hardirq_stack_inuse`, and the current stack pointer. The wrapper
entry is before hardirq accounting and the exit sample is after `irq_exit_rcu()`
but before `irqentry_exit()`; neither establishes the interrupted pre-IDT state
or post-`iret` baseline. The stack-pointer sample is not historical
high-water, budget, or headroom. `hardirq_stack_inuse` is a Linux state flag,
not proof that a future bridge stack is safe.

This measures only the generic Linux call-function IPI path and owner task
context in a modified disposable kernel under QEMU TCG. It does not validate
the TLB bridge, an XNU ownership path, XNU entry, host recovery, or physical
Intel or AMD acceptance. The harness powers off its disposable Linux test
guest; this does not test XNU-initiated shutdown of a Tahoe guest. The normal
x86_64 runtime remains fail-closed and experimental.

Run the end-to-end check with
tests/x86_64/test-kernel-ipi-progress-vm.sh after building the pinned kernel
with tests/x86_64/build-boot-reserve-test-kernel.sh. The VM script accepts an
optional fourth argument for an evidence output directory.
