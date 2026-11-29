# Linux-owned BootKC staging copy contract

This is a validation-only contract for copying a synthetic or inventoried BootKC image into pages that Linux allocated and still owns. It connects three bounded pieces of evidence without expanding their claims:

- #278 plans physical placements and can rehearse copies in private userspace memory. Its addresses are a proposed layout, not owned memory.
- #281 materializes the synthetic collection in a userspace byte array and validates copy bytes, zero-fill, positions, and end markers. It has no physical allocation or real boot-memory writes.
- #282 proves acquisition and release of Linux-owned aligned memory in disposable VMs and validates layout arithmetic for the returned base. It copies no BootKC bytes.

The bridge is implemented and validated by `tests/x86_64/test-boot-reserve-staging-vm.sh`; `docs/x86_64-bounded-boot-reservation-probe.md` records that disposable-VM evidence. The harness copies bytes into the Linux-owned allocation under explicit ownership and lifetime rules. This remains synthetic validation-only evidence and does not authorize duplicate reimplementation, chained-fixup execution, entry/control work, real boot-table installation, XNU execution, production use, physical-host claims, or a stable ABI.

## Ownership and lifetime

The allocation belongs to Linux for the entire staging transaction. Ownership here means only that Linux allocated the pages, the loader/test module holds the references needed to release them, and no other agent may reuse them while the transaction is live. It does not mean that the memory is already boot memory, that XNU owns it, or that ownership is safe for a production boot.

One owner instance owns one allocation and one staging transaction. The owner must be the kernel test module or loader component that acquired the pages; userspace planners and test harnesses are clients, not owners. Only the owner may write through its kernel mapping. Userspace must not write the allocation through `/dev/mem`, a persistent physical alias, or a mapping whose lifetime escapes the transaction.

The transaction lifetime is:

1. **Acquire:** allocate pages with the profile-specific allocator and validate alignment, physical bounds, DMA32 containment, and the pinned BootKC layout for the actual base before any staging write.
2. **Open:** bind the allocation to one source identity and, for placement-aware staging, one placement plan. Reject a second concurrent transaction rather than sharing or reusing the allocation.
3. **Stage:** ingest input bytes through the bounded input profile and produce the staged image required by that profile.
4. **Close input:** end mutation before validation. In the firmware-direct and firmware+manifest profiles this is the module-internal end of copying; in the client-driven profile the owner closes the generation and late writes or writes after close must fail without changing memory.
5. **Validate:** read back the staged image and compare it with the source identity and, when applicable, plan.
6. **Release:** after evidence capture, close the transaction exactly once and release or return the full allocation. After any refusal or initialization/copy/validation failure, the owner must fail closed and clean up before reporting the error.

If cleanup or release cannot be proven, the owner must retain the allocation, keep the generation closed, mark the transaction failed, and prevent unloading or reuse rather than leaking references or exposing a partial image as valid. When release is possible there is no prior-content rollback obligation because the pages are exclusively owned test memory.

## Input channel profiles and identity

Three input profiles must remain distinct.

### Isolated firmware-direct copy proof

The initial proof may use `request_firmware_direct` inside a disposable VM. In that profile the image is generated and verified outside the guest, supplied as one firmware blob, and copied inside the kernel owner without an open device, mmap, or concurrent userspace writer. A misc-device interface is not required for this isolated proof because userspace has no live access to the transaction after module load.

The firmware-direct proof is narrower than the full staging contract: the owner must hold the firmware reference for the copy lifetime, validate the allocation/reservation before copying, poison the image range, copy the exact firmware bytes, compare readback before release, and fail closed on refusal or copy mismatch. It proves Linux-owned memory copy/readback for one immutable input blob. Because the firmware image is already materialized, its zero bytes are input data rather than proof that the owner generated zero-fill. It does not yet prove placement application, owner-generated zero-fill, a client-controlled placement protocol, or concurrent-access lifetime rules.

### Firmware+manifest placement-aware staging

A later placement-aware harness may use a firmware+manifest placement-aware profile without becoming client-driven only when all mutable inputs are supplied as immutable firmware blobs before the transaction begins: the exact synthetic collection or BootKC member plus a bounded placement manifest generated from the planner output. Userspace does not write chunks or placement commands while the transaction is live, so this profile does not require a misc-device interface. It also must not be treated as the whole-image firmware-direct proof, because the owner applies placements and generates zero-fill rather than copying an already materialized image.

