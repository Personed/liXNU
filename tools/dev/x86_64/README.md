# x86_64 Mach-O inspection helper

`xnu-macho-inspect` is a host-side, read-only inspector for the bounded x86_64
`MH_EXECUTE` Mach-O subset accepted by `xnu_macho_x86_64_parse()`. Build it
from the repo root with:

```sh
cc -std=c11 -Wall -Wextra -Werror \
  tools/dev/x86_64/xnu-macho-inspect.c \
  xnu-ko/macho_parse_x86_64.c \
  -o /tmp/xnu-macho-inspect
```

Then inspect a candidate XNU kernel artifact:

```sh
/tmp/xnu-macho-inspect /path/to/kernel.development
```

On success it writes one JSON object with the accepted architecture/subtype,
the unslid RIP from `LC_UNIXTHREAD`, the aggregate VM range, and each
`LC_SEGMENT_64` name, file/VM range, protections, flags, and section count.
Addresses and offsets are printed as hexadecimal strings to preserve all 64
bits. Valid UTF-8 paths are preserved; invalid path bytes are represented as
their U+00XX code points for display and labeled in `file_path_encoding`.
`file_path_bytes_hex` always preserves the exact path bytes. Segment names are
displayed similarly, with each fixed 16-byte field preserved in
`name_bytes_hex`; this keeps distinct non-UTF-8 byte sequences distinguishable
even when their display strings collide. The report uses the parser's
validated descriptors, in load-command order, and is bounded to 24 segments.

Each segment's `chained_starts` is `null` when it has no starts record.
Otherwise the report includes the Mach-O `pointer_format` number,
`page_size` in bytes, and `page_count` from the starts record.
`linkedit_metadata.chained_starts_segment_count` counts slots in the encoded
starts table, including empty slots.
`linkedit_metadata.chained_starts_nonempty_segment_count` counts slots with
records, including records whose pages have no active chains. Both counts
are zero without an `LC_DYLD_CHAINED_FIXUPS` command. `page_count` describes
the page array in the record, which may cover only a prefix of the segment.

An unsupported ABI or required command, or a malformed range, exits nonzero
without printing a report. Inputs must be regular files no larger than 1 GiB.

The helper reads file bytes into ordinary process memory for inspection only.
It does not map executable image segments, allocate kernel memory, relocate or
rebase pointers, interpret fixups, change protections, or execute XNU. A valid
report confirms only the parser's structural subset; it does not establish
that the image is loadable or runnable.

The synthetic fixtures run with:

```sh
tests/x86_64/test-macho-inspect.sh
```

## Verifying a built kernel artifact

`verify-xnu-artifact.py` combines the inspector with the matching XNU
`build-result.json` for the Tahoe 26.5 source build. It requires manifest
schema version 1, the pinned XNU commit/tag, source release, SDK, Xcode and
runtime target fields, plus the passed artifact's exact size and SHA-256. The
old absolute `artifact` path is not used. The CPU subtype must be selected
explicitly; it is not inferred from the parser's support list. The structural
profile requires a unique `__TEXT` segment at file offset zero, read/execute
protections, at least one section, one leading optional `__PAGEZERO`, unique
segment names, and no unclassified optional load commands. The pinned XNU
linker selects `__start`, which `osfmk/x86_64/start.s` places in `__HIB,__text`.
The standard inspector accepts a file-backed RIP in an executable `__HIB`.
If standard parsing rejects the image as invalid, the verifier tries the
userspace `--hib-entry-metadata` mode. That mode requires a file-backed
instruction section `__HIB,__text` in an `rw-` segment. It reports the entry
file offset and number of file-backed section bytes remaining from the entry,
and keeps the declared permissions, so the JSON marks the entry file-backed
and records that the segment lacks execute permission. The Tahoe KDK audit
uses this bound to require a complete 32-byte fingerprint window within the
section. That fingerprint is static artifact metadata; it does not establish a
load, boot, handoff, or correspondence with the OTA BootKC. The
manifest must report the pinned XNU patch hashes, the expected non-Intel
vendor policy, and a native x86_64 build host and process.

Earlier artifacts can record the vendor guard under its former path in
`xnu-patches/`. Both manifest paths use the SHA-256 of the same patch checked
out under `scripts/x86_64/`.

```sh
python3 tools/dev/x86_64/verify-xnu-artifact.py \
  --output /tmp/xnu-artifact-report.json \
  --expected-subtype X86_64_ALL \
  /path/to/kernel.development /path/to/build-result.json
```

Pass `--expected-variant hosted-pmap` for the experimental hosted kernel.
The verifier requires the manifest to identify that variant and its patch
SHA-256 to match `scripts/x86_64/experimental-owned-pmap.patch` in this
checkout. This option uses the same structural inspection as the standard
build and records the variant and patch digest in the report.

The verifier compiles and runs the inspector from this checkout, on a private,
read-only snapshot. It hashes the snapshot before and after inspection. The
report is structural preflight evidence only: the parser validates selected
Mach-O headers, segment/section ranges, thread state, entry range and relevant
linkedit command bounds. For chained-fixup metadata it validates selected
formats and table/range bounds, but does not resolve pointer values, relocate
the image, or write fixups. It does not perform a real load, establish
XNU/Linux ABI compatibility, or boot the kernel. Data in the
manifest about runtime targets is recorded as build metadata and is not runtime
evidence. Unknown optional load commands are rejected because the inspector
cannot classify their semantics.

The layout profile remains provisional until the Intel job inspects a real
build artifact. Run the synthetic cases with the command below.

```sh
tests/x86_64/test-xnu-artifact-verifier.sh
```

The CI integration runs this preflight in the Intel-native build job and
uploads its structural report with that job's artifact. It does not inspect or
include the separate Apple Silicon cross-build artifact.

