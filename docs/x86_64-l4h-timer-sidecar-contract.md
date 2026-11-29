# x86_64 L4H kernel-owned timer sidecar contract

Status: **interface-decision proposal only**. This document does not implement timer multiplexing, does not change provider/kernel ABI or shared layouts, does not authorize a downstream overlay, and does not claim a production interface, stable ABI, XNU execution, or physical-host support.

It refines the storage decision in `docs/x86_64-l4h-timer-state-storage-decision.md`: use kernel-owned mutable sidecar state while keeping provider code immutable and all version-1 shared layouts byte-for-byte fixed. The userspace model in `tests/x86_64/l4h-timer-mux-model.h` remains a semantic reference, not runtime evidence.

## Decision

Define an explicitly versioned **kernel-owned timer-mux sidecar** as the only canonical mutable state for multiplexing Linux clockevents, provider internal waits, and foreign deadlines on one vCPU timer.

The guest kernel owns allocation, lifetime, memory reclamation, and the sidecar pointer table. The provider may operate on that memory only through the negotiated contract; it must not allocate or own writable global state, hide a copy of the queue, or infer the sidecar address from a fixed shared-layout field.

The contract is experimental until upstream accepts it. It is not a module-facing production ABI.

## Ownership alternatives considered

| Ownership/discovery shape | Assessment |
|---|---|
| Kernel-owned per-vCPU sidecar table, discovered through an explicit upstream contract | **Recommended.** Matches the allocation authority that already owns `l4h_vcpus[]`; avoids writable provider globals and preserves fixed shared-layout stride. Requires exact versioning and fail-closed negotiation. |
| Provider-owned writable globals | Rejected for this pin: the provider architecture explicitly forbids writable global state, and `provider.lds` asserts the forbidden writable section is empty. |
| Append fields to `struct l4h_vcpu` or event-page reserved words | Rejected for version 1: shared layouts are fixed, and both existing event-page reserved words are already consumed by the experimental foreign-event overlay. |
| Host/vmmgr-owned timer queue | Possible later for production quota/policy isolation, but too large for the first guest-local contract and does not remove the need to coordinate the existing Linux/provider timer users inside the guest. |
| Module-owned queue | Rejected as canonical state: the entity programming `seL4_TCB_SetTimer()` must serialize Linux, provider waits, and all foreign clients. A module cannot own that invariant alone. |

## Concrete state ownership and lifetime

The sidecar is conceptually per vCPU:

```text
kernel-owned immutable-after-registration pointer table:
  vcpu index -> struct l4h_timer_mux_sidecar *

kernel-owned mutable sidecar:
  magic, abi_version, header_bytes, capability flags
  serialization/lock state
  current monotonic time sample or clock-interface state
  fixed client slots for Linux/provider-wait/foreign clients
  per-slot state, deadline, generation, owner/domain token
  currently programmed earliest deadline/generation
  rollback/drain state
```

The exact byte layout is intentionally **not** frozen here. Upstream must freeze it in a versioned header before implementation. The pointer table may be immutable after boot registration, but the pointed-to state is mutable only under the synchronization rules below.

Lifetime rules:

1. the kernel allocates and zeroes one sidecar for each vCPU before enabling any multiplexed timer operation;
2. registration must complete before the first provider call that can arm, cancel, collect, or observe multiplexed timer state;
3. foreign timer creation fails closed when its target vCPU has no validated sidecar;
4. provider waits and Linux clockevents may continue through the legacy single-deadline path only when the negotiated contract explicitly selects that compatibility mode;
5. sidecar memory remains valid while any provider call can execute on that vCPU;
6. destruction requires quiescence of the vCPU provider path, cancellation/drain of foreign timers, preservation or handoff of Linux clockevent state, and removal of the pointer-table entry before memory reclamation;
7. no live provider/kernel replacement or live ABI upgrade is implied. Upgrade/rollback is a boot-time decision.

## Discovery and versioning contract

The contract needs one upstream-owned discovery mechanism. Two acceptable shapes are:

- an append-only provider operation that registers or validates the kernel-owned sidecar table before use; or
- an upstream-defined kernel/provider symbol or boot registration structure whose presence, version, and size are validated before first use.

A hidden downstream patch that depends on symbol layout, linker order, or trailing provider slots without validation is not acceptable.

The negotiated header must carry at least:

```text
magic
abi_version
header_bytes
sidecar_bytes
feature_flags
max_clients
client_slot_bytes
```

Rules:

- exact `abi_version` match is required for the first implementation; no partial compatibility is inferred;
- `header_bytes` and `sidecar_bytes` must cover every field the implementation accesses;
- unknown feature bits are rejected, not ignored, unless upstream explicitly marks them optional;
- client count/slot size mismatch rejects the sidecar;
- missing magic, wrong version, truncated layout, absent registration, or unsupported feature set makes multiplexed timer operations fail closed;
- old kernels must not accidentally use a new provider's timer-mux operations merely because unknown trailing provider operation slots are tolerated;
- new kernels must detect an old provider that lacks the contract before exposing foreign timer operations.

A provider that does not implement the negotiation/discovery contract cannot participate in negotiation. When the kernel detects that absence, it must select an explicit **legacy-only compatibility mode**: do not register or use a sidecar, do not expose foreign timer operations, do not invoke missing timer-mux operations, and use the existing single-deadline Linux/provider ABI only as the legacy contract already defines it. This is a deliberate compatibility decision, not silent acceptance of foreign timers on the legacy variable.

Compatibility outcome matrix:

| Kernel | Provider | Required result |
|---|---|---|
| No timer-mux contract | No timer-mux contract | Legacy single-deadline behavior only; no foreign timers. |
| No timer-mux contract | Contract present | Provider/registration validation fails before multiplexed operations; legacy Linux timer behavior may continue only if upstream defines it as compatible. |
| Contract present | No timer-mux contract | Kernel disables foreign timer operations and never invokes missing provider operations. |
| Contract present, exact same version | Contract present, exact same version | Experimental multiplexing may be enabled after registration validation. |
| Any version/layout mismatch | Any version/layout mismatch | Fail closed: no multiplexed arming, collection, or foreign timer creation. |

“Fail closed” applies to multiplexed timer operation. It does not require breaking the already validated legacy Linux clockevent path unless upstream decides the new provider is inseparable from the new contract. That choice must be explicit in the upstream implementation review.

## Reference validity for remote callers

A remote supervisor must never cache or dereference a sidecar pointer whose lifetime can end concurrently. For the first version, prefer boot-time registration with entries immutable for the lifetime of the provider instance: lookup of the kernel-owned pointer table cannot race removal because removal is impossible until after all provider execution on that vCPU is quiesced.

If upstream later permits dynamic registration, the contract must instead define an acquire/lease or refcount operation with release/acquire ordering, no pointer reuse while any lease exists, and destruction waiting for active references to drain. Serializing the timer queue alone is insufficient: validity must begin before the pointer-table lookup and cover the entire operation.

## Synchronization and atomicity

Each sidecar is a per-vCPU serialization domain. Mutations of client slots, cancellation state, expiry acknowledgement, and the currently programmed earliest deadline must be atomic as one logical queue update.

Required properties:

1. one vCPU has exactly one canonical timer-mux sidecar;
2. all arming, cancellation, acknowledgement, expiration scanning, and reprogramming decisions for that vCPU are serialized;
3. a remote supervisor may request an operation for a target vCPU only through the contract's synchronization primitive; it must not write slots locklessly;
4. the atomic update unit includes reading time, updating client state, selecting the earliest armed deadline, deciding the value programmed into the underlying timer, and applying that program operation in the same serialization order;
5. two concurrent queue updates must not allow an older or stale earliest-deadline program operation to overwrite the program operation selected by the later queue update;
6. expiry acknowledgement is generation-checked; stale wake badges may wake the provider but must not acknowledge or cancel a newer generation;
7. cancellation at or after the deadline reports `expired`, not successful cancellation;
8. delayed wakes do not lose expiries: every due armed slot becomes pending for its owner until acknowledgement;
9. foreign activity cannot delete, overwrite, or delay the Linux client's slot; the earliest overall deadline may be foreign, but Linux expiry remains due at its original TSC deadline;
10. rollback/drain is serialized with arming so a timer cannot re-arm after destruction begins;
11. memory ordering must make slot/generation state visible before any notification or event bit that reports it.

