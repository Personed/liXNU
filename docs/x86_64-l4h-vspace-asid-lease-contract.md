# x86_64 L4H foreign-domain memory/VSpace+ASID lease contract

## Status and scope

This is a validation-only contract for a future implementation lane. It turns the host/vmmgr-mediated direction plus a provider wrapper into an implementable ownership contract for foreign-domain memory, VSpace roots, and ASID lifetime.

This document authorizes no implementation, upstream/provider/host change, XNU execution, XNU patch, stable ABI, production use, or physical Intel/AMD claim. It does not authorize using the finite borrowed process-VSpace pool as production-independent memory ownership.

Pinned upstream evidence is `losfair/l4h` commit `69c0a8d24d2c0e6d830ff515b79f71c28baac9a9`. In that pin, `enum l4h_obj_type` has page-table objects below the root but no retypeable VSpace/PML4 root object type; `L4H_SLOT_VSPACE_POOL` is a fixed CNode of pre-assigned ASID-bearing roots; `l4h_vspace_get()` temporarily lends one finite empty pool entry and `l4h_vspace_put()` returns it. The API deliberately refuses to lend enough entries to leave fewer roots than vCPUs for normal Linux processes.

## Decision: finite pool versus upstream/host interface

The finite borrowed pool is **sufficient only for a bounded prototype lease**: a small, explicitly quota-limited experiment can wrap `l4h_vspace_get()`/`l4h_vspace_put()` with exclusive ownership, generation, capacity accounting, and teardown proof. That prototype may validate mediation mechanics for one or two foreign domains.

The finite borrowed pool is **not sufficient** for the production foreign-domain memory/VSpace+ASID model because it is pre-sized, shared with normal Linux process execution, not independently created or destroyed, and has no module-visible way to retype a fresh ASID-bearing VSpace root or control its ASID allocation policy. Production therefore requires an upstream-reviewed host/vmmgr-mediated interface plus a provider wrapper. The first implementation lane must either remain explicitly bounded to the pool or produce the exact upstream interface proposal; it must not silently treat the pool as the production design.

## Roles and ownership model

1. The **host/vmmgr** is the ultimate owner of ASID-bearing VSpace roots and allocation policy. In the bounded prototype this role is represented by the preassigned pool and its existing guest-kernel lender.
2. The **downstream prototype lease manager** is bounded harness/module code that wraps the existing finite borrowed pool. It is not an upstream provider feature, not a production authorization boundary, and not evidence of dynamic VSpace creation.
3. The **future upstream provider wrapper** is the production-facing authority that may create, validate, revoke, or destroy a lease through the host/vmmgr interface. It must serialize operations and mediate host/vmmgr access. The prototype manager and future provider wrapper may share semantics but must not be conflated: only the upstream-reviewed wrapper can be part of the production boundary.
4. The **Linux/FKI supervisor** is a lease client. It may request operations and own domain policy, but it does not own the raw VSpace root, ASID, or capability namespace.
5. A **foreign domain** is the execution/memory object using the lease. It never receives raw ownership of the root or authority to allocate additional roots.

A lease handle is `{lease_id, generation, owner_token, revoke_token, quota_class}`. In the future upstream/provider design the raw root cptr is provider-private and clients receive only the handle. The bounded downstream prototype cannot enforce that encapsulation because existing module-visible mapping operations need the borrowed root cptr; it must treat that root as a scoped non-security reference subordinate to the handle and must not claim production encapsulation from it. A stale handle, wrong owner token, wrong generation, wrong revoke token, or use of the scoped root after teardown must fail closed without mutation.

`owner_token` and `revoke_token` are generation-checked cooperative kernel tokens in the prototype, not capability security against a malicious guest-kernel module. Any production security claim requires an upstream capability/authorization design.

## Required operation contract

The future implementation must expose these semantic operations even if their names differ:

- `lease_create(request) -> handle`: reserve or create one VSpace/ASID lease under a quota class. It is all-or-none and returns zero partially initialized state on failure.
- `lease_enter(handle, enter_spec)`: bind one prepared execution context per call and enter/resume it only when configuration is complete, the context belongs to this lease generation, and stop state is coherent. The aggregate lease may contain multiple contexts only where the quota class permits them; the bounded prototype clamps that quota to one.
- `lease_stop(handle, stop_spec)`: stop or request stop of active execution, synchronize register/FPU state, and report whether quiescence completed.
- `lease_resume(handle)`: resume only a stopped/repairable context owned by the same generation; never resurrect destroyed or revoked state.
- `lease_inspect(handle) -> state`: expose state, generation, fault/stop metadata, capacity counters, mapping counts, teardown stage, and error provenance without exposing raw authority.
- `lease_destroy(handle, revoke_token)`: perform ordered teardown and release the lease exactly once.

Memory operations are subordinate operations on the same handle: map, unmap, protect, flush, and inspect mappings. They must fail after revoke, during incompatible teardown stages, or with a stale generation. No operation may mutate partially when its resource bundle cannot be fully reserved.

Enter, stop, resume, and inspect are not self-contained memory operations. They depend externally on execution scheduling/notification/fault/timer ownership. The bounded prototype may rely only on the validated harness assumptions: finite supervisor threads, a dedicated control vCPU, existing module-owned user-context primitives, attributed foreign notification bits, restored shared timer deadlines, bounded polling, and explicit cleanup of callbacks. Those assumptions do not establish production scheduling/priority control, production event multiplexing, inactive-domain wakeup, or general timer ownership. A production implementation must not claim enter/stop/resume semantics until the scheduling-context binding, notification routing, fault-endpoint ownership, timer multiplexing/deadline ownership, cross-vCPU interruption, and inactive delivery contracts are independently satisfied or explicitly rejected as upstream gaps.

Minimum state machine:

`EMPTY -> RESERVED -> CONFIGURED -> ENTERABLE -> RUNNING -> STOPPED -> TEARDOWN -> RELEASED`

This is the aggregate lease state, not proof that the domain has only one execution context. Each execution context must have its own state (`created/configured/running/stopped/faulted/destroyed`), owner, generation, stop reason, and cleanup ordering. The bounded prototype may clamp `active_execution_contexts` to one per lease, but the contract must represent plurality explicitly and fail closed if a second context would be created. Production multi-vCPU or multi-thread domains require per-context quorum rules: `RUNNING` means at least one owned context is active, `STOPPED` means every owned context is stopped and synchronized, and teardown cannot proceed while any context is running, preempted with unsynchronized state, inside a hostcall, or waiting on an uncompleted callback.

`FAULTED` is a stop substate, not a terminal state. `REVOKING` is part of `TEARDOWN`. Resume is valid only from `STOPPED` or a repairable `FAULTED` substate after explicit repair. Enter is valid only from `ENTERABLE` or a valid stopped state. Destroy is valid from any state, but its ordering depends on whether execution is active.

## Quota, capacity, and failure behavior

Every lease has explicit quota dimensions: maximum VSpace roots, page-table objects, frames, mappings, executable mappings, active execution contexts, outstanding fault repairs, and concurrent operations. The bounded prototype must additionally declare how many borrowed pool entries it may pin and must never starve the per-vCPU Linux reserve enforced by upstream.

Capacity exhaustion is a first-class negative result. The implementation must distinguish at least:

- no lease slot or domain id;
- no VSpace root/ASID capacity;
- no frame or page-table memory;
- mapping count or VA-range quota exhausted;
- execution-context or scheduling capacity exhausted;
- shutdown/revoke already in progress.

Errors must be non-ambiguous and must not collapse capacity failure, stale generation, wrong owner, malformed input, and downstream seL4 errors into one undifferentiated failure. Bounded retries are allowed only when the retry owner, maximum count, cancellation path, and cleanup ordering are explicit.

## Teardown and revocation ordering

`lease_destroy()` must be synchronous-proof or hierarchical-revoke based, and the future implementation must choose and prove one mode per operation.

### Synchronous-proof teardown

