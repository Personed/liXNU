# x86_64 L4H execution-ownership hardening evidence

## Scope

This note documents validation-only hardening of the synthetic foreign-domain runtime harness. It uses only the pinned upstream tree `69c0a8d24d2c0e6d830ff515b79f71c28baac9a9` and currently exported module-visible primitives. It does not change upstream, the provider, the host kernel, module exports, VSpace/ASID ownership, timer multiplexing, XNU, or any production interface.

The hardening adds evidence for four bounded gaps left after the lease-manager validation:

1. aggregate activation/quorum behavior across multiple logical execution contexts;
2. foreign-event retention and later collection while no domain consumer is active;
3. cancellation/destroy while an unreplied fatal fault remains outstanding after preemption;
4. cancellation/destroy ordering while a synthetic hostcall callback is still in progress.

## Validation-only boundaries

The aggregate is a harness coordinator around finite borrowed VSpaces and synthetic execution contexts. It is not a production multi-context scheduler. One active execution context per lease remains the bounded harness clamp.

The inactive-event test uses finite foreign notification bits and cooperative owner bytes. It proves retention/coalescing behavior in the pinned harness, not production inactive-domain wakeup. Production wakeup requires an upstream/provider-owned notification or callback mechanism; until that exists, users requiring inactive wakeup must fail closed.

The fault test leaves a controlled fatal `ud2` exception unreplied after a prior foreign preemption and then cancels/destroys the context. It is evidence about queued/outstanding fault-IPC cleanup in this harness, not a complete proof of every late fault race or production fault-endpoint ownership.

The hostcall test is synthetic: a kernel callback worker accesses shared domain memory after the foreign context reaches its exit/syscall stop while cleanup is concurrently requested. It proves only the harness ordering rule that callback completion precedes memory/object release. It is not a production hostcall ABI.

The concurrent stop/resume/destroy negative exercises serialized lifecycle state transitions and double-destroy rejection. Actual execution resumption remains runner-mediated in this synchronous harness; the test does not prove production concurrent scheduling or a production asynchronous resume API.

Timer multiplexing remains unresolved and out of scope. The shared per-vCPU timer is not a foreign timer owner.

## Required negative evidence

The runtime harness includes non-vacuous negative or adversarial evidence for:

- stale lease generation, wrong owner/revoke token, wrong state, double destroy, and use after revoke;
- wrong foreign-event owner, non-owner collection, and same-bit wrong-vCPU isolation;
- invalid foreign-event masks/owners and mixed valid/invalid operations;
- duplicate/coalesced foreign signals while inactive, followed by exactly-once owner collection and an empty second collection;
- cross-vCPU foreign preemption distinguished from Linux IPI state;
- activation rollback where failure of a required context prevents partial aggregate execution;
- cancellation of a preempted context and cancellation/destroy with an unreplied fatal fault;
- hostcall callback cleanup ordering, with timeout handling that preserves memory rather than risking use-after-free;
- concurrent stop/resume/destroy requests serialized by the harness ownership lock, with destroy exactly once and no frame/lease residue;
- repeated lifecycle, capacity exhaustion/recovery, rollback injection, and concurrent independent domains.

## Runtime evidence format

Acceptance requires the exact pinned upstream commit, upstream `xapic-nopcid` kernel variant, three dom0 vCPUs, QEMU TCG, and these markers in addition to the pre-existing markers:

```text
FDRT: aggregate activation rollback PASS
FDRT: aggregate multi-context quorum PASS
FDRT: inactive foreign retention/coalescing PASS
FDRT: hostcall cancel callback-before-cleanup PASS
FDRT: queued fault cancel/destroy PASS
FDRT: concurrent stop/resume/destroy PASS
```

A passing run must also contain no `FDRT: FAIL`, kernel warning, use-after-free report, or refcount diagnostic. Even then, the evidence remains validation-only and does not establish production scheduling, production notification/fault ownership, inactive wakeup, timer multiplexing, stable ABI, XNU execution, physical-host support, or production readiness.
