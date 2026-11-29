# x86_64 L4H dynamic VSpace/ASID lease interface proposal

## Status and scope

This is a docs-only, implementation-ready interface proposal for upstream review. It consumes the merged foreign-domain memory/VSpace+ASID lease contract and the production-interface design, using pinned upstream evidence from `losfair/l4h` commit `69c0a8d24d2c0e6d830ff515b79f71c28baac9a9`.

This document authorizes no implementation upstream, in the provider, in vmmgr, in the host, or in the Linux kernel. It does not change `CtlReq`, does not freeze a stable ABI, does not authorize XNU execution, production use, physical Intel/AMD claims, scheduling lanes, timer lanes, or a userspace helper as an ownership boundary. The finite Linux process-VSpace pool remains prototype-only and never becomes production by accumulation of downstream validation.

The proposal separates two layers:

1. **Upstream host/vmmgr interface**: extensions to the dom0 control device protocol, vmmgr ASID/VSpace accounting, and completion semantics. The host/vmmgr remains the ultimate owner of ASID-bearing roots and allocation policy.
2. **Downstream provider wrapper**: a kernel-mediated guest/provider authority consumed directly by the Linux/FKI supervisor. `/dev/l4hctl` and its ioctl ABI are evidence that the pinned control device exists and is serialized; they are not a valid ownership solution because they are userspace-oriented, optional, and outside kernel module ownership.

## Pinned control-device facts that constrain the interface

In the pin, the dom0 control device is one 4 KiB page. A `struct l4h_ctl_req` starts at offset 0, a `struct l4h_ctl_resp` at `L4H_CTL_RESP_OFF` (2048), `struct l4h_ctl_sync` at `L4H_CTL_SYNC_OFF` (2040), and `L4H_CTL_TAKEN_OFF` is 4088. The guest increments `seq`, signals the kick notification, and waits for `done == seq`. The host writes `taken` once it has consumed the request and data area; a request that waits for a driver can be answered much later, or never, and a newer request can take the place of one still waiting. Bulk bytes use the host-owned control data area, never arbitrary dom0 RAM. `L4H_CTL_VERSION` is 3 in the pin, and upstream comments say a new operation does not require a version bump: unknown operations return `-ENOSYS`; the version is bumped only when existing request/response meaning or layout changes.

Those facts imply three non-negotiable rules for lease operations:

- request/response fields must fit the fixed six `u64` argument words, six `u64` response words, and bounded little-endian payload in `data[L4H_CTL_DATA_MAX]`;
- completion ordering must be defined in terms of `seq`, `taken`, and `done`, with acquire/release ordering matching the existing control protocol;
- cancellation/replacement of an in-flight lease request is currently ambiguous in the pin and must either be prohibited by the upstream lease protocol or resolved upstream before implementation.

## Control-page ownership and coexistence

The pinned transport has one global control page per dom0, not one channel per client. Because `/dev/l4hctl` userspace and other kernel consumers can use that same page, per-lease serialization is insufficient. The implementation-ready baseline is therefore a **single kernel-mediated control transport owner** in dom0:

1. the provider/l4h control-transport component is the only component that writes the control page, advances `seq`, signals kick, and waits for `done`;
2. `/dev/l4hctl` becomes a userspace frontend to that same kernel transport rather than an independent owner of the page;
3. non-lease host operations and lease operations share one global submission queue, with at most one request written to the control page at a time;
4. once a request is written it is non-replaceable from the guest side: later requests queue instead of overwriting a request waiting for a deferred answer;
5. a caller may cancel its wait, but cancellation never cancels or reuses the host-visible `seq`; the transport owner still consumes the terminal response before submitting the next request;
6. lease operations carry no special priority over host-critical operations, but the queue must be FIFO enough to prevent starvation and must report queueing/backpressure errors rather than silently dropping a lease request.

This is an upstream/provider boundary change relative to the pin. If upstream does not accept that single kernel-mediated owner and non-replacement rule, the lease interface must use an alternate upstream-defined channel rather than the dom0 control page. There is no downstream fallback in which the lease manager, `/dev/l4hctl` userspace, and other operations independently write the same page.

## Exact upstream operation set

