# Synthetic x86 page-table validation contract

This is a validation-only contract for constructing and auditing synthetic x86_64 page tables for the BootKC staging path. It connects existing bounded pieces without expanding their claims:

- `tests/x86_64/test-x86-boot-kc.c` uses a private table image to validate the initial outer-header, embedded-kernel-header, and fixup-blob aliases needed by the pinned fileset handoff.
- `xnu-ko/x86_64_boot_ptd.c` builds the pinned four-page BootPTD shape: 2048 large-leaf slots covering a 4 GiB aperture, with present entries only inside a supplied owned physical interval.
- `xnu-ko/x86_64_page_table_audit.c` audits a private stable snapshot for physical coverage, malformed entries, ownership bounds, a bounded work limit, and effective permissions of expected mappings.
- #292 establishes lease-backed or Linux-owned contiguous-memory ownership evidence. It does not establish XNU execution, page-table installation, translation cleanup, or foreign-kernel quiescence.

This document defines how implementations may validate permissions and mappings in synthetic tables. It does not implement or authorize boot-table installation, CR3 use, XNU execution, or production memory ownership.

## Current validation-only implementation status

The first bounded implementation lane provides the shared userspace/kernel helper `xnu-ko/x86_64_pte_placement.c` and a hardened `xnu_x86_page_table_audit` implementation. Userspace fixtures exercise same-path cycle rejection, independent low/high cross-path table sharing, partial physical leaf overlap rejection, exact same-leaf structural aliases, planned table-image placement, post-rebase rechecking, object overlap negatives, wrong-byte versus wrong-permission separation, and mutation-after-validation rejection.

The follow-up lease-backed disposable-VM lane integrates those helpers with real owned-memory placement evidence in the patched upstream 6.12 test kernel. The probe acquires the exact 128 MiB lease, validates the pinned layout/aperture and final pre-image table placement before writing, stages the synthetic BootKC image, builds a private seven-page synthetic table image inside the lease, audits the final lease-derived physical addresses, checks low/high mappings and effective permissions, separates byte identity from permission evidence, exercises placement/mapping/audit negatives, then scrubs and releases the exact lease generation; a scrub-verification negative instead holds the lease quarantined and proves reuse refusal. This remains validation-only: it does not integrate the generic FKI allocation backend and does not install or use real boot tables, write CR3, execute chained fixups or XNU, or support production/physical-host claims.

## Meaning of synthetic

A synthetic page table is a private byte image whose entries use the x86_64 PTE encoding. It is not installed in CR3, not referenced by a running CPU as a translation root, not part of Linux's own page tables, and not evidence that XNU or any foreign kernel can execute. The audited object must remain stable for the duration of one validation transaction.

Userspace fixture tables may use synthetic physical addresses because they test encoding and logic only. A disposable-VM harness that claims integration with owned memory must place the table bytes and described leaves inside the actual owned or leased physical extent and must derive addresses from that extent. It must not validate an unrelated fabricated snapshot and then claim memory integration.

## Ownership and lifetime

The owner of a synthetic-table transaction is the same kernel component that owns the staging allocation or lease. Userspace planners, shell harnesses, and firmware providers are clients or input sources, not owners. Only the owner may write table bytes through its kernel mapping. Userspace must not inspect or mutate the extent through `/dev/mem` or persistent aliases.

The transaction lifetime is:

1. acquire and validate the owned or leased memory extent before any write;
2. validate the pinned BootKC layout and aperture for the actual base before constructing tables;
3. construct a complete private table image in memory owned by the transaction;
4. audit the image while it is stable and uninstalled;
5. check every expected handoff mapping and permission before treating the layout as valid;
6. capture read-only evidence, scrub written table bytes with the rest of the staging extent, and release the memory according to the allocation or lease contract.

A second concurrent synthetic-table transaction on the same extent is invalid. Failure before release must not expose a partially valid table image. If cleanup or release cannot be proven, the owner keeps the allocation or lease quarantined and prevents unload/reuse rather than reporting success.

In the disposable lease-backed probe, the failed test module does not remain loaded: quarantine is enforced by the provider retaining the lease so any later acquisition or reuse fails closed until the VM is reset. A long-lived production owner would additionally have to prevent its own unload while such a quarantine is active; this validation lane does not implement or authorize that production owner.

## Required construction inputs

A valid transaction must bind these inputs to one generation of one owned extent:

- physical base and size of the owned or leased extent;
- allocation provider kind and, for the lease-backed profile, the exact lease generation;
- effective `NKPT` or equivalent aperture bound from the selected artifact profile;
- selected boot layout metadata and the shared pinned layout validator result;
- physical address width used by the audit;
- one page-aligned planned early-table region base and size, plus the table-image physical base, size, and root physical address;
- metadata inspected from the exact BootKC collection being staged;
- expected virtual-to-physical mappings and permission requirements for each handoff object.

