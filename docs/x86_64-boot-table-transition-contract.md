# x86_64 boot-table transition contract

## Status and scope

This is a validation-only contract for a future transition from privately validated synthetic x86_64 page-table bytes to any real boot-table installation. It is derived from the lease-backed VM evidence merged in #295 and the validation-only synthetic table contract merged in #293/#294.

This document does not authorize implementation. It does not authorize a CR3 write, XNU execution, chained-fixup execution, a real boot page-table installation, a production interface, a stable ABI, or physical Intel/AMD support. Any future implementation lane requires separate explicit authorization.

## Inputs that must already be proven

A transition candidate may be considered only after all of the following are tied to the same transaction:

1. exact owned or leased physical extent, provider kind, physical base, size, alignment, and exact lease generation;
2. pinned BootKC layout and aperture validation for the actual base before any write;
3. final post-rebase placement validation of the page-aligned early-table region before the first table-image write;
4. construction completeness of every required table page and leaf, including entry stack, entry code, handoff data, outer/kernel headers, fixup blob, boot arguments, MemoryMap/ADT, copies, zero-fill, and bootstrap allocations when those objects exist;
5. final audit of the rebased image, including owned-extent containment, physical-address width, malformed-entry rejection, same-path cycle rejection, bounded termination, partial-overlap rejection, and intended exact-alias validation;
6. low/high mappings and effective write/NX/user permissions for every required handoff object;
7. byte identity of the staged BootKC bytes, kept separate from synthetic permission evidence;
8. mutation-after-validation detection and fail-closed rejection;
9. explicit handling of entry stack and additional handoff objects. If those objects are not yet modeled, they remain dependencies blocking any implementation rather than optional omissions.

The exact lease generation must remain live through validation, installation preparation, and any future installation attempt. A stale generation, changed base/size/provider, mutation, missing object, missing negative, or unsupported alias makes the candidate invalid.

## Serialization and installation boundary

If a future lane is ever authorized to install a table root, installation must be one serialized transaction. The design must define:

- which CPUs participate and which are excluded;
- how concurrent loaders, unloads, CPU hotplug, interrupts, NMIs, machine checks, and callbacks are excluded or bounded;
- the exact ordering of validation, quiescence, root installation, TLB/PCID invalidation, first use, validation of use, rollback, and release;
- how the old root and host mappings are preserved and restored;
- how installation failure is distinguished from post-installation foreign execution failure.

No atomicity may be assumed from a single CR3 write. The transaction must fail closed if any required serialization or rollback primitive is unavailable. Until such a design is separately accepted and implemented, boot-table installation remains prohibited.

## TLB, PCID, and CPU-state obligations

The future design must specify the exact TLB invalidation scope for every root or leaf transition, including global pages, PCID-enabled and PCID-disabled operation, other CPUs, stale translations, and ordering relative to CR3 replacement. PCID use requires explicit feature validation and separation of root physical address from PCID low bits.

Entry and exit faults must have defined ownership before installation. The design must classify expected faults, unexpected faults, fatal faults, nested faults, NMI/machine-check behavior, and the exact state captured for diagnosis. A synthetic audit never proves CPU permission enforcement, TLB behavior, or foreign-kernel quiescence.

## Shutdown, quiescence, aliases, and callbacks

A successful installation transaction must define shutdown before memory release. Shutdown evidence must establish that foreign execution has stopped, no asynchronous callback can still reference the memory, required aliases have been removed, stale translations cannot be reused, and host control state has been restored in reverse dependency order.

Alias removal must cover every intentionally exact low/high alias and every temporary validation or bootstrap alias. Removing an alias must not destroy the canonical mapping before callbacks and foreign execution are quiescent. Callback completion must be tied to the transaction; unknown or late callbacks are terminal failures.

Lease generation prevents stale provider release only. It is not quiescence proof. If shutdown or quiescence cannot be proven, the memory must remain owned, leased, or quarantined until reboot.

## Failure, rollback, and memory-release ordering

Every failure class must have a deterministic outcome before implementation begins:

| Failure class | Required outcome |
| --- | --- |
| invalid input, stale generation, mutation, placement/audit/mapping failure | no installation, no partial use, preserve/scrub/release according to the already-validated lease rules |
| serialization or quiescence primitives unavailable before installation | no installation and no foreign/translation use; because the memory was never exposed to foreign execution or a translation root, exact-generation release or quarantine according to scrub result |
| TLB/PCID invalidation unavailable or incomplete | no installation or rollback before any foreign use |
| fault before foreign execution | rollback without foreign-resume ambiguity |
| fault after possible foreign execution | do not release memory until shutdown/quiescence proof exists; otherwise quarantine until reboot |
| callback or alias cleanup failure | fail closed and retain/quarantine memory |
| scrub verification failure | retain/quarantine the lease and refuse later reuse |

Rollback must occur in reverse order: stop foreign execution, complete or reject callbacks, remove aliases, invalidate translations, restore host control state, validate host state, scrub memory, and only then release the exact generation. No release may occur while a CPU, TLB entry, callback, alias, foreign object, or installed translation root can still reference the memory.

## Paging mode, control state, and table-memory ordering

The future design must pin the paging mode before validation: four-level paging without LA57 or five-level paging with LA57 enabled. It must reject mixed assumptions, validate CR4.LA57 and the actual table depth consistently, and keep acceptance evidence separate because a four-level synthetic audit does not validate five-level translation. Root width, canonical-address rules, physical-address width, leaf sizes, and all negatives must be repeated or explicitly parameterized for the selected mode.

The design must validate and restore the relevant control state exactly: EFER.NXE governs executable/NX interpretation, CR0.WP governs supervisor write enforcement, and CR4.PCIDE governs whether PCID low bits are meaningful. Synthetic permission evidence is not CPU enforcement. Any future installation must snapshot host values, validate feature support, reject unsupported combinations, install only the planned values, and restore host state in reverse order. Reserved bits, NXE-disabled NX use, PCIDE-disabled nonzero PCIDs, and mismatched LA57/table-depth combinations are invalid.

The table pages themselves require ordering and memory-type rules. Writes to table bytes must be ordered before root publication; subsequent mutations require the same serialization and invalidation protocol as installation. The design must define cacheability/memory type, ordering with respect to the validating CPU and any other CPU, and the fence/serializing operations required before and after root or control-register changes. Future negatives must cover unsupported paging mode, wrong LA57 depth, NXE-disabled NX, CR0.WP mismatch, PCIDE/nonzero-PCID mismatch, stale memory ordering, wrong memory type, mutation without serialization, and missing reverse-order control-state restoration.

## Required evidence in any future implementation lane

Before any real installation is even claimed, a future implementation lane must provide disposable-VM evidence for construction completeness, same-base/size/provider/generation binding, placement and audit finality, mutation rejection, serialization refusal when primitives are absent, TLB/PCID policy validation, entry/exit fault classification, shutdown/quiescence failure handling, alias cleanup, callback completion, deterministic rollback, exact-generation release after success, quarantine after unproven shutdown or scrub failure, and reuse refusal after quarantine.

Intel and AMD VM profiles must remain separate. QEMU/KVM evidence is not physical-host acceptance, and QEMU TCG evidence is never native XNU acceptance. None of these requirements authorize implementation in this documentation lane.

## Explicit non-goals

This contract does not implement or authorize CR3 access, real boot-table installation, XNU execution, chained-fixup execution, APIC/MSR/IDT ownership, CPU possession, syscall routing, production use, stable ABI exposure, physical Intel/AMD claims, or integration with the generic FKI backend. It only records the minimum boundary that a separately reviewed future implementation must satisfy.