The exact numeric operation values are upstream-assigned. This proposal names them semantically; assigning numbers is part of upstream review, not a downstream decision. Each operation uses `version = L4H_CTL_VERSION` and is serialized through the same control page. Implementations that do not know an operation must fail with `-ENOSYS` before interpreting any argument.

### `VSPACE_LEASE_INFO` — capability discovery

Request:

| Field | Meaning |
|---|---|
| `op` | upstream-assigned `VSPACE_LEASE_INFO` |
| `args[0]` | requested interface minor, initially 1 |
| `args[1]` | guest/vendor feature bitmask being queried; 0 for baseline |
| `args[2..5]` | zero, reserved |

Response on success:

| Field | Meaning |
|---|---|
| `vals[0]` | supported interface minor |
| `vals[1]` | upstream feature bitmask: dynamic-create, revoke-sync, revoke-hierarchical, root-copy, host-mediated-map, cancellation, completion-progress |
| `vals[2]` | total dynamic ASID-bearing root capacity visible to this guest |
| `vals[3]` | currently available capacity |
| `vals[4]` | per-guest maximum simultaneous leases |
| `vals[5]` | maximum lease payload bytes supported in `data` |
| `data[0..]` | little-endian capability record: ASID pool count/slots if upstream chooses to expose them, minimum Linux reserve, alignment, maximum quota-class count, and supported quota classes |

`VSPACE_LEASE_INFO` is mandatory before any other lease operation. If dynamic-create is absent, downstream must fail closed. `VSPACE_LEASE_INFO` never authorizes use of the finite Linux process-VSpace pool as production capacity.

### `VSPACE_LEASE_CREATE` — reserve/create a lease

Request:

| Field | Meaning |
|---|---|
| `args[0]` | quota class, nonzero upstream-defined value |
| `args[1]` | maximum frames or bytes the lease may map, aligned to the advertised quantum |
| `args[2]` | maximum simultaneous mappings |
| `args[3]` | maximum page-table objects beneath the root |
| `args[4]` | requested owner identifier/domain identifier, nonzero but not security authority |
| `args[5]` | flags: allow-hierarchical-revoke, require-root-copy, require-host-mediated-map, no-reuse-during-boot, reserved bits zero |
| `data[0..]` | optional little-endian create extension record, length-prefixed and versioned |

Response on success:

| Field | Meaning |
|---|---|
| `vals[0]` | `lease_id`, nonzero within the guest/host epoch |
| `vals[1]` | `generation`, nonzero, unique for `(lease_id,generation)` reuse detection |
| `vals[2]` | granted frame/byte capacity |
| `vals[3]` | granted mapping capacity |
| `vals[4]` | granted page-table capacity |
| `vals[5]` | state, initially `RESERVED` |
| `data[0..63]` | little-endian `l4h_vspace_lease_create_resp_v1` record defined below |

The successful `CREATE` inline payload is exactly 64 bytes in interface minor 1. All integer fields are little-endian and all reserved bytes are zero:

| Offset | Type | Meaning |
|---:|---|---|
| 0 | `u16` | payload layout version, exactly 1 |
| 2 | `u16` | payload size in bytes, exactly 64 |
| 4 | `u32` | payload flags; bit 0 means root metadata is present, bit 1 means hierarchical revoke was granted, other bits zero |
| 8 | `u64` | host-generated nonzero `owner_token` |
| 16 | `u64` | host-generated nonzero `revoke_token` |
| 24 | `u64` | host lease epoch used for reuse diagnostics |
| 32 | `u64` | root reference kind: 0 = host-mediated/no root copy, 1 = provider-private root copy authorized, 2 = upstream extension; other values invalid |
| 40 | `u64` | opaque root reference handle or slot identifier when kind 1 is granted, otherwise zero; this is not authority for the foreign domain and is never a userspace handle |
| 48 | `u64` | granted quota class echo |
| 56 | `u64` | upstream extension offset within the inline data area, or zero when no extension exists |

A host that does not implement the exact version-1 layout must not return success for interface minor 1. A downstream consumer validates version, size, nonzero tokens, reserved zero bits/bytes, root kind, and consistency with discovered capabilities before using the handle. Unknown layout versions or malformed root metadata fail closed and require the lease to be revoked/released if the host already committed it.

