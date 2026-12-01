# Proposed x86_64 Linux–XNU cooperation boundary

## Status

This is a design proposal for review. It selects a direction for discussion,
not an executable protocol. It does not change `fki_caps()`, the normal
`xnu.ko` refusal, any Linux entry path, or the ARM64 implementation. No XNU
entry is authorized by this document.

The proposal is to keep Linux as the installed host and add a small,
version-pinned x86_64 cooperation layer to the Linux kernel build used by
liXNU. A normal out-of-tree module callback is insufficient for the required
ownership of syscall entry, synchronous exceptions, address-space changes,
and rollback. The disposable Linux 6.12 hooks in PR #397 are evidence that a
test kernel can dispatch selected callbacks; they are not this interface.

This direction is compatible with the project requirement for native XNU
execution on Linux PCs. Its cost is that supported Linux kernels must be
built with the reviewed liXNU cooperation layer. Distribution and ISO work
remains downstream of a supported runtime.

## Boundary model

The host kernel and XNU must never both own the same CPU state at once. For
the first implementation, one Linux worker task enters a single designated
CPU. Linux continues scheduling on the other CPUs. While the designated CPU
is in XNU mode, a kernel cooperation layer owns the handoff and the XNU
machine layer owns the CPU's execution state. The Linux worker resumes only
after an explicit return or a classified terminal failure has restored the
host state.

This is a single-CPU proposal. It does not include XNU AP bring-up, CPU
hotplug, migration of the XNU owner, or simultaneous XNU execution on
multiple CPUs. Those require later contracts and separate evidence.

| Resource | Linux mode | XNU mode | Return requirement |
| --- | --- | --- | --- |
| CPU and Linux task identity | Linux owns both; the worker is pinned to the selected online CPU. | The cooperation layer retains the Linux owner record; XNU runs on that CPU. | Resume on the same CPU and Linux task, or abort before entry. |
| Physical pages | Linux owns all backing and the reserved XNU extent. | XNU may use only the validated extent and explicitly shared handoff pages. | Tear down translations, scrub the lease, then release the exact lease generation. |
| CR3/PCID and page tables | Linux owns the active root and PCID state. | XNU owns a separately validated root; a minimal return trampoline and handoff control block remain reachable. | Switch to the saved Linux root, invalidate the required translations, and verify root plus PCID before Linux code resumes. |
| GS and syscall MSRs | Linux owns per-CPU GS and syscall-entry MSRs. | XNU owns its pinned per-CPU data and syscall-entry state for its run. | Restore all saved bases and MSRs before invoking Linux C or returning to the worker. |
| IDT and synchronous exceptions | Linux owns the IDT. | XNU handles only the vectors required by its reviewed source ABI. The cooperation layer owns the escape path for classified fatal faults. | Restore and compare the original IDT image before releasing control state. |
| XSAVE and debug state | Linux task state is authoritative. | XNU may use only the feature mask and state format explicitly negotiated for the selected CPU. | Restore the complete saved host image and verify it before return. |
| IRQ, NMI and machine check | Linux owns normal host delivery. | The reviewed design must name the active owner and stack for each event. | An unowned event is terminal; it must not fall through into Linux with XNU CR3/GS active. |

The proposal does not assume that copying Linux kernel mappings into the XNU
root is safe. The mapping composition, trampoline placement, TLB/PCID
invalidation, and all asynchronous event ownership are review gates, not
implementation details left to the loader.

## Entry transaction

The kernel cooperation layer should expose one versioned operation to a
separately named test artifact. Registration and entry are disabled in the
normal distributed build until the full acceptance gates pass. The operation
must perform these steps in order:

1. Validate the request version, CPU vendor/profile, online CPU, Linux task,
   source/build identity, XNU artifact identity, and all preallocated control
   and stack ranges. Reject before changing host state if any field is absent
   or inconsistent.
2. Pin the worker to the designated CPU and acquire an exclusive per-CPU
   owner token. Reject re-entry, concurrent requests, cancellation, and
   CPU-offline transitions. Record the Linux task and CPU identities in
   independently owned control memory.
3. Snapshot the complete host state required by the reviewed kernel/source
   ABI: GPRs, RSP/RIP/RFLAGS, selectors and FS/GS bases, CR0/CR3/PCID/CR4,
   EFER, GDTR/IDTR/LDTR/TR, syscall MSRs, XCR0 and enabled XSAVE components,
   debug state, preemption/IRQ state, and the Linux task/stack envelope.
   The final state list must be pinned to a Linux kernel build and XNU source
   revision; this proposal does not claim the list is already complete.
4. Validate the owned XNU reservation and the complete page-table plan.
   Require disjoint backing for source bytes, staged image, control memory,
   and verifier scratch. Reject writable/executable aliasing and any mapping
   outside the reviewed shared trampoline and reserved XNU extent.
5. Install the reviewed per-CPU entry/exception state and switch address
   spaces in a fixed order. Keep an assembly-only return path reachable from
   both roots. Do not call Linux C while foreign CR3, GS, stack, or extended
   state is active.
