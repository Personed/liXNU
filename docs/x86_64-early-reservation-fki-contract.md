# Early reservation to FKI allocation contract

This document defines the validation-only contract for using the experimental bounded boot reservation from `patches/linux/x86_64/0001-bounded-boot-reservation.patch` as an FKI contiguous-memory fallback. It connects the upstream-Linux reservation probe merged in #288 with the Linux-owned BootKC staging evidence merged through #289. It does not implement the integration.

The reservation provider is experimental, x86_64-only, and currently tied to an audited upstream Linux 6.12 source tree. It is not a Debian kernel patch, a stable upstream interface, a production allocator, or evidence that XNU can execute.

## Roles and ownership

The boot-time provider owns the memblock reservation for the lifetime of the boot. The pages never become free Linux buddy memory and cannot be returned to Linux before reboot.

`lixnu_boot_reserve_acquire()` grants a temporary exclusive lease, not page ownership. The lease holder may use the full physical extent only while that exact lease is active. The holder must keep the original start, size, and generation private and must release the same triple exactly once. Generation mismatch, altered extent fields, duplicate release, and stale release are errors and must not affect the active lease.

For the FKI integration, the owner of one staging transaction is the kernel component that acquired the lease. Userspace planners and shell harnesses are clients, not owners. The owner alone may create kernel mappings, write staged bytes, scrub, and release the lease. Userspace must not access the extent through `/dev/mem` or persistent aliases.

At most one lease is active at a time. A held lease makes later acquisition fail with `-EBUSY`; this is expected exclusion, not a transient allocation retry condition. A leaked lease makes the reservation unavailable until reboot. Module unload is forbidden while a lease is held or while release failure leaves ownership ambiguous.

## Fallback eligibility

The early-reservation path is a fallback only when all of these conditions hold:

1. the host is x86_64 and runs a kernel built from the audited patched source profile;
2. the kernel command line contains exactly one valid opt-in `lixnu_reserve=SIZE:ALIGN:LIMIT` argument, and duplicate arguments disable leasing fail-closed;
3. the provider acquired a memblock reservation before the buddy allocator started and exported the lease API;
4. Kbuild evidence for that exact kernel shows that the runtime page-search wrapper needed by the normal FKI path is unavailable, or another explicitly documented compile-time allocator condition selects this fallback;
5. the selected artifact profile requires a physically contiguous extent compatible with the reservation.

A runtime allocation failure, fragmentation, or an unsuccessful `alloc_contig_pages` attempt is not fallback eligibility when the wrapper is exported. The fallback must not silently replace the normal path on kernels where the runtime allocator is available. Selection is a compile-time/host-profile decision with explicit evidence, not opportunistic probing after a runtime failure.

The initial integration profile is only the large BootKC staging allocation. It must require the lease extent to match the tested profile exactly: 128 MiB, nonzero base, at least the required 2 MiB reservation alignment, below the effective `NKPT` aperture, and inside the validated physical bound. Undersized, oversized, misaligned, zero-based, out-of-aperture, or overflowing leases fail closed. A future profile may accept a different size only after its layout validator and tests define that profile.

Small synthetic allocations must not consume the boot lease. They continue to use the existing small-page allocator path or fail exactly as they do today. In particular, a 4 KiB or 2 MiB probe must not acquire, fragment, or hold the 128 MiB reservation. The lease-backed path is entered only for the exact large allocation profile.

## Validation before use

After acquiring a lease and before any write, the owner must independently validate:

- start and size match the active lease exactly;
- the base is nonzero and independently satisfies the BootKC 2 MiB reservation alignment requirement;
- the full extent is below the effective aperture and does not overflow the configured physical limit;
- the pinned boot-layout validator accepts the actual base and size for the selected artifact metadata;
- every page belongs to the originally reserved extent as evidenced by the lease, while understanding that `PageReserved` checks are test evidence, not a proof against all kernel misuse;
- the generation is nonzero and remains unchanged until release.

The current provider validates the command-line alignment while handling `lixnu_reserve=` but does not export that original alignment value. The initial integration must not claim independent validation of the command-line alignment unless a future audited provider interface exposes it. Until then, command-line-alignment correctness is an explicitly trusted provider obligation, while the consumer independently validates the BootKC 2 MiB alignment, bounds, extent, generation, and layout. This trust boundary must be recorded in test evidence rather than hidden as a consumer check.

Lease acquisition errors must remain semantically distinct: `-ENODEV` means no valid reservation exists, `-EBUSY` means the reservation is already leased, and `-EINVAL` means the caller supplied an invalid lease object. These errors must not be collapsed into generic allocation failure in test evidence, and `-EBUSY` must not trigger silent reuse or an unbounded retry loop.

The memory must not be assumed zero. Early reservations can contain firmware, loader, or prior test data. After validation succeeds and before the extent is exposed as an FKI allocation or staging buffer, the owner must explicitly zero the complete leased extent once and verify that this initialization completed. This initial zeroing is distinct from the final scrub before release. It does not replace placement-aware explicit zero-fill operations: every planned zero-fill range must still be written as part of staging, and whole-image input zero bytes remain copied input data rather than owner-generated zero-fill evidence.

## Staging compatibility

The lease-backed extent may be used for the same two validation profiles defined for Linux-owned staging, without weakening their contracts.

Whole-image firmware-direct staging keeps its narrower meaning: one immutable firmware image is copied, read back, corrupted-input negatives fail, and zero bytes are input bytes. The allocation mechanism changes, not the semantics of the image proof.

