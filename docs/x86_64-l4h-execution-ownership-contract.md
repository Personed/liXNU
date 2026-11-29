# x86_64 L4H foreign-domain scheduling/notification/fault ownership contract

## Status and scope

This is a docs-only contract and implementation-ready proposal for a later upstream/provider review. It integrates the merged production-interface design, the foreign-domain memory/VSpace+ASID lease contract, the bounded lease-manager evidence, the dynamic VSpace/ASID interface proposal, and pinned upstream evidence from `losfair/l4h` commit `69c0a8d24d2c0e6d830ff515b79f71c28baac9a9`.

This document authorizes no implementation upstream, in the provider, in the host, in the Linux kernel, or in module exports. It does not authorize a prototype now, a stable ABI, XNU execution, production use, physical Intel/AMD claims, or completion of the timer-multiplexing lane. Finite harness badges, finite foreign-event bits, borrowed VSpaces, synthetic threads, and helper execution contexts remain validation-only mechanisms and must not be treated as production ownership.

The purpose is to define ownership precisely enough that a later implementation can be reviewed without guessing which component owns scheduling contexts, notifications, fault endpoints, execution state, rollback, or late fault/event lifecycle.

Inputs and evidence are the production-interface design, the VSpace+ASID lease contract and bounded lease-manager implementation/hardening sequence (#300/#302/#305), the dynamic upstream/provider VSpace+ASID interface proposal (#306), and the pinned runtime behavior cited below. This contract deliberately excludes memory-lease authority except where execution rollback orders quiescence before memory revocation.

## Ownership layers

1. **Upstream-only ownership**: seL4 capability/model semantics, vCPU kernel-thread behavior, SC_U/SC_K policy, hardware timer authority, endpoint/notification semantics, priority classes, migration policy, and any change to generic event collection or exported provider operations.
2. **Future provider kernel-mediated ownership**: the sole downstream-facing authority for foreign execution. It creates and binds TCBs, scheduling contexts, fault endpoints, notifications, reply objects, and execution contexts; it enforces generation/quota/capacity; it serializes enter/stop/resume/destroy; it mediates rollback and proves quiescence before memory revocation.
3. **Downstream supervisor/harness ownership**: domain policy, validation fixtures, memory lease client decisions, shared-memory payloads, failure injection, and acceptance evidence. The supervisor never receives raw scheduling primitives or independent authority to rebind SC_U, notifications, or fault endpoints.
4. **Foreign domain**: consumes execution and memory according to the lease/execution handles. It has no ownership of host/provider objects.

`/dev/l4hctl`, userspace helpers, finite harness owner bytes, and test-only threads are not production ownership boundaries.

## Pinned primitives and gaps

Pinned primitives relevant to this contract:

- `l4h_user_run()`/`l4h_user_run_ex()` are exported and mediate one `struct l4h_uctx` on the current vCPU. The provider writes registers before binding SC_U, binds the vCPU's SC_U at fixed `L4H_PRIO_USER`, blocks on the vCPU endpoint, deschedules immediately on notification preemption, and classifies syscall/page-fault/exception/interrupt stops.
- `l4h_user_sync_regs()`, `l4h_user_sync_seg()`, `l4h_user_mark_dirty()`, `l4h_user_deschedule()`, FPU operations, TCB configure/space/flags/suspend/resume operations, and the foreign-event helpers are exported in the pin.
- Raw `l4h_tcb_sched()`, `l4h_tcb_bind_notification()`, and direct scheduling-context unbind/policy operations are not exported as a production supervisor interface. Even where the provider operation table names them, production ownership must remain provider-mediated rather than exposing raw scheduling authority.
- Notification badges use `L4H_BADGE_TIMER`, `L4H_BADGE_IPI`, and `L4H_BADGE_EVENT` for Linux-owned state. Bits 32..39 are an experimental foreign-event mask with per-vCPU packed owner bytes; ownership is cooperative, finite, and not capability security.
- Generic event collection moves foreign badges out of the shared notification word into per-vCPU foreign-pending storage so Linux does not consume or spin on them. This is useful prototype evidence but not a stable ABI or complete ownership design.
- `l4h_timer_arm()` is exported but programs one shared per-vCPU deadline. It does not create multiplexed foreign timer ownership.
- A fault endpoint is a badged mint of the current vCPU endpoint; endpoint badges carrying `L4H_EP_BADGE_TASK` distinguish task faults from notification badges. The reply object is per execution context. A fault that races an event may be queued and drained before reporting preempted state.

Pinned gaps that must fail closed until upstream/provider acceptance:

- no production dynamic scheduling policy, budget/quota classes, migration semantics, or multi-context quorum machinery;
- no production attributed event queue, unlimited/client-scoped event bits, inactive-domain wakeup ownership, or hard security ownership;
- no production fault-endpoint ownership API independent of the current `l4h_user_run()` context lifecycle;
- no multiplexed timer ownership;
- no stable public ABI.

## Required handles and objects

The future provider exposes opaque generation-checked handles; exact names and binary layout are upstream/provider review decisions:

```text
exec_domain_handle = {domain_id, generation, owner_token, quota_class}
exec_context_handle = {domain_id, context_id, generation, owner_token}
event_handle = {domain_id, event_id, generation, owner_token, cpu_mask}
sched_handle = {domain_id, sched_id, generation, owner_token, policy_class}
fault_handle = {domain_id, context_id, generation, endpoint_epoch}
```

Handles are cooperative kernel ownership tokens unless upstream adds capability security. They must be checked on every operation. Stale generation, wrong owner token, cross-domain object use, wrong CPU binding, and use after rollback or destruction fail closed without mutation.

The raw TCB, SC_U/SC_K, endpoint, reply object, notification object, CNode slots, and capability derivation remain provider-private. The supervisor receives no raw scheduling primitive and no raw endpoint/TCB/SC capability.

## Common provider operation envelope

Although the binary ABI is upstream/provider review output, every operation in this contract must share the same semantic envelope:

- input: opaque handle fields, operation generation, flags, quota/policy class, and any CPU/context target explicit in the operation;
- output: resulting state, accepted generation/epoch, capacity or pending counters where relevant, and provenance/error class;
- atomicity: either the complete state transition is applied or no externally visible mutation occurs; partial resource allocation is rolled back before return or remains owned by a named rollback state machine;
- serialization: one provider-mediated serialization point per domain/context generation, with global provider serialization for scarce vCPU/event/SC resources; independent domains may proceed concurrently only when their resources and vCPU ownership are disjoint;
- error taxonomy: `EINVAL` malformed/state-incompatible input, `ENOENT` unknown object, `ESTALE` stale generation/epoch, `EPERM` wrong owner or forbidden raw authority, `EBUSY` active/in-flight conflict, `ENOSPC` capacity/quota exhaustion, `ETIMEDOUT` bounded wait expired without quiescence proof, `ECANCELED` cancellation won before commit, `EIO` inconsistent provider/upstream state, and `ENOSYS` unsupported upstream/provider capability;
- fail closed: unknown state, contradictory object ownership, lost terminal evidence, or ambiguity about quiescence prevents activation/resume/memory release.

A later upstream/provider proposal may rename these errors or map them to existing errno values, but it must preserve distinct stale-generation, wrong-owner, state-conflict, capacity, timeout, cancellation, and unsupported-capability outcomes.

## Foreign-event ownership contract

### Ownership model

A foreign event is attributed control evidence for a domain, not a payload stream. Payloads live in per-domain shared memory or endpoint messages. Event ownership is per provider-registered handle and per vCPU mask.

Required semantic operations:

```text
foreign_event_register(domain, cpu_mask, event_class, quota) -> event_handle, generation, first_bit_or_queue
foreign_event_signal(event_handle, target_cpu, reason_token) -> accepted/already-pending/error
foreign_event_collect(event_handle, cpu, max_events, out) -> attributed events/overflow state
foreign_event_wait_or_arm_wakeup(event_handle, wakeup_spec, generation) -> pending/armed/unsupported
foreign_event_drain(event_handle, generation) -> drained state
foreign_event_unregister(event_handle, generation) -> after drain/quiescence
```

The implementation may use attributed bits in the vCPU notification badge space for a bounded prototype, but production may require per-domain notification objects or queues. The contract requires these semantics regardless of representation:

1. Linux scheduler IPIs remain distinct. Foreign signaling must not overwrite `ipi_pending`, consume Linux reschedule/call-function/stop reasons, or masquerade as timer/device events.
2. Generic `l4h_poll_events`/Linux event collection must preserve foreign ownership. It may move foreign bits into owner-visible pending storage, but must not silently consume, merge, or drop them.
3. Event bits are level/coalescing evidence only within one event handle and generation. Independent domains or independent event classes must not merge into an anonymous bit.
4. Loss/ordering rules are explicit: bit coalescing is not loss only because payloads require sequence numbers; overflow or dropped queue entries must be reported as overflow, never converted into a clean empty result.
5. An inactive domain/supervisor does not make events vanish. If no consumer is active, attributed pending state remains inspectable and the next owner activation observes it or an explicit overflow state. `foreign_event_wait_or_arm_wakeup` must define one of two modes before implementation: poll/inspect-only retention for validation, or provider-mediated wakeup of a registered kernel consumer through a generation-checked callback/notification that is safe in the signaling context. If neither mode is available for a required production use, the feature fails closed rather than pretending an inactive supervisor was woken.
6. Cross-vCPU interruption must target the vCPU where the execution context is pinned/active, atomically publish payload/state before signaling, use release/acquire ordering, and trigger the same preempt/deschedule path used by `l4h_user_run()` for active user execution.
7. Cleanup requires drain before unregister: no pending unconsumed event, no in-flight cross-vCPU signal, no late signal after generation release, and no residue in generic Linux state.

### Prototype versus production

The pin permits validation-only experiments with bits 32..39, exported claim/release/collect-owned helpers, and cooperative owner bytes. It does not prove production ownership because the range is finite, owner bytes are not security, inactive-domain wakeups are not a complete product contract, and representation depends on shared notification state. Production requires upstream/provider acceptance of attribution, capacity, routing, queue/overflow semantics, and cleanup.

## Scheduling ownership contract

### Provider-owned scheduling operations

Required semantic operations:

```text
foreign_sched_create(domain, cpu_mask, policy_class, budget, period, quota) -> sched_handle
foreign_sched_attach(sched_handle, exec_context, generation) -> attached or error
foreign_sched_deactivate(sched_handle/context, generation) -> not runnable
foreign_sched_detach(sched_handle, context, generation) -> after deactivation/quiescence
foreign_sched_destroy(sched_handle, generation) -> after all contexts detached
```

The provider, not the supervisor, performs TCB scheduling-parameter changes, SC_U binding/unbinding, migration bookkeeping, priority decisions, and notification binding. No raw `l4h_tcb_sched`, `l4h_tcb_bind_notification`, SC_U unbind, or equivalent primitive is exposed to the supervisor.

Initial upstream-reviewed policy may be intentionally narrow:

- pinned vCPU execution only;
- fixed provider-owned priority class derived from current `L4H_PRIO_USER` behavior;
- one execution context per scheduling handle;
- no migration while attached;
- budget/period inherited from the vCPU or a conservative host-approved quota.

Production evolution may add migration, multi-context scheduling groups, budget/period classes, and host-balancer interaction. Those require explicit upstream decisions and must not be inferred from the pin.

### Binding and rollback invariants

1. A context is runnable only while the provider owns an attached scheduling binding for the same generation and vCPU.
2. Register writes that affect resume state must happen while the context cannot run, matching the pinned reason for writing registers before SC_U binding.
3. Notification preemption must deschedule before the supervisor mutates memory, fault state, or lifecycle state.
4. Migration is prohibited unless provider-owned migration updates fault endpoint affinity, SC binding, register synchronization, and memory flush ordering atomically enough to prevent stale execution.
5. Rollback while a TCB still holds SC_U or is otherwise runnable is incomplete. Destroy cannot continue to memory revocation until scheduling deactivation and quiescence are proven.
6. Capacity failure, budget exhaustion, or policy denial must fail before activation or fail closed with no partially runnable context.

## Fault-endpoint ownership contract

### Endpoint/reply lifecycle

The provider owns creation, minting, binding, replacement, draining, and destruction of fault endpoints and reply objects. Required semantic operations:

```text
foreign_fault_bind(exec_context, cpu, fault_policy) -> fault_handle/endpoint_epoch
foreign_fault_inspect(exec_context) -> stop kind, fault metadata, endpoint_epoch, reply state
foreign_fault_reply_or_resume(exec_context, resume_spec, generation) -> resumed/rejected
foreign_fault_cancel(exec_context, generation) -> canceled only after terminal fault state is preserved
foreign_fault_unbind(exec_context, generation) -> after drain and no late fault can be lost
```

Required semantics:

1. Endpoint badges identify exactly one execution context generation on one vCPU. Reuse requires a new endpoint epoch/generation and proof that no old fault remains queued.
2. A fault IPC remains owned until classified and either replied/resumed, converted into terminal fatal state, or explicitly drained during destroy.
3. A repairable page fault must expose at least stop kind, fault IP/address/code/raw syndrome where available, coherent register state, and memory-lease generation. Resume after repair must resume the faulting instruction/stream exactly once.
4. A fatal synchronous exception must stop only the foreign context/domain and must not stop Linux. It must preserve enough register/FPU state for diagnostics and rollback.
5. Syscall stops, page faults, exceptions, interrupts/preemptions, hostcall/callback stops, shutdown, timeout, and panic/fatal states must be distinguishable.
6. Register synchronization must obey the pinned invariant: do not overwrite a queued fault or preempted register state after the context has become runnable. FPU synchronization must happen on the owning/pinned vCPU when the pinned primitives require it.
7. Timeout or cancellation never discards an unconsumed fault. If cancellation races a fault, the fault is terminal evidence for rollback; the endpoint/reply generation remains owned until it is drained or safely revoked.
8. A late fault after stop/cancel must be preserved long enough to prove whether execution reached quiescence. Destroy may revoke endpoint authority only after the TCB cannot execute and any queued IPC is drained or accounted.

## Enter/stop/resume/quiescence state machines

### Per-context state machine

```text
ABSENT -> CREATED -> CONFIGURED -> ENTERABLE -> RUNNING
RUNNING -> STOPPING -> STOPPED
RUNNING -> STOPPING -> FAULTED
STOPPED/FAULTED -> RESUMABLE -> RUNNING
any active state -> CANCELING -> QUIESCED -> TEARDOWN -> RELEASED
```

`ENTERABLE` means memory lease, scheduling handle, fault endpoint, notification ownership, and register/FPU initial state are complete, but the context has not been made runnable. `RUNNING` includes actively executing or being eligible to run under SC_U. `STOPPING` means a stop/preempt/cancel request is in flight but quiescence is not proven. `STOPPED` means not runnable with coherent state. `FAULTED` means not runnable with a provider-owned fault/reply state. `RESUMABLE` is a validated subset of stopped/faulted state. `QUIESCED` means the TCB cannot run, pending endpoint/notification evidence is drained or terminalized, and register/FPU state is synchronized as required.

### Aggregate domain state machine

```text
EMPTY -> PREPARED -> ACTIVE -> STOPPING -> STOPPED -> TEARDOWN -> RELEASED
             \-> FAILED -> STOPPING
```

The aggregate is not proof by itself. Each context has independent state. Aggregate `ACTIVE` means at least one context is active unless the quota class defines a stricter all-active requirement. Multi-context quorum rules are explicit:

- activation quorum: all contexts required by the domain spec must reach `ENTERABLE` before any is committed to `RUNNING`;
- stop quorum: stop is requested for every active context before the aggregate enters `STOPPING`;
- quiescence quorum: every context must reach `QUIESCED` before memory revoke/release begins;
- failure quorum: one activation failure before commit causes no context to run; one failure after commit causes stop/quiesce of every committed context.

### Cancellation and hostcall/callback states

Cancellation is valid in `RUNNING`, `STOPPING`, `FAULTED`, preempted/interrupted state, hostcall, or callback state, but semantics differ:

- in running/preempted state, cancellation signals/preempts, deschedules, synchronizes state, and then quiesces;
- in hostcall/callback state, cancellation marks the context canceling and waits for callback completion or terminal timeout evidence; it must not free callback memory or assume the hostcall is synchronous;
- in faulted state, cancellation terminalizes or drains the fault without resuming it;
- concurrent stop/resume/destroy operations resolve through the provider serialization point. Resume after cancel begins always fails closed.

Timeout is failure, never assumed quiescence. A timed-out context remains allocated and unreleased until later terminal proof or upstream-defined hierarchical teardown exists.

## Ordering before memory revoke/release

The required rollback ordering is:

1. close the generation to new enter/resume/event/timer operations;
2. cancel or drain foreign timers through the future timer owner; this lane defines only the dependency boundary, not multiplexing implementation;
3. signal/preempt active contexts and stop accept new hostcall/callback work;
4. prove each context non-runnable by provider-owned SC/TCB state;
5. drain/classify pending notification and fault IPC, including late faults racing preemption;
6. synchronize required register/FPU state on the owning/pinned vCPU;
7. detach scheduling bindings and notification/event ownership;
8. unbind/revoke fault endpoints and reply objects only after no late fault can be lost;
9. only then unmap/protect/revoke memory or release the memory lease;
10. release object/capability/slot accounting and retire the generation exactly once.

Reordering memory revocation before quiescence is a hard failure. Rollback after partial failure must preserve enough state to retry or fail closed without leaks.

## Failure injection and negative requirements

A future implementation must include non-vacuous negatives for:

- stale domain/context/event/sched/fault generation and wrong owner token;
- endpoint, TCB, SC, notification, or event handle used across the wrong domain/context/vCPU;
- scheduling capacity exhaustion, event-bit/queue exhaustion, endpoint/reply object exhaustion, and quota exhaustion;
- lost, duplicated, coalesced, or out-of-order events, including events during inactive-domain periods;
- concurrent stop/resume/destroy on the same context and across two independent domains;
- cancellation while running, preempted, inside hostcall/callback, and while a cross-vCPU signal is in flight;
- late fault after preemption, cancel, or destroy start;
- timer/notification crossing the same preemption window, with timer behavior only inspected as a dependency boundary;
- failure injection at event registration, scheduling attach, fault bind, activation, preemption, drain, detach, memory revoke, object cleanup, and final release;
- rollback partial failure with no leaked TCB/SC/endpoint/reply/notification/event bit/timer/capability/slot within module-visible accounting.

## Timer dependency boundary

This lane does not implement or solve timer multiplexing. It only requires the execution contract to expose these integration points:

- every foreign timer belongs to a timer owner handle with generation and owning domain;
- execution rollback must cancel/drain foreign timers before event handles are destroyed;
- a timer expiry may become an attributed foreign event but must not be confused with Linux clockevent ownership;
- timeout/quiescence logic must not reuse `l4h_timer_arm()` as a private foreign deadline because it is a shared per-vCPU resource in the pin.

The full timer client API, sidecar storage, earliest-deadline programming, cancellation/ack semantics, and drift validation belong to the timer-multiplexing lane.

## What the pin allows later as validation-only prototype

After explicit authorization, the pinned/exported primitives can support a bounded validation-only prototype of mediation mechanics:

- fixed-priority, pinned-vCPU synthetic execution contexts through `l4h_user_run()`/`l4h_user_run_ex()`;
- provider-internal SC_U binding/descheduling behavior as exercised by the existing harness;
- repairable page fault, fatal exception, syscall stop, interrupt preemption, register/FPU synchronization, and cross-vCPU signal evidence;
- finite foreign-event bits 32..39 with cooperative owner bytes and preservation across generic collection;
- failure-injection harnesses using synthetic hostcalls/callbacks and bounded cancellation windows.

That prototype must be labeled validation-only. It cannot prove production scheduling policy, secure ownership, inactive-domain wakeup completeness, migration, dynamic quota/fairness, scalable event ownership, or timer multiplexing.

## What requires upstream/provider change before production

Production requires upstream/provider acceptance and implementation of at least:

1. provider-integrated scheduling policy handles and attach/detach/quiesce operations, with no raw scheduling primitive exposed to supervisors;
2. production foreign-event attribution/routing/ownership semantics, capacity, inactive-domain behavior, overflow/loss reporting, and cleanup;
3. fault-endpoint/reply lifecycle ownership independent enough for cancellation, late-fault drain, and multi-context rollback;
4. multi-context quorum and hostcall/callback cancellation semantics;
5. timer multiplexing through the separate timer contract;
6. migration semantics or an explicit production no-migration boundary;
7. capability/security properties if malicious or mutually distrustful in-guest components are in scope.

Until those exist, missing behavior is a hard upstream/provider gap and downstream code must fail closed.

## Minimum acceptance criteria for a later implementation

A later implementation lane must not start as production implementation until upstream/provider review accepts:

- exact operation names, handle layout, generation/token rules, error taxonomy, quota classes, and serialization ownership;
- event representation/ownership, overflow semantics, inactive-domain behavior, and cleanup ordering;
- scheduling policy classes, budget/period authority, migration/no-migration decision, and rollback ownership;
- fault endpoint/reply lifecycle, late-fault semantics, register/FPU synchronization ownership, and cancellation behavior;
- context and aggregate state machines including multi-context quorum;
- exact ordering before memory revoke/release;
- the boundary with timer multiplexing.

## Required future QEMU/L4H evidence

A later implementation must report upstream pin, Linux/L4H kernel variant, vCPU count, QEMU profile, host profile, and exact markers. Minimum evidence:

1. one context positive lifecycle: create, configure, enter, syscall/fault/interrupt stops, register/FPU sync, resume, controlled exit, quiesce, destroy;
2. two independent domains with disjoint events/scheduling/fault ownership and no cross-domain mutation;
3. multi-context activation/quiescence quorum or explicit single-context clamp with fail-closed second activation;
4. Linux scheduler IPI, device event, and foreign event simultaneously preserved with correct attribution;
5. event preservation across `l4h_poll_events`, inactive-domain pending/overflow behavior, and drain-before-unregister;
6. cancellation while running, preempted, hostcall/callback, and during cross-vCPU signal in flight;
7. late fault racing preemption/cancel/destroy preserved or terminalized without loss;
8. rollback never revokes memory before quiescence and leaves no leaked TCB/SC/endpoint/reply/notification/event/timer/capability/slot within visible accounting;
9. failure injection at every stage listed above with recovery or fail-closed terminal state;
10. QEMU logs contain no Linux warning, panic, use-after-free, refcount diagnostic, ambiguous pass marker, or timeout.

No result from this contract or a later bounded prototype may claim XNU execution, stable ABI, production readiness, physical-host support, production scheduling/event/timer ownership, or that finite harness mechanisms are production mechanisms.