The exact locking primitive is an upstream implementation choice, but it must be correct when called across vCPUs and when a timer notification preempts foreign execution. A simple downstream atomic-word emulation is insufficient if independent operations can interleave queue state and hardware programming.

## Timer semantics carried from the userspace model

The implementation contract should preserve the semantics already encoded in `tests/x86_64/l4h-timer-mux-model.h`:

- fixed clients per vCPU for the fixture lifetime;
- one active generation per client;
- re-arming the identical active generation/deadline is idempotent;
- arming a new generation requires an idle slot and a generation newer than the last accepted one;
- cancellation at the deadline owes expiry;
- one delayed wake after several deadlines keeps every due generation pending;
- stale badges do not make a future deadline due;
- `next` is zero only when no armed slot remains.

The current legacy Linux path can replace its outstanding deadline directly, while the simple userspace model rejects a different deadline in an occupied slot. The implementation contract must reconcile that gap with an explicit atomic replace operation (or an equivalently atomic cancel-and-rearm unit). Replacement is valid only for the owning client, only while the old generation is armed and not expired, and must atomically retire the old armed generation, install the newer generation/deadline, and recalculate the programmed earliest deadline. If the sampled time already reaches the old deadline, replacement reports expiry instead of discarding it. Foreign clients may use the same rule, but rollback/drain removal takes precedence over replacement.

The userspace model is serialized and uses a non-wrapping simulated TSC. It does not prove cross-vCPU locking, interrupt masking, clock drift, notification delivery, or provider/kernel mismatch behavior; those are runtime-validation requirements for any future implementation lane.

## Rollback and failure handling

Rollback of foreign timer clients must occur before sidecar reclamation:

```text
stop new foreign timer creation/arming
cancel or mark expired all armed foreign generations
attribute and drain pending expiries to their owners
prevent re-arming while drains are in progress
remove foreign slots from earliest-deadline selection
preserve/reprogram the still-valid Linux/provider deadline
unregister the sidecar only after no provider operation can reference it
```

Failure injection required in a future implementation:

- allocation failure for sidecar or client state;
- absent/invalid registration;
- version/layout mismatch;
- foreign arm while rollback is active;
- cancel before/after expiry and after a newer generation is armed;
- wake delayed past several deadlines;
- stale notification after cancellation and re-arm;
- target-vCPU operation racing a remote owner;
- two concurrent queue updates racing the underlying timer program operation, including proof that the effective program order cannot contradict queue-update order;
- destruction while a foreign signal is pending.

Every mismatch must be deterministic. There must be no silent fallback in which foreign timers appear accepted but are serviced by the legacy single-deadline variable.

## Impact on the userspace timer-mux model

No model change is required for this decision. The model already represents the correct client semantics for one serialized vCPU. If upstream accepts this contract, a later implementation lane may extend the fixture, not production code, with cases for:

- explicit contract-version negotiation outcomes;
- cross-vCPU serialized operations;
- rollback while armed;
- sidecar absence/mismatch;
- Linux deadline preservation under foreign earliest deadlines.

Those extensions remain validation fixtures. They must not be represented as runtime ABI evidence.

## Conservative boundary

Accepting this document would only choose the design direction for upstream review. It would not authorize:

- timer multiplexing implementation;
- provider-private writable global state;
- changes to `struct l4h_vcpu`, event-page words, or other fixed shared layouts;
- a stable module ABI or capability-security claim;
- scheduling, VSpace, XNU, KVM, physical-host, or production claims.

A follow-up implementation lane still needs explicit upstream acceptance of the exact layout, discovery operation, synchronization primitive, error namespace, and validation plan.