The operation is all-or-none. A failure after object allocation but before response must be rolled back by vmmgr before `done`; the client must never receive a partially usable lease. The host must reserve at least the normal per-vCPU/process VSpace minimum before admitting dynamic leases. Capacity exhaustion returns `-ENOSPC`; malformed alignment/range/class returns `-EINVAL`; policy denial returns `-EPERM`; missing upstream support returns `-ENOSYS`.

### `VSPACE_LEASE_INSPECT` — inspect without authority transfer

Request:

| Field | Meaning |
|---|---|
| `args[0]` | `lease_id` |
| `args[1]` | `generation` |
| `args[2]` | full 64-bit `owner_token` |
| `args[3..5]` | zero/reserved |

Response:

| Field | Meaning |
|---|---|
| `vals[0]` | exact state |
| `vals[1]` | generation actually held by host |
| `vals[2]` | active mappings |
| `vals[3]` | frames/bytes consumed |
| `vals[4]` | page-table objects consumed |
| `vals[5]` | error/provenance code |
| `data[0..]` | teardown stage, revocation epoch, owner/domain identifier, quota counters, ASID-pool accounting class, and whether the root is empty/quiesced |

A stale generation returns `-ENOENT` or a distinct stale error upstream defines; it must not inspect or mutate the successor lease. Inspect is read-only and must not expose raw root capability bits unless upstream explicitly authorizes root-copy capability discovery.

### `VSPACE_LEASE_REVOKE` — begin/complete authority withdrawal

Request:

| Field | Meaning |
|---|---|
| `args[0]` | `lease_id` |
| `args[1]` | `generation` |
| `args[2]` | full 64-bit `revoke_token` |
| `args[3]` | full 64-bit `owner_token` |
| `args[4]` | revocation mode: synchronous-empty-only or hierarchical-verified, intersected with discovered support |
| `args[5]` | timeout/ordering class, or zero for upstream default |

Response:

| Field | Meaning |
|---|---|
| `vals[0]` | resulting state |
| `vals[1]` | revocation epoch |
| `vals[2]` | number of mappings withdrawn, if countable |
| `vals[3]` | number of page-table objects withdrawn, if countable |
| `vals[4]` | completion class: synchronous-complete, deferred-terminal, failed-nonempty, failed-timeout |
| `vals[5]` | error/provenance code |

Revocation is idempotent only when the same `(lease_id,generation,revoke_token)` repeats; replay returns the same terminal state without double-freeing. A wrong token or stale generation fails closed. Revoking capabilities is not proof that execution stopped or memory is unreachable; the provider must separately prove quiescence and memory unreachability before release.

### `VSPACE_LEASE_RELEASE` — final destruction/accounting release

Request:

| Field | Meaning |
|---|---|
| `args[0]` | `lease_id` |
| `args[1]` | `generation` |
| `args[2]` | full 64-bit `owner_token` |
| `args[3]` | full 64-bit `revoke_token` |
| `args[4]` | expected terminal revocation epoch |
| `args[5]` | zero/reserved |

Response:

| Field | Meaning |
|---|---|
| `vals[0]` | state, `RELEASED` on success |
| `vals[1]` | final generation |
| `vals[2]` | frames/bytes still charged, zero required |
| `vals[3]` | mappings still charged, zero required |
| `vals[4]` | page-table objects still charged, zero required |
| `vals[5]` | ASID/root objects released, normally one |

Release succeeds only after revocation, execution quiescence, mapping withdrawal, and accounting reach zero. It is exactly-once for a generation. After release, the host may reuse the underlying object only under a new generation; reuse of `(lease_id,generation)` is forbidden for the host epoch.

## State machine, tokens, and serialization

The host-visible state machine deliberately covers only resource ownership transitions caused by the operations in this proposal:

```text
ABSENT -> RESERVED -> REVOKING -> REVOKED -> RELEASING -> RELEASED
              \-> FAILED -> REVOKING
```

`RESERVED` means capacity/accounting exists but no downstream execution authority is implied. `REVOKING` is terminal-directed: new memory or execution operations fail closed. `REVOKED` means authority is withdrawn but accounting/root destruction is incomplete. `RELEASED` means no charge remains. `FAILED` is a host diagnostic state entered after a partial host-side configure/revoke failure and always proceeds toward revocation; it is not a success state.

