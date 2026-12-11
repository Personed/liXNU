# Lease-backed x86 boot metadata preflight

The exact-large fallback case in `test-fki-lease-fallback-vm.sh` uses the
exported `fki_contig_alloc()` API to obtain the real 128 MiB Linux boot
reservation lease. While that lease is held, the test composes and validates
the BootArgs core fields, reservation layout, and two-entry EFI map against
public XNU `xnu-12377.121.6`. This source pin applies only to those helpers.

The probe separately builds a `lease_ptd_fixture`: only the 64 2 MiB entries
covering the lease are mapped, while all 2048 table entries are checked and
the rest must be zero. This is not a source-pinned XNU BootPTD. The pinned XNU
BootPTD identity maps the full 0–4 GiB range, so `actual_bootptd` is
`not_validated` and the fixture must never be passed to the kernel. After the
checks, the probe reaches the shared cleanup path, where `fki_contig_free()`
scrubs and releases the lease.

The kernel span, advertised physical-memory size, bootstrap budget, and
device-tree address range are structural fixture values; the test does not
stage a kernel image or create an ADT. The exact XNU/KDK provenance for Tahoe
26.7.3 (25G342) remains unverified, so this test does not establish target
compatibility or bootability.

This test is independent of the frozen #216 experimental pmap patch. It does
not apply that patch, generate or inspect `IdlePML4`, install `BootPTD`, read
or write CR3, enter XNU, or alter the x86 refusal stub or `fki_caps()==0`.
Any failure after lease acquisition goes through `fki_contig_free()` before
the probe returns the error.
