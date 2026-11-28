# x86_64 L4H KVM-inside-guest validation-only PoC

## Scope

`tests/x86_64/run-l4h-kvm-inside-guest-poc.sh` is a heavyweight validation-only harness for the pinned upstream L4H commit `69c0a8d24d2c0e6d830ff515b79f71c28baac9a9`. On a suitable host it boots L4H under nested hardware KVM, starts dom0 through upstream `tests/run-kvmtest.sh`, verifies `/dev/kvm`, and runs upstream `tests/guest/kvmtest.c` inside that dom0.

The intended positive evidence is:

- `KVMPOC: /dev/kvm present` in dom0;
- `KVMTEST: API version` from the upstream test;
- `KVMTEST: PASS` from the upstream synthetic test;
- `L4H_KVM_INSIDE_GUEST_POC_PASS` from the host harness.

The current host does **not** produce that positive evidence. The lane result is a blocked/evidentiary result, documented below.

## Downstream KernelHugePage configuration

The current host exposes VMX/EPT/VPID/unrestricted-guest nested KVM facilities but does not expose `pdpe1gb`. Upstream's x86_64 kernel configuration seeds `KernelHugePage ON`, and upstream boot code expects the corresponding 1 GiB huge-page CPU support. The harness therefore uses `KernelHugePage OFF` as a **downstream harness configuration** only.

The pinned upstream tree is not edited. The harness derives a copy of `kernel/configs/l4h-x86_64.cmake` with exactly that setting changed, read-only-bind-mounts that copy over the seed config inside the disposable container view, builds the separate `kvm-nohuge` kernel variant, and verifies that the generated kernel configuration has `CONFIG_HUGE_PAGE` disabled and `CONFIG_VTX 1`.

This is not a claim that upstream should change its default, that huge-page support is unnecessary on physical hosts, or that the resulting kernel variant is a supported upstream configuration. It is the minimum documented configuration needed to get past the first harness blocker in this nested environment.

## Security preflight and fail-closed behavior

The harness requires host `/dev/kvm` and either VMX or SVM before it starts, passes `/dev/kvm` into the disposable container, and uses QEMU's `host,+invtsc` CPU profile with KVM enabled. It does not use the TCG wrapper and does not hide VMX/SVM.

It also fails closed unless the host vulnerability report establishes a conservative virtualization-safety boundary:

- `meltdown` must report `Not affected`, because the upstream non-SKIM kernel refuses to boot on a CPU reported as Meltdown-vulnerable;
- `l1tf` must report `Not affected` or an explicit VMX cache-flush mitigation, and any `SMT vulnerable` report is rejected;
- a missing vulnerability report is a failure, never a skip.

`KVMTEST_TIMEOUT` must be numeric and is passed to the disposable container as Docker environment rather than interpolated into its shell command. Missing host KVM, missing VMX/SVM, missing container `/dev/kvm`, missing dom0 `/dev/kvm`, an upstream `KVMTEST: FAIL`, a kernel fault, or a dom0 restart is also an explicit failure.

## Observed blocked result on this host

The boot log in this section came from a harness execution before the conservative security preflight was added. With the current harness, the same host stops before QEMU at that preflight, so the log is preserved as evidence of the second blocker rather than presented as output reproducible by the current script on this host.

On the current host, the downstream `KernelHugePage OFF` configuration was generated without editing the pinned upstream source. The resulting kernel build had `KernelHugePage:BOOL=OFF`, `CONFIG_HUGE_PAGE` disabled, and `CONFIG_VTX 1`. QEMU started through nested KVM with `-cpu host,+invtsc`; QEMU warned that the host does not support the requested `invtsc` CPUID bit, but continued.

That first configuration step got past the huge-page blocker. The boot then failed before dom0 with this exact evidence:

```text
CPU reports vulnerable to Rogue Data Cache Load (aka Meltdown https://meltdownattack.com) yet SKIM window is *not* enabled. Please re-build with SKIM window enabled.
seL4 called fail at /l4h/build/seL4-src/src/arch/x86/kernel/boot_sys.c:926 in function boot_sys, saying "boot_sys failed for some reason :("
halting...
```

The host vulnerability reports are consistent with that failure: `meltdown` reports `Mitigation: PTI`, not `Not affected`; `l1tf` reports `Mitigation: PTE Inversion; VMX: conditional cache flushes, SMT disabled`. The exposed CPU flags include `ibrs`, `ibpb`, and `ssbd`, but not `rdcl_no`, `md_clear`, or `l1d_flush`.

SKIM is not a valid workaround for this PoC. Upstream patch 0038 states that VT-x stays off with the SKIM window because SKIM serves Meltdown-affected CPUs that are also L1TF-affected and VM entry does not flush L1D. The AMD/SVM patch makes the same design choice for SKIM builds. Enabling SKIM would therefore remove the VT-x/SVM facility being tested. The harness must not bypass Meltdown/L1TF safety, expose false CPU flags, enable SKIM+VT-x, or modify upstream to weaken that check.

Therefore E/KVM-inside-guest is **not validated** on this VM/host. This is not evidence that E is impossible in general: it remains a theoretical candidate for suitable VT-x/AMD-V hosts whose CPU and virtualization exposure establish the required Meltdown/L1TF safety boundary. It is only evidence that the current environment cannot validate it safely.

## Result boundary

Even a future passing run on suitable hardware would validate only the synthetic KVM API/behavior of the pinned L4H kernel in that specific environment. It is **not XNU**, **not a macOS device model**, **not FKI rollback**, **not SMP XNU validation**, **not production safety**, **not physical-host validation**, and **not universal-PC evidence**. It does not validate rollback/cleanup for hosted XNU, Tahoe artifact boot, macOS devices, concurrent FKI mediation, production interrupt latency, AMD and Intel profiles interchangeably, or hardware without VT-x/AMD-V.

The result is one falsification step for the bounded E/KVM-inside-guest hypothesis in `docs/x86_64-l4h-kvm-inside-guest-assessment.md`. It does not select the final architecture and does not remove the need for the B/ring-3 foreign-domain research path where hardware virtualization is unavailable.

The runtime is intentionally outside normal CI because generic GitHub runners may not expose nested KVM or a suitable CPU security profile. CI validates the harness and documentation statically through `tests/x86_64/test-l4h-kvm-inside-guest-poc.py`; the hardware-dependent result must be reproduced and recorded on a suitable host.
