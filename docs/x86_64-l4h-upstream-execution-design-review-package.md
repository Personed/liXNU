# x86_64 L4H execution/events/fault/timer design-review preparation package

## Status and scope

This is a docs-only internal package preparing a possible future upstream design review for foreign-domain execution, event, fault, and timer ownership in `losfair/l4h`. Package status: draft for design review preparation, revision 1, dated 2026-11-29. It is derived from liXNU `main` after the validation-only execution-ownership hardening lane and pinned upstream evidence at `losfair/l4h` commit `69c0a8d24d2c0e6d830ff515b79f71c28baac9a9`.

This package is contingent on the outcome of [`losfair/l4h#272`](https://github.com/losfair/l4h/issues/272). It does not presume acceptance of that dynamic foreign-domain VSpace/ASID design review, is not a public follow-up, and has not been submitted externally. It authorizes no implementation upstream, in the provider, in the host, in the Linux kernel, or in module exports. It does not authorize a stable ABI, XNU execution, production use, physical Intel/AMD support, or completion of timer multiplexing.

The intended future channel is a separate upstream design issue only if upstream review of #272 makes execution-ownership design relevant and the owner separately approves public submission. This package must not be posted as part of #272 in a way that turns memory ownership, execution ownership, events, faults, and timers into one diffuse bundle.

## How to use this package

The section titled **Future upstream-facing draft (copyable text)** is the only text intended for possible later adaptation into a separate upstream design issue. Everything from **LiXNU-local readiness snapshot** onward is local coordination material and is not part of any upstream submission.

## Future upstream-facing draft (copyable text)

### Title

Design: foreign-domain execution, event, fault, and timer ownership boundaries

### Status

Draft for a possible future design review, revision 1, 2026-11-29. No implementation is included or requested. This draft is contingent on the outcome of the separate dynamic foreign-domain VSpace/ASID design review and does not presume that upstream accepts that design. Operation names and state names here are semantic sketches, not a proposed stable ABI.

### Relationship to the VSpace/ASID design review

This draft is intentionally separate from the dynamic foreign-domain VSpace/ASID lease design review in [`losfair/l4h#272`](https://github.com/losfair/l4h/issues/272). The memory design asks whether and how upstream should own independent ASID-bearing foreign-domain VSpace leases. This draft asks the follow-on question: if upstream supports that class of foreign-domain ownership at all, which execution, event, fault, and timer ownership interfaces are required before memory can be safely entered, stopped, resumed, revoked, or released?

The topics should remain separate design reviews. Combining them into one implementation request would obscure independent decisions: memory/ASID ownership, scheduling ownership, notification attribution, fault endpoint lifecycle, and timer multiplexing. Memory design feedback may also change or invalidate this draft; it must be revised after that review rather than treated as pre-approved.

### Problem and objective

A foreign-domain memory lease is not sufficient for safe execution. Entering foreign code requires a scheduling binding, a way to attribute and deliver foreign events, a fault endpoint and reply lifecycle, coherent stop/resume/quiescence rules, and a boundary for timer ownership. Without those decisions, rollback cannot prove that execution stopped before memory is revoked or released.

Pinned L4H evidence shows useful bounded mechanics, but not production ownership: `l4h_user_run()`/`l4h_user_run_ex()` mediate synthetic user contexts on the current vCPU; scheduling-context and TCB manipulation remain provider-internal rather than a production supervisor API; notification badges are shared with Linux timer/IPI/event state; the finite foreign-event mask and cooperative owner bytes exist only in the downstream experimental overlay, not as upstream production ownership; fault endpoints are currently tied to the running context lifecycle; and `l4h_timer_arm()` programs one shared per-vCPU deadline rather than multiplexed foreign timers.

The objective of a future review would be to decide ownership and semantics before implementation. It would not ask upstream to implement XNU, to accept a stable ABI, or to treat downstream harness mechanisms as production interfaces.

### Ownership layers

The proposed separation for review is:

1. **Upstream-only ownership**: seL4 capability/model semantics, vCPU kernel-thread behavior, scheduling-context policy, hardware timer authority, endpoint/notification semantics, migration policy, priority classes, and any generic event-collection changes.
2. **Future provider kernel-mediated ownership**: the sole downstream-facing authority for foreign execution. It would create and bind TCBs, scheduling contexts, fault endpoints, notifications, reply objects, and execution contexts; enforce generation/quota/capacity; serialize enter/stop/resume/destroy; mediate rollback; and prove quiescence before memory revocation.
3. **Downstream supervisor/harness ownership**: domain policy, validation fixtures, memory-lease client decisions, shared-memory payloads, failure injection, and acceptance evidence. The supervisor must not receive raw scheduling, endpoint, notification, or TCB authority.
4. **Foreign domain**: consumes execution and memory according to provider-owned handles and has no ownership of host/provider objects.

`/dev/l4hctl` userspace helpers, finite harness owner bytes, synthetic callbacks, finite foreign-event bits, and test threads are not production ownership boundaries.

### Foreign-event ownership design questions

A future review should answer these questions before implementation:

1. Should production foreign events use attributed notification-badge bits, per-domain notification objects, endpoint messages, queues, or another upstream-owned representation?
2. How are foreign events distinguished from Linux scheduler IPIs, timer events, device events, and generic `l4h_poll_events` consumption so foreign ownership is preserved rather than silently consumed or merged?
3. What are the loss, coalescing, ordering, and overflow rules? If bits can coalesce, what payload sequence or overflow evidence prevents silent loss?
4. What happens when no domain consumer is active: inspectable retention only, provider-mediated wakeup, or explicit unsupported failure? Who owns wakeup safety in the signaling context?
5. How does cross-vCPU signaling target the vCPU where an execution context is pinned/active, with payload publication and release/acquire ordering before the signal?
6. What cleanup proves drain-before-unregister: no pending event, no in-flight cross-vCPU signal, no late signal after generation release, and no residue in generic Linux state?

The semantic operation sketch is registration, signal, collect, wait-or-arm-wakeup, drain, and unregister. These are required semantics for discussion, not proposed operation names or binary ABI.

### Scheduling ownership design questions

A future review should answer:

1. Does the provider own all TCB/scheduling-context/vCPU binding, priority, budget, policy, migration, activation, deactivation, and rollback, with no raw scheduling primitive exposed to supervisors?
2. Is the initial production scope pinned-vCPU only, fixed priority, one context per scheduling handle, no migration while attached, and budget inherited from the vCPU or a conservative host-approved quota? If not, what policy classes are supported?
3. How are register writes ordered before a context becomes runnable, matching the pinned reason for writing registers before scheduling-context binding?
4. How are TCB, scheduling context, notification binding, fault endpoint affinity, register synchronization, and memory flush ordering updated if migration is ever supported?
5. What rollback proves that a TCB no longer holds runnable scheduling authority before memory revocation, and what happens when capacity, budget, or policy denial occurs after partial attach?

The semantic operation sketch is scheduling create, attach, deactivate, detach, and destroy. Again, these are semantics rather than ABI names.

### Fault-endpoint ownership design questions

A future review should answer:

1. Who creates, mints, binds, replaces, drains, and destroys fault endpoints and reply objects, and how are endpoint badges/epochs scoped to exactly one execution-context generation and vCPU?
2. How long is fault IPC owned, and what are the exact rules for classification, reply/resume, terminal fatal conversion, and drain during destroy?
3. What fault metadata must be exposed for repairable page faults and fatal synchronous exceptions, and how does resume guarantee exactly-once continuation after repair?
4. How are syscall stops, page faults, exceptions, interrupts/preemptions, hostcall/callback stops, shutdown, timeout, and panic/fatal states distinguished?
5. How are register and FPU synchronization performed on the owning/pinned vCPU without overwriting a queued fault or preempted state?
6. What happens when timeout or cancellation races a fault, and how is a late fault after stop/cancel/destroy preserved long enough to prove quiescence or terminal failure?

The semantic operation sketch is fault bind, inspect, reply-or-resume, cancel, and unbind. The exact endpoint/capability representation is an upstream decision.

### Enter/stop/resume/quiescence and memory ordering

A future review should decide whether the following per-context states are sufficient and who owns each transition:

```text
ABSENT -> CREATED -> CONFIGURED -> ENTERABLE -> RUNNING
RUNNING -> STOPPING -> STOPPED
RUNNING -> STOPPING -> FAULTED
STOPPED/FAULTED -> RESUMABLE -> RUNNING
any active state -> CANCELING -> QUIESCED -> TEARDOWN -> RELEASED
```

`ENTERABLE` means memory, scheduling, fault, notification, and initial register/FPU state are complete but the context is not runnable. `QUIESCED` means the TCB cannot run, endpoint/notification evidence is drained or terminalized, and required register/FPU state is synchronized. Aggregate multi-context behavior needs explicit activation, stop, quiescence, and failure quorum; an aggregate state is not proof when individual contexts disagree.

The minimum rollback order before memory revoke/release is:

1. close the generation to new enter/resume/event/timer operations;
2. cancel or drain foreign timers through the timer owner;
3. signal/preempt active contexts and stop accepting hostcall/callback work;
4. prove each context non-runnable through provider-owned scheduling/TCB state;
5. drain or terminalize pending notification and fault IPC, including late faults racing preemption;
6. synchronize required register/FPU state on the owning/pinned vCPU;
7. detach scheduling and notification/event ownership;
8. unbind or revoke fault endpoints and reply objects only after no late fault can be lost;
9. only then unmap, protect, revoke, or release memory;
10. release object/capability/slot accounting and retire the generation exactly once.

A future review should decide how cancellation while running, preempted, in a hostcall, or in a callback is represented; whether asynchronous resume exists; and what timeout means. Timeout must be failure rather than assumed quiescence.

### Timer dependency boundary

This draft does not propose or resolve timer multiplexing. It asks only that execution ownership expose the dependency boundary: every foreign timer needs an owner handle and generation; rollback must cancel/drain foreign timers before event handles are destroyed; timer expiry may become an attributed foreign event but must not be confused with Linux clockevent ownership; and timeout/quiescence logic must not treat the shared per-vCPU `l4h_timer_arm()` deadline as private foreign timer ownership.

The separate timer design would need to answer client API, storage ownership, earliest-deadline programming, cancellation acknowledgement, drift validation, and interaction with scheduling/event ownership.

### Downstream validation-only evidence and limitations

liXNU, the downstream Linux-hosted XNU compatibility project that produced the validation harness, has validated bounded execution-ownership mechanics using the pinned upstream tree and currently exported primitives. The pinned evidence profile was upstream commit `69c0a8d24d2c0e6d830ff515b79f71c28baac9a9`, the `xapic-nopcid` harness kernel variant, three dom0 vCPUs, and QEMU TCG.

The downstream experimental overlay added finite foreign-event bits 32..39, cooperative owner bytes, and preservation across generic collection for validation. That overlay is not an upstream interface or upstream acceptance. The validation-only harness passed markers for aggregate activation rollback, aggregate multi-context quorum, inactive foreign-event retention/coalescing, hostcall cancel callback-before-cleanup ordering, queued fault cancel/destroy, and concurrent stop/resume/destroy serialization. It also covered stale generations, wrong owner/revoke tokens, wrong foreign-event owner, non-owner collection, invalid masks/owners, coalesced inactive signals, cross-vCPU preemption, activation rollback, cancellation of preempted contexts, unreplied fatal faults, repeated lifecycle, capacity exhaustion/recovery, rollback injection, and concurrent independent domains.

Downstream references (all validation-only, not production evidence):

- [Execution ownership contract](https://github.com/Personed/liXNU/blob/main/docs/x86_64-l4h-execution-ownership-contract.md)
- [Execution ownership hardening evidence and limitations](https://github.com/Personed/liXNU/blob/main/docs/x86_64-l4h-execution-ownership-hardening.md)
- [Foreign-domain probe harness notes](https://github.com/Personed/liXNU/blob/main/docs/x86_64-l4h-foreign-domain-probe.md)

This evidence is not production evidence:

- finite foreign notification bits and cooperative owner bytes are not secure production event ownership or scalable attribution;
- inactive retention/coalescing does not provide production inactive-domain wakeup;
- the harness coordinator is not a production multi-context scheduler;
- the synthetic hostcall/callback test is not a production hostcall ABI;
- the queued fatal-fault test is not proof of every late-fault race or production fault-endpoint ownership;
- serialized harness stop/resume/destroy is not production concurrent scheduling or a production asynchronous resume API;
- the shared per-vCPU timer is not foreign timer multiplexing;
- no XNU execution, stable ABI, production readiness, or physical-host support is established.

### Minimum acceptance criteria before implementation

Before any implementation starts, upstream/provider review should decide:

1. exact ownership split among upstream, provider, downstream supervisor, and foreign domain;
2. production event representation, attribution, capacity, loss/ordering/overflow, inactive behavior, wakeup policy, cross-vCPU signaling, and cleanup;
3. scheduling policy classes, TCB/SC/vCPU binding authority, priority/budget ownership, migration or explicit no-migration boundary, and rollback ownership;
4. fault endpoint/reply lifecycle, endpoint epoch reuse, repair/fatal semantics, register/FPU synchronization, cancellation, timeout, and late-fault drain;
5. per-context and aggregate state machines, multi-context quorum, cancellation/hostcall/callback semantics, and asynchronous or synchronous resume ownership;
6. exact ordering that proves quiescence before memory revoke/release;
7. the boundary with the separate timer-multiplexing design;
8. whether any interface is experimental and how versioning/capability discovery works;
9. what remains deliberately unsupported and must fail closed.

### Required evidence for any later implementation

A future implementation should not be accepted without pinned QEMU/L4H evidence for one-context lifecycle, two independent domains, multi-context quorum or explicit single-context clamp, simultaneous Linux/foreign event attribution, preservation across generic event collection, inactive pending/overflow behavior, cancellation in running/preempted/hostcall/callback states, late fault after preemption/cancel/destroy, timer/notification dependency-boundary behavior, failure injection at every lifecycle stage, and rollback with no leaked TCB/SC/endpoint/reply/notification/event/timer/capability/slot within visible accounting.

No such evidence may claim production scheduling, production event ownership, production fault ownership, production timer multiplexing, XNU execution, stable ABI, physical-host support, or production readiness.

## LiXNU-local readiness snapshot (2026-11-29)

This dated snapshot is local coordination material, not part of the future upstream draft. At preparation time:

- `losfair/l4h#272` was open with zero comments, so no upstream feedback had yet validated or invalidated the dependency framing;
- a preparation-time read-only check found upstream default `main` still at pinned commit `69c0a8d24d2c0e6d830ff515b79f71c28baac9a9`;
- the VSpace/ASID submission record is in `docs/x86_64-l4h-upstream-design-review-package.md`;
- this package has not been submitted and must not be treated as a public follow-up.

These facts are time-sensitive. Revalidate #272, upstream default branch/commit, contribution guidance, labels/templates, and any maintainer feedback immediately before adapting this draft.

## LiXNU-local use checklist

Before any future external use of this package:

- [ ] read and analyze every upstream response to `losfair/l4h#272`;
- [ ] decide whether execution/events/fault/timer ownership remains relevant under upstream's answer;
- [ ] split or narrow this draft if upstream asks for a smaller first design question;
- [ ] update all pinned facts and downstream evidence references;
- [ ] keep VSpace/ASID memory ownership and execution ownership as separate review requests unless upstream explicitly asks for a combined design;
- [ ] obtain separate explicit owner approval before posting publicly;
- [ ] do not reply publicly to upstream comments from this package alone.

## LiXNU-local boundary

This document is coordination material only. It does not itself implement or approve upstream/provider/host/kernel changes, does not authorize public replies or external submission, does not change exports, and does not authorize XNU, production, physical-host, stable-ABI, or timer-multiplexing work. If upstream rejects or substantially modifies #272, this draft must be revised or discarded rather than treated as approved design direction.
