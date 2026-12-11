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

### Linux progress while the owner CPU is ceded

Keeping the other CPUs in Linux does not guarantee forward progress. Linux
cross-CPU TLB invalidations, stop-machine rendezvous, CPU-hotplug operations,
and other IPI-based work may wait for an acknowledgement from the designated
CPU. If that CPU cannot service Linux-owned requests safely while XNU state is
active, a waiter may stall or the host may continue with stale translations.
This proposal does not claim that Linux makes progress while the owner CPU
executes XNU.

Before XNU entry is implemented or authorized, a design pinned to an exact
Linux source and configuration must choose and prove one of these mechanisms:

- A Linux-owned IPI service path with a reviewed switch/restore sequence that
  services every in-scope vector and acknowledgement without running general
  Linux C under XNU CR3, GS, or stack state; or
- An enforced quiescence protocol that prevents every operation requiring
  service from the ceded CPU, including TLB shootdowns, and proves its
  timeout and memory-safety behavior.

Neither mechanism is defined or validated by this proposal or PR #397. The
kernel API and synthetic-entry gates must enumerate the relevant IPI vectors
and wait paths, then demonstrate bounded completion and host-memory safety
under SMP stress. Until one mechanism passes design review and tests, entry
remains disabled. Keeping other CPUs scheduled is not sufficient evidence.

| Resource | Linux mode | XNU mode | Return requirement |
| --- | --- | --- | --- |
| CPU and Linux task identity | Linux owns both; the worker is pinned to the selected online CPU. | The cooperation layer retains the Linux owner record; XNU runs on that CPU. | Resume on the same CPU and Linux task, or abort before entry. |
| Physical pages | Linux owns all backing and the reserved XNU extent. | XNU may use only the validated extent and the dedicated shared handoff allocation. | Tear down translations, scrub the lease, then release the exact lease generation; keep handoff backing pinned through return. |
| Handoff pages | Linux cooperation layer owns and pins a dedicated, page-aligned allocation outside the XNU reservation, image, stacks, and scratch. | The trampoline is executable; the separate host-control page is read-only to XNU; XNU writes only its dedicated stop-record page while it owns the CPU. | Linux consumes the stop record only after restoring and verifying its own state, then releases the exact allocation generation. |
| CR3/PCID and page tables | Linux owns the active root and PCID state. | XNU owns a separately validated root; only the reviewed shared handoff allocation and XNU reservation remain mapped. | Switch to the saved Linux root, invalidate the required translations, and verify root plus PCID before Linux code resumes. |
| GS and syscall MSRs | Linux owns per-CPU GS and syscall-entry MSRs. | XNU owns its pinned per-CPU data and syscall-entry state for its run. | Restore all saved bases and MSRs before invoking Linux C or returning to the worker. |
| IDT and synchronous exceptions | Linux owns the IDT. | XNU handles only the vectors required by its reviewed source ABI. The cooperation layer owns the escape path for classified fatal faults. | Restore and compare the original IDT image before releasing control state. |
| XSAVE and debug state | Linux task state is authoritative. | XNU may use only the feature mask and state format explicitly negotiated for the selected CPU. | Restore the complete saved host image and verify it before return. |
| IRQ, NMI and machine check | Linux owns normal host delivery. | The reviewed design must name the active owner and stack for each event. | An unowned event is terminal; it must not fall through into Linux with XNU CR3/GS active. |

The shared handoff allocation has a fixed, reviewed virtual layout in the
Linux and XNU roots. Its Linux-owned control page holds the immutable owner
token, CPU/task identity, lease generation, and saved-state handle; Linux
initializes it and XNU maps it read-only. A distinct stop-record page is
writable by XNU only while the owner CPU is ceded; the host does not read or
change it until the return trampoline has restored and verified Linux state.
The Linux cooperation layer keeps both pages pinned and disjoint from the XNU
reservation, source bytes, staged image, stacks, and verifier scratch. The
page-table verifier must check each allowed virtual and physical range,
permissions, and aliases. This layout is a requirement for review, not
evidence that the current Linux/XNU mappings can safely be composed.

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
   Require disjoint backing for source bytes, staged image, XNU stacks, the
   shared handoff allocation (trampoline, host-control page, and stop-record
   page), and verifier scratch. Permit in the XNU root only the explicitly
   reviewed handoff mappings and reserved XNU extent. Verify every allowed
   virtual and physical range and its permissions; reject writable/executable
   aliases and every unreviewed mapping.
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
trampoline. XNU publishes a versioned stop record in the dedicated stop-record
page at its fixed, reviewed virtual address. It contains the owner token,
CPU/task identity, lease generation, stop kind, exact RIP/RSP,
vector/error/address metadata, and XNU build identity. The trampoline switches
to the saved Linux root and restores the host execution context before Linux
validates the complete record or resumes the worker. An unknown, duplicate,
nested, or stale stop is terminal.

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
| Design review | Review the owner model, complete state list, shared handoff allocation and permissions, CR3/PCID composition, syscall/exception/MSR rules, NMI/IRQ/MCE ownership, stop ABI, IPI/TLB progress, and reverse-order rollback against pinned Linux and XNU sources. Reject the proposal if any event lacks a safe owner. |
| Linux progress while ceded | Against the pinned Linux build, prove every in-scope IPI/TLB wait path completes through a reviewed service path or enforced quiescence protocol, with bounded behavior and no stale translations. If this is unresolved, XNU entry remains disabled. |
| Kernel API test | On a disposable VM, validate ABI/version refusal, exclusive CPU ownership, same-task/same-CPU enforcement, registration removal, stale/duplicate stop rejection, and callback/module lifetime. Exercise the selected IPI/TLB progress mechanism under SMP stress. This is still not XNU execution. |
| Synthetic entry | Use the reviewed cooperation entry to run a test-owned shim through normal return, abort, controlled recoverable faults, fatal faults, and shutdown classification. Exercise Linux cross-CPU IPI/TLB operations while the shim runs. Compare the full saved Linux state and prove the host remains usable. |
| Target artifact and ABI | Obtain or independently pin XNU source/configuration matching Tahoe 26.7.3, then bind the target BootKC, handoff symbol, boot arguments, and fixup rules to that source. |
| XNU test boot | Only after the prior gates pass, use a separately named test artifact in a disposable VM to reach a recorded XNU console and clean XNU-initiated shutdown. Preserve the normal refusal path. |
| Physical Intel | Complete the full native route and host-integrity record on one identified physical Intel Linux PC. |
| Physical AMD | Complete the same route on a separately identified physical AMD Linux PC; do not inherit the Intel result. |
| ARM64 regression | Pass the existing ARM64 module build and runtime smoke after every shared loader/FKI change. |
| Distribution | Produce an installable ISO only after at least one supported native profile has reproducible installation, boot, runtime, and recovery behavior; list validated hardware profiles without claiming universal compatibility. |

