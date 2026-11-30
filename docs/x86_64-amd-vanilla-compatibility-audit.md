# AMD_Vanilla signature census for Tahoe 26.7.3

The OTA inventory workflow downloads the exact Intel Tahoe 26.7.3 (build 25G342)
BootKC and inspects the embedded XNU kernel's file-backed __TEXT bytes. It
compares the enabled AMD_Vanilla x86_64 kernel patch Find patterns whose Darwin
kernel range includes 25.7.3. The source is pinned to AMD-OSX/AMD_Vanilla commit
eaf52ef292abf4ebec899df6d48626569ba50cc6; the patches.plist SHA-256 is
4bc820109b3d020c3c547fa23c49e0098e4f4a2c625ed6184dd54e390e84e1ab.

This is a read-only signature census. The uploaded workflow artifact lists each
selected pattern and its match count. Missing patterns are reported for
investigation and do not fail the inventory job. A match does not validate
OpenCore Base symbol resolution, replacement bytes, CPU-family behavior,
ProvideCurrentCpuInfo, execution, or boot. The project does not apply the
OpenCore patches to the OTA or the installed System.

The census is an input to an AMD port; it is not evidence that AMD PCs are
supported. That claim still requires native AMD CPU initialization and MSR/CPUID
handling in the hosted kernel, an implementation of any required OpenCore CPU
information behavior, AMD-specific KVM and TCG coverage, and separate physical
AMD hardware acceptance. Intel x86_64 and ARM64 remain independent paths and
must keep their existing gates.