`CONFIGURED` and `ACTIVE` are **provider-local execution states**, not host-visible states in this interface. The host operations above do not configure mappings or enter execution contexts, so nothing in `VSPACE_LEASE_CREATE` can infer or cause `RESERVED -> CONFIGURED -> ACTIVE`. The provider may use those labels internally for the contract-#300 lifecycle after memory/configuration and execution validation, but it must not report them as host facts. If upstream later adds host-mediated map/configure/enter operations, upstream must extend the host state machine and define the exact operations/events causing those transitions before implementation.

The lease handle exposed downstream remains `{lease_id, generation, owner_token, revoke_token, quota_class}`. Tokens are host-generated, nonzero, generation-checked cooperative ownership tokens. They are not security against a malicious guest kernel module and are not a substitute for capability enforcement. The raw ASID-bearing root capability and ASID allocation policy remain host/vmmgr-owned. If upstream permits a root copy, that copy must be provider-private, never exposed to the foreign domain or arbitrary Linux consumers.

All lease operations use the existing control-page ordering:

1. guest writes request/payload, then release-stores the next `seq` and signals kick;
2. host acquires `seq`, copies request/payload, then writes `taken`;
3. host performs or defers the operation;
4. host writes the terminal response, release-stores `done = seq`, and raises the event;
5. guest acquires `done` before reading the response.

Lease requests must not read or write arbitrary dom0 RAM. Small extension records use the inline bounded `data` arrays in the request/response page; only future bulk extensions would use the separate host-owned control data area. All integer fields are little-endian. Sizes and capacities are page-aligned or quantum-aligned as discovered; unaligned requests fail before mutation. All lease operations are submitted through the single kernel-mediated control transport owner defined above; the lease manager never writes the page independently, and per-lease ordering is additional rather than a substitute for global transport ordering.

## ASID/root ownership and accounting

Dynamic lease capacity is accounted separately from the pinned finite Linux process-VSpace pool:

- normal Linux process execution keeps a minimum reserve of one usable process VSpace per vCPU, plus any upstream-required slack;
- dom0/vmmgr owns the ASID pools; neither an ASID pool nor raw ASID allocation authority is delegated to the guest;
- each dynamic lease consumes one ASID-bearing root plus explicit quotas for frames/mappings/page-table objects;
- quotas are per guest and per quota class; a foreign domain cannot create additional roots indirectly;
- root and ASID reuse is allowed only after `RELEASED` and only under a fresh generation;
- host accounting must survive partial create/revoke failure without leaking root, ASID, frame, page-table, capability, or slot charges.

The future provider wrapper must fail closed if feature discovery does not prove dynamic capacity, if the host cannot report reserve accounting, or if revocation semantics are ambiguous for the requested mode. Absence of those proofs is an upstream gap, not a downstream workaround.

## Upstream decisions still open

These points are intentionally not frozen by this document:

1. **Revocation semantics**: whether upstream implements synchronous-empty-only revocation, provider-assisted hierarchical verified revoke, or both. The downstream prototype uses synchronous-proof teardown; production mode requires an upstream decision.
2. **Raw root privacy/copying**: whether vmmgr ever copies the root capability into a provider-private guest CNode, or whether all map/unmap/protect/flush operations remain host-mediated. A root copy is a capability delegation design question, not a downstream convenience.
3. **Cancellation/replacement in flight**: the pinned control protocol allows a newer request to replace a request waiting for a later answer. Upstream must define whether lease operations are non-cancellable, whether replacement is rejected while lease operations are pending, or whether a cancellation/completion token exists.
4. **Completion ordering for long revoke**: upstream must define whether deferred completion remains attached to the original `seq`, how progress is inspected, and how failure is reported if the dom0 requester exits or reboots.
5. **Rollback partial failure ownership**: upstream must specify which side performs rollback for host-mediated map/configure operations if this interface grows beyond create/revoke/release.
6. Exact numeric operation assignments, quota-class values, payload layout versioning, maximum token representation, and stable/public ABI status.

Until answered, downstream implementation must fail closed rather than infer behavior from the pin.

## Mapping contract #300 onto the future provider wrapper