Firmware+manifest placement-aware staging keeps the allocation-independent manifest format. The owner derives the actual image base exactly once from the leased base plus the manifest image offset, rebases relative destinations exactly once, validates digest, layout, bounds, overlaps, coverage, and positions before writes, applies explicit copy and zero-fill operations, validates readback and nonzero end markers, scrubs the staged extent, and releases the lease. Malformed manifests and digest mismatches must fail before writes and still release the lease when release is possible.

The host-side parser must tie successful staging markers to the exact leased physical address and generation reported for that transaction. Reused physical addresses across generations are acceptable only when the earlier generation was released cleanly and the later generation differs. Rejected attempts may appear as noise only when every allocation/write/lease operation is accounted for and the final successful transaction is the canonical suffix.

## Cleanup, scrub, and unload ordering

Before release, the owner must remove its mappings in module-owned order and scrub every byte it may have written. The conservative initial harness scrubs the complete leased extent before release; narrower scrubbing is acceptable only if complete write coverage is tracked and validated.

Release ordering is mandatory:

1. stop all mutation and close input;
2. complete readback evidence capture;
3. remove mappings and aliases owned by the transaction;
4. scrub the required extent;
5. verify no module worker or firmware reference still uses the memory;
6. release the exact active lease once;
7. only then allow module unload.

If any step fails, the owner must fail closed: keep the lease closed, reject further staging, prevent unload when necessary, and do not expose a partial image as valid. A successful acquire/write/validate/scrub/release cycle after each negative case is required cleanup evidence.

## Quiescence limitation

The provider cannot prove that a consumer removed every mapping, stopped every CPU access, invalidated TLB state, or quiesced a foreign kernel. Generation checking prevents stale release of the provider lease; it does not prove memory-use quiescence. For the current staging harness this is acceptable only because no XNU execution occurs and the test module controls every mapping it creates.

After any future foreign-kernel execution, release requires separate proof of execution shutdown, callback completion, mapping removal, and translation invalidation. Without that proof the memory must remain leased or otherwise quarantined until reboot. This contract does not solve that problem.

## Required VM evidence

An implementation PR must add disposable-VM evidence on a patched upstream kernel for at least:

- valid Intel and AMD virtual CPU profiles acquiring the lease, validating bounds/alignment, and proving complete initial zeroing before staging;
- small 4 KiB/2 MiB FKI probe allocations continuing through their existing path without acquiring the boot lease;
- absent, duplicate, malformed, undersized, misaligned, and unavailable reservations failing closed;
- exclusive acquisition, concurrent `-EBUSY`, stale/altered release refusal, reacquisition with a new generation, and release-after-retry behavior;
- whole-image staging into the lease with correct readback, corruption/omission detection, scrub, release, and unload;
- firmware+manifest staging into the lease with valid positive staging and malformed/overlap/digest negatives releasing cleanly before later successful retries;
- coupling of host parser evidence to the same physical address and generation for the final successful transaction;
- refusal while the lease is held and correct module-unload ordering;
- no reuse after a leaked or ambiguous release.

The normal `alloc_contig_pages` FKI tests must remain green so the fallback does not regress the primary runtime-allocation path.

## Compile-time fallback implementation boundary

The x86 FKI backend may use the boot lease only when the kernel build evidence simultaneously shows that the normal `alloc_contig_pages`/`free_contig_range` wrapper is unavailable and `lixnu_boot_reserve_acquire`, `lixnu_boot_reserve_run`, `lixnu_boot_reserve_finish`, and `lixnu_boot_reserve_release` are exported. Kernels with only the older acquire/release API fail closed for this fallback. If the normal wrapper exists, it remains the only large-allocation path even when lease symbols are also present. There is no opportunistic fallback after a runtime allocation failure.

Under that compile-time condition, only an exact 128 MiB allocation request may use the lease. Rounded-up requests such as 80 MiB and small 4 KiB/2 MiB requests must not consume it. The backend validates the leased extent, reserved pages, BootKC alignment, bounds, generation, and pinned layout before any write; explicitly zeroes and verifies the complete extent through a provider-guarded operation before exposing it; keeps exactly one mapping for the allocation lifetime; and scrubs, verifies, and unmaps through a provider-guarded finish before release. A stale lease never runs the cleanup callback, and a cleanup failure leaves the lease held; in either case FKI removes its local mapping and remains pinned. Provider `-ENODEV`, `-EBUSY`, and `-EINVAL` acquisition errors are propagated without collapsing them into generic allocation failure or retrying without bound.

The guarded operations serialize initialization and final cleanup against provider acquisition and release. They cannot police arbitrary writes through an already returned FKI mapping, or protect against other kernel code deliberately breaking the lease protocol. Foreign execution and release still require the separate quiescence proof above.

The implementation evidence is allocator/fallback evidence only. It does not make the lease ABI stable or production-safe, and it does not weaken the staging, XNU-execution, page-table, quiescence, or physical-host limitations in this contract.

## Explicit non-goals

This contract does not port the patch to a Debian distribution source tree, define a stable kernel ABI, execute XNU, apply chained fixups, create or install real boot page tables, validate permissions in real PTEs, establish safe release after foreign execution, validate memory encryption or physical Intel/AMD hosts, or authorize production use. Synthetic PTE validation remains a separate later lane after this contract and its implementation evidence are reviewed.