The manifest is test input, not a production ABI. It must have a fixed-size versioned header and bounded entries, and it must bind source length, source SHA-256, placement-plan version, reservation size/alignment, image offset, image length, and layout version. It must not carry final reservation base, slide, or absolute destination addresses because the Linux-owned base is known only after allocation. Destination fields are zero-based offsets relative to the staged image base. After acquiring the allocation, the owner derives the actual image base exactly once as the acquired allocation base plus the manifest image offset, verifies that the image extent is aligned and contained in the owned extent, rebases each offset exactly once, and validates that the resulting slide, `kaddr`, and placements satisfy the pinned boot layout before any write. A deterministic pre-known-base mechanism may replace this rebasing contract only if the mechanism itself is documented and proven; allocation coincidence is not evidence.

Before any write the owner must reject unknown manifest versions, truncated entries, trailing bytes, unknown operation types, zero-length copy, file-backed, or zero-fill ranges, unaligned or overflowing ranges, placements outside the image or owned extent, file ranges outside the source, and unplanned physical or file overlap. Every entry must describe exactly one copy or zero-fill operation in destination-address order or another deterministic order that lets the owner prove coverage. The owner must track copy and zero-fill coverage with a coverage bitmap or equivalent complete-range accounting and must close input only after every planned range is complete. The owner retains both firmware references, for the source collection and the manifest, during the entire parse/copy/validation lifetime. This profile does not become a client-controlled placement protocol because there is no live userspace mutation after module initialization starts.

