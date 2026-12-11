# Native x86_64 code-path audit

Status on 2026-12-01, after the Intel source build in #187, the Recovery
audit in #217, and the pinned Tahoe 26.7.3 OTA audits in #339. This audit
covers the experimental native x86_64 hosted-XNU path for Tahoe 26.7.3.

## Current path and gates

| Layer | Current code | Evidence boundary |
| --- | --- | --- |
| XNU module selection | `xnu-ko/Makefile` links only `xnu_x86_64_stub.o` for `CONFIG_X86_64`; ARM64 still links `xnu_main.o`, `macho.o`, `adt.o`, and `world.o`. | Normal x86 `xnu.ko` cannot call ARM64 loader/world-switch code. |
| XNU module init | `xnu-ko/xnu_x86_64_stub.c` checks the documented CPU feature floor, then returns `-EOPNOTSUPP` even when the features exist. | The feature check does not enable execution. The x86 module load test remains a refusal test in a disposable VM. |
| FKI x86 backend | `fki-ko/fki_x86_64.c` supplies CPU ID, monotonic counter, alternate Linux stacks, and an FPU save boundary. `fki_caps()` returns zero. | There is no x86 implementation of `fki_enter/leave`, PAC swap, address-space mapping, user contexts, or exception delivery. The shared `fki.h` state/capability API still includes ARM concepts; it must not be reinterpreted as an x86 ABI. |
| Mach-O and BootKC preparation | `xnu-ko/macho_parse_x86_64.c` inspects a bounded `MH_EXECUTE` subset. Separate `x86_64_boot_kc` helpers verify staged segment bytes, preflight signed outer `LC_DYSYMTAB` records, and apply supported 32/64-bit vanilla local relocations to a staged buffer after checking every target and addition. | The x86 branch in `xnu-ko/macho.c` still returns `-EOPNOTSUPP`; these helpers are not wired into `macho_load()` or `xnu.ko`. PR #389's offline OTA job applies the raw Tahoe 25G342 local-relocation table in a private writable mapping, checks one source-derived post-application value per width, and confirms the staged file on disk is unchanged; see the OTA evidence below. The helpers do not apply chained fixups, allocate executable pages, enter XNU, or establish a native boot. |
| ARM64 loader and handoff | `xnu-ko/xnu_main.c`, `world.S`, and `world.h` use `_arm_init`, `linux64_abi.h`, PAC, AArch64 system registers, and ARM page-table setup. | These are not an x86 boot path. `tests/x86_64/build-xnu-main.sh` is only a diagnostic compile attempt and is not in the required x86 workflow; its Kbuild invocation also needs an explicit architecture before it can be treated as x86 evidence. |
| Host boundary probe | Merged PR #97 strengthens the disposable Linux-to-Linux call/return probe for normal return and software abort. | It does not switch CR3/GS, route XNU syscalls or faults, validate XNU boot arguments, or enter a kernel image. The #87 contract keeps exception-ownership design and real-artifact ABI pinning as separate gates. |

## Build and collection evidence

