# x86_64 L4H foreign-domain probes

Status: **experimental synthetic probe evidence only**. This is not XNU execution, not a complete foreign-kernel-domain primitive, not production evidence, and not a KVM-inside-guest evaluation.

Pinned upstream evidence: `losfair/l4h` commit `69c0a8d24d2c0e6d830ff515b79f71c28baac9a9` (`Bump FL4 to afdfbe2757af`, 2026-11-27), the same pin used by `docs/x86_64-l4h-xnu-design.md`.

## Artifacts

`tests/x86_64/l4h-foreign-domain/l4h_fdprobe.c` is the original fail-closed provider-capability probe. At load time it exercises module-visible allocation, badged fault-endpoint minting, TCB configuration, syscall-trap flags, provider feature reporting, and reverse-order rollback.

`tests/x86_64/l4h-foreign-domain/fdrt_main.c` and `fdrt_user.S` form the first synthetic runtime probe. The runtime probe:

- borrows one empty process VSpace with `l4h_vspace_get()` and returns it only after unmapping/freeing the probe frames and page-table objects;
- copies a small x86_64 instruction page into the borrowed VSpace through module-visible capability and paging exports;
- creates a module-owned TCB/reply/fault-endpoint context using the pinned `struct l4h_uctx` layout;
- runs it with `l4h_user_run()`, traps a synthetic `getpid` syscall, returns `777`, writes a pinned x87/SSE XSAVE image through `l4h_fpu_write()`, and initializes fs/gs bases through the module-visible register array. The user context proves supervisor-to-user transfer by recording XMM0/fs/gs values in the shared page, then uses `wrfsbase`/`wrgsbase` and an XMM1 write to prove user-to-supervisor transfer through `l4h_user_sync_seg()` and `l4h_fpu_read()` at the next syscall stop. FSGSBASE absence is an explicit harness failure rather than a skip;
- after the ABI synchronization syscall, uses the existing spinning-rendezvous proof: a pinned kernel thread on another online vCPU waits for the marker and an in-spin heartbeat before sending exactly one signal to the target vCPU notification slot. The supervisor accepts preemption only when the preempted register state is inside the spin loop, the interrupt carries the reasonless IPI badge, the context is preempted, and the sending vCPU is foreign. It then arms a short one-shot deadline with `l4h_timer_arm()` only after saving the existing `l4h_vcpu.timer_deadline`; the same proven spin loop then proves that the TIMER badge preempts coherent user execution distinctly from IPI/syscall/fault; the probe requires the interrupted IP in that loop and a TSC value at or after the armed deadline before accepting the event, after which the probe restores the saved Linux clockevent deadline. Restoring a past or future deadline causes the Linux clockevent notification to fire again rather than silently dropping it; the controlled window is short, but this remains a harness-specific shared-resource proof rather than a general timer ownership API. The context then traps a page fault at `0x500000`, maps a zero page there, resumes the faulting instruction, and requires a later `exit(777)` syscall as the post-fault marker;
- rewrites the post-exit instruction pointer to a controlled `ud2`, requires `L4H_STOP_EXCEPTION` with exception number 6 and coherent IP/RAX/RDI state synchronized by `l4h_user_sync_regs()`, and treats that as isolation/diagnostic evidence only, not exception recovery. It then suspends/deschedules the context and rolls back slots, objects, and the borrowed VSpace.

After that regression path, the same module runs a bounded two-domain validation. Each synthetic domain has its own borrowed VSpace, program/shared frames, TCB/reply objects, badged fault endpoint, kernel threads, and rollback state. The validation now runs five controlled phases:

