# AMD_Vanilla signature census for Tahoe 26.7.3

The OTA inventory workflow downloads the exact Intel Tahoe 26.7.3 (build 25G342)
BootKC and inspects the embedded XNU kernel's file-backed __TEXT bytes. The
embedded kernel reports Darwin 25.6.0 and XNU
12377.161.15.701.48~2; these identifiers come from the inspected kernel and
are distinct from the macOS product version/build. The census compares enabled
AMD_Vanilla x86_64 kernel patch Find patterns whose Darwin range includes
25.6.0. The source is pinned to AMD-OSX/AMD_Vanilla commit
eaf52ef292abf4ebec899df6d48626569ba50cc6; the patches.plist SHA-256 is
4bc820109b3d020c3c547fa23c49e0098e4f4a2c625ed6184dd54e390e84e1ab.

The inventory reports each selected pattern and its match counts. The workflow
also rehearses OpenCore's generic patch operation in a discardable
copy-on-write mapping of the extracted BootKC. It records each applied offset,
the configured `Skip` and `Count`, the private result hash, and the source hash
before and after. The selected offsets and final private-copy hash are checked
against a separate source-oriented implementation of the pinned OpenCore
`ApplyPatch` routine in `DataPatcher.c`; `Base` and `Limit` resolution follows
`KextPatcher.c` at the same commit.
The extracted OTA member is opened read-only; no patch is written to the OTA,
the installed System, or the source BootKC. Missing signatures or a configured
positive `Count` that cannot be met fail the rehearsal.

This remains offline compatibility evidence. It does not validate CPU-family
behavior, `ProvideCurrentCpuInfo`, execution, or boot, and it does not show
that the replacements are safe or required by hosted XNU. The report keeps
`execution_attempted` and `boot_verified` false.

## Pinned 25G342 result

The macOS Intel inventory run 132 inspected BootKC SHA-256
9bb053cf695957c13ce4b5497490b1f24ab69fea1cdeed57138580a8235ba840. All 14
enabled AMD_Vanilla signatures selected for the embedded Darwin 25.6.0 release
appeared at least once in the kernel __TEXT. The artifact records their indices
and whole-segment occurrence counts.

Those occurrence counts are not scoped to each patch's `Base` symbol. The
report now also models the OpenCore generic patcher's read-only scan window
for each selected entry and records the two scopes side by side. For example,
signature 3 changes from 51 whole-`__TEXT` occurrences to 38 in its effective
OpenCore window, and signature 10 changes from 2 to 23. Signature 20 appears
33 times in the whole segment with configured `Count` 2. The model follows the
`LC_SYMTAB` OpenCore actually keeps: `KextFindKmodAddress` may initialize an
outer collection symbol table before the nested kernel table is connected. It
then maps the first exact `Base` symbol to a BootKC file offset and counts
`Find` matches from there. An empty `Base` starts at the beginning of the
supplied image. A positive `Limit` caps the remaining byte range at its
configured value. The private-copy rehearsal applies matches in plist order,
honors `Skip`, applies `Count` matches (`Count=0` means all matches), and uses
the configured `ReplaceMask`. It recalculates each patch's search window after
previous replacements. This establishes behavior only for the pinned bytes
and the modeled OpenCore generic patch routine; it does not establish that
OpenCore would load this exact OTA buffer on a PC.

These bounds follow `PatcherInitContextFromBuffer`,
`PatcherGetSymbolAddressValue`, and `PatcherApplyGenericPatch` in
[KextPatcher.c](https://github.com/acidanthera/OpenCorePkg/blob/4bafe4d7eb8c7b8a6cb5a526c651b329fccf496e/Library/OcAppleKernelLib/KextPatcher.c),
while match, `Skip`, `Count`, `Replace`, and `ReplaceMask` behavior follows
`InternalFindPattern` and `ApplyPatch` in
[DataPatcher.c](https://github.com/acidanthera/OpenCorePkg/blob/4bafe4d7eb8c7b8a6cb5a526c651b329fccf496e/Library/OcMiscLib/DataPatcher.c).
The window resolver does not count matches; the census performs one bounded
scan, while the private-copy rehearsal uses that window directly to apply and
cross-check offsets. `InternalConnectExternalSymtab` is in
[PrelinkedContext.c](https://github.com/acidanthera/OpenCorePkg/blob/4bafe4d7eb8c7b8a6cb5a526c651b329fccf496e/Library/OcAppleKernelLib/PrelinkedContext.c).
Symbol-to-file-offset mapping follows `MachoSymbolGetFileOffset` in
[SymbolsX.h](https://github.com/acidanthera/OpenCorePkg/blob/4bafe4d7eb8c7b8a6cb5a526c651b329fccf496e/Library/OcMachoLib/SymbolsX.h).
The model first requires a usable outer `__TEXT` segment, matching
`PatcherInitContextFromBuffer`, and then requires the first outer `__TEXT_EXEC`
segment to point at the unique `com.apple.kernel` fileset entry. It uses the first outer `LC_SYMTAB` if
OpenCore can initialize it; otherwise it uses the first nested table, and it
stops symbol lookup at the first invalid nlist string index. The pinned
25G342 BootKC has an outer `LC_SYMTAB` with a zero-byte string table. OpenCore's
`InternalInitialiseSymtabs` rejects that table before setting
`Context->SymbolTable`, so `InternalConnectExternalSymtab` can attach the
nested kernel table. The model includes a present-but-empty outer-table fixture
and requires the nested symbol to resolve.

For XML plist strings, OpenCore trims leading and trailing `IsAsciiSpace`
characters (space, tab, vertical tab, form feed, carriage return, and line
feed) before comparing `Base` with symbol names. The report preserves the value
decoded from the source plist in `base_symbol` and records the effective
OpenCore lookup value in `opencore_base_symbol`; the symbol-table lookup itself
remains exact after that XML normalization. This narrower compatibility
evidence does not show that the patches are safe or needed in hosted XNU. The
next AMD work remains native CPUID/MSR support, CPU information behavior,
virtual-machine coverage, and separate physical acceptance.

The census is an input to an AMD port; it is not evidence that AMD PCs are
supported. That claim still requires native AMD CPU initialization and MSR/CPUID
handling in the hosted kernel, an implementation of any required OpenCore CPU
information behavior, AMD-specific KVM and TCG coverage, and separate physical
AMD hardware acceptance. Intel x86_64 and ARM64 remain independent paths and
must keep their existing gates.