The table image must fit inside the owned extent. The audit snapshot must describe the same bytes that will be used later; copying a validated table afterward requires either a validated exact copy or a new audit of the final bytes. Physical-address rebasing may happen once from a builder template to the actual owned base, and the final rebased image must be audited.

## Table-image placement and non-overlap

The placement plan must assign one explicit page-aligned early-table region inside the owned extent before table construction. The synthetic table image must be page-aligned, nonzero-sized, and wholly contained in that planned region; bytes outside the image but inside the region are unused padding only; other objects must use separate planned regions. A table image outside the planned early-table region is invalid even when it remains inside the broader owned extent.

The region may be a validation-only pre-image metadata region or an artifact-compatible bootstrap/early-tables region. The synthetic table image is validation storage in this lane: even when it models the static `__HIB,__bootPT` contents or a future installed table, its bytes must be separate from the BootKC image bytes. If the region is inside the bootstrap budget, the placement plan must account for it explicitly rather than using unaccounted slack. It must either be the exact assigned span of post-image pinned early tables represented by the synthetic image, or be disjoint validation memory with evidence that it cannot collide with the pinned fixed tables, physmap tables, double-map tables, or other bootstrap allocations modeled for the selected artifact. This contract does not solve real boot-table allocation order or in-place use of `__HIB,__bootPT`; it only prevents ambiguous overlap in synthetic validation evidence.

The early-table region and the final rebased table image must not overlap any of the following physical spans:

- the staged BootKC image span `kaddr..kaddr+ksize`, including copied file bytes and owner-generated zero-fill;
- boot arguments, MemoryMap, ADT/device-tree, and any other boot metadata;
- entry code, entry stack, handoff data, outer/kernel headers, fixup blob, or other handoff objects;
- copy destinations, zero-fill destinations, scratch/readback areas, or source bytes staged inside the owned extent;
- pinned fixed tables, physmap tables, double-map tables, or bootstrap allocations when those spans are part of the selected artifact model, except that an exactly identified post-image span represented by the synthetic table image is identity rather than overlap.

No identity exception in this section permits overlap with the BootKC image span in this validation lane.

Overlap checking must use final physical addresses after the single rebase to the acquired base and must complete successfully before the first table-image write. A plan that overlaps an already prepared object must be rejected without overwriting those bytes. Passing overlap checks on a template before rebase is insufficient. The final rebased image must preserve the same separation, and any later mutation of table base, image base, boot layout, or object placements requires a fresh containment and overlap check before audit evidence is valid.

Negative validation must independently cover at least table/image overlap, table/boot-args overlap, table/MemoryMap or ADT overlap where those objects exist, table/copy-or-zero-fill overlap, table/handoff-object overlap, and a table image partially or wholly outside the planned early-table region.

## Audit requirements

Before any use as staging evidence, the owner must run the full snapshot audit plus the structural checks in this section. Together they must prove that:

- the root and every reachable table page fit inside the audited snapshot;
- the snapshot itself is contained in the owned physical extent;
- every present 4 KiB or 2 MiB leaf is contained in the same owned extent;
- unsupported levels, malformed flags, noncanonical physical addresses, nonzero absent entries, unaligned large leaves, and entries outside the configured physical width fail;
- excessive walks fail at the bounded visit limit, while understanding that the limit is not cycle detection;
- the table is not accepted when it contains no valid leaf;
- intended low and high aliases are both audited when both exist.

The visit budget is a termination bound, not proof of acyclicity. A later implementation must reject reuse of a table page already encountered on the same top-down walk path as a structural cycle, unless a future artifact explicitly documents a recursive mapping and its semantics. Sharing a table page across independent low/high bootstrap paths may be valid when intended; each path still counts as a separate audit visit and must be checked.

Physical leaf overlap must be classified exactly. A partial overlap between physical leaf extents, such as a 4 KiB leaf inside a different 2 MiB leaf, must fail because ownership and byte identity become ambiguous. The exact same physical leaf may appear under more than one virtual address only as an explicit intended alias, such as the pinned low/high bootstrap aliases; those aliases must be documented and independently checked for their effective permissions. Unintended virtual-object overlap is invalid unless the artifact explicitly says the objects share bytes.

The audit proves ownership coverage of the encoded physical addresses. It does not prove that the pointed-to bytes contain the correct collection, zero-fill, entry code, stack, boot arguments, or fixup data. Those byte identities require the separate staging and readback checks.

## Expected mapping and permission requirements

After the full audit, the owner must validate each required handoff object with `xnu_x86_page_table_check_mapping` or an equivalent checker that preserves its semantics. The initial BootKC objects are:

- the outer Mach-O header and load commands, supervisor-writable;
- the embedded kernel header and load commands, supervisor-writable;
- the outer chained-fixup blob, supervisor-readable without a write requirement;
- any entry code, stack, boot arguments, or data object added by a later lane, with object-specific permissions documented before implementation.