1. **Lifecycle stress.** Eight complete repetitions create both domains, run and preempt each once from the control vCPU, release both to their distinct exit markers, and clean both domains. Every cycle requires exactly one controlled preemption per domain and no wrapper residue after cleanup. Because the pinned provider does not export module-visible slot/object/frame usage counters, this repetition plus subsequent capacity recovery is the best module-safe leak/deriva evidence available to the harness; it is not byte-exact allocator accounting.
2. **Borrowed-VSpace capacity.** Using the module-visible `l4h_bootinfo`, the harness lends VSpaces until `l4h_vspace_get()` fails closed, requires exactly `nr_vspaces - nr_cpu_ids` successful lends, releases them, repeats the same count, and then proves functional recovery with another full create/preempt/exit/cleanup cycle. In the three-vCPU harness profile this lent 61 VSpaces while the upstream API reserved the per-vCPU minimum. This exercises the finite host-preallocated pool without bypassing its built-in Linux/dom0 reservation; it does not create independently owned dynamic VSpaces.
3. **Preempted cancellation.** Four additional cycles create both domains, run and preempt each once, and then cancel them without releasing either spin loop to exit. The harness alternates cancellation order: domain 0 first in even cycles and domain 1 first in odd cycles. Before destruction it requires the victim to be `L4H_UCTX_PREEMPTED`, have `sc_vcpu < 0`, and have no vCPU `sc_owner`; after the first cancellation it requires the other domain to remain in that same inactive/preempted state with an unchanged heartbeat. Exact borrowed-VSpace lending capacity is checked before and after the cycles. This is rollback during bounded execution, not production cancellation under concurrent event ownership.
4. **Repeated rollback injection.** Domain 0 is started on one foreign vCPU, preempted once by a signal originating on the control vCPU, and left in a coherent preempted/descheduled state. Domain 1 construction is then failed deliberately after four separate partial-construction points — borrowed-VSpace acquisition, program/shared-frame mapping, object/fault-endpoint construction, and TCB user configuration — repeated for two rounds. Each partial domain is cleaned before the next attempt. The harness requires no residue in domain 1, requires domain 0 to remain preempted with an unchanged heartbeat, then resumes domain 0 to its per-domain exit marker. Cleanup order is suspend/deschedule before memory rollback, unmap/free frames before object destruction, and object destruction before `l4h_vspace_put()`.
5. **Bounded concurrency.** Fresh instances of the two domains start on distinct online vCPUs with spin-only users, while a control kernel thread remains on a third vCPU. The control vCPU is required because `l4h_user_run()` blocks the whole vCPU kernel thread in the provider receive operation; using one of the two foreign vCPUs as the orchestrator would make the harness depend on the condition it is trying to measure. The supervisor requires both users to reach the spin rendezvous and requires both heartbeats to advance together in at least half of eight 100 µs sampling windows. Before the controlled signal is armed, interrupt notifications are passed back to the exported `l4h_poll_events()` path so Linux timer/reasoned-IPI events are not misclassified or dropped. After the user is demonstrably spinning, the runner drains that shared event path one final time and only then arms the one-shot signaler; after arming it does not enter the generic event path, so that path cannot consume the reasonless probe bit before the supervisor observes it. The harness then sends exactly one reasonless cross-vCPU IPI from the control vCPU to domain 0, waits for that preemption to be consumed, repeats sequentially for domain 1, releases both spin loops, and requires each domain to exit with its distinct magic value after exactly one probe preemption. Any reasoned Linux IPI or same-vCPU/unknown-origin signal after the probe signal is an explicit ambiguity failure, not a pass. This validates bounded concurrency and independent rollback under controlled conditions only; it does not validate production event multiplexing because the shared IPI badge remains reasonless.

The runtime probe deliberately performs **no direct libsel4 invocation**. It uses the module-visible provider operations exported by the pinned guest kernel. That distinguishes it from upstream `tests/guest/abitest`, which remains a useful test-only template but runs below Linux with direct libsel4 calls and interrupts off. The probe is still synthetic and small; it is not yet a concurrent FKI implementation.

## What remains a gap

The artifact must not be read as proof of these capabilities:

1. **Independent VSpace ownership.** `l4h_vspace_get()` borrows a finite process-VSpace pool entry and must return it; it does not create an independently owned, unlimited domain VSpace.
2. **Scheduling/priority control.** `l4h_tcb_sched()`, `l4h_tcb_bind_notification()`, and `l4h_sc_unbind()` are provider operations in the pin but are not exported by `arch/l4h/kernel/ksyms.c` for external modules. `l4h_user_run()` internally binds the current vCPU user scheduling context, but that is not a general exported priority/scheduling API.
3. **Production cross-vCPU interruption/IPI semantics.** One synthetic reasonless notification through `l4h_signal()` and the internal IPI slot is validated in this harness, but `l4h_send_ipi()` is not established as a module-safe export, the slot layout is not a stable ABI guarantee, and Linux-generic SMP/IPI behavior under concurrent foreign-domain execution remains unvalidated.
4. **Stable machine ABI.** The FPU/fsgs/timer/exception results are evidence for a future minimum machine ABI, using the pinned 832-byte x87/SSE XSAVE layout and this harness CPU profile. They are not a stable ABI contract, do not cover AVX/AVX-512 or feature negotiation, and do not make the internal IPI slot or shared timer ownership production interfaces.
5. **Production concurrent FKI integration.** The probe validates only two bounded synthetic contexts on distinct vCPUs with sequential single-shot preemptions. It does not implement FKI transactions, general concurrent user tasks, XNU memory ownership, exception ownership, production event multiplexing, or production rollback semantics under overlapping faults/interrupts.
6. **Resource accounting.** Upstream object-memory statistics exist through procfs, but the pin does not export module-visible slot/object/frame counters. The lifecycle stress therefore uses repeated allocation/run/cleanup success, wrapper-residue checks, and exact borrowed-VSpace lending recovery as evidence; it does not prove byte-exact absence of allocator drift.
7. **XNU integration.** No XNU code, patch, stable ABI, boot artifact, physical-host claim, or production safety claim is implied.