The version 2 test profile takes the verified Intel OTA inventory for `25G342`.
The 620 copy operations and the 12 KiB zero-fill gap cover the entire image
in destination order. The manifest carries the full lengths of the outer
header, embedded kernel header, and fixup blob. The owner requires each of
these ranges to fit inside a copy operation and compares the SHA-256 of the
entire readback image with the planner rehearsal. The VM harness also compares
the manifest digest with the hash of the separate whole-image staging input.
An omitted final copy byte must differ from its poisoned destination even when
the source byte is zero.
The version 1 synthetic profile retains its nonzero end-marker fixtures.
To generate the real manifest locally, regenerate the audit JSON with the
current fileset inspector using the [OTA audit recipe](x86_64-native-code-path-audit.md#build-and-collection-evidence).
The archived evidence JSON predates the full outer segment inventory.

### Client-driven placement staging

When userspace supplies placement tables or byte chunks while the transaction is live, the first harness must use a bounded test-only misc-device interface with copy-in/copy-out operations. This is deliberately narrower than a memory-mapping interface: file descriptor lifetime, module unload, aliases, and unmap ordering do not have to be invented before the copy bridge is validated. A production-like `/dev/mem` path is not acceptable evidence because it bypasses ownership and lifetime enforcement.

The client-driven interface contract has five operation classes:

- **Open** starts a generation and binds source length, source SHA-256, placement-plan version, reservation base/size, slide, and a bounded placement table supplied by the client.
- **Write** copies one bounded chunk from userspace into the allocation. Each chunk must belong to a file-backed range in the bound placement table; the owner rejects out-of-range spans, unknown generations, overlapping write commands, and writes after close.
- **Zero-fill** asks the owner to zero an explicit range belonging to a planned zero-fill range. Relying on freshly allocated memory being zero is invalid.
- **Close writes** seals the generation without releasing the allocation. It is the explicit transition that makes later writes fail while preserving the memory needed for readback. Close must reject incomplete byte coverage of any planned copy or zero-fill range; coverage tracking, not the initial poison pattern alone, proves that no input command was omitted.
- **Readback** copies bytes out for userspace inspection after writes close. Readback does not mutate the transaction and is the evidence input for independent comparison.

In the client-driven profile, variable-length chunks are an implementation detail, but every chunk must have a generation, destination offset or span identifier, and length. A partial copy is not a valid staged image, and an error anywhere invalidates the whole transaction.

Before copying, each profile must bind the owner to source identity: byte length, SHA-256, the exact input blob (synthetic collection, BootKC member, or planner-materialized image), and, for placement-aware staging, placement-plan version. The whole-image and client-driven profiles may bind reservation base/size and slide as transaction inputs when those values are already known. In the firmware+manifest profile those absolute values are not manifest inputs; reservation size/alignment and relative layout are inputs, while actual base, slide, `kaddr`, and absolute placements are derived after allocation and then bound before validation. The hash is an integrity/identity check for the test input, not a security or authenticity claim. For a real inventoried BootKC, the source must be a regular file whose size and hash match the planner inventory and must not change during staging. For the synthetic fixture, the harness must generate or transport the same single-source bytes parsed by the fixture rather than reconstructing independent constants. Hashing the source before and after staging can detect inconsistent input, but it is not a completeness proof for copied spans by itself; the final readback comparison remains mandatory. A mismatch invalidates the transaction even if every copied byte happened to match.

## Validation obligations

The owner validates the allocation and applicable placement commands before writes. The harness validates the contents after writes. Validation must not treat a successful copy system call as proof of correctness.

Common obligations before staging:

- the base must be nonzero, aligned to the required allocation boundary, inside DMA32, below the effective aperture used by the layout validator, and able to contain the full allocated extent without overflow;
- the pinned layout validator must accept the synthetic boot metadata for the actual base and allocation size;
- the source length and hash must match the declared inventory, fixture, or planner-materialized image identity.

Firmware-direct whole-image proof:

- before copying, the owner must poison the destination image range with values known to differ from the corresponding source bytes, so an unwritten byte cannot pass as copied data; a repeated nonzero pattern is insufficient because it can coincide with the source;
- the copied length must cover the exact firmware image, including nonzero end markers or stronger end-of-image patterns;
- readback must compare every byte of the image before release;
- the proof must report that zero bytes in the firmware image are copied input data, not owner-generated zero-fill evidence.

Placement-aware staging adds these obligations:

- every placement must stay inside `kaddr..kaddr+ksize` and inside the owned extent, with no unplanned physical or file overlap;
- before any planned bytes are written, the owner must poison the staging image range with a nonzero pattern so freshly allocated or accidentally zero memory cannot hide a missing zero-fill operation; copy completeness still requires the close-time coverage check rather than relying on poison bytes differing from source bytes;
- file-backed bytes must be copied to the planned destinations;
- every zero-fill range must be written explicitly, even when freshly allocated memory is expected to be zero;
- readback must compare copied bytes and zero-fill independently of the write path;
- outer-header, embedded-kernel-header, and fixup-blob positions must match the planner/preflight interpretation validated in #277/#281;
- synthetic nonzero end markers in `__TEXT`, `__HIB`, `__DATA`, and `__LINKEDIT` must survive readback; the real profile must prove final-byte omission detection using source-dependent poison and check complete readback;
- endpoint bytes or stronger first/last-page patterns must prove that the endpoints of the owned allocation remain writable and distinct;
- dirty zero-fill, truncated input, moved destinations, corrupted outer/kernel/fixup bytes, spans outside the image, malformed manifests, and unexpected mutations after close must each fail at the layer that detects them. For profiles with a live mutation channel, writes after close must also fail without changing memory.

## Failure and cleanup behavior

A refusal before any write must release the allocation before returning the error whenever release is possible. The harness must then perform a successful acquisition/release cycle to prove that refusal cleanup did not corrupt the allocator path.

A failure after some bytes were written must not report a partial image as usable. The owner closes the generation immediately, rejects later writes, and releases the full allocation when release is possible. If the allocation must be retained because release or module-unload ordering failed, the owner must keep it quarantined and must not open another transaction on it.

A successful transaction must also have a bounded lifetime. After readback evidence is captured, the owner closes the generation and releases or returns the full extent. Repeated success after a failure is required cleanup evidence, not an optional stress case.

## Explicit non-goals

This contract does not execute XNU, apply chained fixups, create or install real boot page tables, validate segment permissions in real PTEs, establish a boot-time lease, validate physical Intel or AMD hardware, define a stable ABI, or authorize production use. It does not prove final ownership of memory used by a real XNU boot. It only records the validation-only contract satisfied by the existing disposable-VM harness `tests/x86_64/test-boot-reserve-staging-vm.sh`, whose evidence is documented in `docs/x86_64-bounded-boot-reservation-probe.md`, while preserving conservative claims.
