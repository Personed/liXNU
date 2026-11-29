# x86_64 L4H foreign-domain production interface design

Status: **validation-only design proposal**. This document does not implement upstream or runtime code, does not freeze an ABI, does not use XNU, does not reopen KVM-inside-guest or #216, and does not make a physical-host or production support claim.

Pinned upstream evidence is `losfair/l4h` commit `69c0a8d24d2c0e6d830ff515b79f71c28baac9a9`; line references are to that pin. It follows the production-primitives assessment in `docs/x86_64-l4h-production-primitives-assessment.md` and the bounded multi-domain validation merged in #258.

## Design goal and integrated ownership model

The goal is a coherent control plane for a foreign domain supervisor running as a guest Linux module. Four resources must have one ownership story:

1. **VSpace+ASID lease** — the root address-space resource for one foreign domain.
2. **Foreign-event ownership** — attributed delivery of cross-vCPU interrupts and foreign timer expiry.
3. **Scheduling policy** — CPU time, priority, notification binding, migration/pinning, and rollback integrated with `l4h_user_run()`.
4. **Timer multiplexing** — Linux clockevents, provider internal waits, and foreign deadlines sharing one underlying seL4 timer safely.

The recommended direction is a **provider-mediated foreign-domain control plane** inside the L4H guest/provider, with host/vmmgr mediation only where the guest cannot have authority (ASID-bearing root VSpace creation). Do not expose raw scheduling operations or the ASID pool as independent module primitives. The supervisor module should own a domain handle/state machine; the provider should enforce invariants, quotas, event attribution, and rollback ordering.

Recommended ownership order for creation:

```text
acquire VSpace+ASID lease
allocate/register foreign-event handle
create/register scheduling policy handle
create timer client handle
create/map memory and TCBs
activate foreign contexts
```

Required rollback order is the reverse in effect, but execution must stop before memory revocation:

```text
stop new activations
quiesce/preempt and suspend/deschedule foreign TCBs
cancel foreign timers and drain/acknowledge their events
unregister the foreign-event handle after in-flight events are attributed
unbind/release scheduling policy after no TCB holds the SC
unmap/free frames and page-table objects
revoke/release the VSpace+ASID lease
free ordinary objects/slots
```

This order matters because a running or runnable TCB can refault into memory being revoked, a pending timer can re-signal a domain being destroyed, a generic Linux event consumer can otherwise consume unattributed foreign bits, and an ASID root cannot safely be reused while page-table objects or runnable threads still reference it.

## 1. VSpace and ASID ownership

### Pinned evidence

- `include/l4h/abi.h:67-70` reserves `L4H_SLOT_ASID_POOL` rather than exposing it as a usable guest primitive.
- `include/l4h/abi.h:139-141` describes `L4H_SLOT_VSPACE_POOL` as pre-assigned ASID-bearing roots for guest processes.
- `host/l4h-vmmgr/src/guest.rs:1470-1483` creates each pool root as a host PML4/VSpace, assigns an ASID, and copies it into the guest pool.
- `guest/linux/arch/l4h/kernel/vspace.c:897-938` lends empty pool roots through `l4h_vspace_get()` only when enough entries remain for vCPUs, and requires the borrower to delete mappings before `l4h_vspace_put()`.
- `DESIGN.md` §5.3 explains that the fixed pool exists because x86_64 seL4 has only 4096 ASIDs and that roots are recycled rather than dynamically owned.

### Alternatives

| Alternative | Assessment |
|---|---|
| Host/vmmgr-mediated create/lease/revoke | **Recommended.** Keeps ASID assignment and global capacity policy in the host TCB, avoids delegating ASID-control authority to an untrusted guest, and can enforce per-guest/per-domain quotas. Cost: a control/hypercall interface and host/guest lifecycle protocol. |
| Provider-mediated create/free | Attractive module-facing shape, but the provider still lacks ASID authority. It would need either a host proxy or delegated ASID-control capability, so it is not simpler end-to-end. It can be the guest-side wrapper around host-mediated allocation. |
| Delegated ASID pool plus root retype | Most flexible but largest security surface. It exposes global ASID policy, revocation accounting, and misuse opportunities to the guest. Not recommended for the first production interface. |
| Bounded existing pool only | Valid for prototypes and possibly a small fixed production deployment. Does not close dynamic ownership, capacity isolation, or independent revocation semantics. |

### Proposed interface shape

Add a host/vmmgr control operation conceptually like:

```text
foreign_vspace_lease_create(guest, quota_class, flags) -> lease_id, root_cap_copy
foreign_vspace_lease_revoke(guest, lease_id, revoke_token) -> synchronous/quiesced result
```

The guest provider may wrap these in module-visible operations such as `l4h_foreign_vspace_get/put`, but the ASID decision remains host-mediated. `root_cap_copy` is capability authority only over the new root subtree, not over the ASID pool. The host records owner, quota, state (`active`, `revoking`, `empty`, `released`), and generation. A revocation token or generation prevents use-after-revoke/reuse confusion.

Ownership and limits:

- the host/vmmgr owns ASID assignment policy and global accounting;
- the guest provider owns the lease state visible to modules;
- the supervisor module owns only an active lease handle;
- quotas must count roots and ASIDs separately from the Linux process-VSpace pool and reserve enough entries for normal Linux execution;
- rollback must require all mappings/page tables underneath the root to be removed before final release, or the provider/host must perform a verified hierarchical revoke that cannot leave runnable references.

Open upstream decision: whether revocation is synchronous-proof (host rejects non-empty roots) or provider-assisted hierarchical teardown. Downstream, we can choose the module registry and cleanup order, but not the ASID authority model.

## 2. Foreign events and cross-vCPU IPI ownership

### Pinned evidence

- `include/l4h/abi.h:73-84` defines per-vCPU objects and documents `L4H_VCPU_IPI` as send-only and badged `L4H_BADGE_IPI`.
- `guest/provider/events.c:190-196` implements Linux IPI sending by ORing reason bits into shared `ipi_pending` and signaling that slot.
- `guest/provider/user.c:332-359` treats every non-task badge as a shared event, ORs it into `ntfn_pending`, deschedules the running foreign context, and drains coalesced notification state.
- `guest/provider/events.c:56-84` drains the entire shared notification word and translates the shared timer deadline into generic events.
- #258 verified that calling generic event collection while a controlled reasonless foreign IPI may be active can consume the bit before its owner sees it; this is exactly the production ownership gap.

### Alternatives

| Alternative | Assessment |
|---|---|
| Reserve foreign bits in the existing vCPU notification word | **Recommended minimum.** Works with the existing bound-notification preemption path and avoids adding scheduler threads. Requires upstream ownership semantics so generic Linux collection preserves/routes foreign bits instead of consuming them. |
| Per-domain notification objects | Stronger isolation, but `l4h_user_run()` currently listens through the vCPU kernel TCB's single bound notification. Using separate objects either adds a forwarding thread/latency or requires the provider to poll/fan-in multiple notifications. This is a possible production evolution, not the smallest coherent change. |
| Raw export of `l4h_send_ipi()` | Insufficient. It does not reserve foreign reason bits, define consumer ownership, or prevent generic collection from misattributing/dropping events. |
| Differently badged module-minted caps with no provider change | Technically plausible as a probe, but still shares `ntfn_pending` and generic collection. Not production-safe ownership. |

### Proposed interface shape

Reserve a small upstream-defined foreign-event bit range in the vCPU notification badge space and add provider operations conceptually like:

```text
foreign_event_register(domain, cpu_mask, bit_count, quota) -> event_handle, first_bit
foreign_event_signal(cpu, event_handle) -> sets the attributed foreign bit/state
foreign_event_wait_or_collect(domain, cpu, timeout) -> attributed events
foreign_event_unregister(domain, event_handle) -> after drain/ack
```

The exact bit allocation is an upstream decision. Semantics are more important than bit positions:

- foreign bits are finite level/edge evidence for control events, not a counted data stream and not a payload channel; payloads/reason words belong in per-domain shared memory or endpoints;
- generic Linux event collection must never consume unclaimed foreign bits silently; it must leave them pending or hand them to the registered owner;
- coalescing is allowed only within the same domain/reason semantics and must be explicitly acknowledged; independent domains must not merge into one anonymous bit;
- if no consumer is registered, the event remains pending and visible as a faulted/idle domain state rather than disappearing;
- signaling a vCPU with an active foreign context still uses the existing preempt/deschedule path, because that path is what safely stops user execution and synchronizes registers;
- delivery while no foreign context is active must not require a running consumer on that vCPU and must survive until the owning supervisor collects it.

Linux impact: Linux reschedule/call-function/stop IPIs keep the existing reason bits and handlers. Foreign bits must not overwrite `ipi_pending`, must not mask Linux IPIs, and must not turn paravirtual-spinlock kicks into false foreign events.

Open upstream decisions: exact bit range, maximum number of foreign event clients per vCPU, whether attribution is bit-based or a small per-vCPU queue, and whether a future per-domain notification object should replace bit multiplexing. Downstream decisions include payload layout, domain state machines, and validation harness shape.

