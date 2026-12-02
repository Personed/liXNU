# Lease-backed x86 boot metadata preflight

The exact-large fallback case in `test-fki-lease-fallback-vm.sh` uses the
exported `fki_contig_alloc()` API to obtain the real 128 MiB Linux boot
reservation lease. While that lease is held, the test composes and validates
only the existing x86 BootArgs core fields, reservation layout, two-entry EFI
memory map, and `BootPTD` table in the lease-backed memory. The probe verifies
the map and all 2048 page-directory entries, then reaches the shared cleanup
path, where `fki_contig_free()` scrubs and releases the lease.

The fixture is pinned to public XNU `xnu-12377.121.6`, commit
`ac9718fb1af618d5ce8678d0dc6e8a58f252216f` (26.5). Its kernel span, advertised
physical-memory size, bootstrap budget, and device-tree address range are
structural fixture values; it does not stage a kernel image or create an ADT.
The existing helper headers state that this is not a complete EFI handoff.
The exact XNU/KDK provenance for Tahoe 26.7.3 (25G342) remains unverified, so
this test does not establish target compatibility or bootability.

This test is independent of the frozen #216 experimental pmap patch. It does
not apply that patch, generate or inspect `IdlePML4`, install `BootPTD`, read
or write CR3, enter XNU, or alter the x86 refusal stub or `fki_caps()==0`.
Any failure after lease acquisition goes through `fki_contig_free()` before
the probe returns the error.
