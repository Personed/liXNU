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

The private-copy rehearsal passed in [OTA workflow run #211](https://github.com/Personed/liXNU/actions/runs/46748069989)
on PR #393 head `0d03e2a581bab7a72ba4e0a78923650a3658a689`. The OTA SHA-256 is
`b7b97ed3337af7408879da969964328f6d78282ab837333d1cc2f0507f4019a4`. The
BootKC source SHA-256 was `9bb053cf695957c13ce4b5497490b1f24ab69fea1cdeed57138580a8235ba840`
both before and after. The 20 replacements across the 14 selected patch
entries matched the source-oriented OpenCore reference at commit
`4bafe4d7eb8c7b8a6cb5a526c651b329fccf496e`,
and the final discarded private-copy SHA-256 was
`9730e22a34965c26cb3947db1f36e75516602689e7014bf7c38e94c5ca2cb36b`.
The report says `all_configured_counts_applied`,
`opencore_reference_matches_private_copy=true`,
`execution_attempted=false`, and `boot_verified=false`. The
[workflow artifact](https://github.com/Personed/liXNU/actions/runs/46748069989/artifacts/15542380012)
contains the full JSON report.

| Patch index | Applied count | Selected BootKC file offsets |
| --- | ---: | --- |
| 3 | 1 | `0x00000000002bdce5` |
| 4 | 1 | `0x00000000002d95fc` |
| 5 | 1 | `0x00000000002bdc93` |
| 6 | 1 | `0x00000000002bc175` |
| 7 | 1 | `0x00000000002bc1bd` |
| 8 | 1 | `0x00000000002bc235` |
| 10 | 1 | `0x00000000002bc574` |
| 12 | 1 | `0x00000000002bcf3e` |
| 14 | 1 | `0x00000000002bcf48` |
| 15 | 3 | `0x00000000002c7b14`, `0x00000000009b163b`, `0x00000000009b1b09` |
| 16 | 1 | `0x00000000002dd9da` |
| 19 | 3 | `0x0000000000183316`, `0x000000000018b66a`, `0x000000000018f05c` |
| 20 | 2 | `0x0000000000292570`, `0x00000000002e82ba` |
| 23 | 2 | `0x00000000002e523c`, `0x00000000002e589a` |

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


## Current native x86_64 stub gate

The x86_64 module target currently links the fail-closed stub and CPU
preflight. It captures CPUID on one pinned Linux CPU and requires the vendor
string `GenuineIntel` before checking family, model, or x86_64h features.
Other vendors, including `AuthenticAMD`, are rejected with
`-EOPNOTSUPP`. Even a CPU that passes the Intel preflight is rejected because
the native x86_64 world switch is not implemented.

The CPU fixture changes a feature-complete profile to `AuthenticAMD` and
expects `UNSUPPORTED_VENDOR`. The QEMU TCG smoke uses
`-cpu max,vendor=AuthenticAMD`, checks the observed vendor in the refusal
log, and verifies that the stub stops before its family, feature, and
world-switch gates. This covers the synthetic stub path; it is not evidence
from physical AMD hardware and does not exercise AMD CPU initialization,
host-state transitions, hosted-XNU boot, host integrity, or guest shutdown.

The preflight facts are pinned to public XNU
`xnu-12377.121.6` at commit
`ac9718fb1af618d5ce8678d0dc6e8a58f252216f`, as recorded in
`xnu-ko/x86_64_cpu_compat.h`. That source pin does not establish the vendor
or family behavior of the requested Tahoe 26.7.3 (25G342) XNU/KDK pair.
Keep native x86_64 fail-closed until the exact target source is verified and
independent physical Intel and AMD acceptance is recorded.

The census is an input to an AMD port; it is not evidence that AMD PCs are
supported. That claim still requires native AMD CPU initialization and MSR/CPUID
handling in the hosted kernel, an implementation of any required OpenCore CPU
information behavior, AMD-specific KVM and TCG coverage, and separate physical
AMD hardware acceptance. Intel x86_64 and ARM64 remain independent paths and
must keep their existing gates.
