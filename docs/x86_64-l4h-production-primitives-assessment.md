# x86_64 L4H foreign-domain production primitives assessment

This is a validation-only assessment of the upstream/provider interfaces needed to move the synthetic x86_64 foreign-domain probes toward production-safe foreign-domain primitives. It is derived from `main` after #256 and evaluates the pinned upstream L4H tree at `69c0a8d24d2c0e6d830ff515b79f71c28baac9a9`. Line references below are to that pin.

This document does **not** implement or freeze a machine ABI, modify upstream, use XNU, reopen KVM-inside-guest, or make a physical-host/production claim. The validated probe evidence remains synthetic: syscall/page-fault resumption, cross-vCPU preemption, x87/SSE and fs/gs transfer, controlled user exception delivery, and one controlled timer window. It does not establish the production primitives assessed here.

## Summary

| Primitive | Existing exports sufficient? | Assessment |
|---|---:|---|
| Bounded exclusive VSpace use | partly | `l4h_vspace_get()` can lend one or more finite preassigned roots while configured capacity exists. Dynamic independent VSpace creation is not closable with current exports because there is no PML4 object type or guest ASID-assignment interface. |
| Scheduling/priority/notification control | no for production | `l4h_user_run()` always binds the current vCPU's `SC_U` at fixed user priority. Low-level scheduling operations exist in the provider ABI but are deliberately not exported, and using them directly would conflict with `l4h_user_run()` ownership invariants. |
| Production cross-vCPU interruption | partly for active probes | Existing exports can signal the documented per-vCPU IPI notification and can preempt an actively running foreign context. Production reason multiplexing, delivery while no foreign context is active, and collision-free ownership require an upstream/provider interface. |
| Private or multiplexed timers | no | There is one timer deadline per vCPU, shared with the Linux clockevent and internal short waits. Save/restore is acceptable only for controlled probe windows, not production ownership. |
| Object rollback and multi-domain bookkeeping | partly | Frame/page-table/object allocation, mapping, capability copy/mint/delete, and object free are exported and sufficient for module-local ownership records. Robust concurrent event ownership and scheduling isolation remain upstream gaps. |

## 1. Independent VSpace ownership

### Evidence

- The logical object enum has page-table levels below the root (`L4H_OBJ_PT`, `L4H_OBJ_PD`, `L4H_OBJ_PDPT`) but no root PML4/VSpace object type (`include/l4h/guest.h:13-32`). The provider's x86 translation table likewise stops at `seL4_X86_PDPTObject` for ordinary process tables (`guest/provider/sys.c:25-45`), and `l4h_obj_bits()` gives sizes only through those existing types (`guest/provider/sys.c:66-107`).
- `L4H_SLOT_ASID_POOL` is marked reserved (`include/l4h/abi.h:67-70`), while the process VSpace pool is explicitly a CNode of preassigned ASID-bearing roots (`include/l4h/abi.h:139-141`).
- The host creates each pool root as a PML4, assigns an ASID in the host, and copies it into the guest's pool CNode (`host/l4h-vmmgr/src/guest.rs:1470-1483`). dom0 defaults to 64 such roots, capped at 256 (`host/l4h-vmmgr/src/guest.rs:80-81`, `host/l4h-vmmgr/src/main.rs:710-716`).
- The guest initializes its finite pool from `bootinfo.nr_vspaces` (`guest/linux/arch/l4h/kernel/vspace.c:1265-1281`). `l4h_vspace_get()` lends an empty pool entry and fails if lending it would leave fewer pool entries than vCPUs; the caller must delete its mappings before `l4h_vspace_put()` (`guest/linux/arch/l4h/kernel/vspace.c:897-938`).

### Closeable with existing exports?

Only for a **bounded** production model. A module can hold one or more borrowed roots exclusively for the lifetime of a foreign domain, and `dom0_vspaces` can be configured larger without changing code. This may be enough for a small fixed number of foreign domains. It is not independent dynamic VSpace ownership: capacity is finite, roots consume host-assigned ASIDs whether used or not, and creation/revocation policy is outside the module.

### Minimum upstream/provider change if dynamic ownership is required

The smallest conceptual change is not merely adding `L4H_OBJ_PML4`. A complete primitive must also assign an seL4 ASID. Options, in increasing capability delegation:

1. **Host/vmmgr-mediated VSpace allocation**: add a hypercall/control operation that creates a PML4, assigns an ASID, copies it into a guest-visible slot, and later revokes it. This keeps ASID policy in the host and is the strongest isolation boundary, but crosses the host/guest control API rather than only the guest/provider ABI.
2. **Provider-mediated VSpace create/free operation**: add a provider operation that retypes a PML4 from guest memory and assigns an ASID through a narrowly delegated ASID pool/control capability. This is smaller for module consumers but requires careful capability delegation and revocation accounting.
3. **Delegated ASID pool plus `L4H_OBJ_PML4`**: expose root retype and ASID assignment as separate primitive operations. This is the most flexible but largest security surface and easiest to misuse.

A purely operational alternative is to treat the existing pool as the intended bounded resource and require `dom0_vspaces >= vCPUs + foreign_domains + margin`. That avoids upstream change but does not close dynamic ownership.

### Risks and validation criterion

Risks include ASID exhaustion, leaked roots, use-after-revocation, interference with the Linux process-VSpace pool, and ambiguity over who revokes page tables before root deletion. A future validation lane must prove create/map/run/unmap/free for at least two independent foreign VSpaces, failure behavior at configured capacity, no Linux process-VSpace starvation, and repeated create/destroy without leaking object memory or ASIDs.

## 2. Scheduling, priority, and notification binding

### Evidence

- `l4h_tcb_sched()`, `l4h_tcb_bind_notification()`, and `l4h_sc_unbind()` are present in the guest/provider ABI declarations (`include/l4h/guest.h:131-150`), but the pinned export list in `arch/l4h/kernel/ksyms.c` omits them while exporting the user-run/register/FPU operations (`guest/linux/arch/l4h/kernel/ksyms.c:12-56`).
- `l4h_user_run()` requires the context fault endpoint for the current vCPU (`include/l4h/guest.h:235-240`) and internally binds the current vCPU's user scheduling context. The bind uses fixed `L4H_PRIO_USER` for both priority and maximum controlled priority, the vCPU kernel TCB as authority, and `v->sc_u` (`guest/provider/user.c:210-235`).
- `l4h_user_deschedule()` requires the context to hold the current vCPU's `SC_U` and unbinds exactly that scheduling context (`guest/provider/user.c:237-250`). `struct l4h_uctx` tracks `fault_ep_vcpu` and `sc_vcpu` (`include/l4h/guest.h:207-216`).
- The event preempt path immediately deschedules the foreign context so it cannot rerun whenever the kernel thread blocks (`guest/provider/user.c:332-359`).
- Object allocation/free are exported (`guest/linux/arch/l4h/kernel/caps.c:661-713`), so a module can allocate scheduling-context objects, but it cannot safely bind them with production policy through exported operations.

### Closeable with existing exports?

No for production scheduling/priority. Simply exporting `l4h_tcb_sched()`, `l4h_tcb_bind_notification()`, and `l4h_sc_unbind()` would expose primitives, but direct use can violate the ownership state machine embedded in `l4h_user_run()` (`sc_owner`, `sc_vcpu`, deschedule-before-register-write, and migration assumptions). It also would not define priority policy, budget/period safety, or starvation prevention relative to Linux users.

### Minimum upstream/provider change

The safest minimal direction is a provider-level scheduling operation integrated with `l4h_user_run()` invariants rather than raw exports alone. For example, extend `l4h_user_ext` or add an append-only operation that lets a supervisor request a validated priority/SC policy for a context while the provider still performs bind/unbind and migration bookkeeping. The operation should reject priorities outside the authority's permitted range, prevent a foreign context from exceeding Linux/user policy, and define rollback when binding fails.

A lower-level alternative is exporting the three existing operations with strict documentation that they must not be combined with `l4h_user_run()`-managed contexts. That is smaller upstream but creates two competing scheduling ownership models and is easier to misuse.

Notification binding is similarly part of the scheduling/TCB state. Production use needs an explicit contract for whether a foreign TCB may bind an additional notification, who owns its badge bits, and how unbinding happens during rollback.

### Risks and validation criterion

