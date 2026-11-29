# x86_64 L4H foreign-domain probes

Status: **experimental synthetic probe evidence only**. This is not XNU execution, not a complete foreign-kernel-domain primitive, not production evidence, and not a KVM-inside-guest evaluation.

Pinned upstream evidence: `losfair/l4h` commit `69c0a8d24d2c0e6d830ff515b79f71c28baac9a9` (`Bump FL4 to afdfbe2757af`, 2026-11-27), the same pin used by `docs/x86_64-l4h-xnu-design.md`.

## Artifacts

`tests/x86_64/l4h-foreign-domain/l4h_fdprobe.c` is the original fail-closed provider-capability probe. At load time it exercises module-visible allocation, badged fault-endpoint minting, TCB configuration, syscall-trap flags, provider feature reporting, and reverse-order rollback.

`tests/x86_64/l4h-upstream-patches/` is an experimental downstream patch overlay for the pinned upstream tree. The runtime harness resets the upstream checkout to the exact pin, verifies that the base tree is clean, checks every versioned patch in sorted order, applies them deterministically, and fails closed if application fails. The current overlay reserves bits 32–39 as experimental overlay foreign-event badges. Generic `l4h_collect_events()` moves non-Linux notification bits out of `ntfn_pending` into per-vCPU foreign-pending storage in reserved event-page word zero instead of discarding them or keeping Linux event detection busy. Reserved event-page word one is overlay-owned metadata: byte `i` is the logical owner byte for bit `32+i`, byte zero means unclaimed, and the two words are explicitly zeroed by per-vCPU provider initialization before foreign use rather than relying on implicit frame contents. Static validation asserts against the real applied header that word zero is at byte 112 and word one at byte 120, each eight bytes after the eight 64-bit `pending` words; the pin has no conflicting host or guest provider writer for these event-page reserved words. This is fixed existing reserved space, not a change to any shared kernel/provider structure size, layout, or stride.

The overlay appends three GPL-exported experimental provider operations. All three ownership operations act on the **current** vCPU only: callers that manage another vCPU must execute on or bind a thread to that target vCPU before claiming, releasing, or collecting its bits. They are: `l4h_foreign_events_claim(mask, owner)`, `l4h_foreign_events_release(mask, owner)`, and `l4h_foreign_events_collect_owned(mask, owner, out)`. In this experiment a **logical owner** is a nonzero cooperative byte selected downstream for a foreign bit on a particular vCPU; the harness uses owner `bit_index+1` (owners 1/2/3 for bits 32/33/34). Claim and release are compare/exchange-backed all-or-none operations over the requested mask; colliding ownership, invalid masks, zero or oversized owners, wrong-owner release, and wrong-owner collection fail closed without mutation or consumption. Collection is strict: every requested bit must be owned by the caller before the owner can collect it. The earlier `l4h_foreign_events_collect(mask)` remains only as compatibility for unclaimed bits; once a bit is claimed it cannot observe or consume that bit. This is not capability security or a production registry: owner bytes are cooperative identifiers, a bit must be claimed before it is signaled, ownership release/reclaim is not synchronized with arbitrary concurrent consumers, and the small byte namespace has no upstream authority or revocation model. A caller racing the bounded transfer from `ntfn_pending` to `foreign_pending` can miss temporarily and must retry; the bit is level state and is not lost. This is not upstream acceptance, an ownership/registry/quota interface suitable for production, a stable ABI, or production event multiplexing/delivery; an owner must actively collect the bits.

The ownership harness now performs negative validation in addition to the positive owner-collection path. On the single-domain vCPU it rejects zero masks, bits outside 32–39, owner zero, and owners above `0xff` for claim/release/owned collection, verifying that invalid input mutates neither owner bytes nor pending bits. It verifies legacy collection only for an unclaimed bit; after the bit is claimed and then signaled, legacy collection can no longer observe or consume it while owner collection can. Using harness-local bits 35/36, it verifies strict multi-bit all-or-none behavior: a partial collision mutates no bit in the mask, wrong-owner multi-bit release does not mutate ownership, wrong-owner collection does not consume pending bits, and a partially owned mask fails without consumption. During the bounded two-domain concurrency phase, both foreign vCPUs simultaneously claim the same harness-local bit 37 with distinct owners and rendezvous while both claims remain active; this validates per-vCPU owner-byte isolation for the experimental overlay. Stale signaling before claim remains outside the supported experimental contract rather than a defined production behavior. These are negative/hardening tests only, not capability security, a production registry, quota enforcement, or stable ABI.