If these gaps cannot be closed with existing exports, the minimum required upstream/provider modification must be reported and reviewed before implementation.

## Static harness

The static/reproducibility harness pins and checks the upstream evidence used by this artifact:

```sh
tests/x86_64/test-l4h-foreign-domain-probe.sh
```

It sparsely clones upstream at the pinned commit when `L4H_SRC` is unset. With an existing checkout:

```sh
L4H_SRC=/path/to/l4h tests/x86_64/test-l4h-foreign-domain-probe.sh
```

Expected output begins with:

```text
L4H_FOREIGN_DOMAIN_PROBE_PASS pin=69c0a8d24d2c0e6d830ff515b79f71c28baac9a9
```

The harness verifies facts by file: object/slot exports in `caps.c`, provider exports in `ksyms.c`, finite borrowed-VSpace semantics in `vspace.c`, upstream test-only syscall/page-fault/FPU/timer evidence in `tests/guest/abitest`, and provider syscall/IP/reply/scheduling behavior in `guest/provider/user.c`. It also fails if either probe uses direct libsel4 or assumes non-exported scheduling/IPI primitives. As compile-time smoke it syntax-compiles both modules against strict local stubs shaped like the pinned API; this catches local C/signature drift but is not an L4H SDK build.

## Real L4H SDK/QEMU harness

`tests/x86_64/run-l4h-real-probe.sh` is the heavyweight opt-in harness. It uses a Debian trixie Docker environment because upstream `tools/ci-setup.sh` pins that build/test profile. It:

1. checks out upstream at the exact pin and initializes submodules;
2. builds the upstream x86_64 L4H guest kernel SDK (`6.18.65-l4h`);
3. extracts `sdk.erofs` and builds both probe modules as external modules;
4. packages a busybox initramfs containing the modules and `init-fdrt`;
5. boots the pinned L4H/seL4 system in QEMU with the SDK exposed as `/dev/l4hsdk` (the harness uses TCG plus upstream's xAPIC/no-PCID kernel variant so nested or feature-limited development hosts are handled without modifying upstream);
6. provisions three dom0 vCPUs — one control vCPU plus two foreign-domain vCPUs — and requires the capability probe pass marker, `FDRT: fpu PASS`, `FDRT: fsgs PASS`, `FDRT: cross-vcpu preempt PASS`, `FDRT: timer PASS`, `FDRT: syscall/fault/resume PASS`, `FDRT: user exception PASS`, `FDRT: multi-domain lifecycle stress PASS`, `FDRT: multi-domain vspace capacity PASS`, `FDRT: multi-domain preempted cancel PASS`, `FDRT: multi-domain rollback PASS`, `FDRT: multi-domain concurrency PASS`, `FDRT: multi-domain PASS`, and final `FDRT: PASS` in the QEMU log.

Run it on an x86_64 host with Docker. `/dev/kvm` is optional and unused by the TCG harness:

```sh
tests/x86_64/run-l4h-real-probe.sh
```

Useful overrides:

```sh
L4H_SRC=/path/to/l4h tests/x86_64/run-l4h-real-probe.sh
L4H_CACHE=/path/to/cache tests/x86_64/run-l4h-real-probe.sh
L4H_TIMEOUT=300 tests/x86_64/run-l4h-real-probe.sh
```

This harness is intentionally outside normal CI because it downloads and builds a full seL4/Linux/Rust hypervisor system. Its result must be recorded with the exact upstream pin, host QEMU/kernel versions, commands, and QEMU log markers. A successful run is evidence for the small synthetic runtime probe only, including controlled cross-vCPU preemption experiments through the internal per-vCPU IPI slot hypothesis and the bounded two-domain lifecycle/capacity/cancellation/rollback/concurrency evidence above. It is not evidence that this slot layout is a stable module ABI, and it is not evidence of independent VSpace ownership, production scheduling/priority or general IPI/event multiplexing semantics, production concurrent FKI integration, XNU compatibility, or physical-host support.

## Validated local result

On 2026-11-28 the lifecycle/capacity/cancellation multi-domain harness completed end-to-end in the Debian-trixie Docker environment on an x86_64 Linux host using QEMU 10.0.13 TCG, upstream pin `69c0a8d24d2c0e6d830ff515b79f71c28baac9a9`, Linux `6.18.65-l4h`, upstream `xapic-nopcid`, and three dom0 vCPUs. The runtime/harness content was the tree at validation commit `e2138accd39f4e7227adeb7d2086316b789e07c8`; this documentation note is added by a later docs-only commit. The harness printed `L4H_REAL_RUNTIME_PROBE_PASS` and the QEMU log contained all required markers:

```text
FDRT: SDK 6.18.65-l4h
l4h_fdprobe: PASS capability-probe
FDRT: fpu PASS
FDRT: fsgs PASS
FDRT: cross-vcpu preempt PASS
FDRT: timer PASS
FDRT: syscall/fault/resume PASS
FDRT: user exception PASS
FDRT: md lifecycle cycle 0 PASS
FDRT: md lifecycle cycle 1 PASS
FDRT: md lifecycle cycle 2 PASS
FDRT: md lifecycle cycle 3 PASS
FDRT: md lifecycle cycle 4 PASS
FDRT: md lifecycle cycle 5 PASS
FDRT: md lifecycle cycle 6 PASS
FDRT: md lifecycle cycle 7 PASS
FDRT: multi-domain lifecycle stress PASS cycles=8
FDRT: md vspace exhaustion PASS lent=61 reserved_cpus=3
FDRT: multi-domain vspace capacity PASS lent=61
FDRT: md preempted cancel cycle 0 PASS reverse=0
FDRT: md preempted cancel cycle 1 PASS reverse=1
FDRT: md preempted cancel cycle 2 PASS reverse=0
FDRT: md preempted cancel cycle 3 PASS reverse=1
FDRT: multi-domain preempted cancel PASS cycles=4 vspaces=61
FDRT: md rollback injection 1 PASS
FDRT: md rollback injection 2 PASS
FDRT: md rollback injection 3 PASS
FDRT: md rollback injection 4 PASS
FDRT: md rollback injection 1 PASS
FDRT: md rollback injection 2 PASS
FDRT: md rollback injection 3 PASS
FDRT: md rollback injection 4 PASS
FDRT: multi-domain rollback PASS
FDRT: multi-domain concurrency PASS
FDRT: multi-domain PASS
FDRT: PASS
```

The run also showed the pinned FPU transfer size as 832 bytes. This validates only the small synthetic module-visible machine-ABI, lifecycle/capacity/cancellation, and bounded two-domain evidence above. It does not establish a stable machine ABI; it does not cover byte-exact slot/object/frame counters, AVX/AVX-512 or feature negotiation, independent VSpace ownership, production scheduling/priority or general IPI/event multiplexing semantics, a private timer/clockevent ownership API, production concurrent FKI integration, XNU compatibility, production use, or physical-host support.

Earlier, on 2026-11-28 the simplified cross-vCPU harness completed end-to-end in the Debian-trixie Docker environment on an x86_64 Linux host using QEMU 10.0.13 TCG, upstream pin `69c0a8d24d2c0e6d830ff515b79f71c28baac9a9`, Linux `6.18.65-l4h`, upstream `xapic-nopcid`, and two dom0 vCPUs. The runtime/harness content was the tree at validation commit `8f8849ed221cf762585662c70141f2c54cf7e1dc`; this documentation note is added by a later docs-only commit. The harness printed `L4H_REAL_RUNTIME_PROBE_PASS` and the QEMU log contained all required markers:

```text
FDRT: SDK 6.18.65-l4h
l4h_fdprobe: PASS capability-probe
FDRT: cross-vcpu preempt PASS
FDRT: syscall/fault/resume PASS
FDRT: PASS
```

This validates only the small synthetic module-visible runtime path above. It does not close independent-VSpace, scheduling/priority, production cross-vCPU IPI semantics, concurrent-FKI, XNU, production, or physical-host gaps.