Risks include priority inversion, starvation of Linux or foreign threads, budget exhaustion loops, incorrect migration, double-binding `SC_U`, and a foreign thread retaining CPU after its supervisor is rolled back. Validation must cover priority/budget rejection, concurrent contexts on multiple vCPUs, rollback while running, migration or explicit pinning behavior, interrupt preemption under CPU caps, and no Linux scheduler regression.

## 3. Production-safe cross-vCPU interrupt/IPI semantics

### Evidence

- The ABI documents per-vCPU slot `L4H_VCPU_IPI` as a send-only notification badged `L4H_BADGE_IPI` (`include/l4h/abi.h:73-84`) and defines the badge values (`include/l4h/abi.h:205-217`).
- `l4h_send_ipi()` atomically ORs reason bits into `l4h_vcpus[cpu].ipi_pending` before signaling that slot (`guest/provider/events.c:190-196`). It is declared (`include/l4h/guest.h:492-493`) but not exported in `ksyms.c:12-56`.
- Linux uses the same mechanism for reschedule, call-function, irq-work, and stop IPIs (`guest/linux/arch/l4h/kernel/smp.c:76-107`).
- The provider treats any non-task notification badge as an event, records it in shared `ntfn_pending`, deschedules the foreign context, and drains coalesced notification state (`guest/provider/user.c:332-359`).
- #256 validated only a single reasonless probe signal against an actively running synthetic context. It did not validate production reason multiplexing or delivery when no foreign supervisor is positioned to consume the event.

### Closeable with existing exports?

Partly. `l4h_signal()` and `l4h_vcpus` are exported, and the IPI slot layout is present in the ABI header. A module can therefore cause a cross-vCPU preemption of an active foreign context, as the probe does. For a narrow production scheduler that only needs to preempt a currently running context and can consume the stop before Linux event delivery, this may be sufficient.

It is not sufficient as a general production IPI interface. Reason bits share one word with Linux IPIs; there is no upstream-assigned foreign bit range, no ownership rule for unknown badges in `ntfn_pending`, and no guarantee that an event remains attributed to the foreign domain if Linux event collection runs first. Minting a differently badged copy is technically possible with exported capability operations, but unknown bits still share the same notification word and can be dropped or misattributed by generic event collection.

### Minimum upstream/provider change

The smallest safe change is an explicit foreign-event contract, not just exporting `l4h_send_ipi()`. It should reserve foreign reason bits or provide a dedicated foreign notification/badge path, define memory ordering, define who consumes the bits, and specify behavior when Linux and foreign events coalesce. Exporting `l4h_send_ipi()` can be part of that contract, but only after the reason-bit allocation and ownership semantics are fixed.

A more robust alternative is a per-domain notification object plus a provider operation that targets it. That avoids collisions with Linux IPIs but requires the provider's user-run/event path to understand or preserve domain-owned notifications.

### Risks and validation criterion

Risks include lost wakeups, misattributed preemption, collision with reschedule/stop IPIs, uncontrolled cross-core noise, and events being consumed by the wrong owner. Validation must include simultaneous Linux IPI/device/timer traffic, repeated cross-vCPU preemption of active and inactive foreign contexts, no lost wakeup after coalescing, correct consumer attribution, and cleanup while an IPI is in flight.

## 4. Private or safely multiplexed timer ownership

### Evidence

- Each vCPU has exactly one `timer_deadline` field shared with the provider (`include/l4h/guest.h:152-165`).
- `l4h_timer_arm()` overwrites that field and invokes `seL4_TCB_SetTimer()` with `L4H_BADGE_TIMER` (`guest/provider/events.c:29-35`).
- The Linux clockevent programs and shuts down the same operation (`guest/linux/arch/l4h/kernel/time.c:83-103`). Provider event collection clears the shared deadline when the badge or time comparison says it expired (`guest/provider/events.c:56-84`).
- `l4h_wait_briefly()` also temporarily programs the same timer and then re-arms the saved deadline (`guest/provider/events.c:154-181`).
- #256 proved only a controlled save/overwrite/restore window. It did not establish a private timer or safe concurrent ownership.

### Closeable with existing exports?

No for production. A foreign module cannot own or virtualize the single deadline without racing the Linux clockevent and provider waits. Saving and restoring is valid only when the supervisor controls a short quiescent window and accepts that expiry ordering is not perfectly attributable.

### Minimum upstream/provider change

