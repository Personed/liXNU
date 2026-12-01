# Experimental bounded x86 boot reservation

The Debian 13 kernel headers inspected in `x86_64-bootstrap-reservation.md`
do not export the page-search wrapper needed for a large runtime allocation.
This experiment tests a different mechanism: an explicitly patched Linux
kernel reserves a bounded region before Linux hands free memory to the buddy
allocator. The experimental x86 FKI backend can use it for the bounded
128 MiB BootKC profile; this does not enable XNU.

`patches/linux/x86_64/0001-bounded-boot-reservation.patch` targets **upstream
Linux 6.12**, not a Debian package. The disposable test build verifies the
source archive and the early-boot and memblock files on which the patch relies.
Porting it to a distribution kernel requires a separate source audit and test.

## Reservation and lease

The optional `lixnu_reserve=SIZE:ALIGN:LIMIT` kernel argument uses decimal or
`0x`/`0X` hexadecimal bytes with an optional single leading `+`; leading
zeroes in decimal values do not imply octal.
`LIMIT` is an exclusive physical upper bound. Size and
limit must be page-aligned, alignment must be a power of two at least one page,
and the limit must be at most 4 GiB. Invalid, duplicate, or unsatisfiable
requests never fall back to an unbounded reservation. A duplicate argument
disables leasing even when the first reservation was physically successful; the
memory remains reserved but no lease is exposed. With no valid reservation, or
after a duplicate disables the lease, acquisition returns `-ENODEV`.

The pinned Linux startup calls the handler after `setup_arch()` has populated
memblock and before the buddy allocator starts. The handler asks memblock for a
nonzero range strictly below the limit and checks the result's bounds,
alignment, and full coverage by reserved memblock ranges. If those checks
fail, it does not expose the address or attempt to unreserve an extent whose
ownership is uncertain. A successful region stays reserved until reboot.

A GPL-exported built-in provider grants at most one lease at a time. Its mutex
serializes acquisition, guarded operations, and release. A lease carries the
physical extent and a monotonic generation: an active lease blocks other acquisition, while an old
or altered lease cannot release the current one. The generation is an
ownership token, not a security boundary against other kernel code. Returning
a lease does not return the reserved pages to Linux. A consumer must remove
its mappings, scrub any sensitive contents, and prove quiescence before
returning the lease; this provider cannot independently establish those
conditions. A leaked lease remains unavailable until reboot.

`lixnu_boot_reserve_run()` checks the exact lease and invokes a non-reentrant
callback while holding the provider mutex, leaving the lease active.
`lixnu_boot_reserve_finish()` requires a non-null cleanup callback and releases
the lease only when that callback returns zero. `run()` and `finish()` reject a
null callback with `-EINVAL`. A stale lease never invokes either callback, and
a failing callback leaves the lease held. `lixnu_boot_reserve_release()` is the
cleanup-free operation for clients that have already completed their cleanup.
Callbacks must not call back into this provider.

For the tested 80 MiB BootKC layout, a sample 128 MiB reservation is:

```
lixnu_reserve=0x08000000:0x200000:0x3e800000
```

The ceiling is a conservative limit for the pinned default `NKPT=500` profile,
not a substitute for validating the actual artifact and returned address with
the boot-layout validator. The experimental FKI fallback validates that layout
before writing or exposing the memory.

## Disposable VM validation

The workflow `x86_64 bounded boot reservation` downloads the pinned upstream
source, builds a small patched x86_64 Linux kernel, and boots disposable QEMU
guests with Intel and AMD virtual CPU identities. The GPL test module verifies all pages in the 128 MiB extent remain
reserved, writes and reads the full extent, scrubs it, checks exclusive and
concurrent acquisition, rejects modified and stale leases, and reacquires the
same extent with a new generation. Separate boots exercise missing arguments,
duplicate arguments failing closed, signed positive values, decimal values with leading zeroes,
invalid alignment and ceiling, and an unavailable range.
Each successful guest unloads the probe and powers off.

A second disposable-VM harness, `tests/x86_64/test-boot-reserve-staging-vm.sh`, validates the lease-backed staging contract without changing the generic FKI allocator. Its separate test module acquires the lease, proves concurrent acquisition is rejected and stale release is refused, validates the 128 MiB extent and 2 MiB BootKC alignment, always performs and verifies complete initial zeroing, stages the digest-bound synthetic whole image and firmware+manifest inputs, validates malformed/overlap/digest negatives before writes, scrubs the full extent, releases the exact generation, and only then unloads. Small 4 KiB/2 MiB allocation controls continue through `alloc_pages_exact` and do not consume the lease. Host-side validation ties every successful or rejected transaction to the same physical address and generation. The harness boots absent, undersized, and unavailable reservation profiles as fail-closed negatives and uses a deterministic synthetic misaligned lease to prove consumer-side 2 MiB alignment refusal. This is still synthetic staging evidence only: it does not integrate `fki_contig_alloc`, execute XNU, apply fixups, install real page tables, or validate physical hardware.

The hosted seed case prepares the writable ADT two pages into the initialized
lease. It waits for the Linux RNG, generates 256 bytes, builds and validates
the ADT, and clears the temporary seed. The probe checks `/chosen/random-seed`
and that all bytes outside the ADT stayed zero. A renamed seed property must
fail validation. The probe then scrubs and verifies the reservation before
release. The next generation prepares its
own ADT, then scrubs, releases and unloads in order. The console records the
length and the lease identity. The XNU reader and mixer are exercised by the
separate hosted pmap fixture.

The staging probe rereads the full extent before releasing a refusal that
reported no writes. A synthetic dirty byte at the end of the lease verifies
that an unreported write changes the failure to `-EIO` and requires verified
scrubbing before release. Failed zeroing or scrub verification retains the
lease. A verified whole-image fixture is first submitted with a different
SHA-256 and then with its correct digest. The serial validator requires the
refusal readback, release of the same generation, and a successful retry.
An independent Intel virtual CPU boot injects a dirty byte before the initial
zero readback and requires quarantine of that generation and `-EBUSY` on an
explicit retry. The existing PTE scrub-failure checks run separately.

To repeat with a disposable, unmodified upstream source checkout:

```sh
bash tests/x86_64/build-boot-reserve-test-kernel.sh /tmp/linux-6.12 /tmp/linux-build
bash tests/x86_64/test-boot-reserve-vm.sh /tmp/linux-build \
  /tmp/linux-build/arch/x86/boot/bzImage "$(command -v busybox)"
bash tests/x86_64/test-boot-reserve-staging-vm.sh /tmp/linux-build \
  /tmp/linux-build/arch/x86/boot/bzImage "$(command -v busybox)"
```

The build script **modifies the supplied Linux source tree**; use a disposable
copy. It needs Linux kernel build dependencies, and the VM test needs QEMU,
static BusyBox, `cpio`, and `gzip`. This is evidence for the tested upstream
kernel and virtual CPU profiles only. It does not test a distribution kernel, an actual
XNU boot, memory encryption, physical Intel or AMD hosts, or
safe release after XNU execution.