1. Prevent new enter/map/resume operations using the lease generation.
2. Stop or suspend every execution context and prove the stopped state before touching memory ownership.
3. Synchronize and archive final register/FPU/stop state needed for diagnostics.
4. Unmap or revoke frames in reverse dependency order, flush the relevant VSpace/ASID translation state, and prove no mapping reference remains.
5. Delete page-table objects, endpoint/notification copies, scheduling/TCB bindings, and provider bookkeeping in reverse construction order.
6. Release the root/ASID lease exactly once and mark the generation dead.

### Hierarchical revoke

Hierarchical revoke is a production/upstream-wrapper mode, not something the bounded borrowed-pool prototype can claim merely by returning a lent root. Hierarchical capability revoke may reclaim object trees only after active execution is stopped and new use is excluded. Revoking capabilities is not proof by itself that TLB entries, in-flight faults, running TCBs, or Linux callbacks cannot reference the memory. The implementation must separately prove execution quiescence, completion of callbacks, translation invalidation, and absence of borrowed references before release or memory reuse.

### Failure teardown

Partial create/enter/map/stop/resume/destroy failures use the same reverse-order cleanup as successful destroy, but must preserve enough diagnostic state to identify the failed stage. Cleanup is idempotent or generation-checked; double destroy, destroy during destroy, wrong revoke token, and release after release fail closed without double-free or reuse.

## Fault-mediation boundary

The lease contract is incomplete unless it supports bounded fault mediation in the foreign domain:

- a page fault on an intentionally unmapped data page must produce a correctly attributed stop with coherent register state;
- the supervisor may map the page through the lease, resume the faulting instruction/stream, and require a post-fault completion marker;
- a fatal synchronous exception must stop the domain without stopping Linux;
- stop kinds must distinguish syscall, page fault, exception, timer, IPI/notification, hostcall, shutdown, and panic;
- fault repair does not create ownership of user memory in the foreign domain and does not weaken lease revocation.

This is validation of mediation mechanics only, not XNU kernel fault recovery.

## Required QEMU/L4H evidence

The future implementation lane must run in the pinned QEMU/L4H harness and report upstream pin, Linux/L4H kernel variant, vCPU count, QEMU profile, host profile, and exact markers. Minimum evidence:

1. Positive lifecycle for one domain: create, configure, enter, stop, inspect, resume, controlled exit or destroy, and release.
2. Two independent domains on distinct borrowed/leased roots, with no cross-domain mapping alias and no Linux process-VSpace starvation.
3. Repeated create/enter/stop/destroy cycles, including cancellation while running or preempted.
4. Capacity exhaustion for lease count/root capacity plus at least one memory-object quota; recovery must be demonstrated after release.
5. Failure injection at each bounded stage: root reservation, frame allocation, page-table allocation, mapping, endpoint/TCB configuration, enter, stop, resume, flush, revoke, and final release.
6. Stale generation, wrong owner token, wrong revoke token, double destroy, use-after-revoke, and map/enter after teardown all rejected without mutation.
7. Repairable page fault resumes to a post-fault marker; fatal exception is isolated and Linux continues running.
8. TLB/VSpace flush behavior after protect/unmap/remap, including cross-vCPU execution when representable in the harness.
9. No leaked root/ASID/frame/page-table/capability/slot within the limits of module-visible accounting; QEMU logs contain no kernel warning, use-after-free, or refcount diagnostics.
10. Both positive and negative runs are reproducible and bounded; a timeout, missing terminal marker, or ambiguous pass marker is failure.

## Non-goals

The bounded prototype must use synchronous-proof teardown; hierarchical revoke remains an upstream/production mode until the host/vmmgr interface gives the wrapper real ownership of the object tree.

## Non-goals

This contract does not define a stable public ABI, dynamic production VSpace creation, production ASID quota policy, capability security against malicious guest-kernel modules, SMP XNU behavior, XNU memory-management integration, upstream acceptance, physical Intel/AMD support, or production use. It also does not authorize implementation in this lane.