The future kernel-mediated provider wrapper is the sole downstream authority implementing the lease contract for the Linux/FKI supervisor:

| Contract operation | Future implementation path |
|---|---|
| `lease_create(request)` | validate quota/request locally, serialize control request, call `VSPACE_LEASE_INFO` if capability cache is stale, then `VSPACE_LEASE_CREATE`; return only the opaque handle, never raw host capability state |
| memory map/unmap/protect/flush | if upstream chooses root-copy, provider-private capability operations under the same handle/generation; if upstream chooses host-mediated memory operations, additional upstream suboperations are required before implementation |
| `lease_enter(handle, enter_spec)` | provider validates generation/state/quiescence and context ownership; actual scheduling/notification/fault/timer ownership remains a separate upstream/provider lane |
| `lease_stop(handle, stop_spec)` | provider-mediated stop/quiescence/register synchronization; memory revocation does not begin until stop proof exists |
| `lease_resume(handle)` | provider resumes only a stopped/repairable same-generation context after validating scheduling/notification ownership |
| `lease_inspect(handle)` | combine local generation/owner state with `VSPACE_LEASE_INSPECT`; report upstream state, capacity, fault/stop provenance, and teardown stage |
| `lease_destroy(handle, revoke_token)` | ordered local context stop/drain, then `VSPACE_LEASE_REVOKE`, memory withdrawal proof, then exactly-one `VSPACE_LEASE_RELEASE` |

Upstream-only responsibilities are ASID/root allocation policy, raw capability privacy, host capacity accounting, control-protocol completion semantics, and any host-mediated memory authority. Downstream responsibilities are lease client policy, context lifecycle, failure-injection harnesses, quota selection, and proof sequencing. A helper userspace process must not become the ownership boundary; the supervisor consumes the provider wrapper directly in kernel context.

## Minimum upstream acceptance criteria before implementation

Before any implementation lane, upstream review must produce at least:

1. assigned operation numbers or an explicit alternate transport, with unknown-operation `-ENOSYS` behavior preserved;
2. acceptance or deliberate modification of the exact version-1 payload layouts and little-endian encoding proposed here, including token representation and extension-record versioning;
3. acceptance of the single kernel-mediated control transport owner plus non-replacement queueing semantics, or an explicit alternate transport with equivalent global ordering;
4. explicit revoke mode, completion class, and failure semantics;
5. explicit statement whether root capabilities stay host-private, are copied provider-privately, or are never exposed because memory operations are host-mediated;
6. capacity/accounting rules proving the Linux per-vCPU reserve and per-guest quotas;
7. rollback ownership for every partial failure;
8. a statement that the interface is experimental and not a frozen stable ABI, unless upstream deliberately chooses otherwise.

## Required future evidence

A later implementation must prove, in pinned QEMU/L4H evidence before any broader claim:

- capability discovery positive and unknown-op `-ENOSYS` negative;
- create/inspect/revoke/release positive for two independent foreign domains;
- capacity exhaustion after preserving the Linux per-vCPU reserve, with no starvation of normal processes;
- stale generation, wrong owner token, wrong revoke token, double revoke, double release, use-after-revoke, and use-after-release negatives without mutation;
- repeated create/revoke/release cycles without root/ASID/frame/page-table/capability/slot leaks;
- no reuse of `(lease_id,generation)` after release within a host epoch;
- revoke while execution is active cannot leave runnable foreign context or reachable memory;
- completion ordering around `seq`, `taken`, `done`, and deferred answers, including proof that userspace `/dev/l4hctl` traffic and non-lease host operations queue through the same transport and cannot replace an in-flight lease request;
- wait-cancellation safety: a canceled caller never cancels/reuses the host-visible `seq` and the transport consumes the terminal response before the next submission;
- rollback after injected partial create/revoke/memory failures leaves zero partial state;
- no-starvation evidence under Linux process, IPI, device, and timer traffic;
- quiescence evidence before memory withdrawal and before release.

Failure to express any requirement in the pin or upstream implementation is a hard upstream gap and must fail closed. No evidence may claim production readiness, physical-host support, XNU execution, stable ABI, production scheduling/event/timer ownership, or that the finite process-VSpace pool became production capacity.