## 3. Scheduling, priority, and notification binding

### Pinned evidence

- `guest/provider/user.c:210-235` binds each user context to the current vCPU `SC_U` at fixed `L4H_PRIO_USER`, waiting for budget when necessary.
- `guest/provider/user.c:237-250` requires same-vCPU ownership for deschedule and unbinds exactly that `SC_U`.
- `guest/provider/user.c:332-359` immediately deschedules on notification preemption so foreign user code does not rerun when the vCPU kernel thread blocks.
- The production-primitives assessment verified that `l4h_tcb_sched()`, `l4h_tcb_bind_notification()`, and `l4h_sc_unbind()` exist in the provider ABI but are not exported for external modules.

### Alternatives

| Alternative | Assessment |
|---|---|
| Integrated provider scheduling operation | **Recommended.** The provider remains the sole owner of `SC_U`/migration/register-write invariants while exposing validated policy hooks. This avoids two competing scheduling ownership models. |
| Export raw `l4h_tcb_sched/bind_notification/sc_unbind` | Smaller code change but unsafe as a production interface: callers can violate `l4h_user_run()` ownership, double-bind `SC_U`, mishandle rollback, or starve Linux. |
| Keep fixed `SC_U` only | Acceptable for bounded experiments. Not production policy: no quota/fairness isolation, no priority contract, no robust multi-domain CPU accounting. |

### Proposed interface shape

Add a provider-integrated operation/handle, conceptually:

```text
foreign_sched_create(domain, cpu_mask, priority_class, budget, period, quota) -> sched_handle
foreign_sched_attach(sched_handle, foreign_tcb/uctx) -> validated binding policy
foreign_sched_detach/quiesce(sched_handle) -> no runnable/running users remain
foreign_sched_destroy(sched_handle) -> after detach
```

The provider, not the module, performs the actual seL4 scheduling-context bind/unbind and migration bookkeeping. It must reject priorities outside the authority allowed for foreign domains, enforce budget/period quotas, define interaction with capped vCPUs, and prevent a foreign context from holding CPU after rollback begins. Initial implementation may be pinned to explicit vCPUs; migration should either be prohibited or provider-owned, never ad hoc module behavior.

Notification binding must be part of this contract. A foreign TCB may need a domain notification for non-preemption messages, but binding it must not replace or confuse the vCPU bound notification that `l4h_user_run()` relies on for preemption. Rollback must define unbind ordering and what happens to queued signals.

Open upstream decisions: exact priority classes, whether foreign scheduling contexts are per-domain-per-vCPU or shared within a domain, whether migration is supported, and how much policy belongs in the host balancer versus guest provider. Downstream decisions include domain-to-vCPU assignment and validation scenarios.

## 4. Timer multiplexing

### Pinned evidence

- `guest/provider/events.c:29-35` shows `l4h_timer_arm()` overwriting the single per-vCPU `timer_deadline` and programming `seL4_TCB_SetTimer()`.
- `guest/provider/events.c:56-84` consumes the shared timer badge/deadline in generic event collection.
- Linux clockevent code uses the same operation, and provider `l4h_wait_briefly()` temporarily reprograms the same timer, as documented in the assessment.

### Alternatives

| Alternative | Assessment |
|---|---|
| Provider-mediated multiplexed timer service with kernel-owned state | **Recommended.** The provider mediates operations and programs the earliest deadline, but the canonical mutable queue storage is a kernel-owned sidecar as refined in `docs/x86_64-l4h-timer-state-storage-decision.md` and `docs/x86_64-l4h-timer-sidecar-contract.md`; Linux, provider waits, and foreign timers are clients. This directly solves ownership and rollback without provider-owned writable globals. |
| Helper TCB/notification timer per foreign domain | Isolates some state but costs threads/scheduling contexts and still needs priority, rollback, and fan-in design. It also does not protect the existing shared vCPU timer from other users. |
| Save/overwrite/restore by module | Valid only for short controlled probe windows, as #256/#258 demonstrated. Not production-safe. |

### Proposed interface shape

```text
foreign_timer_create(domain, cpu, flags) -> timer_handle
foreign_timer_arm(timer_handle, tsc_deadline, generation)
foreign_timer_cancel(timer_handle, generation) -> cancel result
foreign_timer_ack(timer_handle, generation) -> accepts expiry
foreign_timer_destroy(timer_handle) -> after cancel/drain
```