Every expected mapping must have a canonical virtual-address span, exact physical equality for the full byte range, contained ownership, and effective permissions derived through all ancestor entries. Permission checks must account for write, execute/NX, and user bits represented by the audit. Readability is a consequence of presence in this bounded model. Effective permissions may be stricter than a leaf because ancestor entries remove rights.

For a candidate layout that requires W^X, use
`xnu_x86_page_table_audit_ranges_no_wx()` with the complete expected range
list. After matching the full root, it rejects a writable/executable range
and any physical overlap between a writable mapping and an executable
mapping, including aliases at different VAs with different leaf sizes. A
read-only, non-executable alias is permitted. This check covers a single
snapshot. The handoff still needs a separate audit of Linux aliases, other
roots and the effective CPU permission controls.

For the pinned high-alias profile, virtual addresses must be derived from the same slide/base relationship used by the BootKC layout. The checker must not accept a mapping merely because a flat-copy guess or unrelated alias happens to contain the bytes.

Negative validation must independently cover absent mappings, wrong physical addresses, wrong write permission, wrong NX/execute permission, wrong user permission, noncanonical ranges, partially overlapping or out-of-owned leaves, unintended virtual-object overlap, malformed entries, snapshot truncation, root outside the snapshot, same-path table-cycle and work-limit behavior, stale lease generation, and mutation after validation. A reused table image after a failed mutation must be re-audited before reuse.

## BootPTD relationship and aperture limits

The BootPTD builder is only one bounded constructor. It creates sparse 2 MiB large leaves inside a supplied owned interval and zero absent entries outside it. Its output may be embedded as a page-directory level in a larger synthetic four-level tree, but the owner remains responsible for the complete root, intermediate tables, aliases, and expected 4 KiB mappings.

Passing the BootPTD builder does not prove the pinned runtime aperture is correct. The layout validator must separately prove that the image and fixed early tables fit below the effective `NKPT` aperture. The synthetic audit must not treat DMA32 or below-4-GiB placement as sufficient when the artifact has a smaller aperture.

The pinned early identity-map shape is hazardous because it begins at physical address zero. Synthetic validation must therefore prove that unowned low-memory leaves are absent or, where a future artifact requires them, are explicitly justified and bounded. Ownership coverage alone does not authorize mapping Linux or firmware memory outside the owned extent.

## Permission-model limitations

The current audit intentionally models only the bits needed by the pinned validation profile: present, write, user, large-leaf form, physical-address width, and NX. It does not model or prove CR0.WP enforcement, EFER.NXE enablement, SMEP/SMAP, protection keys, memory type/PAT behavior, encryption bits, caching, or CPU errata. It supports 4 KiB and 2 MiB leaves only; 1 GiB leaves are unsupported and must fail rather than being approximated.

A permission pass is therefore synthetic permission evidence, not a real memory-protection guarantee. A future implementation that installs tables must validate the actual CPU control state and feature bits separately before entry.

## Quiescence and installation boundary

This contract stops before installation. A validated private snapshot does not prove that a CPU can safely use the table, that a foreign kernel stopped using it, that TLB entries were invalidated, or that all aliases are gone. Those are separate obligations.

Before any future real installation, the implementation must define and validate at least: construction completeness, serialization around CR3 replacement, required TLB invalidation, entry/exit fault behavior, foreign execution shutdown, callback completion, alias removal, and memory-release ordering. After foreign execution, release requires proof of execution shutdown and translation cleanup. Without that proof the memory must remain owned, leased, or otherwise quarantined until reboot.

The lease generation mechanism prevents stale release of the provider lease; it does not prove memory-use quiescence. A successful synthetic audit must never be cited as quiescence evidence.

## Required evidence in the later implementation lane

The implementation lane after this contract must remain validation-only and must provide at least:

- userspace fixture positives tying BootKC metadata to exact synthetic mappings and permissions;
- independent non-vacuous negatives for wrong bytes versus wrong permissions, so byte corruption is not misreported as a page-table failure and permission corruption is not hidden by byte correctness;
- disposable-VM evidence that table bytes and described leaves are inside the actual Linux-owned or lease-backed extent;
- host evidence tying the validation result to the same physical base, size, provider kind, and lease generation when applicable;
- positive high-alias and intended low-alias behavior, plus negative unowned-low-memory cases;
- positive placement inside the planned early-table region and non-vacuous table/image, table/boot-args, and outside-planned-region negatives after final rebase;
- explicit zero/scrub/release behavior after success and after every failure class;
- proof that no CR3 write, XNU execution, real boot page-table use, or production claim is being made.

## Explicit non-goals

This contract does not execute XNU, install synthetic tables in CR3, create real boot page tables for a production boot, apply chained fixups, validate real CPU permission enforcement, establish foreign-kernel or TLB quiescence, validate memory encryption, validate physical Intel or AMD hardware, define a stable ABI, or authorize production use. It does not prove ownership of memory beyond the bounded Linux-owned/lease-backed validation profiles already established.
