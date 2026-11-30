# x86_64 entry-strategy and control-memory ownership contract

## Status and scope

This is a validation-only integration contract. It connects the source-pinned XNU entry facts, control/memory ownership matrix, host entry/return evidence, synthetic page-table validation, boot-table transition contract, and the exact limits of the disposable CR3-switch probe. Its purpose is to make the next implementation decision reviewable without selecting a route.

This document does not authorize entry into XNU, additional CR3 use beyond the existing disposable probe, an XNU patch, chained-fixup execution, a stable ABI, production use, or physical Intel/AMD claims. `XNU_PREBOOT_LONG` remains rejected and unmodeled in FKI ABI v1, and `_start+0x5c` remains only a structural anchor, not an authorized entry point.

## Integrated evidence inputs

The following records are inputs, not independent authorization:

- `docs/x86_64-entry-abi-source-pin.md` pins the public XNU BSP entry environment: 32-bit protected mode, paging disabled, flat segments, `%eax` carrying the kernbootstruct pointer, initial `%esp` from `low_eintstack` in `__HIB`, and unpinned incoming interrupt/NMI/debug state. It also records the source bootstrap table shape and the post-transition path toward `_vstart`.
- `docs/x86_64-control-memory-ownership.md` classifies memory/control ownership but leaves CR0, CR3/PCID, CR4, EFER, GDTR, IDTR, RFLAGS, debug state, segment state, XSAVE, FS/GS bases, rollback, and several early side effects unresolved.
- `docs/x86_64-entry-architecture-decision.md` records that protected-mode and INIT/SIPI-style routes remain blocked or unresolved by missing injection/ownership evidence, while cooperative patched long-mode handoff is only not blocked by that specific physical-CPU-possession gap.
- `docs/x86_64-cpu-quiescence-decision.md` records that ordinary Linux CPU hotplug, cpuhp, hotplug blocking, and `stop_machine` are not sufficient production-safe CPU ownership or quiescence mechanisms.
- `docs/x86_64-entry-return-contract.md` provides Linux-to-Linux boundary evidence and controlled test-only #PF/#GP recovery evidence. That evidence does not enter XNU, switch to a foreign root, route production exceptions, or cover NMI.
- `docs/x86_64-synthetic-pte-validation-contract.md` and `docs/x86_64-boot-table-transition-contract.md` bind memory ownership, lease generation, placement, audit, mappings, serialization, TLB/PCID policy, shutdown, aliases, callbacks, rollback, scrub, release, and quarantine. They do not authorize installation.
- `docs/x86_64-address-space-coexistence.md` records unresolved Linux/XNU high-memory layout conflicts and hard KPTI/full-CR3/PCID namespace obligations.

These inputs are complementary. Passing any one of them does not relax the requirements of another.

## Exact boundary of the disposable CR3-switch probe

The `tests/x86_64/cr3-switch` probe installs two test-owned copies of the active Linux root and restores the original CR3. The positive QEMU TCG runs use the `Haswell-v4` and `EPYC-v4` CPU models. Each requires one possible CPU, 4 KiB `PAGE_SIZE`, four-level paging with LA57/LAM/LASS-clear CR4, EFER.NX enabled, plain physical addresses, PCID disabled, kernel page-table isolation disabled, and memory encryption absent. Both copies preserve every existing Linux mapping.

The probe maps distinct owned sentinel pages at the same VA in the two copies. It tests an unused lower-half VA, with each root mapping the same unused lower-half VA to a distinct owned sentinel page. It also tests XNU's high bootstrap alias `0xffffff8000000000`, which shares PML4 index 511 with Linux kernel text. The occupied-text control uses Linux's exported `schedule()` symbol, rather than code in the test module. For the high alias it uses a vacant entry in a private copy of the Linux PDPT and checks preservation of the remaining entries. A synthetic occupied alias goes through the same guarded dispatcher used by the live path, and its callback counter must remain zero. The mappings are read-only, supervisor-only, non-global and NX. After `INVLPG` under the Linux root, the probe reads the first sentinel and then reads the second through the same VA after changing CR3 again. With preemption and maskable interrupts disabled, it verifies both translations and exact CR3 restoration for normal and cooperative-abort paths. A two-possible-CPU guest must refuse before any switch.

The probe does not evidence foreign-root safety. It recovers one deliberately injected #PF for the known absent page after the high alias using Linux's exception-table fixup while a private copy of the Linux root is active, then checks the live Linux CR3 before restoring IRQs or preemption. It does not use XNU tables, remove or replace Linux mappings, compose KPTI user/kernel roots, exercise PCID, run on multiple CPUs, handle NMI/IRQ/#GP/machine check or any other #PF under a private root, tolerate concurrent page-table edits, prove TLB namespace separation, establish foreign execution shutdown, or validate physical Intel/AMD hardware. It is an input to serialization/restoration design, not permission to install a boot table or enter foreign code.

## Strategy comparison without route selection