The provider operates per-vCPU ordered deadline state stored in the kernel-owned sidecar, in the same TSC time base as the pinned timer path. Only the earliest deadline is programmed into `seL4_TCB_SetTimer`. Expiry is routed to the owning client and becomes an attributed foreign event when the client is foreign. Linux clockevent expiry remains owned by Linux. Provider internal waits are anonymous short-lived clients or use a separate internal priority class.

Coalescing and ordering rules:

- identical/expired foreign deadlines may coalesce only within the same timer handle/generation;
- cancellation after expiry but before ack must report `expired`, never pretend cancellation succeeded;
- rollback while armed cancels and drains the timer before the event handle is destroyed;
- reprogramming must always preserve the earliest Linux deadline, so foreign activity cannot delay dom0/Linux timekeeping;
- long-running drift/ordering behavior is a validation requirement, not an implementation detail.

### Reference fixtures

Run `tests/x86_64/test-l4h-timer-mux.sh` for a userspace model of one vCPU
with fixed Linux, provider-wait, and two foreign clients. Serialized operations
sample one simulated, non-wrapping TSC. A client must cancel its armed
generation or acknowledge its pending expiry before arming a new generation.
Fixtures check the earliest programmed deadline, owner-specific expiry at
equal deadlines, cancellation at the deadline, and delayed or stale wakes.
Provider synchronization, notification delivery, and clock drift require
separate L4H runtime validation.

## Minimum experimental subset versus production requirements

For a first more robust experimental mediation lane, the minimum upstream surface is narrower than full production:

1. attributed foreign-event preservation/routing in the existing notification word;
2. a provider-integrated scheduling policy hook sufficient to prevent ad hoc `SC_U` misuse, even if initially fixed-priority and pinned;
3. provider-mediated multiplexed timer ownership, backed by kernel-owned sidecar state, for at least one foreign timer per domain;
4. bounded host-mediated VSpace lease semantics layered on the existing finite pool, with explicit capacity and revocation accounting.

Full production additionally requires dynamic/scalable VSpace+ASID allocation, multi-domain quotas and fairness policy, delivery while no supervisor is active, migration or explicit no-migration semantics, repeated create/destroy without leaks, stress under Linux IPI/device/timer traffic, and physical-host validation. Neither subset is an ABI freeze or XNU integration.

A possible downstream-only follow-up lane is **repeated bounded create/destroy/capacity stress** using the existing finite borrowed-VSpace pool and current synthetic contexts. It would measure rollback/object leaks and pool exhaustion behavior without upstream changes, but it must not claim production ownership. Any foreign-event, scheduling, or timer implementation requires upstream/provider design acceptance first.

## Integrated validation criteria for the future implementation

A future implementation lane should prove, in real QEMU/L4H and static validation:

1. two foreign domains with independent leases can activate, run, be preempted, and be destroyed in either order without object/ASID/VSpace leaks;
2. Linux process VSpaces and dom0 clockevents remain operational under foreign create/destroy stress and capacity exhaustion;
3. simultaneous Linux IPI, device/timer traffic, and foreign cross-vCPU signals preserve owner attribution without lost wakeups;
4. a foreign timer expiring out of order with Linux deadlines is delivered exactly once or is reported canceled/expired according to generation rules;
5. rollback during active execution cannot leave a runnable foreign TCB, armed timer, unattributed event, live scheduling binding, or use-after-revoke VSpace;
6. multi-vCPU concurrency does not violate `l4h_user_run()` SC ownership, register synchronization, or deschedule-before-memory-revocation invariants;
7. failure injection covers allocation, ASID lease creation, mapping, scheduling attach, event registration, timer arm/cancel, preemption in flight, and destruction while a signal is pending.

## Open questions needing upstream decision

- exact foreign-event bit allocation or queue mechanism and maximum client count;
- host control operation shape for VSpace+ASID lease/revoke and quota accounting;
- whether revocation rejects non-empty roots or performs verified hierarchical teardown;
- foreign scheduling priority classes, budget/period constraints, migration semantics, and host-balancer interaction;
- exact timer client API and generation/cancel/ack semantics;
- whether production should later migrate from bit multiplexing to per-domain notification objects.

## Decisions available downstream

- domain registry/rollback ordering in the supervisor module;
- payload layout in per-domain shared memory/endpoints;
- validation harness, fault-injection points, and capacity stress shape;
- whether bounded experiments pin domains to vCPUs;
- conservative support claims and staging.

No downstream choice can substitute for upstream decisions about ASID authority, foreign-event ownership, scheduling authority, or the single hardware timer owner.
