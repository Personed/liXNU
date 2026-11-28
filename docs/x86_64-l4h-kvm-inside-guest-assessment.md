# x86_64 L4H KVM-inside-guest assessment for XNU/FKI

Status: validation-only architectural assessment. This document introduces no implementation, no runtime harness, no XNU artifact integration, no stable ABI, and no production or physical-host support claim.

Pinned upstream evidence is losfair/l4h commit `69c0a8d24d2c0e6d830ff515b79f71c28baac9a9` (`Bump FL4 to afdfbe2757af`, 2026-11-27), especially `DESIGN.md` §5.10, `guest/linux/arch/l4h/kvm/`, `guest/provider/kvm.c`, and `tests/run-kvmtest.sh`. Facts below are upstream facts only when tied to those files; applicability to XNU is inference.

## Pinned upstream evidence

### Facts established by the pin

1. On x86_64 hosts with usable VT-x or AMD-V, an L4H guest Linux kernel can provide `/dev/kvm` for unmodified QEMU, Firecracker, and cloud-hypervisor (`DESIGN.md` §5.10).
2. The guest kernel runs in ring 3 and cannot execute VMX/SVM instructions itself. It builds the common x86 KVM code while `guest/linux/arch/l4h/kvm/vmx.c`, `svm.c`, and `common.c` implement `kvm_x86_ops` on seL4 VCPU/EPT objects.
3. `KVM_RUN` enters the nested VM through `seL4_VMEnter`. VM exits return GPRs, RIP, RFLAGS, CR2, interruptibility, exit qualification/reason, and IDT-vectoring information in message registers. A notification for a timer, IPI, or device event also ends the call and is treated as an external-interrupt exit.
4. vmmgr can provide up to `L4H_MAX_EPT_ROOTS` (8) EPT roots with ASIDs. Each KVM VM consumes one root; with no roots the guest does not register `/dev/kvm`.
5. The common KVM code includes the TDP MMU, local APIC, I/O APIC, PIT, x86 emulator, and generic `virt/kvm` infrastructure. APICv/AVIC and posted interrupts are explicitly unavailable, so interrupt virtualization is software-emulated rather than hardware-posted.
6. The VMX backend handles `MSR_STAR`, `MSR_LSTAR`, `MSR_CSTAR`, `MSR_SYSCALL_MASK`, `MSR_KERNEL_GS_BASE`, and the SYSENTER CS/EIP/ESP VMCS fields; the SVM backend has corresponding VMCB state. This is direct evidence that the nested-VM boundary models the x86 syscall/sysenter control state needed by a ring-0 kernel.
7. Nested-guest memory uses KVM's software TDP page table mirrored into seL4 EPT/NPT leaves. Fast page faults are disabled; dirty logging and aging use write protection/access tracking because accessed/dirty bits are unavailable. seL4 invalidates EPT translations on cores that used a root when leaves/tables are removed.
8. Upstream explicitly lists as unavailable: APICv, AVIC, posted interrupts, PML, nested VMX/SVM, vNMI, PMU, PKU, XSAVES, AVX-512, RDTSCP/RDPID, guest hardware breakpoints, speculation-control MSRs, and SMM. Five-level paging is hidden; nested guests are limited to four-level paging.
9. Upstream has a validation harness, `tests/run-kvmtest.sh`, whose synthetic tests cover real-mode execution, memory-slot replacement, dirty logging, XCR0, SMAP across paging changes, no-five-level behavior, FPU across migration, register preservation, notification interruption, NMIs, injected exceptions, CR8/TPR, IRQ windows, and optional boots under QEMU/Firecracker/cloud-hypervisor. This assessment did not rerun that harness.
10. The route depends on hardware virtualization. `tests/run-kvmtest.sh` expects VMX or SVM visible in the outer CPU profile; without VT-x/AMD-V the implementation cannot create the seL4 VCPU/EPT machinery and `/dev/kvm` is absent.

### Inferences for XNU/FKI

These are not upstream claims:

1. A nested KVM VM is materially closer to a machine boundary than ring-3 deep paravirtualization: XNU would execute as ring-0 guest software with its own paging, interrupt, syscall, and control-register state, while privilege-sensitive operations become VM exits mediated by KVM/seL4.
2. This boundary can isolate XNU kernel failure inside a disposable machine: ordinary synchronous faults are still delivered first to XNU as the nested guest kernel, but an unrecoverable fault/panic/reset does not become a fault of the surrounding Linux kernel. Some events can also be intercepted as VM exits where VMX/SVM controls and the L4H backend support that interception. It does not prove correct XNU recovery semantics; it provides machine isolation plus limited mediation points.
3. KVM does not provide a macOS machine. A VMM must still provide firmware/boot handoff, ACPI or an equivalent machine description, interrupt topology, timers, storage/console devices, CPUID/feature policy, and any XNU-specific patches or artifacts.
4. KVM does not provide FKI transaction/rollback semantics. Memory ownership, generation cleanup, object lifetime, XNU state rollback, and Linux/XNU shutdown ordering remain project responsibilities.

## Fit to XNU/FKI requirements