| Strategy | What it would mean | Evidence already available | Blocking obligations |
| --- | --- | --- | --- |
| Protected-mode reproduction | Reproduce the source-pinned `_start`/`pstart` environment: 32-bit protected mode, paging disabled, flat segments, boot-argument pointer in `%eax`, low boot stack, and XNU's own CR4/EFER/CR3/CR0 transition. | Source pin and artifact entry-sequence decoding show the unmodified sequence. Memory placement and synthetic table validation exist. | Requires controlled departure from Linux long mode, exact CPU/control ownership, unpinned interrupt/NMI/debug inputs, GDT/segment state, rollback while paging/Linux execution are unavailable, exception recovery, and CPU quiescence. No module-safe mechanism is established. |
| Direct long-mode anchor reuse | Skip the protected-mode prefix and enter existing unmodified bytes at a later structural anchor after reproducing every skipped side effect exactly. | `_start+0x5c` is decoded as a structural anchor and the post-far-jump path is pinned. | The anchor is not an authorized ABI. The host would have to reproduce/rebase tables, descriptors, control registers, stack, `%edi` upper-bit semantics, and every skipped ordering effect before the point where unmodified XNU code resumes its own canary and `_vstart` setup without a patch. Any missed side effect is silent corruption. |
| Cooperative patched long-mode handoff | Use a reviewed XNU patch and explicit handoff contract so Linux retains or mediates CPU/control ownership while XNU starts in long mode. | The entry-architecture matrix says only that this category is not blocked by the physical-CPU injection gap. Boundary and CR3 probes provide host-state inputs. | Requires a reviewed patch, exact replacement entry ABI, ownership mediation for control registers and address spaces, exception/syscall/NMI design, Linux/XNU mapping composition, rollback, and proof that skipped or replaced source behavior is unnecessary or reproduced. |

No route is selected. The protected-mode route is faithful but control-invasive. Direct anchor reuse avoids a patch but makes skipped-state reconstruction fragile and unpinned. A patched cooperative route may reduce CPU-possession requirements but does not solve address-space, exception, syscall, or rollback ownership. These are comparative constraints, not viability claims.

## Ownership obligations common to every strategy

A future design must assign exact ownership and restoration for CR0, CR3 root/PCID, CR4 including LA57/PCIDE, EFER including LME/NXE, GDTR, IDTR, segment selectors/bases, RFLAGS/interrupt state, debug state, XCR0/XSAVE, FS/GS/KERNEL_GS bases, CPU identity, Linux task identity, and every early side effect pinned in the entry source. Host memory outside the owned reservation remains forbidden. Linux task and CPU identity remain host-owned.

CPU identity and CPU execution ownership are distinct obligations. CPU identity is host-owned accounting: the design must pin the Linux CPU/task that starts a transaction and detect migration or reuse. CPU execution ownership or mediation is strategy-dependent. Protected-mode reproduction and direct anchor reuse would put foreign instructions in control of execution for at least the transition window, while a cooperative patched handoff might mediate that control under a reviewed ABI. The existing probes do not authorize any of those execution-ownership models.

The source pin also names early side effects that rollback cannot ignore: `vstart_idt_init(TRUE)` installs boot IDT state, and XNU writes `EARLY_GSBASE_MAGIC` to `MSR_IA32_GS_BASE` before the memory guard. The memory guard is therefore not the first side effect. Each strategy must classify those effects as executed by unmodified XNU, reproduced by the host, replaced by a patch, or removed by the selected handoff, and rollback must reverse or reject every partial setup in the correct order.

The physical reservation is temporarily transferred only under a bounded lease/ownership transaction with exact generation, scrub, release, or quarantine. Bootstrap page-table memory and low/high boot-stack contents would be foreign-controlled during any real execution while Linux retains backing. Lease generation prevents stale release only; it is not execution or TLB quiescence proof.

## Entry and handoff object classification

| Object or state | Strategy-independent part | Strategy-dependent part |
| --- | --- | --- |
| Physical reservation, provider identity, base/size/alignment/generation | Ownership, containment, scrub/release/quarantine discipline are required for every route. | None; loss or staleness blocks every route. |
| BootKC bytes, segment copies, zero-fill, outer/kernel headers, fixup blob | Artifact layout, byte identity, placement, containment, and mapping requirements can be validated without entering XNU. Chained fixups remain unapplied. | Runtime relocation/fixup ownership and whether patched entry changes consumption order. |
| `boot_args`, EFI memory map, ADT/device tree | Input containers must be complete, owned, non-overlapping, and describe only owned memory. | Exact physical/virtual addresses, `%edi` upper bits, revision/profile fields, and whether a patch changes the handoff representation. |
| Bootstrap PML4/PDPT/PTD inventory | The source-pinned initial shape, 4 GiB large-leaf aperture, low/high alias relationship, owned-extent containment, and audit requirements are shared inputs. | Exact rebase state before entry, installation timing, whether tables are host-prebuilt or XNU-rebased, CR3/PCID use, and rollback mutation semantics. |
| Low boot stack backing in `__HIB` | The backing bytes and ownership accounting exist independent of route. | Whether entry actually uses `low_eintstack`, a replacement low stack, or no protected-mode stack; required mappings and rollback contents. |
| High boot-stack alias | Unmodified post-entry XNU raises and aligns the boot stack in the high window, so high-alias mapping correctness is a shared concern. | Whether patched/direct entry reaches that source path unchanged, when the alias becomes live, and how it is removed or rolled back. |
| XNU entry code bytes | The artifact bytes and structural decode are independent evidence. | Authorized entry target, executable mapping, permissions, patch state, and whether skipped instructions must execute. |
| Host or patch shim entry code, entry stack, and handoff block | No strategy-independent layout exists today. | Entirely strategy-dependent; these objects cannot be modeled as final handoff objects until a route and ABI are reviewed. |
| Linux entry/exception/syscall mappings | Linux host ownership and restoration obligations are independent. | Whether they remain present in a foreign/transition root and how KPTI, PCID, IDT, GS, and syscall behavior are mediated. |