`tests/x86_64/l4h-foreign-domain/fdrt_main.c` and `fdrt_user.S` form the first synthetic runtime probe. The runtime probe:

- borrows one empty process VSpace with `l4h_vspace_get()` and returns it only after unmapping/freeing the probe frames and page-table objects;
- copies a small x86_64 instruction page into the borrowed VSpace through module-visible capability and paging exports;
- creates a module-owned TCB/reply/fault-endpoint context using the pinned `struct l4h_uctx` layout;
- runs it with `l4h_user_run()`, traps a synthetic `getpid` syscall, returns `777`, writes a pinned x87/SSE XSAVE image through `l4h_fpu_write()`, and initializes fs/gs bases through the module-visible register array. The user context proves supervisor-to-user transfer by recording XMM0/fs/gs values in the shared page, then uses `wrfsbase`/`wrgsbase` and an XMM1 write to prove user-to-supervisor transfer through `l4h_user_sync_seg()` and `l4h_fpu_read()` at the next syscall stop. FSGSBASE absence is an explicit harness failure rather than a skip;
- after the ABI synchronization syscall, uses the existing spinning-rendezvous proof: a pinned kernel thread on another online vCPU waits for the marker and an in-spin heartbeat before sending one harness-local attributed foreign notification bit while the controlled probe is armed. Setup mints a write-only copy of the target vCPU's original notification capability with `l4h_cnode_mint`, using experimental bit 34 (distinct from Linux badges and multi-domain bits 32/33), tracks the slot for rollback, and signals it with exported `l4h_signal()`. Before arming, normal Linux events are drained. When the controlled foreign bit first preempts the user, the runner deliberately enters the generic event path once and then requires `l4h_foreign_events_collect_owned()` to observe that bit after rejecting wrong-owner and legacy unowned collection, proving that generic collection preserved it by moving it out of the Linux-owned notification word rather than discarding it. Collection uses a bounded retry because the overlay documents a temporary `ntfn_pending`-to-`foreign_pending` transfer window; this is not one-shot production delivery. After that controlled preservation check, and while the controlled timer is live, the runner again avoids the generic event path until normal events can be drained safely. The supervisor accepts preemption only when the preempted register state is inside the spin loop, the interrupt carries the attributed foreign badge, the context is preempted, and the sending vCPU is foreign. It then arms a short one-shot deadline with `l4h_timer_arm()` only after saving the existing `l4h_vcpu.timer_deadline`; the same proven spin loop then proves that the TIMER badge preempts coherent user execution distinctly from IPI/syscall/fault; the probe requires the interrupted IP in that loop and a TSC value at or after the armed deadline before accepting the event, after which the probe restores the saved Linux clockevent deadline. Restoring a past or future deadline causes the Linux clockevent notification to fire again rather than silently dropping it; the controlled window is short, but this remains a harness-specific shared-resource proof rather than a general timer ownership API. The context then traps a page fault at `0x500000`, maps a zero page there, resumes the faulting instruction, and requires a later `exit(777)` syscall as the post-fault marker;
- rewrites the post-exit instruction pointer to a controlled `ud2`, requires `L4H_STOP_EXCEPTION` with exception number 6 and coherent IP/RAX/RDI state synchronized by `l4h_user_sync_regs()`, and treats that as isolation/diagnostic evidence only, not exception recovery. It then suspends/deschedules the context and rolls back slots, objects, and the borrowed VSpace.

After that regression path, the same module runs a bounded two-domain validation. Each synthetic domain has its own borrowed VSpace, program/shared frames, TCB/reply objects, badged fault endpoint, kernel threads, and rollback state. The validation now runs five controlled phases:

1. **Lifecycle stress.** Eight complete repetitions create both domains, run and preempt each once from the control vCPU, release both to their distinct exit markers, and clean both domains. Every cycle requires exactly one controlled preemption per domain and no wrapper residue after cleanup. Because the pinned provider does not export module-visible slot/object/frame usage counters, this repetition plus subsequent capacity recovery is the best module-safe leak/deriva evidence available to the harness; it is not byte-exact allocator accounting.
2. **Borrowed-VSpace capacity.** Using the module-visible `l4h_bootinfo`, the harness lends VSpaces until `l4h_vspace_get()` fails closed, requires exactly `nr_vspaces - nr_cpu_ids` successful lends, releases them, repeats the same count, and then proves functional recovery with another full create/preempt/exit/cleanup cycle. In the three-vCPU harness profile this lent 61 VSpaces while the upstream API reserved the per-vCPU minimum. This exercises the finite host-preallocated pool without bypassing its built-in Linux/dom0 reservation; it does not create independently owned dynamic VSpaces.
3. **Preempted cancellation.** Four additional cycles create both domains, run and preempt each once, and then cancel them without releasing either spin loop to exit. The harness alternates cancellation order: domain 0 first in even cycles and domain 1 first in odd cycles. Before destruction it requires the victim to be `L4H_UCTX_PREEMPTED`, have `sc_vcpu < 0`, and have no vCPU `sc_owner`; after the first cancellation it requires the other domain to remain in that same inactive/preempted state with an unchanged heartbeat. Exact borrowed-VSpace lending capacity is checked before and after the cycles. This is rollback during bounded execution, not production cancellation under concurrent event ownership.
4. **Repeated rollback injection.** Domain 0 is started on one foreign vCPU, preempted once by a signal originating on the control vCPU, and left in a coherent preempted/descheduled state. Domain 1 construction is then failed deliberately after four separate partial-construction points — borrowed-VSpace acquisition, program/shared-frame mapping, object/fault-endpoint construction, and TCB user configuration — repeated for two rounds. Each partial domain is cleaned before the next attempt. The harness requires no residue in domain 1, requires domain 0 to remain preempted with an unchanged heartbeat, then resumes domain 0 to its per-domain exit marker. Cleanup order is suspend/deschedule before memory rollback, unmap/free frames before object destruction, and object destruction before `l4h_vspace_put()`.
5. **Bounded concurrency.** Fresh instances of the two domains start on distinct online vCPUs with spin-only users, while a control kernel thread remains on a third vCPU. The control vCPU is required because `l4h_user_run()` blocks the whole vCPU kernel thread in the provider receive operation; using one of the two foreign vCPUs as the orchestrator would make the harness depend on the condition it is trying to measure. The supervisor requires both users to reach the spin rendezvous and requires both heartbeats to advance together in at least half of eight 1 ms sampling windows. Before the controlled signal is armed, interrupt notifications are passed back to the exported `l4h_poll_events()` path so Linux timer/reasoned-IPI events are not misclassified or dropped. After the user is demonstrably spinning, the runner drains that shared event path one final time and only then arms the controlled signaler; after arming it still defers generic Linux event delivery during the short controlled window so Linux IPI handling cannot be mistaken for probe evidence; the overlay is what preserves foreign bits if generic collection does run. Multi-domain probes use a harness-local attributed foreign notification bit rather than the reasonless internal IPI slot: setup mints a per-domain copy of the target vCPU's original notification capability with `l4h_cnode_mint`, using bit 32 for domain 0 and bit 33 for domain 1, tracks the slot for rollback, and signals it with the existing exported `l4h_signal()`. The signaller also queues a normal Linux cross-call with `smp_call_function_single(..., wait=0)` as negative noise; a reasoned Linux IPI may therefore be pending in the same controlled window, but only the attributed foreign bit is probe evidence. Because that asynchronous callback carries domain state, the harness waits for its completion and then completes a second synchronous empty cross-call on the same target before cleanup on both success and failure paths. This is required because asynchronous call-single locking is released before the callback returns; the synchronous barrier cannot execute until the earlier callback has fully left module text. If completion never happens, the harness emits failure and keeps the domain data alive while waiting rather than reusing it. The minted foreign cap uses only the pinned write right needed for `Signal`. Finite single-domain and multi-domain runner/signaller/cleanup kernel threads remain alive until `kthread_stop()` after completing their result completion, so joining them cannot race an already-exited task; the harness also rejects kernel warnings/use-after-free/refcount diagnostics in the QEMU log. Because the experimental overlay moves attributed bits out of the Linux event path and the runners consume bits 32/33 through `l4h_foreign_events_collect_owned()`, the controlled probes remain single-shot and bounded; this is not a production delivery or ownership claim. When the foreign bit and a Linux IPI are observed together, the log records that they were distinguished. The control vCPU signals domain 0, waits for that preemption to be consumed, repeats sequentially for domain 1, releases both spin loops, and requires each domain to exit with its distinct magic value after exactly one probe preemption. This validates bounded concurrency and independent rollback under controlled conditions only; it does not validate production event multiplexing, upstream routing, or preservation of foreign bits when no supervisor is active.