Add a multiplexed timer service in the provider: Linux clockevent, provider waits, and foreign-domain timers become separate clients of a deadline queue; only the earliest deadline is programmed into the underlying seL4 timer, and expiry is routed to the owning client. The API should support create/cancel/fire acknowledgment and rollback of all foreign timers.

An alternative is a dedicated helper TCB/notification timer per foreign domain, but that costs threads/scheduling contexts and still needs priority/rollback design. Merely exporting more of `seL4_TCB_SetTimer` would not solve single-deck ownership.

### Risks and validation criterion

Risks include dropped or duplicated clockevents, early/late foreign deadlines, starvation by frequent rearming, and rollback leaving a timer armed. Validation must run Linux timer activity concurrently, multiple foreign deadlines in and out of order, cancellation before and after expiry, rollback while armed, and long-running drift/ordering checks.

## 5. Rollback, concurrency, and object ownership for multiple foreign domains

### Evidence

- The provider exposes object allocation and free with accounting of chunks/slots (`guest/linux/arch/l4h/kernel/caps.c:661-713`), capability operations (`include/l4h/guest.h:47-56`), paging operations (`include/l4h/guest.h:64-96`), and user-context state/register operations (`include/l4h/guest.h:190-276`).
- The probe validated a rollback order for one synthetic context: suspend/deschedule the context before touching its memory objects, unmap/free frames before returning the borrowed VSpace, and only then destroy the remaining slots/objects and call `l4h_vspace_put()`. That is evidence for a single controlled context only.
- `l4h_user_run()` assumes the caller runs on the vCPU named by `fault_ep_vcpu` and coordinates scheduling through per-vCPU `SC_U` ownership (`include/l4h/guest.h:235-240`, `guest/provider/user.c:253-284`).
- Notification state is shared per vCPU memory, not a per-domain queue (`include/l4h/guest.h:161-165`, `guest/provider/user.c:332-359`).

### Closeable with existing exports?

Partly. A module can implement per-domain object registries, badged fault endpoints, locking, memory accounting, and rollback ordering with existing exports. Multiple domains are possible in a bounded prototype if they use bounded borrowed VSpaces and accept fixed-priority `SC_U` time-sharing.

It is not production-complete until the event, scheduling, VSpace, and timer ownership gaps above are resolved. In particular, shared notification memory is not a reliable per-domain ownership boundary, and fixed-priority scheduling does not provide isolation or fairness policy.

### Minimum upstream/provider change

No broad object-ownership redesign appears necessary for the first production iteration. The minimum upstream work is the combination of the narrower primitives above: explicit foreign event ownership, integrated scheduling policy, bounded or dynamic VSpace ownership, and multiplexed timers. Module-local rollback can then remain downstream.

### Risks and validation criterion

Risks include use-after-free of TCB/VSpace/frame caps, a fault arriving after rollback begins, one domain consuming another's event, cross-domain memory exhaustion, and deadlock from nested rollback. Validation must run concurrent domains on multiple vCPUs, inject forced failure at every rollback stage, repeat create/destroy cycles, verify object-memory accounting returns to baseline, and show Linux remains schedulable and responsive.

## Recommended sequencing

1. **Small runtime lane possible without upstream change:** bounded multi-VSpace/multi-domain object rollback using the existing finite pool, explicitly labeled non-production and capacity-limited. This would test module-local registries and rollback concurrency but must not claim independent VSpace ownership or production event/timer semantics.
2. **Upstream design lane before implementation:** choose the least-privileged interface for VSpace creation/ASID assignment, foreign event ownership, integrated scheduling policy, and timer multiplexing. These four should be designed together because their ownership and rollback rules interact.
3. **Only after that design is accepted:** implement the smallest upstream/provider change and validate it in the existing QEMU/L4H harness, with Linux stress/concurrency and rollback fault injection.

No lane in this assessment authorizes XNU integration or declares a stable machine ABI.

## Static validation

Run the evidence validator with:

```sh
tests/x86_64/test-l4h-production-primitives.sh
```

Expected output begins with `L4H_PRODUCTION_PRIMITIVES_PASS pin=69c0a8d24d2c0e6d830ff515b79f71c28baac9a9`. The validator checks that the pinned upstream object model, exports, scheduling ownership, shared timer, IPI, VSpace-pool, host ASID-assignment, and object rollback evidence still match this assessment; it does not build or run a foreign domain.
