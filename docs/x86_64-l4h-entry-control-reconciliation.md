# x86_64 L4H entry/control reconciliation

## Status and scope

This is a validation-only reconciliation note. It reconciles the entry-strategy/control-memory contract merged in #297 with the owner-accepted type-1 L4H/seL4 main path. It does not replace either document and does not select L4H-B or L4H-E as the final production architecture.

This document authorizes no implementation, operational entry stack/handoff modeling, boot-table installation, CR3 or control-state transfer, XNU execution, XNU patch, stable ABI, upstream/provider change, production use, or physical Intel/AMD claim.

## Terms

- **Stock-hosted path**: XNU would execute through or beside a stock Linux kernel/host CPU model. This is the context in which protected-mode reproduction, direct long-mode anchor reuse, cooperative patched entry, boot-table installation, CR3/PCID, Linux KPTI, Linux IDT/MSR ownership, and CPU-possession questions were originally framed.
- **L4H-B**: XNU is a separate logically privileged but architecturally unprivileged seL4 execution domain supervised by Linux/FKI. Privileged operations must become explicit hostcalls or be rejected. This is deep paravirtualization, not unmodified ring-0 XNU.
- **L4H-E**: XNU runs as a hardware-assisted VM through KVM inside an L4H Linux guest. VM control state is mediated through the KVM-over-seL4 boundary. This remains an unevaluated architecture candidate and depends on suitable VT-x/AMD-V plus host security properties.

## Reconciliation matrix

| #297 obligation or object family | L4H-B classification | L4H-E classification | Interpretation |
| --- | --- | --- | --- |
| Physical memory ownership, base/size/alignment, exact generation, mutation detection, scrub, release, quarantine | retained | retained | The ownership discipline survives unchanged, even though frames may be represented as seL4 frame capabilities or KVM memslots rather than a stock-Linux contiguous boot allocation. |
| BootKC/collection bytes, segment copies, zero-fill, outer/kernel headers, fixup blob as immutable artifact data | retained | retained | Static artifact/memory validation remains useful. It does not imply chained-fixup execution or entry permission semantics. |
| `boot_args`, EFI memory map, ADT/device-tree containers and non-overlap | retained as input inventory | retained as input inventory | Exact contents, addresses, register handoff, and whether a VM firmware/VMM or paravirtualized host consumes them remain strategy-dependent. |
| Generic placement/audit helpers and overlap-negative methodology | retained | retained | The helpers are reusable evidence tools for byte placement and synthetic translation descriptions. They do not authorize using the resulting tables as a CPU root. |
| Bootstrap PML4/PDPT/PTD byte inventory | reinterpreted/stock-only | potentially retained as guest-internal VM evidence | Under B, XNU must not own real CR3, so these tables are at most paravirtualized memory objects or reference data. Under E they may become guest page tables inside VM memory, mediated by EPT/NPT rather than installed on the host CPU. |
| Boot-table installation, CR3 write, host TLB/PCID invalidation, LA57/PCIDE host policy | stock-only | reinterpreted | No host-CPU installation is part of L4H-B. Under E, CR3 is guest vCPU state and host translation is mediated through VMCS/EPT/NPT; PCID/TLB evidence must come from that VM stack, not the disposable Linux CR3 probe. |
| CR0.WP, EFER.NXE, CR4 feature ownership, GDT/IDT, syscall MSRs, GS/control registers | stock-only as direct transfer questions | reinterpreted as virtual/vCPU state | Under B these cannot be foreign-owned architectural state; they must be patched away, virtualized, or rejected. Under E they are guest state mediated by KVM/seL4, not direct host control transfers. |
| CPU identity accounting | retained | retained | The supervisor must still know which host/vCPU context owns a transaction and detect migration or reuse. |
| CPU execution ownership | reinterpreted | reinterpreted | Under L4H the machine owner is seL4, not stock Linux. Execution ownership is expressed through TCBs, scheduling contexts, vCPUs, endpoints, priorities, and stop/resume state rather than possession of a Linux CPU. Under E the KVM vCPU lifecycle is an additional mediation layer. |
| Exception and fault ownership | retained goal, reinterpreted mechanism | retained goal, reinterpreted mechanism | Under B faults must arrive as correctly attributed seL4 fault IPC/stops at supervisor endpoints and be isolated from Linux. Under E VM exits are the first architectural mediation mechanism. Neither is proven by stock-Linux #PF/#GP probes. |
| Syscall ownership/routing | retained goal, reinterpreted mechanism | unresolved/reinterpreted | Under B foreign user syscalls can be mediated as seL4 syscall faults with Darwin-specific decoding. Under E, syscalls inside a VM are not automatically exposed as individual host-mediated user tasks; this is a major semantic difference. |
| Low/high boot stack, `%edi` handoff, entry target, protected-mode/direct/patched stock entry semantics | stock-only or deferred | strategy-dependent VM guest state | These objects must not become operational ABI under B. Under E they may matter inside the VM, but only after the VM route is separately validated. |
| Host/patch shim entry code, entry stack, handoff block | deferred/strategy-dependent | deferred/strategy-dependent | No route-neutral layout exists. Modeling them now would freeze the wrong ABI. |
| Linux host preservation, rollback ordering, callback completion, alias removal, shutdown/quiescence, exact-generation release | retained | retained | The mechanism changes, but fail-closed ordering and no-release-without-quiescence remain mandatory. |
| Disposable QEMU evidence | retained only as profile evidence | retained only as profile evidence | QEMU/TCG results remain harness evidence. They are not physical Intel/AMD acceptance and do not prove production behavior. |