The runtime probe deliberately performs **no direct libsel4 invocation**. It uses the module-visible provider operations exported by the pinned guest kernel. That distinguishes it from upstream `tests/guest/abitest`, which remains a useful test-only template but runs below Linux with direct libsel4 calls and interrupts off. The probe is still synthetic and small; it is not yet a concurrent FKI implementation.

That foreign-pending storage is deliberately outside `l4h_events_pending()`: after generic collection moves a foreign bit, Linux idle and pv-wait event detection do not treat it as a Linux timer/IPI/event-page event, avoiding the previous unconsumed-bit busy-idle hazard. The original notification still preempts active foreign user execution through the existing notification path, as the cross-vCPU probes demonstrate. This does not provide a production wakeup or delivery guarantee for a sleeping/inactive foreign supervisor: the current experimental API is bounded collection/retrieval and an owner must poll or otherwise supervise it. Runtime completion without a busy loop is supporting evidence, not a formal liveness proof.

## What remains a gap

The artifact must not be read as proof of these capabilities:

1. **Independent VSpace ownership.** `l4h_vspace_get()` borrows a finite process-VSpace pool entry and must return it; it does not create an independently owned, unlimited domain VSpace.
2. **Scheduling/priority control.** `l4h_tcb_sched()`, `l4h_tcb_bind_notification()`, and `l4h_sc_unbind()` are provider operations in the pin but are not exported by `arch/l4h/kernel/ksyms.c` for external modules. `l4h_user_run()` internally binds the current vCPU user scheduling context, but that is not a general exported priority/scheduling API.
3. **Production cross-vCPU interruption/IPI semantics.** Harness-local attributed notification bits minted through the existing `l4h_cnode_mint()`/`l4h_signal()` exports are validated only for this controlled probe, but `l4h_send_ipi()` is not established as a module-safe export, the slot layout and high badge bits are not a stable ABI guarantee, and Linux-generic SMP/IPI behavior, production routing, quota enforcement, or foreign-bit behavior under concurrent uncontrolled consumers remains unvalidated.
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