The strategy-independent rows permit more validation-only memory/layout work. They do not make the strategy-dependent rows optional. If an object is needed only by one route, it must not be hard-coded into a route-neutral ABI.

## Proof gates before any implementation lane

Before any lane implements entry or installation-adjacent behavior, the accepted design must require and name evidence for:

1. exact artifact/source/config identity, entry-sequence decode, artifact hash, BootKC layout, fixup metadata, and the selected strategy profile;
2. exact reservation ownership, lease generation, layout/aperture validation, final placement, audit, mappings, byte identity, mutation detection, and no host memory outside the reservation;
3. a complete inventory of strategy-dependent entry code, low/high stacks, handoff metadata, bootstrap tables, aliases, and callback memory;
4. paging mode and control-state policy for four-level versus LA57 operation, EFER.NXE, CR0.WP, CR4.PCIDE/LA57, memory type, table-write ordering, TLB invalidation, and PCID namespace;
5. Linux/XNU address-space composition, including KPTI user/kernel transition mappings and high-memory conflicts;
6. serialization around any future CR3 or control-register transition, CPU identity versus execution-ownership boundary, CPU/hotplug exclusion, interrupt/NMI/machine-check policy, and rollback while Linux execution is or is not available;
7. production exception and syscall ownership design, including nested faults, fatal faults, GS/IDT/stack behavior, and no C callback while foreign state is active;
8. shutdown, callback completion, foreign execution quiescence, alias removal, translation cleanup, host-state restoration, scrub, exact-generation release, or reboot-scoped quarantine;
9. disposable-VM evidence separately for Intel and AMD profiles where the design claims CPU-specific coverage, without treating QEMU as physical acceptance.

No implementation may begin by assuming that the existing CR3 probe, boundary probe, synthetic table audit, or lease evidence satisfies these gates.

## Required future negative classes

The implementation design must include non-vacuous negatives for at least:

- stale lease generation, mutated BootKC bytes, wrong mapping permissions, missing low/high alias, unowned low memory, host memory outside the reservation, and incomplete construction;
- mixed protected-mode/long-mode assumptions, wrong entry target, wrong `%edi`/boot-argument identity or upper bits, wrong boot-stack backing, missing handoff object, wrong bootstrap-table rebase state, and missing or misclassified rollback for `vstart_idt_init(TRUE)`/`EARLY_GSBASE_MAGIC`;
- wrong paging depth or LA57 state, NX use with NXE disabled, CR0.WP mismatch, PCIDE/nonzero-PCID mismatch, wrong memory type, table mutation without serialization, incomplete TLB/PCID invalidation, and stale translations;
- fault before installation, fault after possible foreign execution, nested fault, unexpected NMI/IRQ/machine check, concurrent CPU/hotplug activity, late callback, missing alias cleanup, and missing translation cleanup;
- release before quiescence, scrub failure, stale-generation release, reuse after quarantine, partial rollback, wrong rollback ordering, and failure to restore host control state.

A negative that cannot distinguish its failure class from generic success or generic cleanup is vacuous and insufficient.

## Rollback and release boundary

Every future implementation must fail closed before entry when any proof gate is missing. After any control-state transition begins, rollback must be explicitly ordered and auditable: stop or exclude foreign execution, complete or reject callbacks, remove aliases, invalidate translations, restore host control state in reverse dependency order, validate Linux state, scrub memory, and only then release the exact lease generation. If any step cannot be proven, the memory remains owned, leased, or quarantined until reboot.

The correct rollback for protected-mode reproduction, direct anchor reuse, and patched long-mode handoff may differ. A future design must not reuse one rollback sequence blindly across strategies.

## Explicit non-goals

This contract does not implement or authorize XNU entry, protected-mode reproduction, a direct `_start+0x5c` jump, a patched long-mode handoff, chained fixups, CR3 installation beyond the existing probe, CPU possession, INIT/SIPI, AP startup, MSR/IDT manipulation, syscall routing, production shutdown, a stable ABI, physical Intel/AMD validation, or use on a normal host. It only defines the integrated evidence boundary that a future route-specific design must satisfy.