## Effect of seL4 on ownership primitives

The type-1 decision reframes the ownership question. Linux is no longer the architectural machine owner: it runs as a paravirtualized guest under seL4. Therefore the stock-hosted concerns about foreign writes to CR3, syscall MSRs, IDT, KPTI, and GS do not disappear by themselves; they are replaced by a different set of ownership objects.

Under L4H-B, CPU execution ownership must be expressed as:

1. a TCB and register/FPU state owned or lent to a foreign domain;
2. a scheduling context and vCPU binding that define when the context may run;
3. fault endpoints and badges that attribute syscall, page-fault, exception, timer, IPI, and hostcall stops without confusing Linux and Darwin namespaces;
4. VSpace/ASID ownership that defines the root and lifetime of the domain's translations;
5. notifications, timers, interruption/preemption, and cleanup ordering owned by explicit supervisor/domain contracts.

Under L4H-E, those objects still exist for the supervisor, but CR3/control-state questions also move into KVM vCPU/VMCS/EPT/NPT state. A passing KVM API test would not by itself prove XNU boot, machine-device fidelity, rollback, or acceptable performance.

## Implementation A disposition

Operational implementation A — modeling entry stack, entry code, and handoff objects as boot-execution objects in the lease-backed Linux-hosted harness — is **deferred**. It must not proceed as a route-neutral lane because it would risk freezing stock-hosted assumptions that are not the L4H main path.

The only part of A that may proceed without a new route decision is narrow artifact/memory validation that treats BootKC bytes, static layout extents, containers, and physical ownership as data. That work must not assign final executable/stack semantics, choose an entry target, construct an operational handoff, install tables, or imply XNU compatibility. Exact `low_eintstack` semantics, high/low stack activation, `%edi` upper bits, entry permissions, table rebase state, and route-specific rollback remain blocked.

## Next executable blocker on the L4H main path

The preferred next executable blocker is **independent foreign-domain memory/VSpace ownership**, with fault-mediation evidence attached where it can remain bounded. This is preferred over stock-hosted entry-stack modeling because the current L4H probes already validate synthetic contexts, repairable page faults, FPU/register transfer, preemption, timers, cancellation, rollback, and bounded concurrency only inside borrowed finite process-VSpace entries. They do not prove independently owned dynamic VSpace lifetime.

Before implementation, the lane design must state whether the existing finite borrowed-VSpace pool is sufficient for a bounded production experiment or whether an upstream/provider interface is required. It must not change upstream/provider behavior as part of this documentation lane.

Required future evidence includes at least:

- create/enter/stop/resume/inspect/destroy semantics for an isolated x86 execution domain, or an exact evidence-based report that existing exports cannot express it;
- explicit owner, generation, capacity, and destruction order for VSpace/root, ASID, page-table objects, frames, TCBs, endpoints, scheduling contexts, timers, and notifications;
- at least two independent foreign domains without Linux process-VSpace starvation or cross-domain aliasing;
- map, unmap, protect, flush, partial-failure rollback, use-after-revoke rejection, capacity exhaustion, repeated create/destroy, and cleanup while running or preempted;
- a repairable page fault that is mapped by the supervisor and resumes to a post-fault marker, plus a fatal exception that cannot stop Linux;
- correct stop attribution through fault endpoints/badges and no confusion with Linux or Darwin syscall/timer/IPI namespaces;
- no leaked ASID/root/frame/capability after success, failure, cancellation, or module unload, within the limits of module-visible accounting;
- QEMU/L4H harness evidence identified by upstream pin, kernel variant, vCPU count, host profile, and exact markers, without physical-host claims.

If those requirements cannot be bounded with existing exports, the correct output is a reviewed upstream/provider interface proposal, not an ad-hoc downstream ownership registry. Machine ABI/fault-mediation work remains the parallel acceptable alternative when it does not depend on unresolved VSpace ownership.

## Explicit non-goals

This reconciliation does not implement or authorize XNU entry, a boot-table installation, additional CR3 probing, control-state transfer, entry stack/handoff operational modeling, chained fixups, an XNU patch, a stable machine ABI, upstream/provider modification, production scheduling/timer/VSpace ownership, physical Intel/AMD validation, or use on a normal host.
