# x86_64 L4H foreign-timer state storage decision

This is a conservative upstream-decision memo. It does not implement timer multiplexing and does not authorize a downstream overlay with provider-private writable state. The current foreign-event ownership overlay remains experimental and non-production.

## Constraint from the pinned provider

The pinned L4H provider is explicitly designed without provider-owned writable global state:

- `include/l4h/provider.h` says the provider is private to one guest, shared by its vCPUs, callbacks run on the calling guest's stack and capabilities, and “the provider has no writable global state”.
- `guest/provider/provider.lds` asserts that the `.forbidden` writable-data section is empty.
- `include/l4h/provider.h` also says shared layouts are fixed within provider version 1, even though unknown trailing operation slots are tolerated.

The existing single timer state is `struct l4h_vcpu.timer_deadline`: one absolute TSC deadline per vCPU. That is sufficient for the current Linux clockevent owner, but not for a queue containing Linux, provider-internal waits, and foreign timers.

The merged downstream foreign-event overlay already uses both reserved words in the existing event-page layout: word zero for foreign pending bits and word one for owner bytes. There is no free reserved word available for timer queue state. Reusing either word would corrupt the validated foreign-event experiment.

## Required upstream decision

Before implementing a multiplexed foreign timer, upstream must choose where its mutable state lives and how mismatched kernels/providers fail closed. “The provider owns a queue” is not an implementable decision by itself, because the provider may not own writable global storage.

The decision must define at least:

1. allocation owner and lifetime for the state;
2. whether state is per guest, per vCPU, per domain, or per timer handle;
3. synchronization and memory ordering across vCPUs;
4. rollback behavior for armed, expired, and cancelled timers;
5. version negotiation or exact-layout validation when kernel/provider builds differ;
6. fail-closed behavior when the required state storage is absent or malformed.

## Options

| Option | Assessment | Main cost or risk |
|---|---|---|
| Kernel-owned sidecar state | **Most direct upstream candidate.** The guest kernel already owns `l4h_vcpus[]` and boot-time provider setup, so it can allocate mutable per-vCPU or per-guest timer state outside fixed shared layouts. The provider would access it only through a new explicit contract. | Requires a provider ABI/version contract for discovery, lifetime, locking, and mismatch rejection. A hidden pointer or ad hoc downstream patch would recreate the same ambiguity. |
| New versioned shared layout | Structurally clean: upstream can add explicit timer-queue fields or a sidecar pointer to a versioned per-vCPU/per-guest layout and reject old/new mismatches. | Not append-only within provider version 1. Requires version negotiation or hard failure before the first provider call and careful migration of existing fixed-layout users. |
| Host/vmmgr-mediated timer service | Keeps the guest provider stateless and places quota/ownership authority outside the guest. This may fit long-term production isolation. | Adds IPC/control latency and a host lifecycle protocol. It does not by itself solve the existing Linux clockevent and provider wait users that already share `l4h_vcpu.timer_deadline` inside the guest. |
| Supervisor/module-owned state only | Foreign timer clients can keep their own request state in module memory. | Insufficient alone: the entity programming `seL4_TCB_SetTimer()` still needs a canonical earliest-deadline queue and synchronization. It cannot protect Linux or provider-internal timer users. |
| Defer implementation | **Correct downstream position until upstream chooses one of the above.** No timer multiplexing implementation is currently justified. | Leaves foreign timer multiplexing unavailable; documented experimental probes must not claim production timer ownership. |

## Recommended upstream direction

Prefer a **kernel-owned sidecar with explicit versioning/fail-closed validation** as the smallest coherent direction:

- keep provider code and its operation table immutable;
- keep `struct l4h_vcpu` byte-for-byte fixed in version 1;
- let the guest kernel allocate timer-mux state outside existing shared layouts;
- expose that state to the provider only through a new upstream-reviewed contract;
- reject operation before the first indirect provider call when kernel/provider capabilities or versions do not match;
- keep Linux as the highest-priority owner of its own deadlines, with foreign activity unable to delay the earliest Linux expiry.

A new versioned shared layout is an acceptable alternative if upstream prefers layout discovery over sidecar discovery. A host-mediated service may still be needed later for production quotas and cross-guest policy, but it should not be used to avoid defining the guest-local timer owner.

## Consequences for downstream work

Until upstream makes this decision, downstream work must not:

- add provider-private writable global queues or registries;
- append fields to `struct l4h_vcpu` or otherwise change shared-layout stride/size;
- consume either reserved event-page word already used by the foreign-event overlay;
- claim production timer multiplexing, stable ABI, capability security, scheduling ownership, VSpace ownership, XNU execution, or physical-host support.

Acceptable downstream work remains documentation, userspace models, negative validation, and review of upstream-design proposals that make state ownership explicit. Any implementation lane must first name the exact storage owner and fail-closed versioning rule it is validating.
