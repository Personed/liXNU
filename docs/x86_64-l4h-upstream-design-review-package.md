# x86_64 L4H upstream design-review package

## Status and scope

This is a docs-only upstream-facing package for design review in `losfair/l4h`. Package status: draft for design review, revision 1, dated 2026-11-29. It is derived from liXNU `main` after the validation-only execution-ownership hardening lane and pinned upstream evidence at `losfair/l4h` commit `69c0a8d24d2c0e6d830ff515b79f71c28baac9a9`.

This package authorizes no implementation upstream, no provider/host/kernel change, no stable ABI, no XNU execution, no production use, and no physical Intel/AMD support claim. It is a request-for-design-review draft, not a patch series and not a request to merge implementation. The design text was externally submitted only after separate explicit owner approval; that submission is recorded below. This document does not authorize public replies, additional submissions, or implementation.

Recommended destination, based on the 2026-11-29 readiness snapshot below: a **new GitHub design issue** in `losfair/l4h`, modeled after existing upstream design issues such as the pluggable-network design issue. GitHub Discussions was observed disabled on that date. A draft pull request containing only a design document is a secondary option only if upstream maintainers prefer document review in PR form. The package should not be posted as an implementation PR.

## How to use this package

The section titled **Upstream-facing draft (copyable text)** is the source text that was copied into the upstream design issue with only the formatting adjustments recorded below. It is self-contained: upstream reviewers should not need to read liXNU pull-request history to understand the request. Everything from **LiXNU-local submission readiness snapshot** onward is local coordination material and is not part of the upstream submission.

## Upstream-facing draft (copyable text)

### Title

Design: dynamic foreign-domain VSpace/ASID leases and ownership boundaries

### Status

Draft for design review, revision 1, 2026-11-29. No implementation is included or requested. The numeric operation assignments, public ABI status, revocation mode, and root-capability exposure are intentionally unresolved pending upstream feedback.

### Evidence and review posture

No upstream implementation exists in this request. Downstream validation-only experiments exercise bounded mechanics and are summarized below, but they are not production evidence and are not a substitute for upstream design acceptance. The requested review posture is design-first: decide ownership, transport, state, capacity, and rollback semantics before any implementation.

### Problem and objective

L4H currently gives a Linux guest a finite set of process VSpaces for normal Linux execution. Downstream experiments can borrow those VSpaces for bounded synthetic foreign domains, but that finite pool is not dynamic foreign-domain capacity and must not become a production mechanism. The design goal is an upstream-owned host/vmmgr interface that can create, inspect, revoke, and release independent ASID-bearing foreign-domain VSpace leases without delegating ASID-pool ownership or raw host authority to the guest.

The immediate question is narrow: whether upstream wants a dynamic VSpace/ASID lease interface, and if so which transport, state machine, revocation semantics, capacity accounting, and capability-exposure model it should use. Scheduling, notifications, fault endpoints, and timer multiplexing are dependencies and later design topics; they are not being bundled into one diffuse implementation request.

### Non-goals of this request

This request does not ask upstream to:

- merge an implementation before the design is accepted;
- freeze a stable/public ABI;
- expose raw scheduling primitives, ASID pools, or host capabilities to guest supervisors;
- treat `/dev/l4hctl` userspace or an ioctl helper as the kernel ownership boundary;
- execute XNU, support macOS, or make a production/physical-host claim;
- decide the full timer multiplexing design in this thread;
- implement provider mediation for every downstream execution operation before VSpace ownership is decided.

### Relationship to existing upstream design issues

This request is adjacent to, but does not reopen, three existing upstream design discussions:

- [`losfair/l4h#200`](https://github.com/losfair/l4h/issues/200), “Design: macOS (vma2) guests on aarch64 l4h without EL2 — unmodified XNU at EL0 with a trap-and-emulate monitor”, explored unmodified aarch64 XNU execution under a monitor. The issue is closed with GitHub state `completed`; that state is not an upstream endorsement of every part of the design. This request does not claim that design, x86_64 XNU execution, or macOS support.
- [`losfair/l4h#201`](https://github.com/losfair/l4h/issues/201), “Design: XNU as a rump kernel inside Linux — a macOS personality for arm64 Linux (and l4h guests)”, reported an M1 proof of concept in which source-built aarch64 XNU code executed inside a stock Linux kernel. The issue is closed with GitHub state `completed`; that state is not an upstream endorsement, does not imply x86_64 support, and does not validate this proposal. This request is not a continuation or acceptance claim for that design; it asks only about x86_64 foreign-domain resource ownership primitives that a Linux guest/provider would need if upstream chooses to support that class of mediated execution.
- [`losfair/l4h#134`](https://github.com/losfair/l4h/issues/134), “Design: pluggable network drivers outside the TCB (Ethernet + PCIe Wi-Fi)”, is technically unrelated but is the exact upstream style precedent used here: a draft with explicit status/revision, a narrow problem statement, explicit progress/evidence boundaries, numbered design decisions, and review before implementation.

The relationship is therefore contextual and stylistic. In particular, `completed` in #200/#201 is only the GitHub issue state observed at preparation time, not evidence that upstream endorses this x86_64 VSpace/ASID proposal or any XNU production path.

### Pinned transport facts that shape the proposal

At upstream commit `69c0a8d24d2c0e6d830ff515b79f71c28baac9a9`, the dom0 control device is one 4 KiB page. `struct l4h_ctl_req` starts at offset 0, `struct l4h_ctl_resp` at `L4H_CTL_RESP_OFF` (2048), `struct l4h_ctl_sync` at `L4H_CTL_SYNC_OFF` (2040), and `L4H_CTL_TAKEN_OFF` is 4088. The guest increments `seq`, signals the kick notification, and waits for `done == seq`. The host writes `taken` after consuming request/data state. Some requests can remain unresolved while a newer request replaces them. Bulk bytes use the host-owned control data area, never arbitrary dom0 RAM. `L4H_CTL_VERSION` is 3; unknown operations return `-ENOSYS`, and version changes are needed only when existing meanings/layouts change.

Those facts imply that lease operations need exact little-endian fixed fields, bounded payload sizes, explicit completion ordering in terms of `seq`/`taken`/`done`, and a defined answer for replacement/cancellation. If the shared control page cannot provide those guarantees, upstream should choose an alternate transport rather than letting downstream infer unsafe behavior.

### Proposed ownership split

The proposal has two layers:

1. **Upstream host/vmmgr interface**: owns ASID-bearing root allocation, capacity accounting, revoke/release authority, control-transport ordering, and the decision whether a root capability ever leaves host ownership.
2. **Guest/provider wrapper**: a kernel-mediated consumer inside the guest/provider. It serializes control transport use and exposes only opaque lease handles to the downstream supervisor. Userspace `/dev/l4hctl` access may exist as a frontend, but it is not the ownership boundary.

The lease handle visible to the downstream supervisor is opaque:

```text
{lease_id, generation, owner_token, revoke_token, quota_class}
```

`owner_token` and `revoke_token` are host-generated nonzero full 64-bit generation-checked cooperative ownership tokens. They are not security against a malicious guest kernel and do not replace capability enforcement. The raw ASID-bearing root capability and ASID allocation policy remain host/vmmgr-owned unless upstream deliberately chooses a provider-private root-copy design.

### Required control-transport ownership

The shared control page needs a single kernel-mediated transport owner before lease traffic is safe:

1. only the provider/control-transport component writes the control page, advances `seq`, signals kick, and waits for `done`;
2. `/dev/l4hctl` userspace becomes a frontend to that owner rather than an independent writer;
3. lease operations are non-replaceable once written and must reach a terminal result: success, bounded failure, bounded timeout reported by the host, or explicit host cancellation; if the host never publishes `done`, that absence is a transport-fatal upstream defect, not a terminal result. The provider must fail closed, must not reuse the `seq`, and must not treat the missing response as permission to retry or clean up independently;
4. legacy operations must be classified as safely replaceable or made terminally completing before lease traffic is enabled;
5. mutating lease operations (`CREATE`, `REVOKE`, `RELEASE`) are not caller-cancellable after submission; a waiter may be interrupted locally, but the provider lease registry still consumes the terminal response and owns cleanup;
6. non-mutating `INFO`/`INSPECT` waits may be locally canceled because their late responses transfer no resource ownership;
7. queueing must prevent starvation and report backpressure rather than silently dropping lease traffic.

If upstream does not accept this model, the open question is which alternate transport provides equivalent global ordering and terminal-completion semantics.

### Proposed operation set

Exact numeric operation values are intentionally upstream-assigned. Unknown operations must return `-ENOSYS` before interpreting arguments. All integer fields are little-endian; reserved fields are zero.

#### `VSPACE_LEASE_INFO` — capability discovery

Request fields:

| Field | Meaning |
|---|---|
| `args[0]` | requested interface minor, initially 1 |
| `args[1]` | guest/vendor feature bitmask being queried; 0 for baseline |
| `args[2..5]` | zero, reserved |

Successful response fields:

| Field | Meaning |
|---|---|
| `vals[0]` | supported interface minor |
| `vals[1]` | upstream feature bitmask: dynamic-create, revoke-sync, revoke-hierarchical, root-copy, host-mediated-map, cancellation, completion-progress |
| `vals[2]` | total dynamic ASID-bearing root capacity visible to this guest |
| `vals[3]` | currently available capacity |
| `vals[4]` | per-guest maximum simultaneous leases |
| `vals[5]` | maximum lease payload bytes supported in `data` |
| `data[0..]` | capability record: ASID accounting classes if exposed, minimum Linux reserve, alignment, maximum quota-class count, and supported quota classes |

`INFO` is mandatory before any other lease operation. Absence of dynamic-create support must fail closed.

#### `VSPACE_LEASE_CREATE` — reserve/create a lease

Request fields:

| Field | Meaning |
|---|---|
| `args[0]` | nonzero upstream-defined quota class |
| `args[1]` | maximum frames or bytes, aligned to the advertised quantum |
| `args[2]` | maximum simultaneous mappings |
| `args[3]` | maximum page-table objects beneath the root |
| `args[4]` | requested owner/domain identifier, nonzero but not security authority |
| `args[5]` | flags: allow-hierarchical-revoke, require-root-copy, require-host-mediated-map, no-reuse-during-boot, remaining bits zero |
| `data[0..]` | optional length-prefixed, versioned little-endian create extension record |

Successful response fields:

| Field | Meaning |
|---|---|
| `vals[0]` | nonzero `lease_id` within the guest/host epoch |
| `vals[1]` | nonzero `generation`; `(lease_id,generation)` is not reused within the host epoch |
| `vals[2]` | full 64-bit `owner_token` |
| `vals[3]` | full 64-bit `revoke_token` |
| `vals[4]` | state, initially `RESERVED` |
| `vals[5]` | inline payload size, exactly 80 for interface minor 1 |
| `data[0..79]` | `l4h_vspace_lease_create_resp_v1` payload |

The fixed `vals` deliberately carry identifiers and cleanup tokens outside the versioned payload. If fixed values are valid but payload validation fails, the provider can still use fixed-format `REVOKE` and `RELEASE` cleanup. If fixed values are malformed or cleanup fails, the interface is not implementation-ready and the client must fail closed.

Version-1 payload layout, all little-endian:

| Offset | Type | Meaning |
|---:|---|---|
| 0 | `u16` | payload layout version, exactly 1 |
| 2 | `u16` | payload size in bytes, exactly 80 |
| 4 | `u32` | payload flags; bit 0 root metadata present, bit 1 hierarchical revoke granted, other bits zero |
| 8 | `u64` | granted frame/byte capacity |
| 16 | `u64` | granted simultaneous mapping capacity |
| 24 | `u64` | granted page-table object capacity |
| 32 | `u64` | host lease epoch used for reuse diagnostics |
| 40 | `u64` | root reference kind: 0 host-mediated/no root copy, 1 provider-private root copy authorized, 2 upstream extension; other values invalid |
| 48 | `u64` | opaque provider-private root reference when kind 1 is granted, otherwise zero; never a userspace or foreign-domain authority handle |
| 56 | `u64` | granted quota class echo |
| 64 | `u64` | upstream extension offset within inline data, or zero |
| 72 | `u64` | upstream extension length in bytes, or zero |

A host that does not implement this exact layout must not return success for interface minor 1. Create is all-or-none: failure after allocation but before response must be rolled back by vmmgr before `done`. Expected errors include `-ENOSPC` for capacity exhaustion, `-EINVAL` for malformed alignment/range/class, `-EPERM` for policy denial, and `-ENOSYS` for missing support.

#### `VSPACE_LEASE_INSPECT` — read-only inspection

Request fields:

| Field | Meaning |
|---|---|
| `args[0]` | `lease_id` |
| `args[1]` | `generation` |
| `args[2]` | full 64-bit `owner_token` |
| `args[3..5]` | zero/reserved |

Response fields:

| Field | Meaning |
|---|---|
| `vals[0]` | exact state |
| `vals[1]` | generation actually held by host |
| `vals[2]` | active mappings |
| `vals[3]` | frames/bytes consumed |
| `vals[4]` | page-table objects consumed |
| `vals[5]` | error/provenance code |
| `data[0..]` | teardown stage, revocation epoch, owner/domain identifier, quota counters, ASID accounting class, and empty/quiesced diagnostics |

A stale generation must not inspect or mutate the successor lease. Inspect must not expose raw root capability bits unless upstream explicitly authorizes that exposure.

#### `VSPACE_LEASE_REVOKE` — withdraw authority

Request fields:

| Field | Meaning |
|---|---|
| `args[0]` | `lease_id` |
| `args[1]` | `generation` |
| `args[2]` | full 64-bit `revoke_token` |
| `args[3]` | full 64-bit `owner_token` |
| `args[4]` | revocation mode: synchronous-empty-only or hierarchical-verified, intersected with discovered support |
| `args[5]` | bits 0..15 timeout/ordering class, bits 16..47 revocation attempt number starting at 1, bits 48..63 zero |

Response fields:

| Field | Meaning |
|---|---|
| `vals[0]` | resulting state |
| `vals[1]` | revocation epoch |
| `vals[2]` | mappings withdrawn, if countable |
| `vals[3]` | page-table objects withdrawn, if countable |
| `vals[4]` | completion class: synchronous-complete, deferred-terminal, failed-nonempty, failed-timeout |
| `vals[5]` | error/provenance code |

Revocation is idempotent only for an exact repeated `(lease_id,generation,revoke_token,attempt)`. A failed revocation is retried with the same tokens and the next monotonically increasing attempt number after the provider repairs the cause. The host must reject zero, non-monotonic, or concurrent attempts without mutation. Revoking authority is not proof that execution stopped or memory is unreachable; quiescence and memory-unreachability proofs remain provider responsibilities before release.

#### `VSPACE_LEASE_RELEASE` — final destruction and accounting release

Request fields:

| Field | Meaning |
|---|---|
| `args[0]` | `lease_id` |
| `args[1]` | `generation` |
| `args[2]` | full 64-bit `owner_token` |
| `args[3]` | full 64-bit `revoke_token` |
| `args[4]` | expected terminal revocation epoch |
| `args[5]` | zero/reserved |

Response fields:

| Field | Meaning |
|---|---|
| `vals[0]` | state, `RELEASED` on success |
| `vals[1]` | final generation |
| `vals[2]` | frames/bytes still charged, zero required |
| `vals[3]` | mappings still charged, zero required |
| `vals[4]` | page-table objects still charged, zero required |
| `vals[5]` | ASID/root objects released, normally one |

Release is exactly-once for a generation and succeeds only after revocation, execution quiescence, memory withdrawal, and zero accounting. Underlying resources may be reused only under a fresh generation.

### Host state machine and capacity accounting

The host-visible resource state machine is intentionally narrow:

```text
ABSENT -> RESERVED -> REVOKING -> REVOKED -> RELEASING -> RELEASED
RESERVED -> FAILED -> REVOKING
REVOKING -> FAILED -> REVOKING
```

`RESERVED` means capacity/accounting exists but does not imply downstream execution authority. The `REVOKING -> FAILED -> REVOKING` transition is the retry path for a failed revocation attempt; each retry uses the next monotonically increasing attempt number after the provider repairs the reported cause. `REVOKING` is terminal-directed; new memory or execution operations fail closed. `REVOKED` means authority is withdrawn but accounting/root destruction may be incomplete. `FAILED` is a diagnostic state after host-side partial failure and must proceed toward revocation. `CONFIGURED` and `ACTIVE` are provider-local execution states, not host facts in this interface. If upstream later adds host-mediated map/configure/enter operations, upstream must extend this state machine explicitly.

Capacity accounting must be independent of the finite Linux process-VSpace pool:

- normal Linux execution keeps at least one usable process VSpace per vCPU plus upstream-required slack;
- dom0/vmmgr owns ASID pools; ASID allocation authority is not delegated to the guest;
- each dynamic lease consumes one ASID-bearing root plus explicit quotas for frames/mappings/page-table objects;
- quotas are per guest and quota class;
- reuse is allowed only after `RELEASED` and only under a fresh generation;
- accounting must survive partial create/revoke failure without leaking root, ASID, frame, page-table, capability, or slot charges.

### Control-page ordering

Every operation uses the existing acquire/release ordering model:

1. the transport owner writes request/payload, release-stores the next `seq`, and signals kick;
2. the host acquires `seq`, copies request/payload, and writes `taken`;
3. the host performs or defers the operation;
4. the host writes the terminal response and release-stores `done = seq`;
5. the guest acquires `done` before reading the response.

Lease requests never use arbitrary dom0 RAM. Small extension records use bounded inline data; future bulk extensions require explicit host-owned data-area rules. Unaligned sizes/capacities fail before mutation.

### Explicit upstream design questions

Upstream feedback is specifically requested on these decisions:

1. Should dynamic foreign-domain VSpace leases exist at all in L4H, or should foreign-domain ownership use a different upstream object model?
2. Are the semantic operations `INFO`, `CREATE`, `INSPECT`, `REVOKE`, and `RELEASE` sufficient as a first interface, or must host-mediated map/unmap/protect/flush be included before acceptance?
3. Should lease traffic use the shared control page after adding a single kernel-mediated transport owner, or should upstream define a separate transport/channel?
4. Are non-replacement and terminal-completion semantics acceptable for mutating lease operations? If not, what cancellation/completion model is authoritative?
5. Should revocation be synchronous-empty-only, hierarchical-verified, or both? If hierarchical revoke exists, what proof and progress model is authoritative?
6. Should the raw root capability always remain host-private, be copied into provider-private guest capability space, or remain hidden because memory operations are host-mediated?
7. Who owns rollback for every partial failure in create/revoke/release and any future host-mediated memory operation?
8. What exact ASID reserve, per-guest quota, capacity-exposure, and reuse rules should be required?
9. Should exact operation numbers, quota-class values, payload layout v1, and extension-record versioning be accepted as proposed or modified before implementation?
10. Is this intended to remain experimental/internal, or is there any path toward a stable/public ABI? The downstream assumption is experimental until upstream says otherwise.
11. How should deferred completion remain attached to the original `seq`, how is progress inspected, and what happens if the whole dom0 instance exits or reboots during a long operation?
12. What is the intended relationship between this interface and future execution scheduling, foreign events, fault endpoints, and timer multiplexing ownership?

### Execution/event/fault/timer dependencies, deliberately separated

The VSpace/ASID lease interface is not sufficient for production foreign-domain execution. The future provider also needs design decisions in separate follow-up areas:

- **Scheduling ownership**: provider-mediated TCB/scheduling-context/vCPU binding, priority/budget policy, activation/deactivation, migration or explicit no-migration, and rollback when scheduling objects remain attached.
- **Foreign-event ownership**: attributed badges/bits, distinction from Linux scheduler IPIs, queue/overflow/loss semantics, inactive-domain wakeup, cross-vCPU interruption, cleanup/drain, and capacity ownership.
- **Fault-endpoint ownership**: endpoint/reply lifecycle, badges, repairable versus fatal stops, register/FPU synchronization, timeout/cancellation, late-fault drain, and cleanup without losing an outstanding fault.
- **Timer multiplexing**: ownership of foreign timer state, cancellation/ack semantics, earliest-deadline programming, drift accounting, and interaction with shared per-vCPU timer ownership.

These dependencies constrain the lease lifecycle because memory revoke/release must not happen before execution quiescence, event drain, fault drain, callback completion, and timer cancellation. They should not turn this VSpace/ASID design review into a single unfocused request. This submission asks upstream first to decide the VSpace/ASID ownership interface and to identify which execution interfaces must be reviewed next.

### Downstream validation-only evidence and limitations

liXNU, the downstream Linux-hosted XNU compatibility project that produced this validation harness, has validated bounded mechanics using the pinned upstream tree and currently exported primitives. This evidence is validation-only and does not prove production ownership.

Validated mechanics include:

- bounded borrowed-VSpace lease lifecycle, memory operations, inspection, generation/token negatives, repeated create/destroy, capacity exhaustion/recovery, and two independent domains;
- repairable page-fault handling with post-fault markers and fatal exception behavior that does not stop Linux;
- preempted cancellation, rollback injection, concurrency across independent domains, cross-vCPU foreign preemption, and foreign-event ownership negatives;
- aggregate activation rollback and multi-context quorum in a test-harness controller;
- inactive foreign-event retention/coalescing and exactly-once later owner collection in the finite harness representation;
- cancellation/destroy ordering while a synthetic hostcall callback still uses domain memory;
- cancellation/destroy with an outstanding controlled fatal fault after preemption;
- serialized concurrent stop/resume/destroy with exactly-one destroy and no lease/frame residue in the harness.

Pinned QEMU/L4H evidence used upstream commit `69c0a8d24d2c0e6d830ff515b79f71c28baac9a9`, Linux `6.18.65-l4h`, the upstream `xapic-nopcid` variant, QEMU TCG, and three dom0 vCPUs. Passing markers included `L4H_REAL_RUNTIME_PROBE_PASS`, `FDRT: lease memory ops PASS`, `FDRT: multi-domain PASS`, `FDRT: aggregate multi-context quorum PASS`, `FDRT: inactive foreign retention/coalescing PASS`, `FDRT: hostcall cancel callback-before-cleanup PASS`, `FDRT: queued fault cancel/destroy PASS`, and `FDRT: concurrent stop/resume/destroy PASS`.

Important limitations:

- finite borrowed Linux process VSpaces are not dynamic production capacity;
- finite foreign notification bits and cooperative owner bytes are not secure production event ownership;
- the inactive-event experiment does not provide production inactive-domain wakeup;
- the aggregate/quorum experiment is not a production multi-context scheduler;
- synthetic hostcall callbacks are not a production hostcall ABI;
- controlled fatal-fault cleanup is not proof of every late-fault race;
- serialized lifecycle operations in the harness are not production concurrent scheduling;
- shared per-vCPU timer behavior is not foreign timer multiplexing;
- no XNU execution, stable ABI, production readiness, or physical-host support is established.

### Minimum acceptance criteria before implementation

Before implementation starts, upstream review should provide at least:

1. assigned operation numbers or an explicit alternate transport, preserving unknown-operation `-ENOSYS` behavior;
2. acceptance or deliberate modification of interface minor 1 payload layouts, little-endian encoding, token representation, and extension-record versioning;
3. acceptance of the single kernel-mediated control transport owner plus non-replacement/terminal-completion semantics, or an alternate transport with equivalent ordering;
4. explicit revoke mode, completion class, progress model, retry semantics, and failure ownership;
5. explicit root-capability privacy/copying decision;
6. capacity/accounting rules proving the Linux per-vCPU reserve and per-guest quotas;
7. rollback ownership for every partial failure;
8. experimental/stable ABI status, with experimental as the default;
9. confirmation of how lease operations interact with future scheduling/event/fault/timer ownership areas.

### Required evidence for any later implementation

A future implementation should not be accepted without pinned QEMU/L4H evidence for:

- capability discovery positive and unknown-operation `-ENOSYS` negative;
- create/inspect/revoke/release positive for two independent foreign domains;
- capacity exhaustion after preserving the Linux per-vCPU reserve, without starving normal processes;
- stale generation, wrong owner token, wrong revoke token, double revoke, double release, use-after-revoke, and use-after-release negatives without mutation;
- repeated create/revoke/release cycles without root/ASID/frame/page-table/capability/slot leaks;
- no reuse of `(lease_id,generation)` within a host epoch;
- revocation while execution is active, proving no runnable foreign context or reachable memory remains;
- completion ordering around `seq`, `taken`, and `done`, including deferred completion and coexistence with non-lease operations;
- interrupted waiters for mutating operations without ownerless leases or lost cleanup;
- failure injection at registration, scheduling attach, fault bind, activation, preemption, drain, detach, memory revoke, object cleanup, and release;
- late fault after preemption/cancel/destroy and timer/notification crossing the same preemption window as dependency-boundary evidence;
- rollback partial failure with no module-visible leak.

## LiXNU-local submission readiness snapshot (2026-11-29)

This dated snapshot is local coordination material, not part of the copyable upstream draft. Public read-only checks on 2026-11-29 found:

- `losfair/l4h` is not archived and its default branch is `main`;
- default `main` still resolves to pinned commit `69c0a8d24d2c0e6d830ff515b79f71c28baac9a9` (`Bump FL4 to afdfbe2757af (#271)`, committed 2026-11-27);
- GitHub Issues are enabled and GitHub Discussions are disabled;
- `.github` was observed to contain `workflows` only; no `CONTRIBUTING`, issue-template directory, or pull-request template was observed;
- upstream issue #134 is an open design issue and the closest format precedent; #200 and #201 are closed with GitHub state `completed`, which is not design endorsement;
- the upstream-facing draft is approximately 25 KiB; final composer preview and any GitHub body-length validation must still be checked before submission.

These facts are time-sensitive. They must be revalidated immediately before any public submission, and the channel decision must be updated if upstream enables Discussions, adds templates/guidance, changes default branch, or moves beyond the pinned commit.

## LiXNU-local submission record (2026-11-29)

The copyable draft was submitted publicly on 2026-11-29 as upstream GitHub design issue [`losfair/l4h#272`](https://github.com/losfair/l4h/issues/272), titled “Design: dynamic foreign-domain VSpace/ASID leases and ownership boundaries”. The channel used was a new GitHub design issue, matching the recommendation above. A read-only check after submission found the issue open with zero comments, upstream Issues enabled, Discussions disabled, `.github` containing only `workflows`, and upstream default `main` still at pinned commit `69c0a8d24d2c0e6d830ff515b79f71c28baac9a9`.

Submission-time editorial transformations were formatting and reference additions only:

- the GitHub issue title carried the draft title, so the duplicate `### Title` and `### Status` labels were removed and the status sentence became the opening paragraph;
- Markdown headings were promoted one level for issue formatting (`###` to `##`, and operation subheadings from `####` to `###`) after the local wrapper heading was removed;
- downstream validation-only references were added to the dynamic VSpace/ASID interface proposal, execution ownership contract, execution ownership hardening evidence, and bounded validation PRs #302, #305, and #308;
- no operation semantics, payload layout, ownership rule, acceptance criterion, evidence limitation, or technical design content was changed.

Monitoring rule: check upstream issue #272 for maintainer comments, state changes, labels, or linked upstream work before any further implementation or public response. Any upstream feedback must first become read-only analysis inside liXNU. Do not reply publicly or implement based on upstream comments without explicit coordination and authorization.

## LiXNU-local submission checklist (not part of the upstream submission)

This checklist is retained as the pre-submission audit checklist. The submission record above is authoritative for the completed initial submission; future follow-up submissions or public comments require a fresh checklist.

Complete this checklist before any external submission:

- [ ] coordinator approval of the exact upstream-facing text;
- [ ] verify current upstream `losfair/l4h` default branch and whether the pinned commit/design assumptions changed;
- [ ] check upstream contribution guidance, issue templates, and existing design-issue conventions;
- [ ] revalidate the exact titles, open/closed state, URLs, and continued relevance of upstream issues #200, #201, and #134 immediately before submission;
- [ ] choose or reconfirm one channel: new GitHub design issue preferred from the 2026-11-29 snapshot, upstream discussion only if enabled later, or docs-only draft PR only if maintainers prefer that form;
- [ ] replace or annotate the pinned commit if upstream asks for a newer baseline;
- [ ] remove liXNU-internal shorthand that is not needed by upstream reviewers;
- [ ] include a concise link/reference list to downstream validation artifacts without presenting them as production evidence;
- [ ] state explicitly that numeric operation assignment and ABI status are upstream decisions;
- [ ] state explicitly that no implementation, stable ABI, XNU execution, production use, or physical-host support is being requested or claimed;
- [ ] obtain separate explicit approval before posting publicly.

## LiXNU-local boundary

This document is coordination material only. It does not itself implement or approve upstream/provider/host changes. Before the recorded submission it did not itself authorize external submission; the actual submission was separately approved by the owner. It does not authorize public replies, additional external submissions, or implementation. If upstream rejects or substantially modifies the design, liXNU downstream work must continue to fail closed rather than treating the finite borrowed-pool harness as production evidence.