6. Enter only the source-pinned XNU handoff symbol with the source-pinned
   register, stack, and boot-argument contract. `LC_UNIXTHREAD` and an
   artifact RIP are inspection metadata; neither alone authorizes entry.

Every step after the first host-state mutation needs a reverse-order rollback
path. A failed restore must retain or quarantine the CPU and memory lease and
must not return through unvalidated Linux state. The exact order is a required
review artifact before executable entry work begins.

## Return, faults, and shutdown

Normal return is an explicit XNU-to-host handoff through the shared assembly
trampoline. It carries a versioned stop record containing the owner token,
CPU/task identity, stop kind, exact RIP/RSP, vector/error/address metadata,
and the XNU build identity. The host validates the complete record before
restoring Linux. An unknown, duplicate, nested, or stale stop is terminal.

Recoverable XNU faults remain inside the source-pinned XNU exception path.
The cooperation layer may accept only specifically reviewed host-return
faults, with an exact vector, RIP range, owner token, and saved host envelope.
An unclassified synchronous fault, nested fault, double fault, NMI, machine
check, or interrupt with no named owner cannot be converted into success or
resumed through Linux C. The production exception matrix must explain the
active IDT gate, stack, and terminal action for every relevant vector before
entry is enabled.

Hosted-task shutdown is a distinct terminal handoff. XNU requests halt or
restart through the versioned stop ABI; the host restores Linux state, removes
XNU translations and callbacks, verifies the reservation is scrubbed, and
releases the exact owner and memory generations once. A real host reboot is
not the normal guest shutdown path. Failure at any teardown step leaves the
host responsive only if the saved-state checks pass; otherwise the CPU and
memory remain quarantined until reboot.

## Build and compatibility contract

The build must identify an exact Linux source/configuration and exact XNU
source/configuration, SDK/KDK, toolchain, and target BootKC. The current
public XNU build `xnu-12377.121.6` / macOS 26.5 does not match Tahoe
26.7.3/25G342's reported XNU `12377.161.15.701.48~2`. The mismatch blocks
using that build to define the target entry ABI.

The cooperation layer must be built into the pinned Linux kernel or delivered
as an explicitly versioned in-tree extension with kernel-owned entry
integration. The API must reject unknown versions and incompatible kernel
configs. Normal x86_64 modules remain fail-closed; a compile-time test target
must be separate, opt-in, and never autoloaded. ARM64 build and runtime
artifacts remain on their existing path and are tested independently.

## Review and acceptance gates

| Gate | Required evidence before advancing |
| --- | --- |
| Design review | Review the owner model, complete state list, CR3/PCID composition, syscall/exception/MSR rules, NMI/IRQ/MCE ownership, stop ABI, and reverse-order rollback against the pinned Linux and XNU sources. Reject the proposal if any event has no safe owner. |
| Kernel API test | On a disposable VM, validate ABI/version refusal, exclusive CPU ownership, same-task/same-CPU enforcement, registration removal, stale/duplicate stop rejection, and callback/module lifetime. This is still not XNU execution. |
| Synthetic entry | Use the reviewed cooperation entry to run a test-owned shim through normal return, abort, controlled recoverable faults, fatal faults, and shutdown classification. Compare the full saved Linux state and prove the host remains usable. |
| Target artifact and ABI | Obtain or independently pin XNU source/configuration matching Tahoe 26.7.3, then bind the target BootKC, handoff symbol, boot arguments, and fixup rules to that source. |
| XNU test boot | Only after the prior gates pass, use a separately named test artifact in a disposable VM to reach a recorded XNU console and clean XNU-initiated shutdown. Preserve the normal refusal path. |
| Physical Intel | Complete the full native route and host-integrity record on one identified physical Intel Linux PC. |
| Physical AMD | Complete the same route on a separately identified physical AMD Linux PC; do not inherit the Intel result. |
| ARM64 regression | Pass the existing ARM64 module build and runtime smoke after every shared loader/FKI change. |
| Distribution | Produce an installable ISO only after at least one supported native profile has reproducible installation, boot, runtime, and recovery behavior; list validated hardware profiles without claiming universal compatibility. |

The current PR #397 mediation probe passes only part of the kernel API test:
its opt-in Linux 6.12 test hooks dispatch one synthetic syscall and selected
`#PF`/`#GP` callbacks. They do not prove exclusive CPU ownership, host-state
transfer, address-space composition, XNU entry, production fault recovery,
shutdown, or either physical host profile.

## Decision requested by this proposal

Review whether a version-pinned Linux cooperation layer with single-CPU
ownership is the project route for native x86_64 hosting. If accepted, the
next implementation unit is the kernel-owned owner-token and entry/return
ABI in a disposable test kernel; no production FKI capability or XNU loader
integration follows automatically. If rejected, the project needs a different
native design before those implementation gates can be satisfied.