| Requirement | KVM-inside-guest assessment |
|---|---|
| Kernel-fault isolation | Strong candidate boundary. Ring-0 XNU executes inside the nested machine, so ordinary synchronous faults remain XNU-owned guest events while fatal machine failure is isolated from the surrounding Linux kernel. Selected privileged events can reach the VMM/KVM path as VM exits. This avoids the upstream L4H ring-3 guest-kernel-fault-stops-the-guest blocker for machine containment, but XNU-specific fault recovery remains unvalidated. |
| Ring-0 fidelity | Stronger than ring-3 deep paravirtualization. The nested VM can execute privileged instructions subject to VMX/SVM controls rather than requiring every control operation to be rewritten as a host call. Fidelity is incomplete because several hardware features are unavailable or hidden. |
| Patching and syscall/sysenter | The pinned backend models syscall MSRs and SYSENTER state. This reduces pressure to rewrite XNU syscall entry as a foreign-user syscall trap. XNU boot/platform patches may still be required for unsupported CPU features and machine devices. |
| APIC, timer, IPI, SMP | Linux KVM common code supplies software local APIC/I/O APIC/PIT emulation and multi-vCPU VM support, but APICv/AVIC/posted interrupts are unavailable. Correct XNU SMP/timer behavior is plausible but unproven and may be expensive. |
| Memory and rollback | EPT/NPT mirroring gives a real nested address-space boundary and dirty tracking through write protection. Rollback of memory and object ownership is not automatic; FKI or the VMM must define generationed teardown and failure cleanup. |
| Device model/VMM | A full VMM is mandatory. Unmodified QEMU proves the API shape upstream, but an XNU runtime likely needs a custom or tightly configured machine model; `/dev/kvm` alone is not a bootable macOS environment. |
| Interaction with Linux/FKI | FKI could act as the VMM/supervisor inside the L4H Linux guest or control a dedicated VMM process. That architecture changes FKI from a pure in-kernel foreign-thread supervisor into a machine/VM orchestrator and must be designed separately. |
| Hardware acceptance | Limited to hosts with usable VT-x or AMD-V and compatible feature exposure. It cannot satisfy a universal-PC requirement by itself. Intel and AMD evidence must remain separate. |

## B versus E machine-boundary comparison

Here **B** means the ring-3 deep-paravirtualized foreign-domain path validated synthetically in the foreign-domain probes, and **E** means XNU as a nested KVM VM inside an L4H Linux guest.

| Dimension | B: ring-3 deep paravirtualization | E: KVM-inside-guest |
|---|---|---|
| Hardware virtualization | Not required for the basic L4H route. | Required: VT-x or AMD-V. |
| XNU privileged execution | XNU would run in ring 3 or in a deeply rewritten/mediating form; ring-0 semantics must be emulated. | XNU can run as ring-0 guest software in a VM. |
| Kernel fault behavior | Recoverable XNU-domain fault mediation remains unvalidated. The synthetic probe proved a repairable page fault in a user execution context, not recovery of an XNU kernel domain; the upstream statement that a guest-kernel fault stops the guest concerns the Linux guest kernel fault domain, not proof about a separate B domain. | Faults and privileged events have a VM-exit mediation boundary; XNU-specific handling still unvalidated. |
| Syscall entry | Must be translated through trap/syscall-stop semantics or XNU patches. | Hardware syscall/sysenter state is modeled more directly, within feature limits. |
| Interrupts/SMP | Cross-vCPU preemption is only a synthetic validated primitive; production IPI/scheduling semantics remain open. | KVM provides software APIC/IPI machinery, but without APICv/AVIC/posted interrupts and with unmeasured XNU correctness. |
| Implementation complexity | Requires foreign-domain ABI, memory ownership, scheduling, fault mediation, concurrent FKI integration, and possibly upstream changes. | Requires a VMM/machine model, XNU boot adaptation, memory/device architecture, and hardware-specific validation. |
| Universality | Potentially broader across non-virtualization-capable x86 PCs if kernel fault mediation is solved. | Cannot be universal: absent/disabled VT-x/SVM or incompatible feature exposure excludes it. |
| Production safety | Not established. | Not established, despite a stronger machine-boundary shape. |

## Technical hypothesis, not an architecture freeze

E/KVM-inside-guest is the more plausible production-safe machine boundary on hardware with working VT-x or AMD-V because it preserves ring-0 execution and mediates machine-level faults through VM exits. It should be treated as a candidate primary **L4H machine-boundary experiment** for virtualization-capable Intel/AMD hosts. This does not replace the repository's native x86_64 hosted-XNU port objective, and it is architecturally closer to the complementary QEMU/KVM route than to stock-native FKI hosting.

E cannot be the only xnulinux path if the objective includes arbitrary PCs without usable hardware virtualization. B remains architecturally important for that broader compatibility goal, but B still lacks a proven recoverable XNU-kernel-fault boundary and production scheduling/IPI/independent-VSpace semantics.

Therefore this assessment does **not** select a final architecture. The bounded hypothesis is:

1. use E as the preferred experimental L4H machine boundary where VT-x/SVM exists, without treating it as native-port acceptance;
2. keep B as the compatibility/deep-paravirtualization research path where hardware virtualization is absent or E's feature gaps are fatal;
3. do not claim XNU support from either path until an actual XNU boot, syscall/fault recovery, SMP/interrupt validation, rollback, and physical-host acceptance exist.

## Validation performed here

Documentation and pinned-source inspection only. `tests/run-kvmtest.sh` and KVM-inside-guest runtime behavior were not executed in this lane. The appropriate next implementation decision remains open: either a minimal machine ABI for B or a validation-only proof of concept for E.
