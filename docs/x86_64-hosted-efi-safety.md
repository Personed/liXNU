# Experimental x86_64 EFI and TrustCache boundary

This note records the EFI and TrustCache policy for the experimental hosted
XNU memory-map patch, currently applied to public XNU commit
`ac9718fb1af618d5ce8678d0dc6e8a58f252216f` (`xnu-12377.121.6`, macOS 26.5).
That source does not match the XNU release identified in the Tahoe 26.7.3
(`25G342`) artifact.

## Hosted behavior

When `XNU_LINUX_HOSTED_PMAP` is enabled:

- `efi_init()` clears the EFI system-table and runtime-services globals and
  does not map `EFI_MEMORY_RUNTIME` descriptors. Their full physical ownership
  and virtual mapping contract is not established.
- `hibernate_page_list_allocate()` returns `NULL` before reading the EFI memory
  map, so the write path declines to create a hibernation image.
- `hibernate_newruntime_map()` panics before removing or installing mappings.
  EFI runtime remapping during hibernation restore is unsupported in this
  profile.
- `efi_get_cfgtbl_by_guid()` returns “not found” before reading the EFI system
  table or ACPI entries. This also prevents the current ACPI firmware-table
  parser from following unbounded RSDP/RSDT/XSDT lengths through the hosted
  physmap. Hosted CPU topology therefore does not come from EFI/ACPI yet.
- Because the hosted profile has no EFI-backed CPU topology or AP startup
  contract, `i386_init()` sets `max_cpus_from_firmware` and `max_ncpus` to one.
  This sizes the initial PERCPU state for the bootstrap CPU and limits the
  configured boot maximum. It does not filter platform CPU enumeration or
  prove that a non-bootstrap CPU cannot be registered. The future hosted entry
  must expose only the bootstrap CPU or explicitly refuse AP registration, and
  verify that behavior before making any SMP or single-CPU runtime claim.
- The x86_64 TrustCache physmap helper checks physical ownership. A non-empty
  TrustCache segment must fit entirely inside the Linux-owned reservation
  before conversion to a virtual pointer; a short header is rejected before
  `num_caches` is read. Zero-length segments are not mapped.

The unhosted EFI and TrustCache branches retain the pinned source behavior.
These guards do not provide a loader, install page tables, enter XNU, or prove
host recovery. They are static boundaries for a future hosted implementation.

## Evidence limits

`tests/x86_64/test-xnu-hosted-pmap-patch.sh` checks the exact source hashes,
patch application and reversal, the hosted refusal/skip branches, and the
TrustCache range-check ordering. The existing range and page-table fixtures
remain synthetic. No EFI firmware table was read, no TrustCache was loaded,
and no XNU entry or return was attempted.

The hosted x86_64 path remains experimental. Before enabling EFI/ACPI or
hibernation, validate every complete physical and virtual extent against an
explicit loader ownership contract and test malformed, overflowing, and
cross-boundary tables. Before enabling TrustCache, validate the loader's
segment format and every module extent against the reserved range. None of
these checks substitutes for the still-missing source-matched Tahoe build,
Linux/XNU state-transition recovery, or separate physical Intel and AMD
acceptance runs.
