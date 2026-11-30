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

This is a read-only signature census. The uploaded workflow artifact lists each
selected pattern and its match count. Missing patterns are reported for
investigation and do not fail the inventory job. A match does not validate
OpenCore Base symbol resolution, replacement bytes, CPU-family behavior,
ProvideCurrentCpuInfo, execution, or boot. The project does not apply the
OpenCore patches to the OTA or the installed System.

## Pinned 25G342 result

The macOS Intel inventory run 132 inspected BootKC SHA-256
9bb053cf695957c13ce4b5497490b1f24ab69fea1cdeed57138580a8235ba840. All 14
enabled AMD_Vanilla signatures selected for the embedded Darwin 25.6.0 release
appeared at least once in the kernel __TEXT. The artifact records their indices
and whole-segment occurrence counts.

Those occurrence counts are not scoped to each patch's Base symbol. For example,
signature 3 appears 51 times with configured Count 1, and signature 20 appears
33 times with configured Count 2. The audit intentionally does not resolve
Base symbols or reproduce the patcher scan range. In OpenCore's generic
patcher, `Base` selects the starting address and the search continues to the
end of the image passed to the patcher unless `Limit` shortens it; it is not
bounded by the containing function. See `PatcherApplyGenericPatch` in
[OpenCorePkg at commit `4bafe4d`](https://github.com/acidanthera/OpenCorePkg/blob/4bafe4d7eb8c7b8a6cb5a526c651b329fccf496e/Library/OcAppleKernelLib/KextPatcher.c).
The next AMD step is to resolve each `Base` against the pinned BootKC symbol
table and audit the exact post-base scan window before translating any patch
behavior into native XNU changes.

The census is an input to an AMD port; it is not evidence that AMD PCs are
supported. That claim still requires native AMD CPU initialization and MSR/CPUID
handling in the hosted kernel, an implementation of any required OpenCore CPU
information behavior, AMD-specific KVM and TCG coverage, and separate physical
AMD hardware acceptance. Intel x86_64 and ARM64 remain independent paths and
must keep their existing gates.