1. resets upstream to the exact pin, verifies a clean base, applies the sorted experimental patch overlay fail-closed, and initializes submodules;
2. builds the upstream x86_64 L4H guest kernel SDK (`6.18.65-l4h`);
3. extracts `sdk.erofs` and builds both probe modules as external modules;
4. packages a busybox initramfs containing the modules and `init-fdrt`;
5. boots the pinned L4H/seL4 system in QEMU with the SDK exposed as `/dev/l4hsdk` (the harness uses TCG plus upstream's xAPIC/no-PCID kernel variant so nested or feature-limited development hosts are handled without modifying upstream);
6. stops QEMU at the first terminal init marker (`FDRT: init runtime complete` or `FDRT: FAIL runtime insmod`) so a dom0 poweroff/reboot loop cannot contaminate the log with an earlier boot's result, and provisions three dom0 vCPUs — one control vCPU plus two foreign-domain vCPUs — while requiring the capability probe pass marker, `FDRT: fpu PASS`, `FDRT: fsgs PASS`, `FDRT: cross-vcpu preempt PASS`, `FDRT: timer PASS`, `FDRT: syscall/fault/resume PASS`, `FDRT: user exception PASS`, `FDRT: foreign invalid input rejected`, `FDRT: foreign legacy unclaimed compatibility PASS`, `FDRT: foreign multi-bit all-or-none PASS`, `FDRT: foreign same-bit vCPU isolation PASS`, `FDRT: multi-domain lifecycle stress PASS`, `FDRT: multi-domain vspace capacity PASS`, `FDRT: multi-domain preempted cancel PASS`, `FDRT: multi-domain rollback PASS`, `FDRT: multi-domain concurrency PASS`, `FDRT: multi-domain PASS`, and final `FDRT: PASS` in the QEMU log.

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

This harness is intentionally outside normal CI because it downloads and builds a full seL4/Linux/Rust hypervisor system. Its result must be recorded with the exact upstream pin, host QEMU/kernel versions, commands, and QEMU log markers. A successful run is evidence for the small synthetic runtime probe only, including controlled cross-vCPU preemption experiments through harness-local attributed foreign notification badges and the bounded two-domain lifecycle/capacity/cancellation/rollback/concurrency evidence above. It is not evidence that this slot layout is a stable module ABI, and it is not evidence of independent VSpace ownership, production scheduling/priority or general IPI/event multiplexing semantics, production concurrent FKI integration, XNU compatibility, or physical-host support.

## Validated local result

On 2026-11-29 the hardened experimental foreign-event ownership harness completed end-to-end **twice consecutively** in the Debian-trixie Docker environment on an x86_64 Linux host using QEMU 10.0.13 TCG, upstream pin `69c0a8d24d2c0e6d830ff515b79f71c28baac9a9`, Linux `6.18.65-l4h`, upstream `xapic-nopcid`, and three dom0 vCPUs. The runtime/harness implementation content was validation head `4ce44360bebedd0079bd436a6defd00fb2ab278a`; this documentation note is added by a later docs-only commit. Both repetitions printed `L4H_REAL_RUNTIME_PROBE_PASS`; neither QEMU log contained `FDRT: FAIL`, kernel warnings, use-after-free, or refcount diagnostics. Each run contained one `FDRT: foreign invalid input rejected`, one `FDRT: foreign legacy unclaimed compatibility PASS`, one `FDRT: foreign multi-bit all-or-none PASS`, and two `FDRT: foreign same-bit vCPU isolation PASS` markers, alongside the existing ownership lifecycle, wrong-owner/non-owner, generic-poll preservation, machine-ABI, lifecycle/capacity/cancellation/rollback/concurrency regressions. The hardening cases proved independent rejection of invalid masks/owners, no mutation or consumption on invalid/wrong-owner/partial-owner operations, explicit consumption on positive legacy/owner collection, strict multi-bit all-or-none ownership behavior, and simultaneous same-bit ownership on distinct vCPUs. This remains experimental hardening evidence only, not production ownership enforcement, capability security, stable ABI, scheduling, timer multiplexing, VSpace ownership, XNU evidence, production use, or physical-host support.

On 2026-11-29 the experimental foreign-event ownership harness completed end-to-end **twice consecutively** in the Debian-trixie Docker environment on an x86_64 Linux host using QEMU 10.0.13 TCG, upstream pin `69c0a8d24d2c0e6d830ff515b79f71c28baac9a9`, Linux `6.18.65-l4h`, upstream `xapic-nopcid`, and three dom0 vCPUs. The runtime/harness implementation content was validation head `244fa002cc827e4da8405cbd5e3bae6c82287d03`; this documentation note is added by a later docs-only commit. That validation head includes the non-vacuous release/reclaim sequence, batched host sparse-checkout validation, and corrected owned-collection documentation. Both repetitions printed `L4H_REAL_RUNTIME_PROBE_PASS` and neither QEMU log contained `FDRT: FAIL`, kernel warnings, use-after-free, or refcount diagnostics. Each run contained 50 successful claim/collision/release/reclaim steps and 31 wrong-owner/non-owner rejection checks before owner collection. Single-domain positive evidence in the second run used owner 3 for bit 34 in `FDRT: foreign bit preserved across generic poll cpu=0 foreign=400000000` followed by `FDRT: sd foreign probe observed cpu=0 pending=400000000 foreign=400000000`; the foreign bit survived the deliberate generic poll and was observed through `l4h_foreign_events_collect_owned()` on the current vCPU. Multi-domain bits 32/33 were likewise claimed, negatively checked against wrong-owner and unowned collection, and consumed by their logical owners rather than direct foreign-bit clearing.

Both runs contained positive attribution evidence for every multi-domain probe, for example:

```text
FDRT: md foreign probe signal sent cpu=0 target=1 badge=100000000
FDRT: md foreign probe observed cpu=1 pending=100000000 foreign=100000000
FDRT: md foreign probe signal sent cpu=0 target=2 badge=200000000
FDRT: md foreign probe observed cpu=2 pending=200000000 foreign=200000000
```

They also contained the intended negative Linux-IPI evidence before attribution, showing that a reasoned Linux IPI remained pending/deferred and was not counted as a probe:

```text
FDRT: md linux IPI deferred cpu=1 pending=2 reasons=2
FDRT: md linux IPI deferred cpu=2 pending=2 reasons=2
```

The required pass markers included:

```text
FDRT: SDK 6.18.65-l4h
l4h_fdprobe: PASS capability-probe
FDRT: fpu PASS
FDRT: fsgs PASS
FDRT: foreign claim/collision/release/reclaim PASS
FDRT: foreign wrong-owner/non-owner rejected
FDRT: foreign bit preserved across generic poll
FDRT: cross-vcpu preempt PASS
FDRT: timer PASS
FDRT: syscall/fault/resume PASS
FDRT: user exception PASS
FDRT: multi-domain lifecycle stress PASS cycles=8
FDRT: md vspace exhaustion PASS lent=61 reserved_cpus=3
FDRT: multi-domain vspace capacity PASS lent=61
FDRT: multi-domain preempted cancel PASS cycles=4 vspaces=61
FDRT: multi-domain rollback PASS
FDRT: multi-domain concurrency PASS
FDRT: multi-domain PASS
FDRT: PASS
```

The runs also showed the pinned FPU transfer size as 832 bytes. Cleanup/residue checks and exact pre/post borrowed-VSpace capacity recovery passed after the minted notification caps and their tracked slots were rolled back with the rest of each domain. This validates only the small synthetic module-visible machine-ABI, lifecycle/capacity/cancellation, bounded two-domain evidence, and minimal experimental foreign-event logical-ownership/retrieval semantics above. It does not establish a stable machine ABI or stable foreign-event ABI; it does not cover byte-exact slot/object/frame counters, AVX/AVX-512 or feature negotiation, independent VSpace ownership, production scheduling/priority or general IPI/event multiplexing semantics, production ownership registration/enforcement or quotas, guaranteed delivery when no supervisor is active, a private timer/clockevent ownership API, production concurrent FKI integration, XNU compatibility, production use, or physical-host support.

Earlier, on 2026-11-28 the simplified cross-vCPU harness completed end-to-end in the Debian-trixie Docker environment on an x86_64 Linux host using QEMU 10.0.13 TCG, upstream pin `69c0a8d24d2c0e6d830ff515b79f71c28baac9a9`, Linux `6.18.65-l4h`, upstream `xapic-nopcid`, and two dom0 vCPUs. The runtime/harness content was the tree at validation commit `8f8849ed221cf762585662c70141f2c54cf7e1dc`; this documentation note is added by a later docs-only commit. The harness printed `L4H_REAL_RUNTIME_PROBE_PASS` and the QEMU log contained all required markers:

```text
FDRT: SDK 6.18.65-l4h
l4h_fdprobe: PASS capability-probe
FDRT: cross-vcpu preempt PASS
FDRT: syscall/fault/resume PASS
FDRT: PASS
```

This validates only the small synthetic module-visible runtime path above. It does not close independent-VSpace, scheduling/priority, production cross-vCPU IPI semantics, concurrent-FKI, XNU, production, or physical-host gaps.