The test-only probes in [#397](https://github.com/Personed/liXNU/pull/397) and
[#401](https://github.com/Personed/liXNU/pull/401) pass part of the kernel API
test. PR #397's opt-in Linux 6.12 hooks dispatch one synthetic syscall and
selected `#PF`/`#GP` callbacks. PR #401's [Linux 6.12 QEMU run
#46768309609](https://github.com/Personed/liXNU/actions/runs/46768309609)
exercised a synthetic owner token bound to task, CPU, and generation: matching
dispatch, refusal for non-owner and wrong-CPU calls, stale and duplicate token
rejection, owner release, close-time revocation followed by a fresh claim, and
the no-owner `-ENOSYS` fallback while the test module was loaded. It also
exercised controlled faults and module unload.

These purpose-built test-kernel hooks do not prove production CPU ownership or
general Linux IPI/TLB progress and quiescence while a CPU is ceded. They also
do not prove host-state transfer, address-space composition, XNU entry/return,
production fault recovery or shutdown, a match to Tahoe 26.7.3's target XNU
source, or either physical Intel or AMD profile.

PR [#406](https://github.com/Personed/liXNU/pull/406) separately probes one
Linux v6.12 synchronous kernel-range TLB flush in a disposable QEMU guest. It
enables `CONFIG_DEBUG_PAGEALLOC` and boots with `debug_pagealloc=on` so
`vfree()` takes the synchronous path. The target CPU masks interrupts before
waiting for either call-function vector in its local APIC IRR, then measures
the IRQ-off window; the remote callback completes after the test restores
interrupts. This narrows uncertainty about that specific `vfree()` path; it
does not test `native_flush_tlb_multi()`, keep a Linux service path active
under XNU, or prove progress for a ceded CPU. The Linux progress gate remains
open.

PRs [#410](https://github.com/Personed/liXNU/pull/410) and
[#413](https://github.com/Personed/liXNU/pull/413) add user-mm TLB cases to
the disposable Linux v6.12/QEMU TCG probes. Run
[#46801926593](https://github.com/Personed/liXNU/actions/runs/46801926593)
passed `mprotect(PROT_NONE)` (`freed_tables=0`) and a touched 4 MiB `munmap()`
(`freed_tables=1`) in both owner/target vCPU directions, 0→1 and 1→0. All
four records observed `CALL_FUNCTION_SINGLE_VECTOR` (`0xfb`) and completed
after the target restored interrupts; the kernel-range case, module unload,
and guest shutdown also passed. This establishes direction coverage for
these test-only Linux paths. It does not implement the proposed service or
quiescence mechanism, and does not prove IPI/TLB progress while XNU owns a
CPU. The ceded-CPU progress gate remains open.

The [bounded Linux 6.12 TLB service probe contract](x86_64-linux-6.12-tlb-service-probe-contract.md)
defines a possible next test-only step. It requires a reviewed assembly
entry/return design and distinct synthetic CR3/PCID, GS, and stack state before
any bridge is implemented. Passing that probe would cover one callback only;
it would not close the broader service/quiescence gate or authorize XNU entry.

## Decision requested by this proposal

Review whether a version-pinned Linux cooperation layer with single-CPU
ownership is the project route for native x86_64 hosting. If accepted, the
next implementation unit is the kernel-owned owner-token and entry/return
ABI in a disposable test kernel, with the shared-page and IPI/TLB gates above
kept closed until they pass. This does not authorize production entry,
production FKI capability, or XNU loader integration. If the pinned Linux
build cannot safely service or quiesce the ceded CPU, the project needs a
different native design before entry work can proceed.
