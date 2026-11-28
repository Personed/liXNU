# x86_64 L4H foreign-domain capability probe

Status: **experimental provider-capability artifact only**. This is not XNU execution, not a complete foreign-kernel-domain primitive, not production evidence, and not a KVM-inside-guest evaluation.

Pinned upstream evidence: `losfair/l4h` commit `69c0a8d24d2c0e6d830ff515b79f71c28baac9a9` (`Bump FL4 to afdfbe2757af`, 2026-11-27), the same pin used by `docs/x86_64-l4h-xnu-design.md`.

## What the artifact is

`tests/x86_64/l4h-foreign-domain/l4h_fdprobe.c` is a small external Linux module intended to build only against an L4H guest kernel tree/SDK. At load time it fail-closed exercises only module-visible L4H exports:

- borrows one empty process VSpace with `l4h_vspace_get()` and returns it with `l4h_vspace_put()`;
- allocates endpoint, reply, and TCB objects with `l4h_obj_alloc()`;
- allocates and mints a badged fault-endpoint slot;
- configures a user TCB with the module empty CSpace and borrowed VSpace;
- installs the fault endpoint with `l4h_tcb_set_space()`;
- requires syscall trapping through `l4h_tcb_set_flags()`;
- reports provider features and FPU-state size, then rolls back every object in reverse ownership order.

The module deliberately performs **no direct libsel4 invocation**. That distinguishes it from upstream `tests/guest/abitest`, which is a valuable test-only template but runs below Linux with direct libsel4 calls and interrupts off. The artifact also does not yet create user memory, enter a synthetic thread, test syscall delivery, repair a page fault, or resume execution.

## What remains a gap

The artifact must not be read as proof of these capabilities:

1. **Independent VSpace ownership.** `l4h_vspace_get()` borrows a finite process-VSpace pool entry and must return it; it does not create an independently owned, unlimited domain VSpace.
2. **Scheduling/priority control.** `l4h_tcb_sched()`, `l4h_tcb_bind_notification()`, and `l4h_sc_unbind()` are provider operations in the pin but are not exported by `arch/l4h/kernel/ksyms.c` for external modules.
3. **Cross-vCPU interruption/IPI semantics.** `l4h_send_ipi()` is likewise not established as a module-safe export; Linux-generic SMP/IPI behavior under concurrent foreign-domain execution remains unvalidated.
4. **Runtime syscall/fault behavior.** The upstream `abitest` demonstrates the shape of syscall traps, repairable VM faults, FPU access, and timers, but this artifact has not yet reproduced those behaviors through the concurrent FKI-facing path.
5. **XNU integration.** No XNU code, patch, stable ABI, boot artifact, physical-host claim, or production safety claim is implied.

If these gaps cannot be closed with existing exports, the minimum required upstream/provider modification must be reported and reviewed before implementation.

## Local harness

The static/reproducibility harness pins and checks the upstream evidence used by this artifact:

```sh
tests/x86_64/test-l4h-foreign-domain-probe.sh
```

It sparsely clones upstream at the pinned commit when `L4H_SRC` is unset. With an existing checkout:

```sh
L4H_SRC=/path/to/l4h tests/x86_64/test-l4h-foreign-domain-probe.sh
```

Expected output begins with:

```text
L4H_FOREIGN_DOMAIN_PROBE_PASS pin=69c0a8d24d2c0e6d830ff515b79f71c28baac9a9
```

The harness verifies facts by file: object/slot exports in `caps.c`, provider exports in `ksyms.c`, finite borrowed-VSpace semantics in `vspace.c`, and syscall/page-fault/FPU/timer evidence in upstream `tests/guest/abitest`. It also fails if the probe uses direct libsel4 or assumes non-exported scheduling/IPI primitives. As compile-time smoke it syntax-compiles the module against strict local stubs shaped like the pinned API; this catches local C/signature drift but is not an L4H SDK build.

## Build command when an L4H SDK exists

The module is not part of the stock x86 kernel build. After building or extracting an L4H guest kernel SDK/tree, build it as an external module with the L4H tree as `KDIR`:

```sh
make -C /path/to/l4h-kernel-tree M="$PWD/tests/x86_64/l4h-foreign-domain" modules
```

A successful insmod in an L4H guest should print a line beginning `l4h_fdprobe: PASS capability-probe`; any allocation, configuration, or rollback failure must print `FAIL closed` and refuse the probe. This repository has not yet run that VM harness or a real L4H SDK module build in CI; the current validated result is the static pinned-evidence plus stub syntax-compile harness above.