The [Intel build in #187](https://github.com/Personed/liXNU/actions/runs/46073430260)
used the verified KDK `26.5/25F71` to build public XNU `xnu-12377.121.6`.
Its [artifact](https://github.com/Personed/liXNU/actions/runs/46073430260/artifacts/15235905935)
contains a 24,730,344 byte `kernel.development` with SHA-256
`77c60cb9be541ce818fa1ece614667df39423117da0cf86cf5428d525de05b9d`.
The matching manifest records 404,791 dependency entries across 1,123 files,
with zero missing. The Apple Silicon job skipped the cross-build without a
matching KDK. The source artifact is evidence for the 26.5 build.

The [Recovery audit in #217](https://github.com/Personed/liXNU/actions/runs/46077603347)
verified the Apple chunklist and inspected the downloaded volume's Intel
`BootKernelExtensions.kc`. Its fileset report has 204 entries. The Recovery
catalog's `latest` selector returned 26.6.2 (`25G83`), so that run did not
select or authenticate the 26.7.3 target. The later pinned OTA audit in #339
checks the separate 25G342 Apple CDN archive.

The Recovery audit uses the pinned OpenCore
[Tahoe recipe](https://github.com/acidanthera/OpenCorePkg/blob/ebea824880706ac9faa8ee45604245de62be658b/Utilities/macrecovery/recovery_urls.txt#L50-L51)
and [`macrecovery.py`](https://github.com/acidanthera/OpenCorePkg/blob/ebea824880706ac9faa8ee45604245de62be658b/Utilities/macrecovery/macrecovery.py).
That script accepts `default` and `latest` as catalog selectors; neither pins a
build. The separate Intel OTA inventory checks the size and SHA-256 of the
Apple CDN ZIP indexed for `25G76 → 25G342` by
[AppleDB](https://github.com/littlebyteorg/appledb/blob/2d59226769714041389efda35daf4b9a938ba8a9/osFiles/macOS/25x%20-%2026.x/25G342.json).
The JSON lists collection files, binary deltas, error correction data, BOMs,
and payload containers visible in the ZIP directory. A delta requires the
matching base. Files inside payload containers and the collection selected by
an installed System volume require separate inspection.

The Intel CI job accepted the BootKC in the OTA's `AssetData/boot` area and
reported 204 fileset entries, 14 kernel segments, and the release string for XNU
`12377.161.15.701.48~2`. The member is 67,600,384 bytes and has SHA-256
`9bb053cf695957c13ce4b5497490b1f24ab69fea1cdeed57138580a8235ba840`.
Its size and SHA-1 `b3b5cf1e743efb443a1c6f8205414b633c8f8d53` match the installed
System delta's declared result. The runner's `25G76` collection matched the
declared delta base. The complete JSON report is preserved from the
2026-11-28 Intel job on PR head `9431670` and synthetic merge `36e13d0`.
[Archived JSON](evidence/tahoe-intel-ota-25g342.json) · [Intel OTA run](https://github.com/Personed/liXNU/actions/runs/46095414995/job/140825507983)

The pinned OTA auditor also reports the nested kernel's declared
`LC_UNIXTHREAD.x86_THREAD_STATE64.RIP`. With `--audit-kernel-entry`, it records
whether the declared RIP maps to one nested executable segment and file-backed
byte, and reports the segment and collection file offset only when that mapping
is established. It reports the outer BootKC's thread entry separately against
the outer segments. With a valid outer RIP, a failed segment inspection is
labeled `segments_unavailable`, distinct from `unmapped`. Without a valid
thread state, the mapping is `thread_state_unavailable`; the raw
`fileset.outer.segment_result` remains in the report. CI inspected the pinned BootKC and found RIP
`0xffffff00003e8000`; it does not fall within any of the 14 VM segments exposed
for `com.apple.kernel` (whose `__TEXT` begins at `0xffffff80002e8000`). The
auditor records this as `mapping_status: "unmapped"` rather than assuming an
address conversion. The outer fileset independently declares RIP
`0xffffff8000100000`, which maps to executable `__HIB` bytes at collection
offset `0x126c000` (`initprot: 7`). The successful [pinned OTA CI run](https://github.com/Personed/liXNU/actions/runs/46311615807/job/141499057032)
preserves both results in its report artifact and sets `boot_verified: false`.
These are declared Mach-O mappings; they do not establish that XNU was loaded
or entered.

The outer segment order in the same 25G342 report places `__PRELINK_INFO`
(`initprot: 3`, `vmaddr: 0xffffff8000cfc000`) before `__DATA` and `__HIB`.
`__PRELINK_INFO` is therefore the first writable outer segment; `__HIB` is
also writable (`initprot: 7`) but appears later. The local-relocation fixture
models both permissions and this order so its signed `r_address` offsets use
the target's base.

The pinned [OTA run #204](https://github.com/Personed/liXNU/actions/runs/46735761770)
applied the actual 25G342 table in a `MAP_PRIVATE` staged image: 65,317 records
(14 width-32, 65,303 width-64), with chain disjointness reported. Its samples
checked post-apply values at preflight-selected offsets. The follow-up [OTA run
#206](https://github.com/Personed/liXNU/actions/runs/46737757117) decoded each
selected raw record, recalculated its destination through outer segment
metadata, confirmed the destination matches preflight, and verified the
post-apply value at that derived offset. Both samples passed and the staged
file SHA-256 remained unchanged. This dev verifier reuses parsed outer
segment metadata; it is not a second Mach-O parser. The current revision adds
known-destination fixtures to `tests/x86_64/test-bootkc-synthetic-copy.py`.
The fixtures call the verifier without a preflight target list and check the
fixed (file, staged) offset pairs `(36, 4)` for a negative displacement and
`(104, 0x2008)` for a positive displacement, plus overflow, underflow, and
no-op refusal. The synthetic-copy suite passed locally; CI for the updated
head is pending. Even after those fixtures pass in CI, the sample checks do
not establish that the whole collection is executable, enter XNU, or validate
native boot.

The private local-relocation application in [OTA workflow run #196](https://github.com/Personed/liXNU/actions/runs/46709438747)
processed the actual 25G342 table: 65,317 records, including 14 width-32 and
65,303 width-64 entries, with `chain_disjoint=1`. It checked that the staged
file SHA-256 (`834d252be2542316700810c6977f06c2f7d337aa448c6b0972f71d1f4223f91d`)
was unchanged after applying the records to a private mapping. The same run's
synthetic identity test exposed that its separate fixture inventory omitted
`__PRELINK_INFO`; commit `a4ef8f3` adds that segment, and the corrected local
synthetic-copy suite passes. The Linux-owned-pages jobs in [run #197](https://github.com/Personed/liXNU/actions/runs/46710747338)
and [run #198](https://github.com/Personed/liXNU/actions/runs/46713096976) passed
the private relocation check but failed while staging the valid version-1
synthetic manifest. Their guest logs show synthetic collection SHA-256
`d347aa3cd6b0f02ec3e5c6957ed01411d0cc2fdf901111337e99664f085affe9`; run #198
classifies the failure as `copy-readback` at bases `0x20000000` and
`0x18000000`. The real version-2 manifest path was not reached. The failure is
the fixture's zero final byte for the copied `__PRELINK_INFO` span, which the
version-1 test verifier deliberately rejects as a missing end marker. The same
synthetic case failed in [boot-reservation run #78](https://github.com/Personed/liXNU/actions/runs/46713096748)
at base `0x36800000`. A local fixture change now sets that final marker and
checks that each version-1 copy span ends nonzero. Commit `bb549bb` contains
that fix. [OTA workflow run #201](https://github.com/Personed/liXNU/actions/runs/46715954827)
then passed both the synthetic version-1 staging and the pinned 25G342
version-2 manifest: 621 operations (620 copies and one zero-fill), 67,600,384
image bytes, and matching staged-image digest (`834d252be2542316700810c6977f06c2f7d337aa448c6b0972f71d1f4223f91d`).
The deliberately wrong image digest was rejected with `-EIO`, and the valid
manifest passed through both the carveout probe and the FKI copy probe. This
is test/dev evidence, not integration into the normal x86 loader or a BootKC
boot.

The [pinned OTA inventory run #117](https://github.com/Personed/liXNU/actions/runs/46391342311)
passed for archive `25G342` and retained its report artifact. The companion
BootKC nlist audit required all 204 fileset members to have unique, backed
nlist spans: 255,845 entries (4,093,520 bytes), zero duplicate symtab or
linkedit commands, and zero overlapping spans with the overlap scan complete.
The [KDK audit #16](https://github.com/Personed/liXNU/actions/runs/46391342377)
and [HIB section comparison #16](https://github.com/Personed/liXNU/actions/runs/46391342661)
also passed. These checks establish pinned artifact structure and metadata,
not the contents of symbols, loader support, an entry into XNU, or a return to
Linux.

The BootKC reports target XNU release `12377.161.15.701.48~2`; the existing
source build uses public XNU `xnu-12377.121.6` from macOS 26.5. Those source
versions differ, so the source build does not establish source-level
compatibility with Tahoe 26.7.3. The [Apple Open Source release index](https://opensource.apple.com/releases/)
currently lists Tahoe source only through 26.5. Until Apple publishes the
matching source, the pinned BootKC remains the target artifact for structural
audits and the source/runtime compatibility gate remains open.

When the outer RIP maps to one executable, file-backed segment, the same
auditor also records `fileset_thread_entry_window`: the SHA-256 of at most 32
bytes starting at that collection file offset, clipped to both the segment's
file-backed extent and the collection. It records only the byte count and
digest, never the bytes themselves. An unavailable mapping produces no digest.
This compact fingerprint can identify the inspected entry window across runs;
it does not authenticate the image, disassemble the bytes, establish their
semantics, or prove that the loader entered them. `boot_verified` remains
`false`. Both pinned OTA CI jobs pass `--require-entry-window`, which requires
the complete 32-byte window at the documented `__HIB` offset. Other audit
invocations retain the explicit unavailable statuses and do not require a
digest.

The OTA-only `--audit-fileset-members` mode performs a separate strict check
for every `LC_FILESET_ENTRY`. It requires the complete member header and load
command table to lie in one nonempty outer file-backed segment, with the same
VM and file offset delta, and checks that `LC_SEGMENT_64` contains all declared
section records and `LC_SYMTAB` has its complete command structure. The generic
Mach-O parser's acceptance rules and result layout remain unchanged. CI gates
the pinned 25G342 OTA on complete coverage of all 204 entries. This metadata
check does not validate member payloads or symbol contents, apply fixups,
establish loader support, or prove a handoff or boot.

Reproduce both steps from the checkout with a local copy of the OTA:

```sh
(
  set -eu
  scratch=$(mktemp -d)
  trap 'rm -rf -- "$scratch"' EXIT
  cc -std=c11 -Wall -Wextra -Werror \
    tools/dev/x86_64/xnu-fileset-metadata.c xnu-ko/macho_parse_x86_64.c \
    -o "$scratch/xnu-fileset-metadata"
  python3 scripts/x86_64/audit-tahoe-ota.py --archive /path/to/intel-ota.zip \
    --fileset-inspector "$scratch/xnu-fileset-metadata" \
    --audit-kernel-identity --audit-kernel-entry --require-entry-window --audit-fileset-members
)
```

Add `--audit-fixups` to inspect the version-zero outer chained-fixup payload.
The audit checks the starts table against the outer segment command order and
validates each format-11 chain's starting page and file-backed segment. A
terminal eight-byte word can straddle a page boundary while staying in that
segment. The one-byte stride and unsigned segment offsets follow the public
XNU x86_64 kernel-cache walker. The summary counts words by cache level and
authentication. For each unauthenticated level-zero word it adds the 30-bit
target to the primary collection's unslid base. The pinned `PE_set_kc_header()`
selects the lowest outer segment VM address. The starts table still uses
`__TEXT` as its reference. `target_words` distinguishes file-backed bytes,
zero-fill, segment endpoints, gaps, overlapping segments, and arithmetic
overflow. Authenticated words and other cache levels have separate counts.
These are observations about the unslid collection bytes. Runtime mapping,
slide, and fixup application have separate validation requirements.
For a stricter static inventory, `--require-primary-file-backed-fixups`
requires `--audit-fixups` and refuses a table with no chain words,
authenticated words, non-primary caches and target start addresses outside exactly one file-backed
segment. It does not validate the bytes read through a resolved pointer, page
permissions, mutation of chains, or successful rebasing. The OTA CI opts into
this profile for the pinned Intel collection.
[Pinned fixup structures](https://github.com/apple-oss-distributions/xnu/blob/ac9718fb1af618d5ce8678d0dc6e8a58f252216f/EXTERNAL_HEADERS/mach-o/fixup-chains.h) · [Pinned kernel fixup walker](https://github.com/apple-oss-distributions/xnu/blob/ac9718fb1af618d5ce8678d0dc6e8a58f252216f/osfmk/mach/dyld_kernel_fixups.h) · [Pinned primary base selection](https://github.com/apple-oss-distributions/xnu/blob/ac9718fb1af618d5ce8678d0dc6e8a58f252216f/pexpert/gen/kcformat.c#L78-L104)

With a local System volume from `25G76`, add `--base-system-root /path/to/volume`
to compare its BootKC with the exact base digest declared by the installed
System delta. CI tries this read-only comparison against its System volume.
The report records eligibility as a delta base. Reconstruction is a later step.

The [full installer catalog recorded by #187](https://github.com/Personed/liXNU/actions/runs/46073430260/job/140755502992)
lists `25G342` at 17,957,880 KiB (about 17.1 GiB). That exceeds the 14 GB of
SSD documented for the [standard Intel runner](https://docs.github.com/en/actions/reference/runners/github-hosted-runners).
Use a compatible Intel Mac with enough free storage and an installation made
from the [Apple full installer](https://support.apple.com/en-us/102662).

## Safe slice in this change

This change adds a source-pinned x86 `boot_args` v2/revision-0 layout and a
core-field fixture builder based on
`pexpert/pexpert/i386/boot.h` in the pinned XNU commit. It asserts the 4096-byte
structure and key field offsets, validates EFI memory-map descriptor extents,
requires 64-bit EFI mode, and applies the source's range semantics per field.
The memory-map and device-tree bases and lengths are widened before their data
is traversed (`ml_static_ptovirt()` in
`osfmk/i386/AT386/model_dep.c` and `pexpert/i386/pe_init.c`), so their
end-exclusive address may equal 4 GiB: the interval `[0xfffff000, 0x100000000)`
contains only representable 32-bit physical addresses. The kernel interval is
stricter: `osfmk/i386/i386_init.c` first evaluates
`uint32_t lphysfree = kaddr + ksize`, and `osfmk/i386/pmap_common.c` also adds
those fields before widening. XNU then rounds the initial `physfree` up to a
4 KiB page and later uses `ID_MAP_VTOP()` to keep the low 32 bits of the
identity-mapped address. The validator accepts a kernel end at most
`0xfffff000`. A higher end rounds to 4 GiB and loses the address. This bound
does not reserve space for bootstrap allocations.

Synthetic tests cover the final 4 KiB page for the memory map and device
tree, the kernel endpoint at `0xfffff000` and one byte above it, malformed
lengths, unsupported versions/modes, unterminated command lines, and intervals
extending past the 32-bit physical-address space.

The builder initializes only a core subset. EFI system-table, runtime-service,
video, security, and target-specific entry fields remain unset. The helper is
compiled as a validation-only object and tested on the host; it is not included
in the x86 `xnu.ko` object list or called by the ARM64 module. A passing fixture
means only that this source-pinned data layout and range checker behave as
specified. It does not produce bootable arguments or prove the real artifact's
handoff ABI.

## Next step

For a prepared Intel Tahoe installation, mount its System volume read-only.
Record the installer source and snapshot or volume identity locally. From the
liXNU checkout with Python 3.9 or later and a C compiler, pass the mounted
path to the audit. It reads the version plist and the collection from the same
System volume, requires `26.7.3/25G342`, and inspects a private snapshot of the
collection. The temporary directory needs space for that snapshot.

```sh
python3 scripts/x86_64/audit-tahoe-system-volume.py \
  --system-root '/Volumes/Tahoe System' > /tmp/lixnu-tahoe-collection.json
```

Record the liXNU commit and the JSON report with both hashes. The audit exits
zero only if the inspector reports `status=accepted`, `parser_result=0`, and a
nonempty nested kernel segment list. `matches_pinned_intel_ota` reports whether
the collection snapshot matches the OTA reference by size and SHA-256. For a
different digest, retain the observed hash and investigate the collection's
origin before using it as a reference. Record Apple installer or sealed volume
provenance in the acceptance record. Keep the paired files on the operator's
machine and share the reviewed metadata and hashes. Use this evidence to compare
the 25G342 layout against the loader and handoff contract. The normal x86 module
retains its refusal until the loader, context transaction, exception and syscall
ownership, and return paths have their own reviewed evidence.