No Apple image or firmware is included in this repository.

## Inspecting a primary Intel kernel collection

The Tahoe OTA and Recovery audits use the read-only
xnu-fileset-metadata helper. The outer report contains up to 1,024 outer
segment descriptors in load-command order, including file/VM extents
and the declared protections. The report keeps the outer segment result
independent of the embedded kernel metadata. A nonzero outer result
leaves its segment list empty.

Use a unique outer `__TEXT` descriptor to inspect where the header maps.
Before using its unslid VM address as placement input, check that the
segment starts at file offset zero and that both its file size and VM
size cover the entire outer Mach-O header and load commands. The tool
bounds segment extents and section records. Staging, member ownership,
chain interpretation, and executable mappings require separate checks.

For the pinned `25G342` OTA, add `--audit-kernel-identity` to check the
embedded kernel's NUL-terminated Darwin version banner in its reported
file-backed `__TEXT` and `__DATA_CONST` ranges:

```sh
python3 scripts/x86_64/audit-tahoe-ota.py --archive /path/to/intel-ota.zip \
  --fileset-inspector /tmp/xnu-fileset-metadata --audit-kernel-identity
```

The `embedded_kernel_identity` result requires the measured XNU release
`12377.161.15.701.48~2` and records the Darwin release and banner count
per segment. The legacy `xnu_release_candidates` field still describes a
scan of the entire collection. The embedded banner records build identity
from the inspected bytes. Entry and runtime compatibility require
separate validation.

## Rehearsing BootKC copies

Build the current fileset inspector and generate an inventory with the outer
segment table. The pinned OTA audit can also rehearse the copy directly from
its temporary boot member.

```sh
cc -std=c11 -Wall -Wextra -Werror \
  tools/dev/x86_64/xnu-fileset-metadata.c xnu-ko/macho_parse_x86_64.c \
  -o /tmp/xnu-fileset-metadata &&
  python3 scripts/x86_64/audit-tahoe-ota.py --download \
    --fileset-inspector /tmp/xnu-fileset-metadata --rehearse-staging \
    > tahoe-intel-ota.json
```

To choose a different reservation or slide, save a local copy of the pinned
Apple OTA ZIP as `tahoe-intel-ota.zip`. The audit verifies the archive before
the following command extracts the same member used by the inspector.
[Pinned Apple OTA](https://updates.cdn-apple.com/2026FallFCS/f3454894-99b2-4749-b569-b52fcfc410ea/com_apple_MobileAsset_MacSoftwareUpdate/f8edc36b86d55418b3534012d22e69c96720f6c3.zip)

```sh
python3 scripts/x86_64/audit-tahoe-ota.py --archive tahoe-intel-ota.zip \
  --fileset-inspector /tmp/xnu-fileset-metadata > tahoe-intel-ota.json &&
  unzip -p tahoe-intel-ota.zip \
    AssetData/boot/System/Library/KernelCollections/BootKernelExtensions.kc \
    > BootKernelExtensions.kc &&
  python3 tools/dev/x86_64/plan-bootkc-stage.py tahoe-intel-ota.json \
    --bootkc BootKernelExtensions.kc \
    --slide 0x02000000 --reservation-pa 0x02000000 --reservation-bytes 0x05000000
```

With `--bootkc`, the planner requires the collection's inventoried size and
SHA-256 before copying segments into private, non-executable process memory.
It reads back the copied bytes and zero-filled tails and verifies the reported
file-backed positions of the outer header, embedded kernel header, and outer
fixup blob. Without `--bootkc`, the command returns the placement plan alone.
Add `--staged-image /path/to/new-image` to retain the verified private image
for a Linux-owned copy probe. The file is created with mode 0600 and its
SHA-256 appears in `copy_rehearsal.staged_sha256`. The command refuses to
overwrite an existing file. Keep Apple-derived image bytes outside the repo.

The pinned Intel OTA workflow requests the same rehearsal with
`--rehearse-staging`. The job stages the temporarily extracted boot member
using the proposed 80 MiB profile and uploads only the JSON report. The
reported physical addresses describe the proposed layout. Actual Linux
memory ownership, page-table mappings, fixup application, and boot require
separate validation.

## Checking planner/preflight consistency

`tests/x86_64/test-bootkc-planner-preflight.py` is a synthetic userspace
consistency harness between the read-only physical staging planner and the
revision-1 bootstrap preflight fixture. It checks that the planner's boot-args
fields and physical placements agree for the outer header, embedded kernel
header, and outer fixup blob, and it exercises independent malformed planner
spans. The preflight half remains the existing synthetic C fixture, including
wrong slide, incomplete/mismatched metadata, missing fixup mapping, and
permission failures.

This is not staging validation: it does not reserve physical memory, copy the
collection, apply fixups, establish page-table ownership, execute XNU, or
validate hardware. It only reduces the risk that the planner and preflight
interpret the same addresses differently.


## Checking synthetic copy staging

`tests/x86_64/test-bootkc-synthetic-copy.py` extends the planner/preflight
fixture by dumping the exact synthetic collection parsed by the C fixture,
materializing each planner placement in a userspace byte array, and checking
copy bytes, clean zero-fill, outer/kernel/fixup positions, and image-span
containment. Negative cases independently cover truncated or moved copies,
corrupted outer/kernel/fixup bytes, dirty zero-fill, and spans outside the
planner image.

This is still not complete staging validation. The simulation has no physical
reservation, no real boot memory writes, no new page-table model, no fixup
application, no XNU execution, and no hardware validation. Placement objects
also do not carry permissions; permission evidence remains limited to what the
separate synthetic preflight fixture validates in its fixed page tables.
